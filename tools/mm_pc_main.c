// mm_pc_main.c —— PC 端验证主程序
//
// 用途：在 PC 上加载与 ESP32 完全相同的权重与 tokenizer，跑前向传播并
//       转储中间值，供与 PyTorch 参考实现逐层对拍。
//
// 编译：
//   gcc -O2 -std=c11 -I. mm_backend_pc.c mm_model.c mm_pie.c mm_tok.c \
//       tools/mm_pc_main.c -o build/mm_pc -lm
//
// 用法：
//   ./mm_pc <weights.bin> <scales.bin> <tok_pack.bin> "<prompt>"
//   ./mm_pc ... --dump-topk 5          同时打印 top-5 logits
//   ./mm_pc ... --raw                  不加 ChatML 模板，直接编码 prompt

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "mm_model.h"
#include "mm_tok.h"

// 与固件 minimind_esp32.ino 保持一致
// 可用 -DSYS_PROMPT='"..."' 覆盖，便于批量对比不同系统提示词
#ifndef SYS_PROMPT
#define SYS_PROMPT  "简短回复问题。用中文回答。"
#endif
#define MAX_NEW_TOK 32

static int cmp_desc(const void *a, const void *b) {
    float fa = *(const float *)a, fb = *(const float *)b;
    return (fa < fb) - (fa > fb);
}

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr,
            "usage: %s <weights.bin> <scales.bin> <tok_pack.bin> <prompt> [options]\n"
            "options:\n"
            "  --raw            不套 ChatML 模板，直接编码 prompt\n"
            "  --dump-topk N    打印 logits 的 top-N（默认 5）\n"
            "  --decode N       生成 N 个 token，默认 0 即只做完 prefill\n"
            "  --temp T         采样温度，0=贪心（默认），>0 启用随机采样\n"
            "  --topk K         采样时限制候选数量，0=全词表\n"
            "  --seed S         随机种子，默认 12345（便于复现）\n",
            argv[0]);
        return 2;
    }

    const char *wpath = argv[1];
    const char *spath = argv[2];
    const char *tpath = argv[3];
    const char *user  = argv[4];

    int   raw      = 0;
    int   topk     = 5;
    int   gen_n    = 0;
    float temp     = 0.0f;   // 0 = 贪心
    int   gen_k    = 0;      // 0 = 不限制
    uint32_t seed  = 12345u;

    for (int i = 5; i < argc; i++) {
        if (strcmp(argv[i], "--raw") == 0)          raw = 1;
        else if (strcmp(argv[i], "--dump-topk") == 0 && i + 1 < argc) topk  = atoi(argv[++i]);
        else if (strcmp(argv[i], "--decode") == 0 && i + 1 < argc)    gen_n = atoi(argv[++i]);
        else if (strcmp(argv[i], "--temp") == 0 && i + 1 < argc)      temp  = (float)atof(argv[++i]);
        else if (strcmp(argv[i], "--topk") == 0 && i + 1 < argc)      gen_k = atoi(argv[++i]);
        else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc)      seed  = (uint32_t)strtoul(argv[++i], NULL, 10);
    }

    // ---- tokenizer ----
    mm_tok *tok = mmt_load(tpath);
    if (!tok) {
        fprintf(stderr, "[E] tokenizer load failed: %s\n", tpath);
        return 1;
    }
    fprintf(stderr, "[I] tokenizer ok (eos=%d)\n", mmt_eos(tok));

    // ---- 拼 prompt ----
    char prompt[1024];
    if (raw) {
        snprintf(prompt, sizeof(prompt), "%s", user);
    } else {
        snprintf(prompt, sizeof(prompt),
            "<|im_start|>system\n%s<|im_end|>\n"
            "<|im_start|>user\n%s<|im_end|>\n"
            "<|im_start|>assistant\n",
            SYS_PROMPT, user);
    }

    int ids[512];
    int n_ids = mmt_encode(tok, prompt, ids, 512);
    if (n_ids <= 0) {
        fprintf(stderr, "[E] encode failed\n");
        return 1;
    }
    fprintf(stderr, "[I] prompt tokens: %d\n", n_ids);

    // 把编码结果打到 stdout，供脚本与 Python 侧对比
    printf("TOKENS %d\n", n_ids);
    printf("IDS");
    for (int i = 0; i < n_ids; i++) printf(" %d", ids[i]);
    printf("\n");

    // ---- 模型 ----
    mm_ctx ctx;
    int rc = mm_model_init(&ctx, wpath, spath);
    if (rc != MM_OK) {
        fprintf(stderr, "[E] mm_model_init failed rc=%d\n", rc);
        return 1;
    }
    fprintf(stderr, "[I] model ready: %d tensors\n", ctx.n_tensors);

    // ---- prefill ----
    for (int i = 0; i < n_ids; i++) {
        rc = mm_forward(&ctx, ids[i], i);
        if (rc != MM_OK) {
            fprintf(stderr, "[E] prefill failed at %d rc=%d\n", i, rc);
            return 1;
        }
    }
    fprintf(stderr, "[I] prefill done\n");

    // ---- 转储 logits 统计与 top-k ----
    int nv = MM_VOCAB;
    double sum = 0.0;
    float  mx  = -INFINITY, mn = INFINITY;
    for (int i = 0; i < nv; i++) {
        sum += ctx.logits[i];
        if (ctx.logits[i] > mx) mx = ctx.logits[i];
        if (ctx.logits[i] < mn) mn = ctx.logits[i];
    }
    printf("LOGITS_STATS n=%d min=%.6f max=%.6f mean=%.6f\n",
           nv, mn, mx, sum / nv);

    // top-k（简单选择，nv 只有 6400）
    if (topk > 0 && topk <= nv) {
        int *arg = (int *)malloc(sizeof(int) * nv);
        for (int i = 0; i < nv; i++) arg[i] = i;
        // 选择排序只排前 topk 个
        for (int k = 0; k < topk; k++) {
            int best = k;
            for (int j = k + 1; j < nv; j++)
                if (ctx.logits[arg[j]] > ctx.logits[arg[best]]) best = j;
            int t = arg[k]; arg[k] = arg[best]; arg[best] = t;
            char piece[64];
            int len = mmt_decode_one(tok, arg[k], piece, sizeof(piece) - 1);
            piece[len > 0 ? len : 0] = 0;
            printf("TOP%d id=%5d logit=%.6f tok=%s\n", k + 1, arg[k], ctx.logits[arg[k]], piece);
        }
        free(arg);
    }

    // ---- 打印全体 logits（供 Python 精确比对）----
    printf("LOGITS_FULL");
    for (int i = 0; i < nv; i++) printf(" %.6f", ctx.logits[i]);
    printf("\n");

    // ---- 可选：贪心生成 ----
    if (gen_n > 0) {
        printf("GEN_START\n");
        int pos   = n_ids;
        uint32_t rng = seed ? seed : 12345u;
        int token = (temp > 0.0f)
                  ? mm_sample(ctx.logits, nv, temp, gen_k, &rng)
                  : mm_argmax(ctx.logits, nv);
        int eos   = mmt_eos(tok);
        fprintf(stderr, "[I] sampling: %s\n",
                temp > 0.0f ? "temperature" : "greedy");
        for (int step = 0; step < gen_n; step++) {
            if (token == eos) { printf("GEN_EOS\n"); break; }
            char piece[64];
            int len = mmt_decode_one(tok, token, piece, sizeof(piece) - 1);
            piece[len > 0 ? len : 0] = 0;
            printf("GEN tok=%d %s\n", token, piece);

            if (pos >= MM_MAX_CTX) { printf("GEN_CTX_FULL\n"); break; }
            rc = mm_forward(&ctx, token, pos);
            if (rc != MM_OK) { printf("GEN_FAIL rc=%d\n", rc); break; }
            pos++;
            token = (temp > 0.0f)
                  ? mm_sample(ctx.logits, nv, temp, gen_k, &rng)
                  : mm_argmax(ctx.logits, nv);
        }
        printf("GEN_END\n");
    }

    mm_model_free(&ctx);
    mmt_free(tok);
    return 0;
}
