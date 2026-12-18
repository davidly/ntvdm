#!/bin/bash
# Builds test86 at every optimization level with GNU C++ (binN/) and clang (clangbinN/).
# On macOS, which has no static linking, both sets are built with clang++.
cd "$(dirname "$0")"

common="-D NDEBUG -D I8086_TEST_HARNESS -fsigned-char -Wno-unused-result -I .. -I . test86.cxx ../i8086.cxx"

if [ "$(uname)" = "Darwin" ]; then
    gnu=clang++
    clang=clang++
    clanglibs=""
    static=""
else
    gnu=g++
    clang=clang-18
    clanglibs="-lm -lstdc++"
    static="-static"
fi

for optflag in 0 1 2 3 fast;
do
    mkdir -p bin"$optflag" clangbin"$optflag"

    opt="-O$optflag"
    # Apple clang deprecates -Ofast.
    [ "$optflag" = "fast" ] && [ "$(uname)" = "Darwin" ] && opt="-O3 -ffast-math"

    _gnubuild="$gnu -ggdb $common -o bin$optflag/test86 $opt $static"
    _clangbuild="$clang -x c++ $common -o clangbin$optflag/test86 $opt $static -Wno-format -Wno-format-security -std=c++14 $clanglibs"

    if [ "$optflag" != "fast" ]; then
        $_clangbuild &
        $_gnubuild &
    else
        $_clangbuild
        $_gnubuild
    fi
done
wait
