@echo off
call "%~dp0m.bat" --clang %*
exit /b %errorlevel%
