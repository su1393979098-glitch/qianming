@echo off
setlocal EnableExtensions
title gdrv control

rem ===========================================================================
rem  gdrv64 (BYOVD) 通道控制
rem  服务已经装好了，指向 tools\bin\gdrv64.sys（Gigabyte 正规签名，未被吊销）
rem  本脚本只负责 start / stop / status，需要管理员运行
rem ===========================================================================

net session >nul 2>&1
if errorlevel 1 (
    echo [!] need administrator. Right click - Run as administrator.
    goto :done
)

if /i "%~1"=="stop" goto :stop
if /i "%~1"=="status" goto :status

:start
echo [*] starting gdrv ...
sc start gdrv
echo.
call :status
goto :done

:stop
echo [*] stopping gdrv ...
sc stop gdrv
echo.
call :status
goto :done

:status
sc query gdrv
if exist \\.\GIO (echo device \\.\GIO : visible to cmd) else (echo device \\.\GIO : not visible from cmd, normal)
goto :eof

:done
echo.
if /i not "%~1"=="nopause" pause
exit /b 0
