# Release v1.0.0

配套固件：v33-final-2026-12-06

## 附件

| 文件 | 大小 | 内容 |
|------|------|------|
| `minimind2_small_q4.bin` | 12.35 MB | int4 权重，group_size=64 |
| `minimind2_small_q4_scales.bin` | 0.77 MB | fp16 量化 scales |
| `tok_pack.bin` | 73 KB | BPE tokenizer 表 |

MD5：

```
11fb39e7ddd16c702c30c36129eed877  minimind2_small_q4.bin
fc870fb1993b97050118efac9fab6dcb  minimind2_small_q4_scales.bin
77b8fbf0a02b29aa651b979dcf47dd56  tok_pack.bin
```

## 烧录

```cmd
esptool --chip esp32s3 --port COMx --baud 921600 write_flash 0x190000 minimind2_small_q4.bin
esptool --chip esp32s3 --port COMx --baud 921600 write_flash 0xE10000 minimind2_small_q4_scales.bin
esptool --chip esp32s3 --port COMx --baud 921600 write_flash 0xEF0000 tok_pack.bin
```

固件烧 `merged.bin` 到 0x0。

烧录偏移量由 `partitions.csv` 决定，修改分区表需同步调整。

> ⚠️ **本文档对应 v1.0.0（旧分区表）**。v34 起 `scales` 分区扩至 0x1C0000，
> `tokpack` 偏移从 `0xEF0000` 后移到 **`0xFD0000`**。若使用 v34 或更新的固件，
> 请以仓库当前 `partitions.csv` 为准，否则固件读不到 tokenizer。

## 硬件要求

ESP32-S3，16MB Flash，8MB PSRAM（N16R8）。

## 校验

串口 115200 波特率，上电输出：

```
=== MiniMind2-Small on ESP32-S3 ===
[init] group_size=64 scales_bpe=2
opened 'weights' @0x190000 size=13107200
opened 'scales' @0x0 size=917504
opened 'tokpack' @0x0 size=131072
[I] tokenizer loaded
[fw] v33-final-2026-12-06
```

`[fw]` 行版本号不符则固件与权重不匹配。
