@echo off
:: ============================================================================
:: Build & run offline verification tests for `mhw_dynres`
:: Set MHW_TEXT_BIN to unpacked 15.23 .text binary to verify prologues too.
:: ============================================================================

setlocal EnableDelayedExpansion

where cl.exe >nul 2>&1
if not errorlevel 1 (
    cl.exe 2>&1 | findstr /I "x64" >nul 2>&1
    if not errorlevel 1 goto :have_cl
)

set "VSDIR="
if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" (
    for /f "usebackq tokens=*" %%I in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%I"
)
if "!VSDIR!"=="" if exist "!ProgramFiles!\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" (
    set "VSDIR=!ProgramFiles!\Microsoft Visual Studio\2022\Community"
)
if "!VSDIR!"=="" (
    echo ERROR: Visual Studio x64 toolchain not found.
    exit /b 1
)
if not exist "!VSDIR!\VC\Auxiliary\Build\vcvars64.bat" (
    echo ERROR: vcvars64.bat not found at !VSDIR!
    exit /b 1
)

set "VSCMD_SKIP_SENDTELEMETRY=1"
call "!VSDIR!\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1

:have_cl
set "ROOTDIR=%~dp0"
set "SRCDIR=%ROOTDIR%src"
set "INCDIR=%ROOTDIR%include"
set "HOOKDIR=%ROOTDIR%third_party\mhw_hook"
set "OUTDIR=%ROOTDIR%build"
if not exist "%OUTDIR%" mkdir "%OUTDIR%"

cl.exe /nologo /std:c++17 /O2 /W4 /WX /EHsc /MT ^
    /D "WIN32" /D "NDEBUG" /D "NOMINMAX" /D "_CRT_SECURE_NO_WARNINGS" ^
    /utf-8 ^
    /I "%SRCDIR%" /I "%INCDIR%" /I "%HOOKDIR%\include" ^
    "%ROOTDIR%tests\test_dynres_offline.cpp" ^
    "%SRCDIR%\dynres_config.cpp" ^
    "%SRCDIR%\dynres_hook.cpp" ^
    "%SRCDIR%\dynres_overlay.cpp" ^
    "%HOOKDIR%\src\memory.cpp" ^
    "%HOOKDIR%\src\detour.cpp" ^
    /Fe:"%OUTDIR%\test_dynres_offline.exe" ^
    /Fo:"%OUTDIR%\\" ^
    /link kernel32.lib user32.lib

if %ERRORLEVEL% NEQ 0 (
    echo ERROR: Test build failed!
    exit /b 1
)

echo.
"%OUTDIR%\test_dynres_offline.exe"
if %ERRORLEVEL% NEQ 0 (
    echo ERROR: Offline tests failed!
    exit /b 1
)

echo.
echo === ALL DYNRES OFFLINE TESTS PASSED ===
exit /b 0
