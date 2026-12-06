// mm_model.h —— MiniMind2-Small 推理内核公共接口
// 设计目标: 同一份推理代码既能跑在 PC(验证) 也能跑在 ESP32-S3(部署),
//           差异全部收敛到 mm_backend.h 的读文件/内存分配抽象。
#ifndef MM_MODEL_H
#define MM_MODEL_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---------- 模型超参 (MiniMind2-Small, 以导出权重为准) ----------
#define MM_HIDDEN        512
#define MM_LAYERS        8
#define MM_QHEADS        8
#define MM_KVHEADS       2
#define MM_HEAD_DIM      64
#define MM_INTERMEDIATE  1408      // 实测权重 gate_proj.shape[0]=1408 (不是 1664!)
#define MM_VOCAB         6400
#define MM_RMS_EPS       1e-6f
#define MM_ROPE_THETA    1e6f
#define MM_GRP_MAX       128       // 最大量化分组 (实际值从 meta 读)
#define MM_MAX_CTX       256       // KV cache 上下文 (512->256 省 2MB PSRAM 给权重缓存)
#define MM_USE_QK_NORM   0         // 该权重无 per-head q/k norm

#define MM_KVDIM         (MM_KVHEADS * MM_HEAD_DIM)   // 128
#define MM_QDIM          (MM_QHEADS * MM_HEAD_DIM)    // 512

// ---------- 错误码 ----------
enum {
    MM_OK = 0,
    MM_ERR_OPEN = -1,
    MM_ERR_MAGIC = -2,
    MM_ERR_PARSE = -3,
    MM_ERR_NOMEM = -4,
    MM_ERR_TENSOR = -5,
    MM_ERR_RANGE = -6,
};

// 张量索引(由 mm_model_init 按名字解析后缓存)
typedef struct {
    int embed, norm;
    int ln1[MM_LAYERS], ln2[MM_LAYERS];
    int q[MM_LAYERS], k[MM_LAYERS], v[MM_LAYERS], o[MM_LAYERS];
    int gate[MM_LAYERS], up[MM_LAYERS], down[MM_LAYERS];
} mm_tensor_idx;

typedef struct {
    int   n_tensors;
    int   kv_len;            // 当前 KV cache 已填充长度
    int   last_token;        // 最近一次 forward 的输入 token
    mm_tensor_idx idx;
    float *logits;           // [MM_VOCAB]
} mm_ctx;

// ---------- 生命周期 ----------
int  mm_model_init(mm_ctx *ctx, const char *weights_path, const char *scales_path);
void mm_model_free(mm_ctx *ctx);

// ---------- 推理 ----------
// 处理单个 token (pos 为绝对位置)，结果 logits 写入 ctx->logits
int  mm_forward(mm_ctx *ctx, int token, int pos);
// 采样: greedy 或 top-k
int  mm_argmax(const float *logits, int n);
int  mm_sample(const float *logits, int n, float temperature, int top_k, uint32_t *rng);

// ---------- 调试 ----------
void mm_set_debug(int on);
uint32_t mm_dbg_getrow_calls(void);
void mm_dbg_cache_stats(int *hits, int *miss);
uint32_t mm_dbg_flash_rows(void);
void mm_dbg_io_stats(uint32_t *calls, uint64_t *bytes);
void mm_dbg_io_reset(void);

// ---------- 工具 ----------
// 取某个 2D int4 张量的第 row 行, 反量化为 float out[N] (N 为原宽度)
int  mm_get_row(mm_ctx *ctx, int tensor_idx, int row, float *out, int n);

#ifdef __cplusplus
}
#endif

#endif // MM_MODEL_H
