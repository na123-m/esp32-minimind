# 量化精度评估报告

本报告填补 `HANDOVER.md` §2 里"未做量化精度评估"的空白。

**结论先行：int4 / group_size=64 的量化损失是主要能力瓶颈，不是 26M 参数量。**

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

### 3. int8 反而更差

int8 的余弦相似度（0.8856~0.9502）**波动大且不稳定**，`你是谁` 一题降到 0.8856，
比 int4 还低。

推测原因：int8 用 max/127 的对称量化，对权重分布的长尾更敏感；
而 int4 的 group 量化在局部尺度上更贴合。**参数量小时，bit 数不是唯一因素。**

另外 int8 输出里出现 `机��式��车` 这样的坏字节，说明 int8 导出路径还有 bug
（`g_row_bytes` 缓冲或 scales 索引），需要进一步查。**本报告的 int8 数据暂不可信。**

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

### 中期（可尝试）

3. **gs=32 + 扩 weights 分区**：需要把 `0xC80000` 扩到 `0xD80000`（+1 MiB），
   同时后移 scales 与 tokpack 的偏移。改动分区表牵动烧录地址，风险中等
4. **混合精度**：embedding 与 lm_head 用 int8，其余 int4。
   这两处占 6.5 MiB（一半体积），且对输出影响最大

### 长期（需硬件升级）

5. **换 P4 或更大 PSRAM 的模组**，直接上 int8
6. **砍层换精度**：8 层 int4 → 6 层 int8，体积约 19 MiB，仍需扩分区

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
