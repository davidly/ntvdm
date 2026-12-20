#!/bin/bash
# run a benchmark in the QuickBASIC interpreter, e.g. ./mi.sh sieve
# m.sh / m.bat compile it instead.

str=$(tr '[a-z]' '[A-Z]' <<< "$1")

ntvdm -u -r:. -c -p QBX.EXE /RUN $str.BAS
