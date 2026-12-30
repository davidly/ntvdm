@echo off
setlocal
pushd "%~dp0"
if not defined VCToolsInstallDir call .\msvcenv.bat
if errorlevel 1 goto failed
if not defined SDL2_DIR set "SDL2_DIR=%LOCALAPPDATA%\ntvdm\SDL2-2.32.10"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File deps.ps1
if errorlevel 1 goto failed
set "out=%CD%"
set "mode=/DNDEBUG"
if /i "%~1"=="--smoke" (
    set "mode=/DPC_SMOKE /DNDEBUG"
    set "out=%~2"
)
set "sdllib=%SDL2_DIR%\lib\%VSCMD_ARG_TGT_ARCH%"
if not exist "%sdllib%\SDL2.lib" goto failed
cl /nologo /utf-8 /std:c++17 /O2 /EHsc /D_CRT_SECURE_NO_WARNINGS /DNTVDM_PC %mode% /I.. /I"%SDL2_DIR%\include" ^
    pc.cxx ..\ntvdm.cxx ..\i8086.cxx ^
    /Fe:"%out%\pc.exe" /link /LIBPATH:"%sdllib%" SDL2.lib user32.lib
if errorlevel 1 goto failed
copy /y "%sdllib%\SDL2.dll" "%out%\" >nul
if errorlevel 1 goto failed
popd
exit /b 0
:failed
popd
exit /b 1
