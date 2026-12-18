#!/bin/bash
# Builds the test86 harness. macOS doesn't support static linking, so it builds with clang++ there.
cd "$(dirname "$0")"

if [ "$(uname)" = "Darwin" ]; then
    clang++ -std=c++17 -ggdb -O3 -fsigned-char -D NDEBUG -D I8086_TEST_HARNESS -Wno-unused-result -Wno-format-security -I .. test86.cxx ../i8086.cxx -o test86
else
    g++ -ggdb -Ofast -fsigned-char -D NDEBUG -D I8086_TEST_HARNESS -I .. test86.cxx ../i8086.cxx -o test86 -static
fi
