# tools

Companion PC-side utilities.

## serial-chat.ps1

Windows PowerShell serial chat client for talking to an ESP32-S3 running
the MiniMind firmware.

### Usage

Easiest: double-click **run.bat**. It handles the working directory and the
execution policy for you.

Or from PowerShell, auto-detect the port (recommended):

```powershell
.\serial-chat.ps1
```

Without `-Port` the script scans available serial ports:

- exactly one -> used directly, prints `[auto] detected port: COMx`
- several -> lists them with an index for you to choose
- none -> prompts you to check the cable and driver (CH340 / CP210x / USB-JTAG)

Explicit port:

```powershell
.\serial-chat.ps1 -Port COM3
```

| Parameter | Default | Description |
|-----------|---------|-------------|
| `-Port` | auto-detect | Leave empty to scan; pass a value to pin the port |
| `-Baud` | `115200` | Must match the firmware's `Serial.begin(115200)` |

Type a message and press Enter to send. Type `quit` to exit.

> **Why the port is not hardcoded:** COM numbers are assigned by the OS and
> USB enumeration order, so they change between machines and USB sockets.
> A hardcoded default would make the script fail immediately for anyone else.
> The port is therefore detected at runtime.

> **The leading `.\` matters.** Without it PowerShell searches `PATH`
> instead of the current directory, and fails with
> `the argument 'serial-chat.ps1' does not exist`.

### Why this tool exists

The firmware works with any serial terminal (PuTTY, minicom, Arduino Serial
Monitor), but this script solves two specific problems that show up with CJK text:

**1. The default encoding is not UTF-8**

PowerShell's `System.IO.Ports.SerialPort` defaults to ASCII, so writing
Chinese to the port turns every character into `?`. The script switches to
UTF-8 explicitly:

```powershell
chcp 65001 > $null
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
[Console]::InputEncoding  = [System.Text.Encoding]::UTF8
```

**2. Multibyte characters get split across reads**

Serial data arrives in fragments. A CJK character occupies 3 bytes in UTF-8
and may be split across two reads. Decoding each read independently corrupts
the half character into `?`.

The script uses a **persistent Decoder** that carries the incomplete sequence
over to the next read:

```powershell
$dec = [System.Text.Encoding]::UTF8.GetDecoder()
...
$cn = $dec.GetChars($bbuf, 0, $n, $cbuf, 0)
```

This is the key difference between `Decoder` and `Encoding.GetString()` --
the former keeps state across calls, the latter parses from scratch every time.

### Correspondence in the firmware

The firmware side does the same thing in `feed_utf8()` / `u8_seq_len()` in
`minimind_esp32.ino`: token boundaries can split a multibyte character, so the
firmware accumulates bytes and only emits complete UTF-8 sequences.

Each side handles the boundary problem on its own end; both are required.

### Known limitations

- Windows only (depends on `System.IO.Ports.SerialPort` and PowerShell)
- Any other program holding the port must be closed first
  (Arduino Serial Monitor, web-based serial tool, VSCode monitor), otherwise
  `Open()` fails
- Not a streaming console: input is line-buffered, so you send a message and
  wait for the full reply
