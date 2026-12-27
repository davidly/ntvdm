#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")"
if [[ ! -x ../ntvdm || ! -f font.inc ]]; then
    echo "Run ./m.sh before the PC smoke test." >&2
    exit 1
fi
if ! pkg-config --exists sdl2 vterm && [[ -r "$HOME/.local/share/ntv-crt/env.sh" ]]; then
    source "$HOME/.local/share/ntv-crt/env.sh"
fi
pkg-config --print-errors --exists sdl2 vterm
tmp=$(mktemp -d)
trap 'rm -f "$tmp/TEST.COM" "$tmp/ntvdm" "$tmp/pc"; rmdir "$tmp"' EXIT
ln -s "$PWD/../ntvdm" "$tmp/ntvdm"
libs=""
if [[ $(uname) == Linux ]]; then libs=-lutil; fi
${CXX:-c++} -O3 -std=c++17 -Wall -Wextra ${CXXFLAGS:-} $(pkg-config --cflags sdl2 vterm) \
    -DPC_SMOKE sdl.cxx -o "$tmp/pc" ${LDFLAGS:-} $(pkg-config --libs sdl2 vterm) $libs

(
cd "$tmp"
# Check the DOS tail, then read a BIOS key and exit with its uppercase ASCII code.
printf '%b' '\xbe\x81\x00\xac\x3c\x20\x74\xfb\x24\xdf\x3c\x41\x75\x0a' \
    '\x31\xc0\xcd\x16\x24\xdf\xb4\x4c\xcd\x21\xb8\x01\x4c\xcd\x21' >TEST.COM
rc=0
./pc -u -r:. -C:50 TEST.COM ABC || rc=$?
if [[ $rc != 75 ]]; then
    echo "PC smoke test expected guest exit 75, got $rc" >&2
    exit 1
fi
)
echo "PC SDL smoke test passed."
