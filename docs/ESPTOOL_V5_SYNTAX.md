# esptool v5 命令行语法变化

arduino-esp32 3.3.x 打包的是 **esptool 5.3.0**，命令与参数从下划线改为连字符。
旧写法仍能运行，但会打印 `Deprecated` 警告并可能在未来版本移除。

## 对照表

| 旧（v3/v4） | 新（v5） |
|---|---|
| `write_flash` | `write-flash` |
| `read_flash` | `read-flash` |
| `erase_flash` | `erase-flash` |
| `erase_region` | `erase-region` |
| `--flash_mode` | `--flash-mode` |
| `--flash_size` | `--flash-size` |
| `--flash_freq` | `--flash-freq` |
| `--before` / `--after` | 未变 |
| `--chip` / `--port` / `--baud` | 未变 |

## 本项目内的正确写法

### 烧 tokpack（数据分区单独烧）

```bat
esptool --chip esp32s3 --port COM5 --baud 921600 ^
  write-flash 0xFD0000 tok_pack.bin
```

### 烧权重与 scales

```bat
esptool --chip esp32s3 --port COM5 --baud 921600 ^
  write-flash --flash-mode dio --flash-size 16MB ^
  0x190000 minimind2_small_q4.bin ^
  0xE10000 minimind2_small_q4_scales.bin
```

### 只擦 app 段（保留权重）

```bat
esptool --chip esp32s3 --port COM5 ^
  erase-region 0x0 0x190000
```

## 为什么 arduino-cli upload 不烧 tokpack

`arduino-cli upload` 的烧录范围只有：

```
0x0      bootloader.bin
0x8000   partitions.bin
0x10000  app.bin
```

**不会触碰任何 data 分区**（weights `0x190000`、scales `0xE10000`、tokpack `0xFD0000`）。

因此修改分区表后，`tok_pack.bin` 必须用 esptool 单独烧到新地址，
否则固件会在 `[E] tokenizer load failed` 处停下。

## 相关

- 分区表偏移见 `partitions.csv`
- FQBN 中的 `FlashMode=qio` 是**编译期**设置，
  烧录时的 `--flash-mode` 应与之匹配；本板实测可用 `dio`
