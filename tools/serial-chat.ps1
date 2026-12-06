# serial-chat.ps1 -- minimind serial chat, SAFE UTF-8 streaming
# Fixes multibyte split issue by using a persistent Decoder
# Usage: powershell -ExecutionPolicy Bypass -File serial-chat.ps1
#        powershell -ExecutionPolicy Bypass -File serial-chat.ps1 -Port COM7
# 不指定 -Port 时自动检测串口；有多个可用时会让你选。

param([string]$Port = "", [int]$Baud = 115200)

chcp 65001 > $null
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
[Console]::InputEncoding  = [System.Text.Encoding]::UTF8

# --- 未指定端口时自动检测 ---
if ([string]::IsNullOrEmpty($Port)) {
    $all = [System.IO.Ports.SerialPort]::GetPortNames()
    if ($all.Count -eq 0) {
        Write-Host "[FAIL] 未检测到任何串口。请确认设备已连接、驱动已装（CH340 / CP210x / 内置 USB-JTAG）。" -ForegroundColor Red
        Write-Host "       若确认有串口，可手动指定: -Port COMx" -ForegroundColor Yellow
        Read-Host "Enter to exit"
        exit 1
    }
    if ($all.Count -eq 1) {
        $Port = $all[0]
        Write-Host "[auto] 检测到串口: $Port" -ForegroundColor DarkGray
    } else {
        Write-Host "检测到 $($all.Count) 个串口，请选择:" -ForegroundColor Yellow
        for ($i = 0; $i -lt $all.Count; $i++) {
            $desc = ""
            try {
                $d = Get-CimInstance Win32_SerialPort -Filter "DeviceID='$($all[$i])'" -ErrorAction Stop
                if ($d) { $desc = " - " + $d.Description }
            } catch {}
            Write-Host "  [$i] $($all[$i])$desc"
        }
        $sel = Read-Host "输入序号（回车默认 0）"
        if ([string]::IsNullOrWhiteSpace($sel)) { $sel = "0" }
        $idx = 0
        if (-not [int]::TryParse($sel, [ref]$idx) -or $idx -lt 0 -or $idx -ge $all.Count) {
            Write-Host "[FAIL] 序号无效" -ForegroundColor Red
            Read-Host "Enter to exit"
            exit 1
        }
        $Port = $all[$idx]
    }
}

$sp = New-Object System.IO.Ports.SerialPort $Port, $Baud, "None", 8, "One"
$sp.ReadTimeout  = 100
$sp.WriteTimeout = 500

try {
    $sp.Open()
} catch {
    Write-Host "[FAIL] $_" -ForegroundColor Red
    Write-Host "  close browser serial page first"
    Read-Host "Enter to exit"
    exit 1
}

# persistent decoder: keeps partial multibyte sequences between reads
$dec  = [System.Text.Encoding]::UTF8.GetDecoder()
$bbuf = New-Object byte[] 4096
$cbuf = New-Object char[] 4096

Write-Host "[OK] $Port @ $Baud (UTF-8 streaming decoder)" -ForegroundColor Green
Write-Host "Type text, press Enter. 'quit' exits." -ForegroundColor Cyan

$running = $true
while ($running) {
    if ($sp.BytesToRead -gt 0) {
        try {
            $n = $sp.Read($bbuf, 0, $bbuf.Length)
            if ($n -gt 0) {
                $cn = $dec.GetChars($bbuf, 0, $n, $cbuf, 0)
                if ($cn -gt 0) {
                    $s = New-Object string($cbuf, 0, $cn)
                    Write-Host $s -NoNewline
                }
            }
        } catch {
        }
    }

    if ([Console]::KeyAvailable) {
        $line = Read-Host "You"
        if ($line -eq "quit") {
            $running = $false
        } else {
            # send UTF-8 bytes + LF explicitly
            $bytes = [System.Text.Encoding]::UTF8.GetBytes($line + "`n")
            $sp.Write($bytes, 0, $bytes.Length)
        }
    }
    Start-Sleep -Milliseconds 20
}

if ($sp.IsOpen) { $sp.Close() }
Write-Host ""
Write-Host "[OK] closed"
