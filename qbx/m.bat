@echo off
rem build and run a benchmark, e.g. m sieve
rem mi.bat / mi.sh run the benchmark in the QuickBASIC interpreter instead.

del %1.exe 2>nul
del %1.lst 2>nul
del %1.map 2>nul
del %1.obj 2>nul

ntvdm -r:. -c bc %1.bas %1.obj %1.lst /O
ntvdm -r:. -c link %1,,%1,,,;

del %1.lst 2>nul
del %1.map 2>nul
del %1.obj 2>nul

ntvdm -r:. -c -p %1.exe
