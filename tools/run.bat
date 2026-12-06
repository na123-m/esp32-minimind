@echo off
REM Launcher for serial-chat.ps1
REM Double-click this file to start the serial chat client.
REM It handles the working directory and execution policy for you.

setlocal
cd /d "%~dp0"

where powershell >nul 2>nul
if errorlevel 1 (
    echo [FAIL] PowerShell not found on this system.
    echo        This tool requires Windows PowerShell.
    pause
    exit /b 1
)

powershell -NoProfile -ExecutionPolicy Bypass -File ".\serial-chat.ps1" %*
set RC=%ERRORLEVEL%

echo.
if not "%RC%"=="0" echo [exit code: %RC%]
pause
exit /b %RC%
