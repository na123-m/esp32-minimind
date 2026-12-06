// mm_tok.h —— ByteLevel-BPE tokenizer (C 端轻量实现)
// 词表/合并表来自 build_tokenizer.py 生成的三件套
#ifndef MM_TOK_H
#define MM_TOK_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

#define MM_TOK_MAX_TOKEN_LEN 32

typedef struct mm_tok mm_tok;

// 从二进制包加载 (tok_pack.bin: 见 build_tok_pack.py)
mm_tok *mmt_load(const char *pack_path);
void    mmt_free(mm_tok *t);

// 编码: 返回 token 数; ids 需预先分配足够空间 (>= text 字节数)
// 支持 <|im_start|>/<|im_end|> 等特殊 token (在文本中直接匹配)
int  mmt_encode(mm_tok *t, const char *text, int *ids, int max_ids);

// 解码单个 token 到 out (UTF-8 字节), 返回写入字节数
int  mmt_decode_one(mm_tok *t, int id, char *out, int max_out);
// 解码整个序列到 out, 返回字节数
int  mmt_decode(mm_tok *t, const int *ids, int n, char *out, int max_out);

// 特殊 token id
int  mmt_eos(mm_tok *t);      // <|im_end|>
int  mmt_pad(mm_tok *t);      // <|endoftext|>

#ifdef __cplusplus
}
#endif
#endif
