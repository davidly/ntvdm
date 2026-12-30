@echo off
call "%~dp0mclang.bat" --release
exit /b %errorlevel%
