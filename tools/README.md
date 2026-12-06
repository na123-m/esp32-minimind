# tools

配套的 PC 端辅助工具。

## serial-chat.ps1

Windows PowerShell 串口对话工具，用于和运行 MiniMind 固件的 ESP32-S3 交互。

### 用法

**自动检测端口（推荐）**

```powershell
powershell -ExecutionPolicy Bypass -File tools/serial-chat.ps1
```

不指定 `-Port` 时会自动扫描当前可用串口：

- 只有一个 → 直接使用，并打印 `[auto] 检测到串口: COMx`
- 有多个 → 列出序号与设备描述，让你选
- 一个都没有 → 提示检查连线与驱动（CH340 / CP210x / 内置 USB-JTAG）

**手动指定端口**

```powershell
powershell -ExecutionPolicy Bypass -File tools/serial-chat.ps1 -Port COM7
```

参数：

| 参数 | 默认值 | 说明 |
|------|--------|------|
| `-Port` | 自动检测 | 留空则自动扫描；需要固定端口时手动传值 |
| `-Baud` | `115200` | 波特率，需与固件 `Serial.begin(115200)` 一致 |

输入文字后回车发送，输入 `quit` 退出。

> 脚本为什么不在代码里写死端口：串口号由系统和 USB 枚举顺序决定，
> 同一块板子换台电脑、换个 USB 口都可能变。写死默认值会让别人拿到脚本后
> 直接报错，所以这里做成运行时检测。

### 为什么需要它

固件本身可以用任意串口工具（PuTTY、minicom、Arduino 串口监视器）连接，但这个脚本解决了两个中文场景下的具体问题：

**① 默认编码不是 UTF-8**

PowerShell 的 `System.IO.Ports.SerialPort` 默认使用 ASCII 编码，直接写中文到串口会全部变成 `?`。脚本开头显式切换到 UTF-8：

```powershell
chcp 65001 > $null
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
[Console]::InputEncoding  = [System.Text.Encoding]::UTF8
```

**② 多字节字符被读取边界切断**

串口数据是分片到达的。一个汉字的 UTF-8 编码占 3 个字节，很可能被拆成两次读取。若每次读取都独立解码，半个字符就会解码失败变成 `?`。

脚本使用**持久化的 Decoder**，把不完整的多字节序列保留到下次读取：

```powershell
$dec = [System.Text.Encoding]::UTF8.GetDecoder()
...
$cn = $dec.GetChars($bbuf, 0, $n, $cbuf, 0)
```

这是 `Decoder` 与 `Encoding.GetString()` 的关键区别——前者维护跨调用的状态，后者每次都从头解析。

### 与固件的对应关系

固件侧有同样的处理，在 `minimind_esp32.ino` 的 `feed_utf8()` / `u8_seq_len()` 中：
token 边界可能切断多字节汉字，因此固件累积字节、只发出完整的 UTF-8 序列。

两端各自处理自己这一侧的边界问题，缺一不可。

### 已知限制

- 仅支持 Windows（依赖 `System.IO.Ports.SerialPort` 与 PowerShell）
- 需先关闭其他占用该串口的程序（Arduino 串口监视器、网页版串口工具等），否则 `Open()` 失败
- 不是流式交互界面：输入是基于行缓冲的，发送后等待固件完整回复
