# 量化精度评估报告

本报告填补 `HANDOVER.md` §2 里"未做量化精度评估"的空白。

**结论先行：int4 / group_size=64 的量化损失是主要能力瓶颈，不是 26M 参数量。**
**int8 几乎无损，int4 gs=32 部分保留，int4 gs=64 已损坏算术能力。**

## 方法

1. 从 ModelScope `gongjy/MiniMind2-pytorch` 下载源权重 `full_sft_512.pth`（fp16，55.5 MB）
2. 用 `tools/export_mmq1.py` 导出四种精度档位
3. 用 PC 后端 `tools/mm_pc_main.c` 跑同一份推理代码，比对 logits 与生成文本

环境：torch 2.15.0+cpu，gcc 14.2，同一 tokenizer、同一 ChatML 模板。

## 档位与体积

| 档位 | 权重 | scales | 合计 | 能上 16MB Flash？ |
|------|------|--------|------|------------------|
| fp16 | 49.3 MiB | — | 49.3 MiB | ❌ 仅作基线 |
| int4 gs=64 | 12.35 MiB | 0.77 MiB | 13.1 MiB | ✅ 当前部署 |
| int4 gs=32 | 12.35 MiB | 1.54 MiB | 13.9 MiB | ⚠️ 超分区 1.4 MiB |
| int8 gs=64 | 24.6 MiB | 0.77 MiB | 25.4 MiB | ❌ 超 Flash |

## 结果

### 1+1等于几

| 档位 | 余弦相似度 | 生成 |
|------|-----------|------|
| fp16 | 1.0000 | `1+1等于2<EOS>` ✅ |
| int4 gs=64 | 0.9054 | `要做得好的数学家，您需要知道一个数学家的具体公式。以下是几个数学家的几个` |
| int4 gs=32 | 0.9259 | `1 + 1 = 1 加上1。<EOS>` |
| int8 gs=64 | 0.9502 | `1. 乘法：乘数是加法的量化形式，可以接受任何数值。例如，` |

### 你是谁

| 档位 | 余弦相似度 | 生成 |
|------|-----------|------|
| fp16 | 1.0000 | `我是阿里云开发的超大规模语言模型，我是阿里云开发的…` |
| int4 gs=64 | 0.9067 | `我是您的机器人助手，我是您的机器人助手。除了我，我是您的机器人助手`（循环） |
| int4 gs=32 | 0.9319 | `我是John。<EOS>` ✅ 干净结束 |
| int8 gs=64 | 0.8856 | `我是阿里巴集团，是阿里巴集团的创始人…` |

### 介绍直升机

| 档位 | 余弦相似度 | 生成 |
|------|-----------|------|
| fp16 | 1.0000 | `直升机是一种小型的直升机，通常用于飞机、空中交通工具…` |
| int4 gs=64 | 0.9158 | `直升机是一种自动驾驶出租车，可以自动驾驶，并且可以自动驾驶…`（循环） |
| int4 gs=32 | 0.9330 | `直升机是一种直升机，它可以飞行、起飞、起飞和降落。` |
| int8 gs=64 | 0.9332 | `直升机是一种可以作为传统机…`（部分字节损坏） |

## 关键发现

### 1. int4 gs=64 摧毁了算术能力

fp16 能干净地答出 `1+1等于2` 并吐 EOS。同一份代码、同一份 tokenizer，仅权重换成
int4 gs=64，输出就崩成"要做得好的数学家"。

**26M 参数量本身够做简单算术，是量化把它毁掉了。**

### 2. gs=32 明显改善，但仍不足

gs=32 把 top-1 从"要"拉回"1"，语义方向正确了（知道在算 1+1），但结果算成 1。
余弦相似度 0.9054 → 0.9259。

代价：scales 从 0.77 MiB 涨到 1.54 MiB，总量 13.9 MiB，**超过 12.5 MiB 的 weights 分区**。

### 3. int8 几乎无损 —— 之前的"int8 更差"是测量 bug

> **勘误**：本报告初版曾记录 int8 余弦相似度波动大（0.8856~0.9502）且输出含坏字节
> `机��式��车`，并据此判断"int8 反而不如 int4"。**该结论是错的，已修正。**

根因：`mm_model.c` 的单行缓冲 `g_row_bytes` 原为 `MM_HIDDEN * 2 = 1024` 字节，
但 int8 一行需 1408 字节、fp16 需 2816 字节，**越界写**导致数据被截断。
修复（扩到 2816 字节）后重测：

| prompt | int8 余弦 | int8 生成 |
|--------|----------|-----------|
| 1+1等于几 | **0.9997** | `1+1等于2<EOS>` ✅ 与 fp16 完全一致 |
| 你是谁 | **0.9995** | 与 fp16 逐字相同 |
| 介绍直升机 | **0.9998** | 与 fp16 几乎相同 |

**int8 的 logits 与 fp16 余弦相似度 > 0.9995，生成结果基本无法区分。**

这意味着：如果 Flash 装得下，int8 是**没有代价**的选择。26M 模型对 int8 几乎不敏感。

### 4. 余弦相似度不能预测能力

| 档位 | 平均 cos | 1+1 是否答对 |
|------|---------|-------------|
| int4 gs=64 | 0.909 | ❌ |
| int4 gs=32 | 0.930 | ~（算成 1）|
| int8 gs=64 | 0.923 | ~（偏题）|

0.91 和 0.93 只差 0.02，但行为差异巨大。**logits 余弦相似度对"能力保留"不敏感**，
评估应以任务正确率为准。

## 对项目的建议

### 短期（不改 Flash 布局）

1. **保持 int4 gs=64 上板**，但把"输出质量受限"写进文档（已完成）
2. **PC 端用 fp16 做回归基线**，任何改动都先在 fp16 上验语义是否正确，再上 int4

### 中期（已实施）

3. **gs=32 分区扩容**：`scales` 从 `0x0E0000`(896K) 扩到 `0x1C0000`(1792K)，
   `tokpack` 偏移从 `0xEF0000` 后移到 `0xFD0000`。weights 分区不变
   （gs=32 的权重体积与 gs=64 相同，只有 scales 翻倍）。详见 `partitions.csv` 注释。
   **注意：tokpack 的烧录地址已变，旧脚本需同步。**
4. **混合精度**：embedding 与 lm_head 用 int8，其余 int4。
   这两处占 6.5 MiB（一半体积），且对输出影响最大

### 长期（需硬件升级）

5. **换更大 Flash 的模组上 int8**：int8 权重 24.6 MiB，实测几乎无损（cos > 0.9995），
   是当前模型质量与体积的最佳平衡点。16MB Flash 装不下，需要 32MB。
6. **砍层换精度**：8 层 int4 → 6 层 int8，体积约 18.5 MiB，仍在 16MB 之外；
   若要塞进 16MB，需砍到 4 层，深度损失可能超过量化收益

## 复现

```bash
# 1. 下载源权重
curl -L -o full_sft_512.pth \
  https://modelscope.cn/models/gongjy/MiniMind2-pytorch/resolve/master/full_sft_512.pth

# 2. 导出各档位
python3 tools/export_mmq1.py full_sft_512.pth -o out/fp16    --precision fp16
python3 tools/export_mmq1.py full_sft_512.pth -o out/q4_g64  --precision int4 --group 64
python3 tools/export_mmq1.py full_sft_512.pth -o out/q4_g32  --precision int4 --group 32
python3 tools/export_mmq1.py full_sft_512.pth -o out/q8_g64  --precision int8 --group 64

# 3. 编译 PC 后端
gcc -O2 -std=c11 -I. mm_backend_pc.c mm_model.c mm_pie.c mm_tok.c \
    tools/mm_pc_main.c -o build/mm_pc -lm

# 4. 对比
./build/mm_pc out/fp16.bin out/fp16_scales.bin tok_pack.bin "1+1等于几" --decode 24
./build/mm_pc out/q4_g64.bin out/q4_g64_scales.bin tok_pack.bin "1+1等于几" --decode 24
```

## 附：本次为支持对照而新增的内核能力

| 能力 | dtype_size | 说明 |
|------|-----------|------|
| int4 打包（原有） | 1 | 每字节 2 值，shape[1] = N/2 |
| int8（新增） | 2 | 不打包，shape[1] = N |
| fp16 未量化（新增） | 3 | 不打包，shape[1] = N，无 scales |
| fp32 1D（原有） | 4 | 仅 RMSNorm |

int8 与 fp16 仅 PC 端可用（ESP32 Flash 装不下），但内核分支是通用的 ——
若将来换更大 Flash 的模组，无需改推理代码。
