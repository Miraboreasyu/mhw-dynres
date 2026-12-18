@echo off
:: ============================================================================
:: Build MHW:I 15.23 GPU-Driven Dynamic Resolution (mhw_dynres.dll)
:: Usage: build.bat [--deploy]
:: Output: build\mhw_dynres.dll (+ optional copy to nativePC\plugins\)
:: ============================================================================

setlocal EnableDelayedExpansion

set "DO_DEPLOY=0"
if /i "%~1"=="--deploy" set "DO_DEPLOY=1"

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
if "!VSDIR!"=="" if not exist "!VSDIR!\VC\Auxiliary\Build\vcvars64.bat" (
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

echo ===== Building mhw_dynres (15.23 DX11+DX12) =====
echo Source: %SRCDIR%
echo Output: %OUTDIR%
echo.

cl.exe /nologo /std:c++17 /O2 /GL /GR- ^
    /W4 /WX /EHsc /MT ^
    /D "WIN32" /D "NDEBUG" /D "_WINDOWS" /D "_USRDLL" /D "NOMINMAX" ^
    /utf-8 ^
    /I "%SRCDIR%" /I "%INCDIR%" /I "%HOOKDIR%\include" ^
    "%SRCDIR%\dllmain.cpp" ^
    "%SRCDIR%\dynres_hook.cpp" ^
    "%SRCDIR%\dynres_config.cpp" ^
    "%SRCDIR%\dynres_overlay.cpp" ^
    "%HOOKDIR%\src\memory.cpp" ^
    "%HOOKDIR%\src\detour.cpp" ^
    /Fe:"%OUTDIR%\mhw_dynres.dll" ^
    /Fo:"%OUTDIR%\\" ^
    /LD ^
    /link kernel32.lib user32.lib /OPT:REF /OPT:ICF ^
    /OUT:"%OUTDIR%\mhw_dynres.dll"

if %ERRORLEVEL% NEQ 0 (
    echo.
    echo ===== BUILD FAILED =====
    exit /b 1
)

echo.
echo ===== BUILD SUCCESS =====
echo Output: %OUTDIR%\mhw_dynres.dll

if "%DO_DEPLOY%"=="1" (
    tasklist /FI "IMAGENAME eq MonsterHunterWorld.exe" 2>NUL | find /I /N "MonsterHunterWorld.exe" >NUL
    if !ERRORLEVEL! EQU 0 (
        echo ERROR: MonsterHunterWorld.exe is currently running! Close the game before deploying.
        exit /b 1
    )
    if "!MHW_GAME_DIR!"=="" set "MHW_GAME_DIR=!ProgramFiles(x86)!\Steam\steamapps\common\Monster Hunter World"
    set "PLUGDIR=!MHW_GAME_DIR!\nativePC\plugins"
    if not exist "!PLUGDIR!" mkdir "!PLUGDIR!"
    copy /Y "%OUTDIR%\mhw_dynres.dll" "!PLUGDIR!\mhw_dynres.dll" >nul
    if !ERRORLEVEL! NEQ 0 (
        echo ERROR: Failed to copy mhw_dynres.dll to !PLUGDIR!
        exit /b 1
    )
    copy /Y "%ROOTDIR%mhw_dynres.ini" "!PLUGDIR!\mhw_dynres.ini" >nul
    if !ERRORLEVEL! NEQ 0 (
        echo ERROR: Failed to copy mhw_dynres.ini to !PLUGDIR!
        exit /b 1
    )
    echo Deployed: !PLUGDIR!\mhw_dynres.dll
    echo Deployed: !PLUGDIR!\mhw_dynres.ini
)

exit /b 0
