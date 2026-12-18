#!/bin/bash
# Release build of ntvdm on Linux or MacOS.
# -fsigned-char because char is unsigned by default on ARM.
cd "$(dirname "$0")"

if [[ $(uname -s) == Darwin ]]; then
  # MacOS's g++ is clang: it can't link statically and has no OpenMP, so threads come from -pthread.
  g++ -pthread -fsigned-char -ggdb -O3 -D NDEBUG -I . ntvdm.cxx i8086.cxx -o ntvdm
else
  # this compiler: g++ (Ubuntu 11.4.0-1ubuntu1~22.04) 11.4.0
  # generates bad code using -O3 and -Ofast. I've yet to get to the bottom of this compiler bug.
  g++ -flto=auto -fsigned-char -ggdb -O2 -D NDEBUG -I . ntvdm.cxx i8086.cxx -o ntvdm -fopenmp -static
fi
