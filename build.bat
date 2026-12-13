@echo off
setlocal EnableExtensions
title crsed-console builder
cd /d "%~dp0"

set "PROJ=%~dp0crsed-console.vcxproj"
set "RC=1"

echo ==========================================================
echo   crsed-console  :  Release ^| x64
echo   project: %PROJ%
echo ==========================================================
echo.

rem ---------- 1) find Visual Studio (vswhere first) ----------
set "VSWHERE="
if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not defined VSWHERE if exist "%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"

set "VSPATH="
if defined VSWHERE (
    for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
    if not defined VSPATH (
        for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -property installationPath`) do set "VSPATH=%%i"
    )
)

rem ---------- 2) fallback: common install roots ----------
if not defined VSPATH (
    for %%r in (
        "%ProgramFiles%\Microsoft Visual Studio\2022\Community"
        "%ProgramFiles%\Microsoft Visual Studio\2022\Professional"
        "%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise"
        "%ProgramFiles%\Microsoft Visual Studio\2022\BuildTools"
        "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools"
        "%ProgramFiles%\Microsoft Visual Studio\18\Community"
        "%ProgramFiles%\Microsoft Visual Studio\18\Enterprise"
        "%ProgramFiles%\Microsoft Visual Studio\2026\Community"
        "%ProgramFiles%\Microsoft Visual Studio\2026\Enterprise"
        "D:\Program Files\Microsoft Visual Studio\2022\Community"
        "D:\Program Files\Microsoft Visual Studio\2022\Enterprise"
        "D:\Program Files\Microsoft Visual Studio\2022\BuildTools"
        "D:\Program Files\Microsoft Visual Studio\18\Enterprise"
        "D:\Program Files\Microsoft Visual Studio\2026\Community"
    ) do if not defined VSPATH if exist "%%~r\VC\Auxiliary\Build\vcvars64.bat" set "VSPATH=%%~r"
)

if not defined VSPATH goto :noVS

echo [1/3] Visual Studio: %VSPATH%

call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
where cl.exe >nul 2>&1
if errorlevel 1 goto :noVC

echo [2/3] compiler ready:
for /f "tokens=1,2,3,4,5,6,7,8" %%a in ('cl.exe 2^>^&1 ^| findstr /i "Version"') do echo        %%a %%b %%c %%d %%e %%f

echo [3/3] building ...
if not exist "%~dp0bin\Release" mkdir "%~dp0bin\Release"
msbuild "%PROJ%" /p:Configuration=Release /p:Platform=x64 /m /v:minimal
if errorlevel 1 goto :buildFail

echo.
echo [OK] built:
echo      %~dp0bin\Release\crsed-console.exe
set "RC=0"
goto :done

:noVS
echo [!] Visual Studio C++ toolchain NOT FOUND on this machine.
echo.
echo     No MSVC compiler here, so the exe cannot be built on this machine yet.
echo     Install "Visual Studio Build Tools" once (about 7 GB):
echo.
echo       https://aka.ms/vs/17/release/vs_BuildTools.exe
echo.
echo     then run this in an ADMIN prompt:
echo.
echo       vs_BuildTools.exe --quiet --wait --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended
echo.
echo     restart this script afterwards.
goto :done

:noVC
echo [!] vcvars64.bat failed, or cl.exe still not found after it.
echo     The "Desktop development with C++" workload is missing from that install.
echo     Open "Visual Studio Installer" -^> Modify -^> add:
echo        - MSVC v143 / v145 x64-x86 build tools
echo        - Windows 10 or 11 SDK
goto :done

:buildFail
echo.
echo [!] build FAILED. Scroll up and copy the error lines (error C.... / error LNK....).
goto :done

:done
echo.
if /i not "%~1"=="nopause" pause
exit /b %RC%
