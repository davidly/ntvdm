@echo off
setlocal
pushd "%~dp0" || exit /b 1

call clangenv.bat
if errorlevel 1 (
    popd
    exit /b 1
)

set "flags=-O2 -g -DDEBUG"
if /i "%~1"=="--release" set "flags=-O3 -DNDEBUG"
echo Building ntvdm.exe with "%clang%" %flags%
"%clang%" -std=c++17 -I. -D_CRT_SECURE_NO_WARNINGS -D_CRT_NONSTDC_NO_WARNINGS %flags% ntvdm.cxx i8086.cxx -o ntvdm.exe -luser32
set "result=%errorlevel%"
popd
exit /b %result%
