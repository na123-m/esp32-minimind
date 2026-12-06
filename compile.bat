@echo off
REM ============================================================
REM  编译 minimind_esp32 (Arduino 版) - 不需要 Python
REM ============================================================
setlocal

set IDE=C:\path\to\arduino-ide
set CLI=%IDE%\resources\app\lib\backend\resources\arduino-cli.exe
set FQBN=esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=custom

if not exist "%CLI%" (
    echo [X] 找不到 arduino-cli.exe
    echo     预期路径: %CLI%
    pause
    exit /b 1
)

echo ============================================================
echo  arduino-cli 编译 minimind_esp32
echo ============================================================
echo.

"%CLI%" version
echo.
echo [1/1] 编译中...
"%CLI%" compile --fqbn "%FQBN%" --output-dir build --verbose .

if errorlevel 1 (
    echo.
    echo [X] 编译失败, 看上面报错
    pause
    exit /b 1
)

echo.
echo ============================================================
echo  编译成功! 产物在 build\ 目录
echo ============================================================
dir build\*.bin 2>nul
echo.
echo 下一步烧录:
echo   esptool --chip esp32s3 --port COMx write_flash 0x0 build\minimind_esp32.ino.merged.bin
echo.
pause
