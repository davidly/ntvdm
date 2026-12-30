@echo off
setlocal
pushd "%~dp0" || exit /b 1
set "clang="
if /i "%~1"=="--clang" (
    shift
    call ..\clangenv.bat
    if errorlevel 1 goto failed
) else (
    if not defined VCToolsInstallDir call .\msvcenv.bat
    if errorlevel 1 goto failed
)
if not defined clang set "arch=%VSCMD_ARG_TGT_ARCH%"
if not defined SDL2_DIR set "SDL2_DIR=%LOCALAPPDATA%\ntvdm\SDL2-2.32.10"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File deps.ps1
if errorlevel 1 goto failed
set "out=%CD%"
set "mode=-DNDEBUG"
if /i "%~1"=="--smoke" (
    set "mode=-DPC_SMOKE -DNDEBUG"
    set "out=%~2"
)
set "sdllib=%SDL2_DIR%\lib\%arch%"
if not exist "%sdllib%\SDL2.lib" (
    echo Cannot find "%sdllib%\SDL2.lib". Check SDL2_DIR and the target architecture. 1>&2
    goto failed
)
if defined clang (
    echo Building pc.exe with "%clang%"
    "%clang%" -std=c++17 -O3 -D_CRT_SECURE_NO_WARNINGS -D_CRT_NONSTDC_NO_WARNINGS -DNTVDM_PC %mode% -I.. -I"%SDL2_DIR%\include" ^
        pc.cxx ..\ntvdm.cxx ..\i8086.cxx -o "%out%\pc.exe" "%sdllib%\SDL2.lib" -luser32
) else (
    cl /nologo /utf-8 /std:c++17 /O2 /EHsc /D_CRT_SECURE_NO_WARNINGS /DNTVDM_PC %mode% /I.. /I"%SDL2_DIR%\include" ^
        pc.cxx ..\ntvdm.cxx ..\i8086.cxx ^
        /Fe:"%out%\pc.exe" /link /LIBPATH:"%sdllib%" SDL2.lib user32.lib
)
if errorlevel 1 goto failed
copy /y "%sdllib%\SDL2.dll" "%out%\" >nul
if errorlevel 1 goto failed
popd
exit /b 0
:failed
popd
exit /b 1
