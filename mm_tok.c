// mm_tok.c —— ByteLevel-BPE tokenizer 的 C 实现
//
// 算法(与 HF tokenizers 一致):
//   1. 输入文本按 UTF-8 字节切开, 每个字节映射到 vocab 里的单字节 token (ByteLevel 已在 pack 中还原为原始字节)
//   2. 反复找 rank 最小的相邻 pair (a,b) 合并, 直到无可合并
//   3. 特殊 token (<|im_start|> 等) 在文本中直接整段匹配
#include "mm_tok.h"
#include "mm_backend.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define MAX_TOK_BYTES 32
#define HASH_PAIR 8192
#define HASH_TOK  8192

typedef struct { int a, b, out; } merge_entry;

struct mm_tok {
    int      n_vocab;
    uint8_t *tok_bytes;      // [n_vocab][MAX_TOK_BYTES]
    uint8_t  tok_len[8192];  // 最多 8192 词
    int      n_merges;
    merge_entry *merges;
    int      mh[HASH_PAIR];  // pair -> merge index+1 (0=空)
    int      th[HASH_TOK];   // len<<16|first2bytes -> token id+1
    int      eos, pad;
    int      special_ids[3]; // endoftext, im_start, im_end
    const char *special_str[3];
};

static unsigned hash_mix(unsigned h, unsigned v) {
    h ^= v + 0x9e3779b9u + (h << 6) + (h >> 2);
    return h;
}

// 计算 (a,b) 的 pair hash
static int pair_hash(int a, int b) {
    unsigned h = 5381;
    h = hash_mix(h, (unsigned)a);
    h = hash_mix(h, (unsigned)b);
    return (int)(h % HASH_PAIR);
}

static int tok_hash(int len, const uint8_t *p) {
    unsigned h = 5381;
    h = hash_mix(h, (unsigned)len);
    for (int i = 0; i < len && i < 4; i++) h = hash_mix(h, p[i]);
    return (int)(h % HASH_TOK);
}

mm_tok *mmt_load(const char *pack_path) {
    mm_file *f = mmb_open(pack_path);
    if (!f) return NULL;
    size_t sz = mmb_size(f);
    uint8_t *buf = (uint8_t *)mmb_alloc(sz);
    if (!buf) { mmb_close(f); return NULL; }
    if (mmb_read(f, 0, buf, sz) != (long)sz) { mmb_free(buf); mmb_close(f); return NULL; }
    mmb_close(f);

    if (memcmp(buf, "TOK1", 4) != 0) { mmb_free(buf); return NULL; }

    mm_tok *t = (mm_tok *)calloc(1, sizeof(*t));
    if (!t) { mmb_free(buf); return NULL; }

    size_t p = 4;
    uint32_t n_vocab, n_merge, _pad;
    memcpy(&n_vocab, buf + p, 4); p += 4;
    memcpy(&n_merge, buf + p, 4); p += 4;
    memcpy(&_pad,    buf + p, 4); p += 4;
    memcpy(t->special_ids, buf + p, 12); p += 12;
    t->n_vocab  = (int)n_vocab;
    t->n_merges = (int)n_merge;
    t->eos = t->special_ids[2];    // <|im_end|>
    t->pad = t->special_ids[0];    // <|endoftext|>
    t->special_str[0] = "<|endoftext|>";
    t->special_str[1] = "<|im_start|>";
    t->special_str[2] = "<|im_end|>";

    uint32_t blob_len;
    memcpy(&blob_len, buf + p, 4); p += 4;
    t->tok_bytes = (uint8_t *)calloc((size_t)t->n_vocab, MAX_TOK_BYTES);
    if (!t->tok_bytes) { mmb_free(buf); free(t); return NULL; }
    for (int i = 0; i < t->n_vocab; i++) {
        uint8_t len = buf[p++];
        if (len > MAX_TOK_BYTES - 1) len = MAX_TOK_BYTES - 1;
        t->tok_len[i] = len;
        memcpy(t->tok_bytes + (size_t)i * MAX_TOK_BYTES, buf + p, len);
        p += len;
    }

    uint32_t mg_len;
    memcpy(&mg_len, buf + p, 4); p += 4;
    t->merges = (merge_entry *)calloc((size_t)t->n_merges, sizeof(merge_entry));
    if (!t->merges) { mmb_free(buf); free(t->tok_bytes); free(t); return NULL; }
    for (int i = 0; i < t->n_merges; i++) {
        uint16_t a, b, o;
        memcpy(&a, buf + p, 2); p += 2;
        memcpy(&b, buf + p, 2); p += 2;
        memcpy(&o, buf + p, 2); p += 2;
        t->merges[i].a = a; t->merges[i].b = b; t->merges[i].out = o;
        int h = pair_hash(a, b);
        while (t->mh[h] != 0) h = (h + 1) % HASH_PAIR;
        t->mh[h] = i + 1;
    }

    // 词表 hash: 用 (len, 前4字节) 做 key
    for (int i = 0; i < t->n_vocab; i++) {
        int h = tok_hash(t->tok_len[i], t->tok_bytes + (size_t)i * MAX_TOK_BYTES);
        while (t->th[h] != 0) h = (h + 1) % HASH_TOK;
        t->th[h] = i + 1;
    }

    mmb_free(buf);
    return t;
}

void mmt_free(mm_tok *t) {
    if (!t) return;
    free(t->tok_bytes);
    free(t->merges);
    free(t);
}

// 查 (a,b) 的 merge 结果, 无则 -1
static int find_merge(mm_tok *t, int a, int b) {
    int h = pair_hash(a, b);
    while (t->mh[h] != 0) {
        merge_entry *m = &t->merges[t->mh[h] - 1];
        if (m->a == a && m->b == b) return m->out;
        h = (h + 1) % HASH_PAIR;
    }
    return -1;
}

// 在词表中找长度 len 的 token, 返回 id, 无则 -1
static int find_token(mm_tok *t, const uint8_t *p, int len) {
    if (len <= 0 || len >= MAX_TOK_BYTES) return -1;
    int h = tok_hash(len, p);
    while (t->th[h] != 0) {
        int id = t->th[h] - 1;
        if (t->tok_len[id] == len &&
            memcmp(t->tok_bytes + (size_t)id * MAX_TOK_BYTES, p, len) == 0)
            return id;
        h = (h + 1) % HASH_TOK;
    }
    return -1;
}

// 单字节 -> token id (ByteLevel 保证 256 个单字节都在词表)
static int byte_to_id(mm_tok *t, uint8_t b) {
    return find_token(t, &b, 1);
}

// 对一段字节做 BPE 合并
static int bpe_segment(mm_tok *t, const uint8_t *src, int n, int *ids, int max_ids) {
    if (n <= 0) return 0;
    static int sym[512];      // 初始符号 id

    if (n > 512) n = 512;
    for (int i = 0; i < n; i++) {
        sym[i] = byte_to_id(t, src[i]);
        if (sym[i] < 0) return -1;
    }
    int len = n;

    // 贪心: 每轮找 rank 最小的可合并邻接对
    while (len > 1) {
        int best = -1, best_out = -1;
        for (int i = 0; i + 1 < len; i++) {
            int out = find_merge(t, sym[i], sym[i + 1]);
            if (out >= 0 && (best < 0 || out < best_out)) {
                best = i; best_out = out;
                if (best_out == 0) break;
            }
        }
        if (best < 0) break;
        sym[best] = best_out;
        for (int j = best + 1; j + 1 < len; j++) sym[j] = sym[j + 1];
        len--;
    }

    // 输出 ids: 贪心地在 vocab 中找最长匹配 (合并后 token 应已归一)
    int o = 0;
    for (int i = 0; i < len && o < max_ids; i++) {
        ids[o++] = sym[i];
    }
    return o;
}

int mmt_encode(mm_tok *t, const char *text, int *ids, int max_ids) {
    if (!t || !text) return -1;
    int out = 0;
    size_t L = strlen(text);
    size_t i = 0;
    while (i < L && out < max_ids) {
        // 1) 优先匹配特殊 token
        int matched = 0;
        for (int s = 0; s < 3; s++) {
            size_t sl = strlen(t->special_str[s]);
            if (i + sl <= L && memcmp(text + i, t->special_str[s], sl) == 0) {
                ids[out++] = t->special_ids[s];
                i += sl;
                matched = 1;
                break;
            }
        }
        if (matched) continue;

        // 2) 普通文本: 找下一段连续字节 (遇到特殊 token 就停)
        size_t start = i;
        while (i < L) {
            int hit = 0;
            for (int s = 0; s < 3; s++) {
                size_t sl = strlen(t->special_str[s]);
                if (i + sl <= L && memcmp(text + i, t->special_str[s], sl) == 0) { hit = 1; break; }
            }
            if (hit) break;
            i++;
        }
        int seg_len = (int)(i - start);
        if (seg_len > 0) {
            int k = bpe_segment(t, (const uint8_t *)text + start, seg_len, ids + out, max_ids - out);
            if (k < 0) return -1;
            out += k;
        }
    }
    return out;
}

int mmt_decode_one(mm_tok *t, int id, char *out, int max_out) {
    if (!t || id < 0 || id >= t->n_vocab) return 0;
    int len = t->tok_len[id];
    if (len > max_out) len = max_out;
    memcpy(out, t->tok_bytes + (size_t)id * MAX_TOK_BYTES, len);
    return len;
}

int mmt_decode(mm_tok *t, const int *ids, int n, char *out, int max_out) {
    int o = 0;
    for (int i = 0; i < n; i++) {
        if (o >= max_out) break;
        int k = mmt_decode_one(t, ids[i], out + o, max_out - o);
        o += k;
    }
    return o;
}

int mmt_eos(mm_tok *t) { return t ? t->eos : 2; }
int mmt_pad(mm_tok *t) { return t ? t->pad : 0; }
