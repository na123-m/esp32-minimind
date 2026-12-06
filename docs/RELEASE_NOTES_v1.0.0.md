# v1.0.0 — MiniMind2-Small on ESP32-S3（v33-final）

首版发布：MiniMind2-Small（26M）int4 量化权重，配套 ESP32-S3 固件 **v33-final**。

## 下载

| 文件 | 大小 | 说明 |
|------|------|------|
| `minimind2_small_q4.bin` | 12.35 MB | int4 权重主体（group_size=64） |
| `minimind2_small_q4_scales.bin` | 0.77 MB | fp16 量化 scales |
| `tok_pack.bin` | 73 KB | BPE tokenizer 打包 |

**MD5 校验**：

```
11fb39e7ddd16c702c30c36129eed877  minimind2_small_q4.bin
fc870fb1993b97050118efac9fab6dcb  minimind2_small_q4_scales.bin
77b8fbf0a02b29aa651b979dcf47dd56  tok_pack.bin
```

## 烧录地址（重要）

三个文件必须烧到分区表 `partitions.csv` 指定的偏移位置，**顺序不能错**：

```bash
# 权重
esptool --chip esp32s3 --port COMx --baud 921600 write_flash \
  0x190000 minimind2_small_q4.bin

# scales
esptool --chip esp32s3 --port COMx --baud 921600 write_flash \
  0xE10000 minimind2_small_q4_scales.bin

# tokenizer
esptool --chip esp32s3 --port COMx --baud 921600 write_flash \
  0xEF0000 tok_pack.bin
```

固件烧到 `0x0`（用 `build/minimind_esp32.ino.merged.bin`）。

## 硬件

- ESP32-S3，**必须 16MB Flash + 8MB PSRAM（N16R8）**
- 编译 FQBN：`esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=custom`

## 分区布局

| 分区 | 偏移 | 大小 | 内容 |
|------|------|------|------|
| factory (app) | 0x10000 | 1.5MB | 固件 |
| weights | 0x190000 | 12.5MB | int4 权重 |
| scales | 0xE10000 | 0.9MB | fp16 scales |
| tokpack | 0xEF0000 | 128KB | tokenizer |

## 固件版本

本次配套固件为 **`v33-final-2026-12-06`**，串口启动时会打印：

```
[fw] v33-final-2026-12-06
```

如果打印的不是这行，说明烧的是旧固件，请重新编译。

## 验证

烧录完成后，串口（115200 波特率）应该看到：

```
=== MiniMind2-Small on ESP32-S3 ===
[init] group_size=64 scales_bpe=2
opened 'weights' @0x190000 size=13107200
opened 'scales' @0x0 size=917504
opened 'tokpack' @0x0 size=131072
[I] tokenizer loaded
[fw] v33-final-2026-12-06
```

然后直接打字回车即可对话。

## 来源

模型由 [MiniMind2-Small](https://github.com/jingyaogong/minimind) 训练，本项目做 int4 量化与 ESP32-S3 移植。
权重遵循上游 Apache-2.0 许可。
