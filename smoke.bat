@echo off
rem Quick smoke test; see tests/smoke.py. Arguments pass through, e.g. smoke -k x87
setlocal
where python3 >nul 2>nul
if errorlevel 1 (
    python "%~dp0tests\smoke.py" %*
) else (
    python3 "%~dp0tests\smoke.py" %*
)
exit /b %errorlevel%
