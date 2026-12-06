# esp32-minimind

> **MiniMind2-Small（26M）在 ESP32-S3 上的 Arduino 移植**
> 纯 C 推理内核，int4 量化，不需要 Python，不需要联网，完全离线跑在单片机上。

[![License](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)
[![Platform](https://img.shields.io/badge/platform-ESP32--S3-green.svg)]()
[![Model](https://img.shields.io/badge/model-MiniMind2--Small%2026M-orange.svg)]()

---

## 这是什么

把 [jingyaogong/minimind](https://github.com/jingyaogong/minimind) 训出来的 **MiniMind2-Small（26M 参数）** 大语言模型，量化到 int4 后塞进 **ESP32-S3**（16MB Flash + 8MB PSRAM），用纯 C 写了一个推理内核，跑在 Arduino 框架下。

- **不依赖 Python**，双击 `compile.bat` 用 Arduino IDE 自带的 `arduino-cli` 编译
- **不需要联网**，模型权重烧在 Flash 分区里，串口输入输出
- 模型占用：权重 12.35MB + scales 0.77MB + tokenizer 73KB

> **一句话**：把一个大模型塞进一块 20 来块钱的芯片里，让它能跟你串口聊天。

## 硬件要求

| 项 | 要求 |
|----|------|
| 芯片 | **ESP32-S3**（必须带 PSRAM，`PSRAM=opi` 模式） |
| Flash | **16MB**（分区表按 N16R8 规划） |
| PSRAM | 8MB（R8）| 
| 开发板示例 | ESP32-S3-DevKitC-1 N16R8 |

## 快速开始

### 1. 下载权重

模型权重**不放在 Git 仓库里**（13MB 二进制会撑爆仓库），请到 [Releases](../../releases) 页下载：

```
minimind2_small_q4.bin          # int4 权重，12.35MB
minimind2_small_q4_scales.bin   # fp16 scales，0.77MB
tok_pack.bin                    # tokenizer，73KB
```

### 2. 编译

**双击 `compile.bat`**，或手动：

```cmd
set IDE=C:\path\to\arduino-ide
set CLI=%IDE%\resources\app\lib\backend\resources\arduino-cli.exe

"%CLI%" compile ^
  --fqbn esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=custom ^
  --output-dir build .
```

### 3. 烧录

**先烧权重（三个分区）**：

```cmd
set ET=%LOCALAPPDATA%\Arduino15\packages\esp32\tools\esptool_py\5.3.0-cn\esptool.exe

%ET% --chip esp32s3 --port COM5 --baud 921600 write_flash 0x190000 minimind2_small_q4.bin
%ET% --chip esp32s3 --port COM5 --baud 921600 write_flash 0xE10000 minimind2_small_q4_scales.bin
%ET% --chip esp32s3 --port COM5 --baud 921600 write_flash 0xEF0000 tok_pack.bin
```

**再烧固件**：

```cmd
%ET% --chip esp32s3 --port COM5 --baud 921600 write_flash ^
  0x0 build\minimind_esp32.ino.merged.bin
```

> `merged.bin` 是 bootloader + 分区表 + 应用三合一，从 `0x0` 烧最省事。

### 4. 对话

串口工具连上，**115200** 波特率，直接打字回车即可。

## 项目结构

```
.
├── minimind_esp32.ino   主程序（setup/loop、串口对话）
├── mm_model.c/h         推理内核（前向传播、注意力、采样）
├── mm_tok.c/h           tokenizer（BPE 解码）
├── mm_pie.c/h           PIE 指令加速（ESP32-S3 专用 SIMD）
├── mm_backend.h         平台抽象接口
├── mm_backend_esp.c     ESP32 实现（esp_partition 读取 + PSRAM 分配）
├── partitions.csv       自定义分区表（weights/scales/tokpack）
├── compile.bat          一键编译脚本
└── docs/
    └── ORIGINAL_BUILD_NOTES.md   原始编译笔记
```

## 自定义

**改系统提示词**——打开 `minimind_esp32.ino`，只改这一行：

```c
static const char *SYSTEM_PROMPT = "简短回复问题。用中文回答。";
```

**改分区布局**——编辑 `partitions.csv`，注意偏移量和大小要跟烧录脚本对应。

## 与上游的关系

本项目是 [jingyaogong/minimind](https://github.com/jingyaogong/minimind) 的**衍生项目**：

| 项目 | 贡献 |
|------|------|
| [jingyaogong/minimind](https://github.com/jingyaogong/minimind) | 模型架构、训练代码、MiniMind2-Small 权重（Apache-2.0） |
| **本项目** | ESP32-S3 移植层：纯 C 推理内核、int4 量化加载、分区表、Arduino 适配 |

**修改说明**（Apache-2.0 §4(b) 要求）：本项目未修改上游训练代码，而是**新增**了面向嵌入式平台的推理实现。模型权重由上游方法训练后经 int4 量化导出。

## 许可证

本项目沿用上游的 **Apache-2.0** 许可证，见 [LICENSE](LICENSE)。
上游版权：Copyright (c) jingyaogong
本项目修改部分：见 [NOTICE](NOTICE)

## 致谢

- [jingyaogong/minimind](https://github.com/jingyaogong/minimind) —— 没有这个项目，就没有这 26M 的模型
- [espressif/arduino-esp32](https://github.com/espressif/arduino-esp32) —— Arduino 框架支持
- ESP32-S3 的 PIE SIMD 指令集 —— 让 int4 推理在单片机上跑得动

## Star History

如果这个项目帮到你了，点个 Star ⭐ 吧——那是本鱼……是本项目作者继续优化的动力。
