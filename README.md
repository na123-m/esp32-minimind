# esp32-minimind

MiniMind2-Small（26M 参数）的 ESP32-S3 移植实现。纯 C 推理内核，int4 量化，Arduino 编译环境，离线运行。

## 功能

- 在 ESP32-S3（16MB Flash + 8MB PSRAM）上加载 26M 参数语言模型
- int4 权重量化（group_size=64），权重驻留 Flash 分区，运行时按需读取
- 提供串口对话接口，115200 波特率，行输入行输出
- 同一份推理代码可在 PC 与 ESP32 上编译，平台差异隔离在 backend 层

## 实现

### 推理内核

`mm_model.c` 实现前向传播：embedding 查表、多头注意力、FFN、RMSNorm、最终 logits 采样。权重以 int4 打包格式存储，加载时解码为 int8 参与计算。

`mm_pie.c` 使用 ESP32-S3 的 PIE（Processor Instruction Extensions）SIMD 指令实现 int8 点积与反量化，为可选加速路径，编译开关控制。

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
| scales | data 0x40 | 0xE10000 | 0.9 MB |
| tokpack | data 0x40 | 0xEF0000 | 128 KB |

修改分区布局需同步修改烧录偏移量。

### 平台抽象

`mm_backend.h` 定义三个接口：文件/分区读取、内存分配、日志输出。`mm_backend_esp.c` 为 ESP32 实现，PC 端另有实现用于离线验证推理正确性。

移植到其他平台只需重新实现该头文件。

## 编译

FQBN：

```
esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=custom
```

`PSRAM=opi` 与 `PartitionScheme=custom` 为必须项：前者启用 8MB PSRAM，后者启用自定义分区表。

执行 `compile.bat`，或直接调用 arduino-cli：

```cmd
arduino-cli compile --fqbn esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=custom --output-dir build .
```

## 烧录

权重三个文件分别烧到固定偏移：

```cmd
esptool --chip esp32s3 --port COM5 --baud 921600 write_flash 0x190000 minimind2_small_q4.bin
esptool --chip esp32s3 --port COM5 --baud 921600 write_flash 0xE10000 minimind2_small_q4_scales.bin
esptool --chip esp32s3 --port COM5 --baud 921600 write_flash 0xEF0000 tok_pack.bin
```

固件烧 `build/minimind_esp32.ino.merged.bin` 到 0x0（已合并 bootloader、分区表、应用）。

权重文件不在 Git 仓库内，见 Releases。

## 配置

系统提示词在 `minimind_esp32.ino` 顶部：

```c
static const char *SYSTEM_PROMPT = "简短回复问题。用中文回答。";
```

修改后需重新编译烧录，该字符串编译进固件。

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

实测输出速度约 **0.6 token/s**（ESP32-S3 N16R8，240MHz，PSRAM opi 80MHz）。生成一个 10 字的回复需要约 20–30 秒。

瓶颈在权重读取：每生成一个 token 都要完整过一遍 8 层，权重从 Flash 经 cache 读入，12.35MB 的 int4 权重无法驻留 PSRAM。

## 已知限制

- 上下文长度 `MM_MAX_CTX = 256`，KV cache 占 PSRAM 约 4MB
- 模型能力上限为 26M 参数规模，不适用于复杂推理任务
- 无流式输出缓冲优化，首 token 延迟明显

## 许可

推断层代码为本项目新增，模型与训练方法来自 [jingyaogong/minimind](https://github.com/jingyaogong/minimind)，Apache-2.0。修改内容见 [NOTICE](NOTICE)。
