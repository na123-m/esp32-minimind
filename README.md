# esp32-minimind

MiniMind2-Small（26M 参数）的 ESP32-S3 移植实现。纯 C 推理内核，int4 量化，Arduino 编译环境，离线运行。

## 功能

- 在 ESP32-S3（16MB Flash + 8MB PSRAM）上加载 26M 参数语言模型
- int4 权重量化（group_size=64），权重驻留 Flash 分区，运行时按需读取
- 提供串口对话接口，115200 波特率，行输入行输出
- 推理代码与平台解耦：差异收敛在 `mm_backend.h` 抽象层，当前仅实现 ESP32 后端

## 实现

### 推理内核

`mm_model.c` 实现前向传播：embedding 查表、多头注意力、FFN、RMSNorm、最终 logits 采样。权重以 int4 打包格式存储，加载时解码为 int8 参与计算。

`mm_pie.c` 为整数点积实现：int4 解包后与 int8 激活乘加，全程 int32 累加，组尾统一转 float，4 路循环展开提升 ILP。**当前为纯 C 实现**，PIE（Processor Instruction Extensions）SIMD 汇编为预留方向、尚未实现；`mm_pie.h` 中的 `MM_USE_PIE` 宏目前未被任何 `#if` 引用，改动它不产生行为差异。

`mm_tok.c` 实现 BPE 解码，token 表由 `tok_pack.bin` 提供。

### 内存布局

| 资源 | 位置 | 大小 |
|------|------|------|
| 权重主体 | Flash partition `weights` | 12.35 MB |
| 量化 scales | Flash partition `scales` | 0.77 MB |
| tokenizer | Flash partition `tokpack` | 73 KB |
| 激活值、KV cache | PSRAM | 动态分配 |

权重通过 `esp_partition_mmap` 映射，避免整体载入 RAM。激活缓冲在 PSRAM 中按层复用。

### 分区表

`partitions.csv`：

| 分区 | 类型 | 偏移 | 大小 |
|------|------|------|------|
| factory | app | 0x10000 | 1.5 MB |
| weights | data 0x40 | 0x190000 | 12.5 MB |
| scales | data 0x40 | 0xE10000 | 1.75 MB |
| tokpack | data 0x40 | 0xFD0000 | 128 KB |

修改分区布局需同步修改烧录偏移量。

### 平台抽象

`mm_backend.h` 定义块读取、内存分配、日志输出三类接口。**当前仓库仅提供 `mm_backend_esp.c`（ESP32-S3 实现）**；PC 端后端尚未提供，因此推理正确性目前无法在 PC 上离线验证——补齐 `mm_backend_pc.c` 是后续工作的前置项。

移植到其他平台只需重新实现该头文件。

## 编译

FQBN：

```
esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=custom
```

`PSRAM=opi` 与 `PartitionScheme=custom` 为必须项，二者作用不同：

- `PSRAM=opi` —— 指定 PSRAM 挂在 **OPI（Octal Peripheral Interface，8 线 SPI）** 总线上。这是总线位宽，不是容量。ESP32-S3 的 PSRAM 有 QSPI（4 线）和 OPI（8 线）两种接法，N16R8 模组的 8MB PSRAM 采用 OPI 接法；选错会导致 PSRAM 初始化失败、启动反复重启。
- `PartitionScheme=custom` —— 采用 `partitions.csv` 定义的自定义分区表。

> 注意区分：**8MB 是容量，来自模组型号 N16R8 的 R8；OPI 是 8 线总线**。两者都用「8」，但不是一回事。

执行 `compile.bat`，或直接调用 arduino-cli：

```cmd
arduino-cli compile --fqbn esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=custom --output-dir build .
```

## 烧录

权重三个文件分别烧到固定偏移：

```cmd
esptool --chip esp32s3 --port COMx --baud 921600 write_flash 0x190000 minimind2_small_q4.bin
esptool --chip esp32s3 --port COMx --baud 921600 write_flash 0xE10000 minimind2_small_q4_scales.bin
esptool --chip esp32s3 --port COMx --baud 921600 write_flash 0xFD0000 tok_pack.bin
```

固件烧 `build/minimind_esp32.ino.merged.bin` 到 0x0（已合并 bootloader、分区表、应用）。

权重文件不在 Git 仓库内，见 Releases。

## 配置

系统提示词在 `minimind_esp32.ino` 顶部：

```c
static const char *SYSTEM_PROMPT = "简短回复问题。用中文回答。";
```

修改后需重新编译烧录，该字符串编译进固件。

## 串口交互工具

固件可用任意串口工具连接，但中文场景下有两个常见坑——`SerialPort` 默认编码是 ASCII、多字节字符会被读取边界切断。仓库内提供了处理好这两点的脚本：

```powershell
powershell -ExecutionPolicy Bypass -File tools/serial-chat.ps1
```

输入回车发送，`quit` 退出。详见 [tools/README.md](tools/README.md)。

## 已验证环境

- 芯片：ESP32-S3-WROOM-1 N16R8
- 开发板：ESP32-S3-DevKitC-1
- 框架：arduino-esp32
- 固件版本：v33-final-2026-12-06（串口启动时打印）

启动输出示例：

```
=== MiniMind2-Small on ESP32-S3 ===
[init] group_size=64 scales_bpe=2
opened 'weights' @0x190000 size=13107200
opened 'scales' @0x0 size=917504
opened 'tokpack' @0x0 size=131072
[I] tokenizer loaded
[fw] v33-final-2026-12-06
```

## 性能

实测输出速度约 **0.6 token/s**（ESP32-S3 N16R8，240MHz，PSRAM 经 OPI 8 线总线 @80MHz）。生成一个 10 字的回复需要约 20–30 秒。

瓶颈在权重读取：每生成一个 token 都要完整过一遍 8 层，权重从 Flash 经 cache 读入，12.35MB 的 int4 权重无法驻留 PSRAM。

## 输出质量

**能跑通，但只能做关键词联想，做不了推理。**

已用 PC 后端（`tools/README-PC.md`）与 ESP32 逐字对比验证，两端输出完全一致，
说明限制来自**参数量与量化精度**，而非实现缺陷：

| 测试 | 结果 |
|------|------|
| `hi` | `Hi-havier, ..........`（触发重复检测中断）|
| `介绍直升机` | `直升机是一自动驾驶出租车，可以自动驾驶，并且可以自动驾驶…`（短语循环）|
| `1+1等于几` | `要做得好的数学家，您需要知道一个数学家的具体公式。以下是几个数学家的几个…` |

模型能识别"这是数学问题"并联想出相关语义簇，但**无法完成算术**。
实测 `temperature=0.7` 可摆脱短语循环，输出变为"您提到的对数怎么换算问题，
我需要知道您提供的具体数值"——不再死循环，但仍未答对。

26M 参数在 int4 量化下的能力上限即在此。若要真正的对话质量，需要更大模型或更低压缩比，
这超出了 ESP32-S3 的 8MB PSRAM 预算。

## 已知限制

- 上下文长度 `MM_MAX_CTX = 256`，KV cache 占 PSRAM 约 2MB（8 层 × 2 × 256 × 128 × 4B = 2,097,152 字节）
- **能力上限**：只能做关键词联想，无法完成算术或需要多步推理的任务（见上节实测）
- 贪心采样易陷入短语循环，默认已改用 `temperature=0.7`
- 无流式输出缓冲优化，首 token 延迟明显

## 许可

本项目以 **Apache License 2.0** 发布，全文见 [LICENSE](LICENSE)。

与上游的关系分两层，请勿混淆：

| 对象 | 来源 | 许可 |
|------|------|------|
| **代码**（`mm_model.c`、`mm_tok.c`、`mm_pie.c`、`mm_backend_*.c`、`minimind_esp32.ino` 等） | 本项目原创的 C 推理实现，未复制上游 Python 代码 | Apache-2.0，版权归本项目作者 |
| **模型权重**（`minimind2_small_q4*.bin`） | 由上游训练产物量化而来，属上游模型的衍生作品 | 随上游 Apache-2.0 |

上游项目：[jingyaogong/minimind](https://github.com/jingyaogong/minimind)（Apache-2.0）。
本项目针对的模型：[MiniMind2-Small](https://huggingface.co/jingyaogong/MiniMind2-Small)。

**模型结构未被修改。** 超参（`hidden_size=512`、`intermediate_size=1408`、`num_hidden_layers=8`、`num_attention_heads=8`、`num_key_value_heads=2`、`head_dim=64`、`vocab_size=6400`、`rope_theta=1e6`、`tie_word_embeddings=true`）与上游 `config.json` 逐项一致。其中 `intermediate_size` 在上游 MiniMind2 中本即为 1408（非 Llama 常见的 1664），并非本项目为适配嵌入式所做的裁剪。

修改内容与新增文件清单见 [NOTICE](NOTICE)。
