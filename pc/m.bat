@echo off
setlocal
pushd "%~dp0"
if not defined VCToolsInstallDir call .\msvcenv.bat
if errorlevel 1 goto failed
if not exist ..\ntvdm.exe (
    pushd ..
    call .\mr.bat
    popd
    if not exist ..\ntvdm.exe goto failed
)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File font.ps1
if errorlevel 1 goto failed
rc /nologo pc.rc
if errorlevel 1 goto failed
cl /nologo /utf-8 /std:c++17 /O2 /W4 /EHsc /DUNICODE /D_UNICODE pc.cxx pc.res user32.lib gdi32.lib
if errorlevel 1 goto failed
popd
exit /b 0
:failed
popd
exit /b 1
