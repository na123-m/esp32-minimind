# Arduino 版 minimind_esp32（不需要 Python）

用 Arduino IDE 自带的 `arduino-cli.exe` 编译，**完全不装 Python**。

## 目录
```
minimind_esp32/
├── minimind_esp32.ino   主程序 (setup/loop, 串口对话)
├── mm_model.c/h         推理内核
├── mm_tok.c/h           tokenizer
├── mm_backend.h         平台接口
├── mm_backend_esp.c     ESP32 实现 (esp_partition + PSRAM)
├── partitions.csv       分区表 (编译时自动采用)
└── compile.bat          一键编译脚本
```

## 编译

**双击 `compile.bat`**，或手动：

```cmd
set IDE=C:\path\to\arduino-ide
set CLI=%IDE%\resources\app\lib\backend\resources\arduino-cli.exe

"%CLI%" compile ^
  --fqbn esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=custom ^
  --output-dir build .
```

## 烧录

**① 先烧权重（三个分区）**
```cmd
set ET=%LOCALAPPDATA%\Arduino15\packages\esp32\tools\esptool_py\5.3.0-cn\esptool.exe

%ET% --chip esp32s3 --port COMx --baud 921600 write_flash 0x190000 minimind2_small_q4.bin
%ET% --chip esp32s3 --port COMx --baud 921600 write_flash 0xE10000 minimind2_small_q4_scales.bin
%ET% --chip esp32s3 --port COMx --baud 921600 write_flash 0xEF0000 tok_pack.bin
```

**② 再烧固件**
```cmd
%ET% --chip esp32s3 --port COMx --baud 921600 write_flash ^
  0x0 build\minimind_esp32.ino.merged.bin
```

> `merged.bin` 是 bootloader + 分区表 + 应用三合一，从 0x0 开始烧最省事。
>
> ⚠️ 本文档记录的是早期状态。v34 起 `tokpack` 偏移改为 `0xFD0000`，
> 请以仓库当前 `partitions.csv` 为准。

**③ 看输出**
用任意串口工具连目标串口（设备管理器 → 端口 里查编号），115200 波特率。

## 预期输出

```
=== MiniMind2-Small on ESP32-S3 ===
[init] group_size=64 scales_bpe=2
opened 'weights' @0x190000 size=13107200
opened 'scales' @0x0 size=917504
opened 'tokpack' @0x0 size=131072
[I] tokenizer loaded
[I] model ready: 74 tensors
[I] free PSRAM: 8388608 bytes

输入问题后回车 (最多 192 字符), 输入 quit 退出:
You> 你好
[I] prompt tokens: 16
[I] prefill 16 tok in 8000 ms (2.00 tok/s)
>>> 您好！我是来自AI的聊天机器人
<<<
[I] generated 12 tok in 6000 ms (2.00 tok/s)
```

> 注：上面 `2.00 tok/s` 是开发初期的预估值，非实测。实际部署测得约 0.6 tok/s，见 README「性能」一节。

## 关键点

**日志走 Serial，不走 UART0**
`mmb_set_log_hook(log_to_serial)` 把内部日志导向 Arduino 的 `Serial`。
否则日志会跑到 UART0 引脚，**你插 USB-JTAG 口就看不到任何输出**。

**分区表必须匹配**
`partitions.csv` 里的地址要和 esptool 烧录地址**完全一致**，否则固件找不到权重。

## 排障

| 现象 | 原因 | 解决 |
|---|---|---|
| `partition 'weights' not found` | 权重没烧或地址不对 | 检查 partitions.csv 与 esptool 地址 |
| 完全没输出 | 日志走了 UART0 | 确认 `mmb_set_log_hook` 已调用 |
| 编译报 `esp_partition.h not found` | 没选对开发板 | FQBN 必须是 `esp32:esp32:esp32s3` |
| 一启动就重启 | PSRAM 总线配置不对 | N16R8 的 PSRAM 走 8 线 OPI，FQBN 要带 `PSRAM=opi` |
| 卡在 prefill 很久 | 正常，26M 模型在 MCU 上就是慢 | 耐心等 |
