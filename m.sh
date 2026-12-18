#!/bin/bash
# Debug build of ntvdm on Linux or MacOS.
# -fsigned-char because char is unsigned by default on ARM.
cd "$(dirname "$0")"

if [[ $(uname -s) == Darwin ]]; then
  # MacOS's g++ is clang: it can't link statically and has no OpenMP, so threads come from -pthread.
  g++ -pthread -fsigned-char -ggdb -O3 -D DEBUG -I . ntvdm.cxx i8086.cxx -o ntvdm
else
  g++ -fsigned-char -ggdb -Og -D DEBUG -I . ntvdm.cxx i8086.cxx -o ntvdm -fopenmp -static
fi
