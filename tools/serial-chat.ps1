# serial-chat.ps1 -- minimind serial chat, SAFE UTF-8 streaming
# Fixes multibyte split issue by using a persistent Decoder
# Usage: powershell -ExecutionPolicy Bypass -File serial-chat.ps1 -Port COM5

param([string]$Port = "COM5", [int]$Baud = 115200)

chcp 65001 > $null
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
[Console]::InputEncoding  = [System.Text.Encoding]::UTF8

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
