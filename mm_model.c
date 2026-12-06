// mm_model.c —— MiniMind2-Small 推理内核实现
//
// 结构 (以导出权重 full_sft_512.pth 为准):
//   embed_tokens(6400,512) -> 8 × [ RMSNorm -> attn(q,k,v,o) -> 残差
//                                  RMSNorm -> FFN(swiGLU: down(silu(gate)*up)) -> 残差 ]
//   -> final RMSNorm -> lm_head (= embed_tokens, tie)
//
// 注意: 该权重 **无 per-head q_norm/k_norm**; intermediate=1408; head_dim=64。
// RoPE: GPT-NeoX rotate_half 风格 (前半/后半交换), theta=1e6。
#include "mm_model.h"
#include "mm_backend.h"
#include "mm_pie.h"
#include "mm_prefetch.h"

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>

// ---------------- 全局运行缓冲 (ESP32 上必须放 PSRAM) ----------------
// 小缓冲留静态; 大块(KV cache / RoPE 表)改成运行时分配
static float g_x[MM_HIDDEN];
static float g_res[MM_HIDDEN];
static float g_hn[MM_HIDDEN];
static float g_q[MM_QDIM];
static float g_k[MM_KVDIM];
static float g_v[MM_KVDIM];
static float g_att[MM_QDIM];
static float g_scores[MM_MAX_CTX];
static float g_ff[MM_INTERMEDIATE];
static float g_ff2[MM_INTERMEDIATE];
static float g_row[MM_HIDDEN > MM_INTERMEDIATE ? MM_HIDDEN : MM_INTERMEDIATE];

// 大块: 运行时从 PSRAM 分配
#define KV_ELEMS   ((size_t)MM_LAYERS * 2 * MM_MAX_CTX * MM_KVDIM)
#define ROPE_ELEMS ((size_t)MM_MAX_CTX * (MM_HEAD_DIM / 2))
static float *g_kv  = NULL;   // [MM_LAYERS][2][MM_MAX_CTX][MM_KVDIM]
static float *g_cos = NULL;   // [MM_MAX_CTX][MM_HEAD_DIM/2]
static float *g_sin = NULL;

// ---------------- 文件句柄 & 张量表 ----------------
typedef struct {
    char     name[64];
    int      ndim;
    uint32_t shape[4];
    int      dtype_size;
    uint64_t offset;
    uint64_t nbytes;
    uint64_t sc_offset;   // 在 scales 文件中的偏移 (仅 2D + int4)
} mm_tensor;

static int g_group_size = 128;      // 从 meta 读取
static int g_scales_bpe  = 2;       // 2=fp16, 1=fp8
static uint64_t g_sc_bytes = 0;     // 实际 scales 数据字节数 (parse_header 累加得出)

static mm_file  *g_wf = NULL, *g_sf = NULL;
static const uint8_t *g_wm = NULL, *g_sm = NULL;   // mmap 指针 (NULL=未映射)
static mm_tensor g_tensors[128];
static int       g_nt = 0;

// ---------------- 小工具: 小端读取 ----------------
static uint16_t rd_u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd_u64(const uint8_t *p) {
    return (uint64_t)rd_u32(p) | ((uint64_t)rd_u32(p + 4) << 32);
}

// ---------------- 解析 MMQ1 头 ----------------
static int parse_header(const char *wpath, const char *spath) {
    mmb_log("[init] opening partitions...\n");
    g_wf = mmb_open(wpath);
    if (!g_wf) { mmb_log("[E] weights partition open failed\n"); return MM_ERR_OPEN; }
    g_sf = mmb_open(spath);
    if (!g_sf) { mmb_log("[E] scales partition open failed\n"); return MM_ERR_OPEN; }

    uint8_t hdr[12];
    mmb_log("[init] reading header...\n");
    if (mmb_read(g_wf, 0, hdr, 12) != 12) { mmb_log("[E] header read failed\n"); return MM_ERR_PARSE; }
    if (memcmp(hdr, "MMQ1", 4) != 0) return MM_ERR_MAGIC;
    uint32_t nt   = rd_u32(hdr + 4);
    uint32_t mlen = rd_u32(hdr + 8);
    mmb_log("[init] magic ok, n_tensors=%u meta_len=%u\n", nt, mlen);
    if (nt > 128) { mmb_log("[E] too many tensors\n"); return MM_ERR_PARSE; }
    g_nt = (int)nt;

    // 读整个 descriptor 段 (含 meta)
    size_t desc_bytes = (size_t)mlen + (size_t)nt * 96;   // 粗估上限, 后续按实际累加
    mmb_log("[init] allocating %u bytes for descriptors...\n", (unsigned)(desc_bytes + 4096));
    uint8_t *buf = (uint8_t *)mmb_alloc(desc_bytes + 4096);
    if (!buf) { mmb_log("[E] descriptor buffer alloc failed\n"); return MM_ERR_NOMEM; }
    mmb_log("[init] descriptor buffer ok at %p\n", (void*)buf);
    // 实际长度: 从 12 开始一直读到 data 起点; 先读足够多的字节
    size_t avail = mmb_size(g_wf) - 12;
    size_t want = desc_bytes + 4096 < avail ? desc_bytes + 4096 : avail;
    if (mmb_read(g_wf, 12, buf, want) != (long)want) { mmb_free(buf); return MM_ERR_PARSE; }

    // 从 meta json 里抠 group_size 与 scales_dtype (简易字符串查找)
    {
        char *js = (char *)buf;
        char *k = strstr(js, "\"group_size\"");
        if (k) {
            char *c = strchr(k, ':');
            if (c) g_group_size = atoi(c + 1);
        }
        if (strstr(js, "fp8_e4m3")) g_scales_bpe = 1;
        else g_scales_bpe = 2;
        if (g_group_size <= 0 || g_group_size > MM_GRP_MAX) g_group_size = 128;
        mmb_log("[init] group_size=%d scales_bpe=%d\n", g_group_size, g_scales_bpe);
    }

    size_t p = (size_t)mlen;   // 跳过 meta json
    uint64_t sc_pos = 0;       // scales 文件游标
    for (int i = 0; i < g_nt; i++) {
        if (p + 2 > want) { mmb_free(buf); return MM_ERR_PARSE; }
        uint16_t nl = rd_u16(buf + p); p += 2;
        if (p + nl + 1 > want || nl >= sizeof(g_tensors[i].name)) { mmb_free(buf); return MM_ERR_PARSE; }
        memcpy(g_tensors[i].name, buf + p, nl);
        g_tensors[i].name[nl] = 0;
        p += nl;
        uint8_t nd = buf[p++];
        if (nd > 4 || p + 4 * nd + 1 + 16 > want) { mmb_free(buf); return MM_ERR_PARSE; }
        g_tensors[i].ndim = nd;
        for (int d = 0; d < nd; d++) { g_tensors[i].shape[d] = rd_u32(buf + p); p += 4; }
        g_tensors[i].dtype_size = buf[p++];
        g_tensors[i].offset  = rd_u64(buf + p); p += 8;
        g_tensors[i].nbytes  = rd_u64(buf + p); p += 8;

        // scales 布局: 只有 2D int4(int8) 量化张量有 scale (fp16, M x ceil(N/gs))
        // dts=3 是未量化的 fp16 权重，不带 scales
        g_tensors[i].sc_offset = sc_pos;
        if (nd == 2 && (g_tensors[i].dtype_size == 1 || g_tensors[i].dtype_size == 2)) {
            // shape[1] 的语义按 dtype 而异：
            //   dts=1 (int4)  shape[1] 是打包后宽度 = N/2  => 原 N = shape[1]*2
            //   dts=2 (int8)  shape[1] 就是原 N（不打包）
            uint32_t origN = (g_tensors[i].dtype_size == 1)
                           ? g_tensors[i].shape[1] * 2
                           : g_tensors[i].shape[1];
            uint32_t ng    = (origN + g_group_size - 1) / g_group_size;
            sc_pos += (uint64_t)g_tensors[i].shape[0] * ng * (uint64_t)g_scales_bpe;
        }
    }
    g_sc_bytes = sc_pos;
    mmb_log("[init] parsed %d tensors, scales bytes=%u\n", g_nt, (unsigned)sc_pos);
    mmb_free(buf);

    // 尝试 mmap: 成功则后续所有读取走 cache, 快 10 倍以上
    g_wm = mmb_mmap(g_wf);
    g_sm = mmb_mmap(g_sf);
    if (g_wm && g_sm) mmb_log("[init] mmap OK (fast path)\n");
    else              mmb_log("[init] mmap FAILED (fallback to esp_partition_read)\n");
    return MM_OK;
}

// 按名字找张量索引
static int find_tensor(const char *name) {
    for (int i = 0; i < g_nt; i++)
        if (strcmp(g_tensors[i].name, name) == 0) return i;
    return -1;
}

static int need(const char *name) {
    int i = find_tensor(name);
    if (i < 0) mmb_log("[warn] tensor not found: %s\n", name);
    return i;
}

// ---------------- fp16 -> fp32 ----------------
static float fp16_to_f32(uint16_t h) {
    uint32_t sign = (uint32_t)(h & 0x8000) << 16;
    uint32_t exp  = (h >> 10) & 0x1F;
    uint32_t man  = h & 0x3FF;
    uint32_t f;
    if (exp == 0) {
        if (man == 0) {
            f = sign;
        } else {
            exp = 127 - 15 + 1;
            while ((man & 0x400) == 0) { man <<= 1; exp--; }
            man &= 0x3FF;
            f = sign | (exp << 23) | (man << 13);
        }
    } else if (exp == 0x1F) {
        f = sign | 0x7F800000 | (man << 13);
    } else {
        f = sign | ((exp + 127 - 15) << 23) | (man << 13);
    }
    float r;
    memcpy(&r, &f, sizeof(r));
    return r;
}

// ---------------- fp8 e4m3 -> fp32 ----------------
static float fp8_e4m3_to_f32(uint8_t b) {
    int sign = (b >> 7) & 1;
    int e = (b >> 3) & 0xF;
    int m = b & 0x7;
    float v;
    if (e == 0) {
        v = (float)m / 8.0f * powf(2.0f, -6.0f);
    } else if (e == 0xF) {
        v = (m == 0x7) ? 0.0f / 0.0f : INFINITY;   // NaN / Inf
    } else {
        v = (1.0f + (float)m / 8.0f) * powf(2.0f, (float)(e - 7));
    }
    return sign ? -v : v;
}

// ---------------- 读 int4 行并反量化 ----------------
// 返回 MM_OK; out 长度 = 原宽度 N
// 复用缓冲: 避免每次 mmb_alloc/free (原实现每 token 调用上万次堆分配!)
// 单行字节缓冲。容量必须覆盖所有 dtype 的最长行：
//   int4  打包: N/2  <= 1408/2 = 704
//   int8  不打包: N   <= 1408
//   fp16  不打包: N*2 <= 2816   <- 最大
// 历史 bug：这里原为 MM_HIDDEN*2 = 1024，导致 int8(1408) 与 fp16(2816)
// 都会越界写，表现为输出里出现截断的坏字节（如 "机��式"）。
#define MM_ROW_BYTES_MAX  (((MM_HIDDEN > MM_INTERMEDIATE ? MM_HIDDEN : MM_INTERMEDIATE)) * 2)
static uint8_t  g_row_bytes[MM_ROW_BYTES_MAX];
static uint8_t  g_sc_raw[MM_HIDDEN];              // scale 原始字节
static uint32_t g_row_calls = 0;                  // 诊断计数

uint32_t mm_dbg_getrow_calls(void) { return g_row_calls; }

// 读未量化 fp16 权重的第 row 行（PC 对照用）
static int get_row_f16(int t_idx, int row, float *out, int n_orig) {
    if (t_idx < 0) return MM_ERR_TENSOR;
    const mm_tensor *t = &g_tensors[t_idx];
    if (t->ndim != 2) return MM_ERR_TENSOR;
    int n = (int)t->shape[1];
    if (n != n_orig) return MM_ERR_TENSOR;
    if (t->nbytes != (uint64_t)t->shape[0] * n * 2) return MM_ERR_TENSOR;
    if (n > (int)(sizeof(g_row_bytes) / 2)) return MM_ERR_TENSOR;

    g_row_calls++;

    uint64_t off = t->offset + (uint64_t)row * (uint64_t)n * 2;
    if (mmb_read(g_wf, off, g_row_bytes, (size_t)n * 2) != (long)(n * 2))
        return MM_ERR_PARSE;

    const uint16_t *h = (const uint16_t *)g_row_bytes;
    for (int i = 0; i < n; i++) out[i] = fp16_to_f32(h[i]);
    return MM_OK;
}

// 读 int8 量化权重的第 row 行并反量化
static int get_row_i8(int t_idx, int row, float *out, int n_orig) {
    if (t_idx < 0) return MM_ERR_TENSOR;
    const mm_tensor *t = &g_tensors[t_idx];
    if (t->ndim != 2) return MM_ERR_TENSOR;
    int n = (int)t->shape[1];
    if (n != n_orig) return MM_ERR_TENSOR;

    g_row_calls++;
    uint64_t off = t->offset + (uint64_t)row * (uint64_t)n;
    if (mmb_read(g_wf, off, g_row_bytes, (size_t)n) != (long)n) return MM_ERR_PARSE;

    int gs = g_group_size, sb = g_scales_bpe;
    int ng = (n_orig + gs - 1) / gs;
    size_t sc_bytes = (size_t)ng * sb;
    if (sc_bytes > sizeof(g_sc_raw)) return MM_ERR_TENSOR;
    uint64_t sc_off = t->sc_offset + (uint64_t)row * ng * sb;
    if (mmb_read(g_sf, sc_off, g_sc_raw, sc_bytes) != (long)sc_bytes) return MM_ERR_PARSE;

    for (int i = 0; i < n; i++) {
        int8_t v = (int8_t)g_row_bytes[i];
        float sc = (sb == 2) ? fp16_to_f32(((const uint16_t *)g_sc_raw)[i / gs])
                             : fp8_e4m3_to_f32(g_sc_raw[i / gs]);
        out[i] = (float)v * sc;
    }
    return MM_OK;
}

static int get_row_int4(int t_idx, int row, float *out, int n_orig) {
    if (t_idx < 0) return MM_ERR_TENSOR;
    const mm_tensor *t = &g_tensors[t_idx];
    if (t->ndim != 2) return MM_ERR_TENSOR;
    // fp16 / int8 权重走各自分支
    if (t->dtype_size == 3) return get_row_f16(t_idx, row, out, n_orig);
    if (t->dtype_size == 2) return get_row_i8(t_idx, row, out, n_orig);
    int n_packed = (int)t->shape[1];
    if (n_packed * 2 != n_orig) return MM_ERR_TENSOR;
    if (n_packed > (int)sizeof(g_row_bytes)) return MM_ERR_TENSOR;

    g_row_calls++;

    uint64_t row_off = t->offset + (uint64_t)row * (uint64_t)n_packed;
    if (mmb_read(g_wf, row_off, g_row_bytes, (size_t)n_packed) != (long)n_packed)
        return MM_ERR_PARSE;

    int gs = g_group_size;
    uint32_t ng = (uint32_t)((n_orig + gs - 1) / gs);
    int sb = g_scales_bpe;
    size_t sc_bytes = (size_t)ng * sb;
    if (sc_bytes > sizeof(g_sc_raw)) return MM_ERR_TENSOR;

    uint64_t sc_off = t->sc_offset + (uint64_t)row * ng * sb;
    if (mmb_read(g_sf, sc_off, g_sc_raw, sc_bytes) != (long)sc_bytes)
        return MM_ERR_PARSE;

    for (int k = 0; k < n_packed; k++) {
        uint8_t b = g_row_bytes[k];
        int lo = (int)(b & 0x0F);
        int hi = (int)((b >> 4) & 0x0F);
        if (lo >= 8) lo -= 16;
        if (hi >= 8) hi -= 16;
        int i0 = 2 * k, i1 = 2 * k + 1;
        float s0, s1;
        if (sb == 2) {
            s0 = fp16_to_f32(((uint16_t *)g_sc_raw)[i0 / gs]);
            s1 = fp16_to_f32(((uint16_t *)g_sc_raw)[i1 / gs]);
        } else {
            s0 = fp8_e4m3_to_f32(g_sc_raw[i0 / gs]);
            s1 = fp8_e4m3_to_f32(g_sc_raw[i1 / gs]);
        }
        out[i0] = (float)lo * s0;
        out[i1] = (float)hi * s1;
    }
    return MM_OK;
}


// ---------------- 读 1D fp32 权重 (RMSNorm) ----------------
static int get_vec_f32(int t_idx, float *out, int n) {
    if (t_idx < 0) return MM_ERR_TENSOR;
    const mm_tensor *t = &g_tensors[t_idx];
    if (t->nbytes != (uint64_t)n * 4) return MM_ERR_TENSOR;
    if (mmb_read(g_wf, t->offset, out, (size_t)n * 4) != (long)(n * 4)) return MM_ERR_PARSE;
    return MM_OK;
}

// ---------------- 算子 ----------------
static void rmsnorm_f32(float *out, const float *x, const float *w, int n, float eps) {
    double ss = 0;
    for (int i = 0; i < n; i++) ss += (double)x[i] * x[i];
    float r = 1.0f / sqrtf((float)(ss / n) + eps);
    for (int i = 0; i < n; i++) out[i] = x[i] * r * w[i];
}

// y[M] = W[M,N] @ x[N]  (W 为 int4 分组量化)
// ---- 方案B+: 张量级 PSRAM 缓存 (embed + 最热的前 N 层) ----
#define MM_CACHE_SLOTS  24                 // 最多缓存 24 个张量 (embed + 2层×9 + 余量)

typedef struct {
    int      tidx;          // 张量索引, -1 = 空槽
    uint8_t *w;             // 权重打包字节
    uint8_t *sc;            // scales
    int      M, np, scrow;  // 行数/每行打包字节/每行scale字节
} mm_cache_slot;

static mm_cache_slot g_cslots[MM_CACHE_SLOTS];
static int g_cslot_used = 0;

static uint8_t *g_embed_cache = NULL;      // 兼容旧字段 (指向 embed 槽)
static uint8_t *g_embed_sc    = NULL;      // 6400 x 8B (gs=64 时 8 组) = 51KB
static int      g_embed_tidx  = -1;        // 缓存的张量索引
static int      g_embed_M = 0, g_embed_packed = 0, g_embed_scrow = 0;
static int      g_embed_hits = 0, g_embed_miss = 0;
static uint32_t g_flash_rows = 0;      // 实际从 Flash 读的行数

// 双核预读上下文（v35）。未初始化或 PC 同步模式下行为与单核一致。
static mm_pf_ctx  g_pf;
static int        g_pf_ready = 0;

// 查缓存槽; 命中返回槽指针, 否则 NULL
static mm_cache_slot *cache_lookup(int t_idx) {
    for (int i = 0; i < g_cslot_used; i++)
        if (g_cslots[i].tidx == t_idx) return &g_cslots[i];
    return NULL;
}

// 把任意 2D int4 张量缓存到 PSRAM; 成功返回 1
static int try_cache_tensor(int t_idx, int N) {
    if (t_idx < 0) return 0;
    if (cache_lookup(t_idx)) return 1;           // 已缓存
    if (g_cslot_used >= MM_CACHE_SLOTS) return 0;
    const mm_tensor *t = &g_tensors[t_idx];
    if (t->ndim != 2) return 0;
    int M = (int)t->shape[0];
    int np = (int)t->shape[1];
    if (np * 2 != N) return 0;

    int gs = g_group_size, sb = g_scales_bpe;
    int ng = (N + gs - 1) / gs;
    size_t wlen = (size_t)M * np;
    size_t slen = (size_t)M * ng * sb;

    uint8_t *w = (uint8_t *)mmb_alloc(wlen);
    if (!w) return 0;
    uint8_t *s = (uint8_t *)mmb_alloc(slen);
    if (!s) { mmb_free(w); return 0; }

    if (mmb_read(g_wf, t->offset, w, wlen) != (long)wlen ||
        mmb_read(g_sf, t->sc_offset, s, slen) != (long)slen) {
        mmb_free(w); mmb_free(s);
        return 0;
    }
    int i = g_cslot_used++;
    g_cslots[i].tidx = t_idx;
    g_cslots[i].w = w;
    g_cslots[i].sc = s;
    g_cslots[i].M = M;
    g_cslots[i].np = np;
    g_cslots[i].scrow = ng * sb;
    mmb_log("[cache] slot %d <- tensor %d (%u KB + %u KB)\n",
            i, t_idx, (unsigned)(wlen/1024), (unsigned)(slen/1024));
    return 1;
}

// 尝试把 embed 张量缓存到 PSRAM; 成功返回 1
static int try_cache_embed(int t_idx, int N) {
    if (t_idx < 0) return 0;
    const mm_tensor *t = &g_tensors[t_idx];
    if (t->ndim != 2) return 0;
    int M = (int)t->shape[0];
    int np = (int)t->shape[1];
    if (np * 2 != N) return 0;

    int gs = g_group_size, sb = g_scales_bpe;
    int ng = (N + gs - 1) / gs;
    size_t wlen = (size_t)M * np;
    size_t slen = (size_t)M * ng * sb;

    g_embed_cache = (uint8_t *)mmb_alloc(wlen);
    if (!g_embed_cache) { mmb_log("[cache] embed alloc failed (%u B)\n", (unsigned)wlen); return 0; }
    g_embed_sc = (uint8_t *)mmb_alloc(slen);
    if (!g_embed_sc) { mmb_free(g_embed_cache); g_embed_cache = NULL; return 0; }

    if (mmb_read(g_wf, t->offset, g_embed_cache, wlen) != (long)wlen) {
        mmb_free(g_embed_cache); mmb_free(g_embed_sc);
        g_embed_cache = NULL; g_embed_sc = NULL; return 0;
    }
    if (mmb_read(g_sf, t->sc_offset, g_embed_sc, slen) != (long)slen) {
        mmb_free(g_embed_cache); mmb_free(g_embed_sc);
        g_embed_cache = NULL; g_embed_sc = NULL; return 0;
    }
    g_embed_tidx = t_idx;
    g_embed_M = M; g_embed_packed = np; g_embed_scrow = ng * sb;
    mmb_log("[cache] embed cached: %u KB weights + %u KB scales\n",
            (unsigned)(wlen/1024), (unsigned)(slen/1024));
    return 1;
}


// ---- scales 预转换: fp16 -> fp32, 避免内层循环反复调用 fp16_to_f32 ----
static float *g_sc_f32 = NULL;        // scales 转好的 float32 (PSRAM)
static size_t g_sc_f32_n = 0;

static int build_scales_f32(void) {
    if (g_sc_f32) return 1;
    // 关键: 用 parse_header 累加出的「实际 scales 字节数」, 不能用分区大小。
    // 分区按 4KB 扇区对齐并留有大量余量; 用分区大小会把尾部 0xFF 也当 fp16
    // 转换, 既浪费 PSRAM, 又让后续缓存装不下 (v35 实测症状:
    //   scales f32 占到 3584KB 而非 1576KB, embed 缓存分配失败, 速度反降)。
    size_t sc_actual = (size_t)g_sc_bytes;     // parse_header 中算出的值
    if (sc_actual == 0 || sc_actual > mmb_size(g_sf)) sc_actual = mmb_size(g_sf);
    size_t n_u16 = sc_actual / 2;              // fp16 个数
    size_t bytes = n_u16 * sizeof(float);
    g_sc_f32 = (float *)mmb_alloc(bytes);
    if (!g_sc_f32) { mmb_log("[E] scales f32 alloc failed (%u KB)\n", (unsigned)(bytes/1024)); return 0; }

    uint8_t *raw = (uint8_t *)mmb_alloc(64 * 1024);
    if (!raw) { mmb_free(g_sc_f32); g_sc_f32 = NULL; return 0; }
    size_t done = 0;
    while (done < n_u16) {
        size_t batch = 32 * 1024;              // 32K 个 fp16 一批
        if (batch > n_u16 - done) batch = n_u16 - done;
        size_t bb = batch * 2;
        if (mmb_read(g_sf, done * 2, raw, bb) != (long)bb) {
            mmb_free(raw); mmb_free(g_sc_f32); g_sc_f32 = NULL; return 0;
        }
        const uint16_t *h = (const uint16_t *)raw;
        for (size_t i = 0; i < batch; i++) g_sc_f32[done + i] = fp16_to_f32(h[i]);
        done += batch;
    }
    mmb_free(raw);
    g_sc_f32_n = n_u16;
    mmb_log("[init] scales -> f32: %u KB\n", (unsigned)(bytes/1024));
    return 1;
}

// ---- 激活量化: x -> int8 (每向量一个 scale), 供整数点积使用 ----
#define MM_MAXDIM_Q  (MM_HIDDEN > MM_INTERMEDIATE ? MM_HIDDEN : MM_INTERMEDIATE)
static int8_t g_x_i8[MM_MAXDIM_Q];
static float  g_x_scale = 1.0f;
static int    g_x_qlen = 0;

// 把 x[0..n) 量化成 int8, 返回 scale (= max|x| / 127)
static float quantize_x(const float *x, int n) {
    float mx = 1e-8f;
    for (int i = 0; i < n; i++) {
        float a = x[i] < 0 ? -x[i] : x[i];
        if (a > mx) mx = a;
    }
    float inv = 127.0f / mx;
    for (int i = 0; i < n; i++) {
        int v = (int)(x[i] * inv + (x[i] >= 0 ? 0.5f : -0.5f));
        if (v >  127) v =  127;
        if (v < -127) v = -127;
        g_x_i8[i] = (int8_t)v;
    }
    g_x_qlen = n;
    return mx / 127.0f;      // 反量化乘数
}

// ---- 批量行缓冲: 一次读 ROWS_PER_BATCH 行, 反量化后算完再读下一批 ----
#define BATCH_BUF_KB   512  // 每批缓冲 512KB (PSRAM, 覆盖最大矩阵 360KB)
#define MM_MAXDIM  (MM_HIDDEN > MM_INTERMEDIATE ? MM_HIDDEN : MM_INTERMEDIATE)  // 1408

// 缓冲按最大维度 1408 分配, 否则 down_proj(N=1408) 会越界写
// 动态缓冲 (PSRAM): 一次读完整个矩阵, 把 624 次读降到 144 次
static uint8_t *g_batch_bytes = NULL;   // 权重打包字节缓冲
static uint8_t *g_batch_sc    = NULL;   // scales 缓冲
static size_t   g_batch_cap   = 0;      // 缓冲容量 (字节)
static float    g_batch_row[MM_MAXDIM]; // 单行反量化结果 (内部 RAM)

// 诊断: 累计 mmb_read 调用次数与字节数
static uint32_t g_read_calls = 0;
static uint64_t g_read_bytes = 0;

// y[M] = W[M,N] @ x[N]  —— W 为未量化 fp16 权重（PC 对照用）
// 仅 PC 后端会用到：ESP32 的 Flash 装不下 49MB 的 fp16 权重。
static int matvec_f16(int t_idx, const float *x, float *y, int M, int N) {
    if (t_idx < 0) return MM_ERR_TENSOR;
    const mm_tensor *t = &g_tensors[t_idx];
    if (t->ndim != 2) return MM_ERR_TENSOR;
    int n = (int)t->shape[1];
    if (n != N) return MM_ERR_TENSOR;
    if (t->nbytes != (uint64_t)M * N * 2) return MM_ERR_TENSOR;

    // 一次读一行（行长度最大 1408*2 = 2816 字节），反量化后与 x 点积
    static uint16_t row[MM_MAXDIM];
    if (N > MM_MAXDIM) return MM_ERR_TENSOR;

    for (int r = 0; r < M; r++) {
        uint64_t off = t->offset + (uint64_t)r * (uint64_t)N * 2;
        if (mmb_read(g_wf, off, row, (size_t)N * 2) != (long)(N * 2))
            return MM_ERR_PARSE;
        float acc = 0.0f;
        for (int c = 0; c < N; c++) acc += fp16_to_f32(row[c]) * x[c];
        y[r] = acc;
    }
    g_row_calls += M;
    return MM_OK;
}

static int matvec_int4(int t_idx, const float *x, float *y, int M, int N) {
    if (t_idx < 0) return MM_ERR_TENSOR;
    const mm_tensor *t = &g_tensors[t_idx];
    if (t->ndim != 2) return MM_ERR_TENSOR;
    int n_packed = (int)t->shape[1];       // 每行打包字节数 (N/2)
    if (n_packed * 2 != N) return MM_ERR_TENSOR;

    int gs = g_group_size;
    int ng = (N + gs - 1) / gs;            // 每行 scale 个数
    int sb = g_scales_bpe;
    int sc_row_bytes = ng * sb;

    // 按缓冲容量算每批行数: 权重缓冲与 scale 缓冲各自限制, 取小
    // 激活量化 (整向量一次, 复用给所有行)
    float act_scale = 0.0f;
    int use_int = 0;
    if (g_sc_f32 && sb == 2 && N <= MM_MAXDIM_Q) {
        act_scale = quantize_x(x, N);
        use_int = 1;
    }

    int rows_per_batch;
    if (g_batch_cap == 0) {
        rows_per_batch = 0x7FFFFFFF;   // 无批缓冲（预读模式），由下面的槽约束定
    } else {
        rows_per_batch = (int)(g_batch_cap / (size_t)n_packed);
        int sc_limit = (int)((g_batch_cap / 8) / (size_t)sc_row_bytes);
        if (sc_limit < rows_per_batch) rows_per_batch = sc_limit;
    }

    // 预读槽容量约束：每批的权重与 scales 都必须放进一个槽。
    // 历史上这里漏了这条，导致 batch 可达 512KB 而槽只有 48KB → 越界写 → segfault。
    {
        int w_limit = (int)(MMPF_SLOT_BYTES / (size_t)n_packed);
        int s_limit = (int)((MMPF_SLOT_BYTES / 8) / (size_t)sc_row_bytes);
        if (w_limit < rows_per_batch) rows_per_batch = w_limit;
        if (s_limit < rows_per_batch) rows_per_batch = s_limit;
    }

    if (rows_per_batch < 1) rows_per_batch = 1;
    if (rows_per_batch > M) rows_per_batch = M;   // 一批不超过整个矩阵

    // ---- 双核流水线取数 ----
    // Core0 读第 n+1 批的同时，Core1 计算第 n 批。
    // 命中 PSRAM 缓存时无需预读，直接指针访问。
    mm_cache_slot *cs_all = cache_lookup(t_idx);
    const int use_pf = (g_pf_ready && !cs_all) && (g_wm && g_sm);
    mm_pf_slot *cur_slot = NULL;

    // 提交首批
    if (use_pf) {
        int cnt0 = M < rows_per_batch ? M : rows_per_batch;
        cur_slot = mmpf_submit(&g_pf,
                    g_wm + t->offset,
                    g_sm + t->sc_offset,
                    (uint32_t)((size_t)cnt0 * n_packed),
                    (uint32_t)((size_t)cnt0 * sc_row_bytes));
    }

    for (int base = 0; base < M; base += rows_per_batch) {
        int cnt = M - base;
        if (cnt > rows_per_batch) cnt = rows_per_batch;

        const uint8_t *batch_w, *batch_s;
        mm_pf_slot *next_slot = NULL;

        mm_cache_slot *cs = cache_lookup(t_idx);
        if (cs) {
            // 命中缓存: 直接指向 PSRAM, 零拷贝
            batch_w = cs->w  + (size_t)base * n_packed;
            batch_s = cs->sc + (size_t)base * sc_row_bytes;
            g_embed_hits++;
        } else if (use_pf) {
            // ---- 先把下一批交给 Core0，再等当前批 ----
            int nbase = base + rows_per_batch;
            if (nbase < M) {
                int ncnt = M - nbase;
                if (ncnt > rows_per_batch) ncnt = rows_per_batch;
                next_slot = mmpf_submit(&g_pf,
                    g_wm + t->offset + (size_t)nbase * n_packed,
                    g_sm + t->sc_offset + (size_t)nbase * sc_row_bytes,
                    (uint32_t)((size_t)ncnt * n_packed),
                    (uint32_t)((size_t)ncnt * sc_row_bytes));
            }
            // 等当前批（Core0 此刻正在读 next_slot）
            mmpf_wait(&g_pf, cur_slot);
            batch_w = cur_slot->w;
            batch_s = cur_slot->s;
            cur_slot = next_slot;
            g_embed_miss++;
            g_flash_rows += cnt;
            g_read_bytes += (uint64_t)cnt * n_packed;
        } else if (g_wm && g_sm) {
            // mmap 快路径（未启用预读时的回退）
            batch_w = g_wm + t->offset + (size_t)base * n_packed;
            batch_s = g_sm + t->sc_offset + (size_t)base * sc_row_bytes;
            g_embed_miss++;
            g_flash_rows += cnt;
            g_read_bytes += (uint64_t)cnt * n_packed;
        } else {
            // 慢路径: esp_partition_read
            uint64_t w_off = t->offset + (uint64_t)base * n_packed;
            size_t   w_len = (size_t)cnt * n_packed;
            g_read_calls++; g_read_bytes += w_len;
            if (mmb_read(g_wf, w_off, g_batch_bytes, w_len) != (long)w_len)
                return MM_ERR_PARSE;
            uint64_t s_off = t->sc_offset + (uint64_t)base * sc_row_bytes;
            size_t   s_len = (size_t)cnt * sc_row_bytes;
            g_read_calls++; g_read_bytes += s_len;
            if (mmb_read(g_sf, s_off, g_batch_sc, s_len) != (long)s_len)
                return MM_ERR_PARSE;
            batch_w = g_batch_bytes;
            batch_s = g_batch_sc;
            g_embed_miss++;
            g_flash_rows += cnt;
        }

        g_row_calls += cnt;   // 统计口径: 处理了多少行

        for (int r = 0; r < cnt; r++) {
            const uint8_t *pk = batch_w + (size_t)r * n_packed;
            const uint8_t *sc = batch_s + (size_t)r * sc_row_bytes;

            // 整数路径: int4 权重 x int8 激活, 全程 int32 累加
            if (use_int) {
                const uint64_t sc_base = t->sc_offset / 2;
                // 注意: r 是批内行号，全局行号是 base + r。
                // 原实现用 r，只有在"整批 = 整个矩阵"时才碰巧正确。
                const float *sc_row = g_sc_f32 + sc_base + (size_t)(base + r) * ng;
                const int bytes_per_group = gs / 2;
                float acc = 0;
                for (int g = 0; g < ng; g++) {
                    int32_t part = mm_dot_i4_i8(pk + g * bytes_per_group,
                                                g_x_i8 + g * gs, gs);
                    acc += (float)part * sc_row[g];
                }
                (void)0;
                y[base + r] = acc * act_scale;
                continue;
            }

            // 融合点积 + 组内累加: 每个 group 只乘一次 scale
            // gs=64 时, 512 次 float 乘法降到 8 次
            if (g_sc_f32 && sb == 2 && (gs % 2 == 0) && (n_packed % (gs / 2) == 0)) {
                const uint64_t sc_base = t->sc_offset / 2;
                // 注意: r 是批内行号，全局行号是 base + r。
                // 原实现用 r，只有在"整批 = 整个矩阵"时才碰巧正确。
                const float *sc_row = g_sc_f32 + sc_base + (size_t)(base + r) * ng;
                const int bytes_per_group = gs / 2;      // 每组的打包字节数
                float acc = 0;
                int pos = 0;                              // 元素下标
                for (int g = 0; g < ng; g++) {
                    const uint8_t *gp = pk + g * bytes_per_group;
                    float s = sc_row[g];
                    float part = 0;
                    for (int c = 0; c < bytes_per_group; c++) {
                        uint8_t b = gp[c];
                        int lo = (int)(b & 0x0F);
                        int hi = (int)((b >> 4) & 0x0F);
                        if (lo >= 8) lo -= 16;
                        if (hi >= 8) hi -= 16;
                        part += (float)lo * x[pos];
                        part += (float)hi * x[pos + 1];
                        pos += 2;
                    }
                    acc += part * s;
                }
                y[base + r] = acc;
                continue;                                 // 跳过后面的通用路径
            }
            // 通用回退路径
            if (g_sc_f32 && sb == 2) {
                const uint64_t sc_base = t->sc_offset / 2;
                for (int k = 0; k < n_packed; k++) {
                    uint8_t b = pk[k];
                    int lo = (int)(b & 0x0F);
                    int hi = (int)((b >> 4) & 0x0F);
                    if (lo >= 8) lo -= 16;
                    if (hi >= 8) hi -= 16;
                    int i0 = 2 * k, i1 = 2 * k + 1;
                    size_t g0 = (size_t)(base + r) * ng + (i0 / gs);
                    size_t g1 = (size_t)(base + r) * ng + (i1 / gs);
                    g_batch_row[i0] = (float)lo * g_sc_f32[sc_base + g0];
                    g_batch_row[i1] = (float)hi * g_sc_f32[sc_base + g1];
                }
            } else {
                for (int k = 0; k < n_packed; k++) {
                    uint8_t b = pk[k];
                    int lo = (int)(b & 0x0F);
                    int hi = (int)((b >> 4) & 0x0F);
                    if (lo >= 8) lo -= 16;
                    if (hi >= 8) hi -= 16;
                    int i0 = 2 * k, i1 = 2 * k + 1;
                    float s0, s1;
                    if (sb == 2) {
                        s0 = fp16_to_f32(((const uint16_t *)sc)[i0 / gs]);
                        s1 = fp16_to_f32(((const uint16_t *)sc)[i1 / gs]);
                    } else {
                        s0 = fp8_e4m3_to_f32(sc[i0 / gs]);
                        s1 = fp8_e4m3_to_f32(sc[i1 / gs]);
                    }
                    g_batch_row[i0] = (float)lo * s0;
                    g_batch_row[i1] = (float)hi * s1;
                }
            }

            // 点积
            float acc = 0;
            for (int k = 0; k < N; k++) acc += g_batch_row[k] * x[k];
            y[base + r] = acc;
        }
    }
    return MM_OK;
}


// y[M] = W[M,N] @ x[N]  —— W 为 int8 分组量化
static int matvec_int8(int t_idx, const float *x, float *y, int M, int N) {
    if (t_idx < 0) return MM_ERR_TENSOR;
    const mm_tensor *t = &g_tensors[t_idx];
    if (t->ndim != 2) return MM_ERR_TENSOR;
    int n = (int)t->shape[1];
    if (n != N) return MM_ERR_TENSOR;

    int gs = g_group_size, sb = g_scales_bpe;
    int ng = (N + gs - 1) / gs;
    int sc_row = ng * sb;

    for (int r = 0; r < M; r++) {
        uint64_t off = t->offset + (uint64_t)r * (uint64_t)N;
        if (mmb_read(g_wf, off, g_row_bytes, (size_t)N) != (long)N) return MM_ERR_PARSE;
        uint64_t sc_off = t->sc_offset + (uint64_t)r * sc_row;
        if (mmb_read(g_sf, sc_off, g_sc_raw, (size_t)sc_row) != (long)sc_row) return MM_ERR_PARSE;

        float acc = 0.0f;
        for (int g = 0; g < ng; g++) {
            float sc = (sb == 2) ? fp16_to_f32(((const uint16_t *)g_sc_raw)[g])
                                 : fp8_e4m3_to_f32(g_sc_raw[g]);
            float part = 0.0f;
            int lo = g * gs, hi = lo + gs;
            if (hi > N) hi = N;
            for (int i = lo; i < hi; i++)
                part += (float)((int8_t)g_row_bytes[i]) * x[i];
            acc += part * sc;
        }
        y[r] = acc;
    }
    g_row_calls += M;
    return MM_OK;
}

// 统一入口：按张量的 dtype_size 分派到 int4 / fp16 实现
static int matvec(int t_idx, const float *x, float *y, int M, int N) {
    if (t_idx < 0) return MM_ERR_TENSOR;
    int dts = g_tensors[t_idx].dtype_size;
    if (dts == 3) return matvec_f16(t_idx, x, y, M, N);
    if (dts == 2) return matvec_int8(t_idx, x, y, M, N);
    return matvec_int4(t_idx, x, y, M, N);
}

static void build_rope_tables(void) {
    for (int pos = 0; pos < MM_MAX_CTX; pos++) {
        for (int i = 0; i < MM_HEAD_DIM / 2; i++) {
            // inv_freq = theta^(-2i/dim)
            float inv = powf(MM_ROPE_THETA, -2.0f * (float)i / (float)MM_HEAD_DIM);
            float ang = (float)pos * inv;
            g_cos[(size_t)pos * (MM_HEAD_DIM / 2) + i] = cosf(ang);
            g_sin[(size_t)pos * (MM_HEAD_DIM / 2) + i] = sinf(ang);
        }
    }
}

// GPT-NeoX rotate_half: 前一半与后一半配对旋转
static void apply_rope(float *vec, int pos) {
    const float *c = g_cos + (size_t)pos * (MM_HEAD_DIM / 2);
    const float *s = g_sin + (size_t)pos * (MM_HEAD_DIM / 2);
    int half = MM_HEAD_DIM / 2;
    for (int i = 0; i < half; i++) {
        float a = vec[i], b = vec[i + half];
        vec[i]        = a * c[i] - b * s[i];
        vec[i + half] = a * s[i] + b * c[i];
    }
}

static float silu_f(float v) { return v / (1.0f + expf(-v)); }

// ---------------- debug (PC 验证用) ----------------
static int g_dbg = 0;
void mm_set_debug(int on) { g_dbg = on; }
static void dbg(const char *tag, const float *v, int n) {
    if (!g_dbg) return;
    char line[256];
    int off = snprintf(line, sizeof(line), "C %s", tag);
    for (int i = 0; i < n && off < (int)sizeof(line) - 16; i++)
        off += snprintf(line + off, sizeof(line) - off, " %.6f", v[i]);
    snprintf(line + off, sizeof(line) - off, "\n");
    mmb_log("%s", line);
}

// ---------------- 初始化 ----------------
int mm_model_init(mm_ctx *ctx, const char *wpath, const char *spath) {
    memset(ctx, 0, sizeof(*ctx));
    int rc = parse_header(wpath, spath);
    if (rc != MM_OK) return rc;

    mm_tensor_idx *ix = &ctx->idx;
    ix->embed = need("model.embed_tokens.weight");
    ix->norm  = need("model.norm.weight");
    for (int l = 0; l < MM_LAYERS; l++) {
        char buf[96];
        #define G(field, suffix) \
            snprintf(buf, sizeof(buf), "model.layers.%d.%s", l, suffix); ix->field[l] = need(buf);
        G(ln1,  "input_layernorm.weight")
        G(ln2,  "post_attention_layernorm.weight")
        G(q,    "self_attn.q_proj.weight")
        G(k,    "self_attn.k_proj.weight")
        G(v,    "self_attn.v_proj.weight")
        G(o,    "self_attn.o_proj.weight")
        G(gate, "mlp.gate_proj.weight")
        G(up,   "mlp.up_proj.weight")
        G(down, "mlp.down_proj.weight")
        #undef G
    }

    mmb_log("[init] allocating logits (%d floats)...\n", MM_VOCAB);
    ctx->logits = (float *)mmb_alloc(sizeof(float) * MM_VOCAB);
    if (!ctx->logits) { mmb_log("[E] logits alloc failed\n"); return MM_ERR_NOMEM; }

    // 大块缓冲: KV cache (4MB) + RoPE 表 (256KB) 必须放 PSRAM
    mmb_log("[init] allocating KV cache (%u KB)...\n", (unsigned)(KV_ELEMS*4/1024));
    if (!g_kv) {
        g_kv = (float *)mmb_alloc(KV_ELEMS * sizeof(float));
        if (!g_kv) { mmb_log("[E] KV alloc failed\n"); return MM_ERR_NOMEM; }
    }
    mmb_log("[init] KV ok\n");
    if (!g_cos) {
        g_cos = (float *)mmb_alloc(ROPE_ELEMS * sizeof(float));
        if (!g_cos) { mmb_log("[E] RoPE cos alloc failed\n"); return MM_ERR_NOMEM; }
    }
    if (!g_sin) {
        g_sin = (float *)mmb_alloc(ROPE_ELEMS * sizeof(float));
        if (!g_sin) { mmb_log("[E] RoPE sin alloc failed\n"); return MM_ERR_NOMEM; }
    }
    mmb_log("[init] RoPE ok\n");
    ctx->kv_len = 0;
    ctx->n_tensors = g_nt;

    // 方案B: 预加载 embed_tokens 到 PSRAM (最热的 6400 行)
    // 批量读缓冲: 512KB 权重 + 64KB scales, 放 PSRAM
    g_batch_cap = (size_t)BATCH_BUF_KB * 1024;
    g_batch_bytes = (uint8_t *)mmb_alloc(g_batch_cap);
    g_batch_sc    = (uint8_t *)mmb_alloc(g_batch_cap / 8);
    if (!g_batch_bytes || !g_batch_sc) {
        mmb_log("[E] batch buffer alloc failed\n");
        return MM_ERR_NOMEM;
    }
    mmb_log("[init] batch buffer %u KB + %u KB\n",
            (unsigned)(g_batch_cap/1024), (unsigned)(g_batch_cap/8/1024));

    mmb_log("[init] converting scales fp16->f32...\n");
    if (build_scales_f32()) mmb_log("[init] scales f32 ready\n");
    else                    mmb_log("[init] scales f32 FAILED (slow path)\n");

    mmb_log("[init] caching hot tensors to PSRAM...\n");
    // embed (最热, 6400 行)
    if (try_cache_tensor(ix->embed, MM_HIDDEN)) g_embed_cache = g_cslots[0].w;
    // 只缓存 layer0 (scales f32 占 1.8MB 后, 预算: KV 2.0+emb 1.7+L0 1.35+sc 1.8+bb 0.6 = 7.45MB)
    for (int l = 0; l < 1; l++) {
        try_cache_tensor(ix->q[l],    MM_HIDDEN);
        try_cache_tensor(ix->k[l],    MM_HIDDEN);
        try_cache_tensor(ix->v[l],    MM_HIDDEN);
        try_cache_tensor(ix->o[l],    MM_HIDDEN);
        try_cache_tensor(ix->gate[l], MM_HIDDEN);
        try_cache_tensor(ix->up[l],   MM_HIDDEN);
        try_cache_tensor(ix->down[l], MM_INTERMEDIATE);
    }
    mmb_log("[init] cached %d tensors\n", g_cslot_used);

    // 顺序很重要：先释放 batch 缓冲，再分配预读槽。
    // 反过来的话 PSRAM 已被 cache hot tensors 占满，槽会 fallback 到
    // 内部 RAM（仅 262KB），Core0 经内部 RAM 中转速度极慢，流水线失效。
    if (g_wm && g_sm && g_batch_bytes) {
        mmb_free(g_batch_bytes); g_batch_bytes = NULL;
        if (g_batch_sc) { mmb_free(g_batch_sc); g_batch_sc = NULL; }
        g_batch_cap = 0;
        mmb_log("[init] released batch buffers before prefetch, +%dKB\n",
                (BATCH_BUF_KB + BATCH_BUF_KB/8));
    }

    mmb_log("[init] starting prefetch pipeline...\n");
    if (mmpf_init(&g_pf) == 0) {
        g_pf_ready = 1;
    } else {
        mmb_log("[init] prefetch init failed, single-core mode\n");
    }

    mmb_log("[init] building RoPE tables...\n");
    build_rope_tables();
    mmb_log("[init] init complete\n");
    return MM_OK;
}

void mm_model_free(mm_ctx *ctx) {
    if (g_pf_ready) { mmpf_deinit(&g_pf); g_pf_ready = 0; }
    if (ctx->logits) { mmb_free(ctx->logits); ctx->logits = NULL; }
    if (g_sc_f32) { mmb_free(g_sc_f32); g_sc_f32 = NULL; g_sc_f32_n = 0; }
    if (g_batch_bytes) { mmb_free(g_batch_bytes); g_batch_bytes = NULL; }
    if (g_batch_sc)    { mmb_free(g_batch_sc);    g_batch_sc    = NULL; }
    for (int i = 0; i < g_cslot_used; i++) {
        if (g_cslots[i].w)  mmb_free(g_cslots[i].w);
        if (g_cslots[i].sc) mmb_free(g_cslots[i].sc);
        g_cslots[i].tidx = -1; g_cslots[i].w = NULL; g_cslots[i].sc = NULL;
    }
    g_cslot_used = 0;
    g_embed_cache = NULL; g_embed_tidx = -1;
    if (g_kv)  { mmb_free(g_kv);  g_kv  = NULL; }
    if (g_cos) { mmb_free(g_cos); g_cos = NULL; }
    if (g_sin) { mmb_free(g_sin); g_sin = NULL; }
    if (g_wf) { mmb_close(g_wf); g_wf = NULL; }
    if (g_sf) { mmb_close(g_sf); g_sf = NULL; }
}

// ---------------- 前向: 处理单个 token ----------------
int mm_forward(mm_ctx *ctx, int token, int pos) {
    if (token < 0 || token >= MM_VOCAB) return MM_ERR_RANGE;
    if (pos < 0 || pos >= MM_MAX_CTX)    return MM_ERR_RANGE;
    const mm_tensor_idx *ix = &ctx->idx;

    // 1) embedding 查表
    if (g_dbg) { char t[48]; snprintf(t, sizeof(t), "[fwd] pos=%d tok=%d emb...\n", pos, token); mmb_log("%s", t); }
    if (get_row_int4(ix->embed, token, g_x, MM_HIDDEN) != MM_OK) return MM_ERR_TENSOR;
    if (g_dbg) mmb_log("[fwd] emb ok\n");
    static int dbg_pos_shown = -1;
    int shown = (pos == 15) && (dbg_pos_shown != pos);
    if (shown) { dbg_pos_shown = pos; }
    if (shown) dbg("emb", g_x, 8);

    for (int l = 0; l < MM_LAYERS; l++) {
        memcpy(g_res, g_x, sizeof(g_x));

        // ---- attention ----
        get_vec_f32(ix->ln1[l], g_row, MM_HIDDEN);
        rmsnorm_f32(g_hn, g_x, g_row, MM_HIDDEN, MM_RMS_EPS);

        if (shown) dbg("Lx.q_pre_placeholder", g_hn, 8);
        if (g_dbg) { char t[48]; snprintf(t, sizeof(t), "[fwd] L%d qkv...\n", l); mmb_log("%s", t); }
        if (matvec(ix->q[l], g_hn, g_q, MM_QDIM, MM_HIDDEN) != MM_OK) return MM_ERR_TENSOR;
        if (shown) { char t[32]; snprintf(t, sizeof(t), "L%d.q_pre", l); dbg(t, g_q, 8); }
        if (matvec(ix->k[l], g_hn, g_k, MM_KVDIM, MM_HIDDEN) != MM_OK) return MM_ERR_TENSOR;
        if (matvec(ix->v[l], g_hn, g_v, MM_KVDIM, MM_HIDDEN) != MM_OK) return MM_ERR_TENSOR;

        // RoPE (无 per-head q/k norm)
        for (int h = 0; h < MM_QHEADS; h++) apply_rope(g_q + h * MM_HEAD_DIM, pos);
        for (int h = 0; h < MM_KVHEADS; h++) apply_rope(g_k + h * MM_HEAD_DIM, pos);

        if (shown) { char t[32]; snprintf(t, sizeof(t), "L%d.q_rope", l); dbg(t, g_q, 8); }
        // 存 KV  (g_kv 布局: [layer][2][ctx][kvdim])
        {
            size_t base = ((size_t)l * 2 * MM_MAX_CTX + pos) * MM_KVDIM;
            memcpy(g_kv + base,             g_k, MM_KVDIM * sizeof(float));
            memcpy(g_kv + base + (size_t)MM_MAX_CTX * MM_KVDIM, g_v, MM_KVDIM * sizeof(float));
        }

        // 注意力 (causal, softmax)
        int n_rep = MM_QHEADS / MM_KVHEADS;
        float scale = 1.0f / sqrtf((float)MM_HEAD_DIM);
        for (int h = 0; h < MM_QHEADS; h++) {
            int kh = h / n_rep;
            const float *q = g_q + h * MM_HEAD_DIM;
            int nt = pos + 1;
            float mx = -INFINITY;
            for (int t = 0; t < nt; t++) {
                const float *k = g_kv + (((size_t)l * 2 * MM_MAX_CTX + t) * MM_KVDIM) + kh * MM_HEAD_DIM;
                float s = 0;
                for (int d = 0; d < MM_HEAD_DIM; d++) s += q[d] * k[d];
                s *= scale;
                g_scores[t] = s;
                if (s > mx) mx = s;
            }
            float sum = 0;
            for (int t = 0; t < nt; t++) {
                float e = expf(g_scores[t] - mx);
                g_scores[t] = e;
                sum += e;
            }
            float inv = 1.0f / sum;
            float *ao = g_att + h * MM_HEAD_DIM;
            for (int d = 0; d < MM_HEAD_DIM; d++) ao[d] = 0;
            for (int t = 0; t < nt; t++) {
                float w = g_scores[t] * inv;
                const float *v = g_kv + (((size_t)l * 2 * MM_MAX_CTX + t) * MM_KVDIM + (size_t)MM_MAX_CTX * MM_KVDIM) + kh * MM_HEAD_DIM;
                for (int d = 0; d < MM_HEAD_DIM; d++) ao[d] += w * v[d];
            }
        }

        if (shown) { char t[32]; snprintf(t, sizeof(t), "L%d.att", l); dbg(t, g_att, 8); }
        if (g_dbg) { char t[48]; snprintf(t, sizeof(t), "[fwd] L%d attn done, o_proj...\n", l); mmb_log("%s", t); }
        if (matvec(ix->o[l], g_att, g_x, MM_HIDDEN, MM_QDIM) != MM_OK) return MM_ERR_TENSOR;
        for (int i = 0; i < MM_HIDDEN; i++) g_x[i] += g_res[i];

        if (shown) { char t[32]; snprintf(t, sizeof(t), "L%d.x_attn", l); dbg(t, g_x, 8); }
        // ---- FFN (swiGLU) ----
        memcpy(g_res, g_x, sizeof(g_x));
        get_vec_f32(ix->ln2[l], g_row, MM_HIDDEN);
        rmsnorm_f32(g_hn, g_x, g_row, MM_HIDDEN, MM_RMS_EPS);

        if (g_dbg) { char t[48]; snprintf(t, sizeof(t), "[fwd] L%d ffn...\n", l); mmb_log("%s", t); }
        if (matvec(ix->gate[l], g_hn, g_ff,  MM_INTERMEDIATE, MM_HIDDEN) != MM_OK) return MM_ERR_TENSOR;
        if (shown) { char t[32]; snprintf(t, sizeof(t), "L%d.gate", l); dbg(t, g_ff, 8); }
        if (matvec(ix->up[l],   g_hn, g_ff2, MM_INTERMEDIATE, MM_HIDDEN) != MM_OK) return MM_ERR_TENSOR;
        for (int i = 0; i < MM_INTERMEDIATE; i++) g_ff2[i] = silu_f(g_ff[i]) * g_ff2[i];
        if (matvec(ix->down[l], g_ff2, g_x, MM_HIDDEN, MM_INTERMEDIATE) != MM_OK) return MM_ERR_TENSOR;
        for (int i = 0; i < MM_HIDDEN; i++) g_x[i] += g_res[i];
        if (shown) { char t[32]; snprintf(t, sizeof(t), "L%d.x_ffn", l); dbg(t, g_x, 8); }
        if (g_dbg) { char t[48]; snprintf(t, sizeof(t), "[fwd] L%d done\n", l); mmb_log("%s", t); }
    }

    // ---- final norm + lm_head (tie: 复用 embed_tokens) ----
    get_vec_f32(ix->norm, g_row, MM_HIDDEN);
    rmsnorm_f32(g_hn, g_x, g_row, MM_HIDDEN, MM_RMS_EPS);
    if (shown) dbg("final_hn", g_hn, 8);
    if (matvec(ix->embed, g_hn, ctx->logits, MM_VOCAB, MM_HIDDEN) != MM_OK) return MM_ERR_TENSOR;

    ctx->last_token = token;
    ctx->kv_len = pos + 1;
    return MM_OK;
}

// ---------------- 采样 ----------------
int mm_argmax(const float *logits, int n) {
    int best = 0;
    float bv = logits[0];
    for (int i = 1; i < n; i++) if (logits[i] > bv) { bv = logits[i]; best = i; }
    return best;
}

static uint32_t xorshift32(uint32_t *s) {
    uint32_t x = *s;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *s = x;
    return x;
}

int mm_sample(const float *logits, int n, float temperature, int top_k, uint32_t *rng) {
    if (temperature <= 0.0f || top_k <= 1) return mm_argmax(logits, n);

    // top-k 过滤
    float thresh = -INFINITY;
    if (top_k > 0 && top_k < n) {
        // 简单选择: 找第 top_k 大的值 (O(n*k))
        float best[64];
        int cnt = 0;
        if (top_k > 64) top_k = 64;
        for (int i = 0; i < n; i++) {
            float v = logits[i];
            if (cnt < top_k) {
                best[cnt++] = v;
            } else {
                int mi = 0;
                for (int j = 1; j < cnt; j++) if (best[j] < best[mi]) mi = j;
                if (v > best[mi]) best[mi] = v;
            }
        }
        thresh = best[0];
        for (int j = 1; j < cnt; j++) if (best[j] < thresh) thresh = best[j];
    }

    double sum = 0;
    static float probs[MM_VOCAB];
    for (int i = 0; i < n; i++) {
        if (logits[i] < thresh) { probs[i] = 0; continue; }
        probs[i] = expf((logits[i] - thresh) / temperature);
        sum += probs[i];
    }
    if (sum <= 0) return mm_argmax(logits, n);
    double r = (double)(xorshift32(rng) >> 8) / 16777216.0 * sum;
    double acc = 0;
    for (int i = 0; i < n; i++) {
        acc += probs[i];
        if (acc >= r) return i;
    }
    return n - 1;
}

int mm_get_row(mm_ctx *ctx, int tensor_idx, int row, float *out, int n) {
    (void)ctx;
    return get_row_int4(tensor_idx, row, out, n);
}

// 缓存命中统计 (变量在文件前半部分定义, 这里可安全引用)
void mm_dbg_cache_stats(int *hits, int *miss) {
    if (hits) *hits = g_embed_hits;
    if (miss) *miss = g_embed_miss;
}
uint32_t mm_dbg_flash_rows(void) { return g_flash_rows; }

void mm_dbg_io_stats(uint32_t *calls, uint64_t *bytes) {
    if (calls) *calls = g_read_calls;
    if (bytes) *bytes = g_read_bytes;
}
void mm_dbg_io_reset(void) { g_read_calls = 0; g_read_bytes = 0; g_row_calls = 0; g_flash_rows = 0; }
