@echo off
rem ===========================================================================
rem  try_load.bat  --  double click to run the driver load test
rem  auto elevates, then runs try_load.ps1
rem
rem  usage:
rem     try_load.bat                 (uses D:\Downloads\1.sys)
rem     try_load.bat C:\path\x.sys
rem ===========================================================================
setlocal
set "PS1=%~dp0try_load.ps1"
set "SYS=%~1"
if "%SYS%"=="" set "SYS=D:\Downloads\1.sys"

if not exist "%PS1%" (
    echo [!] try_load.ps1 not found next to this bat
    pause
    exit /b 1
)
if not exist "%SYS%" (
    echo [!] driver file not found: %SYS%
    echo     drag the .sys onto this bat, or pass the full path
    pause
    exit /b 1
)

net session >nul 2>&1
if errorlevel 1 (
    echo [*] requesting administrator...
    powershell -NoProfile -Command "Start-Process -FilePath powershell -Verb RunAs -ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-File','%PS1%','-Sys','%SYS%'"
    exit /b 0
)

echo [*] running test on %SYS%
powershell -NoProfile -ExecutionPolicy Bypass -File "%PS1%" -Sys "%SYS%"
echo.
pause
