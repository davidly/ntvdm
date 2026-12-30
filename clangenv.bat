@echo off
rem Called under setlocal by the ntvdm and PC builds. Sets clang and arch.
rem Prefer a compiler selected by the caller, then a standard LLVM installation.
set "clang="
for %%C in (clang++.exe) do set "clang=%%~$PATH:C"
for %%D in ("%ProgramW6432%" "%ProgramFiles%" "%LOCALAPPDATA%\Programs" "%ProgramFiles(x86)%") do (
    if not defined clang if exist "%%~D\LLVM\bin\clang++.exe" set "clang=%%~D\LLVM\bin\clang++.exe"
)

rem Look in the active Visual Studio installation, then all installations with LLVM.
set "arch=x64"
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set "arch=ARM64"
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set "arch=ARM64"
set "llvm=VC\Tools\Llvm\%arch%\bin\clang++.exe"
set "vcvars="
if defined VSINSTALLDIR call :checkVS "%VSINSTALLDIR%"
set "vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not defined vcvars if exist "%vswhere%" (
    for /f "delims=" %%C in ('"%vswhere%" -products * -prerelease -sort -property installationPath') do call :checkVS "%%C"
)
if not defined clang (
    echo clang++.exe not found. Install LLVM or the Visual Studio C++ Clang tools. 1>&2
    exit /b 1
)

rem Without a developer prompt, an older bundled Clang may otherwise pick
rem the newest Visual Studio's incompatible C++ headers and linker.
if not defined VCToolsInstallDir if defined vcvars (
    call "%vcvars%" %arch% >nul
    if errorlevel 1 exit /b 1
)

exit /b 0

:checkVS
if not exist "%~1\%llvm%" exit /b 0
if not defined clang set "clang=%~1\%llvm%"
if /i "%clang%"=="%~1\%llvm%" set "vcvars=%~1\VC\Auxiliary\Build\vcvarsall.bat"
exit /b 0
