# serial-chat.ps1 -- MiniMind ESP32 serial chat, UTF-8 safe streaming
#
# Usage:
#   .\serial-chat.ps1                 auto-detect serial port
#   .\serial-chat.ps1 -Port COM3      explicit port
#   .\serial-chat.ps1 -Port COM3 -Baud 115200
#
# Note: the leading ".\" is required. Without it PowerShell searches PATH
#       instead of the current directory.

param(
    [string]$Port = "",
    [int]$Baud = 115200
)

# --- UTF-8 console ---
try { chcp 65001 > $null } catch {}
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
[Console]::InputEncoding  = [System.Text.Encoding]::UTF8

# --- auto-detect port when not specified ---
# GetPortNames() may return $null instead of an empty array when no port
# exists. $null.Count does not throw in PS 5.1, so the empty-array check
# would silently pass and $all[$i] would raise "Cannot index into a null
# array". Wrap with @() to force an array and filter out empty values.
if ([string]::IsNullOrEmpty($Port)) {
    $all = @([System.IO.Ports.SerialPort]::GetPortNames() | Where-Object { $_ })

    if ($all.Count -eq 0) {
        Write-Host "[FAIL] No serial port found." -ForegroundColor Red
        Write-Host "       Check that the board is connected and the driver is installed" -ForegroundColor Yellow
        Write-Host "       (CH340 / CP210x / built-in USB-JTAG)." -ForegroundColor Yellow
        Write-Host "       If Device Manager shows a port, specify it manually: -Port COM3" -ForegroundColor Yellow
        Read-Host "Press Enter to exit"
        exit 1
    }

    if ($all.Count -eq 1) {
        $Port = [string]$all[0]
        Write-Host "[auto] detected port: $Port" -ForegroundColor DarkGray
    }
    else {
        Write-Host "[select] $($all.Count) ports found:" -ForegroundColor Yellow
        for ($i = 0; $i -lt $all.Count; $i++) {
            Write-Host ("  [{0}] {1}" -f $i, [string]$all[$i])
        }
        Write-Host "  (unsure which one? unplug the board and run again - the missing one was it)" -ForegroundColor DarkGray
        $sel = Read-Host "Enter index (press Enter for 0)"
        if ([string]::IsNullOrWhiteSpace($sel)) { $sel = "0" }
        $idx = 0
        if (-not [int]::TryParse($sel, [ref]$idx) -or $idx -lt 0 -or $idx -ge $all.Count) {
            Write-Host "[FAIL] invalid index" -ForegroundColor Red
            Read-Host "Press Enter to exit"
            exit 1
        }
        $Port = [string]$all[$idx]
    }

    if ([string]::IsNullOrWhiteSpace($Port)) {
        Write-Host "[FAIL] empty port name, specify manually with -Port COMx" -ForegroundColor Red
        Read-Host "Press Enter to exit"
        exit 1
    }
    Write-Host "[info] using $Port @ $Baud" -ForegroundColor DarkGray
}

# --- open port ---
$sp = New-Object System.IO.Ports.SerialPort $Port, $Baud, "None", 8, "One"
$sp.ReadTimeout  = 100
$sp.WriteTimeout = 500

try {
    $sp.Open()
}
catch {
    Write-Host "[FAIL] cannot open $Port : $_" -ForegroundColor Red
    Write-Host "       Another program is probably holding the port." -ForegroundColor Yellow
    Write-Host "       Close Arduino Serial Monitor / web serial page / VSCode monitor." -ForegroundColor Yellow
    Read-Host "Press Enter to exit"
    exit 1
}

# Persistent decoder: keeps partial multibyte sequences between reads.
# A CJK character is 3 bytes in UTF-8 and may be split across two reads;
# Encoding.GetString() would corrupt it, Decoder keeps the remainder.
$dec  = [System.Text.Encoding]::UTF8.GetDecoder()
$bbuf = New-Object byte[] 4096
$cbuf = New-Object char[] 4096

Write-Host "[OK] $Port @ $Baud (UTF-8 streaming decoder)" -ForegroundColor Green
Write-Host "Type a message and press Enter. Type 'quit' to exit." -ForegroundColor Cyan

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
        }
        catch {
        }
    }

    if ([Console]::KeyAvailable) {
        $line = Read-Host "You"
        if ($line -eq "quit") {
            $running = $false
        }
        else {
            $bytes = [System.Text.Encoding]::UTF8.GetBytes($line + "`n")
            $sp.Write($bytes, 0, $bytes.Length)
        }
    }
    Start-Sleep -Milliseconds 20
}

if ($sp.IsOpen) { $sp.Close() }
Write-Host ""
Write-Host "[OK] closed"
