#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")"
# Prefer system packages, then try the optional per-user CRT toolchain.
if ! pkg-config --exists sdl2 2>/dev/null; then
    if [[ -r "$HOME/.local/share/ntv-crt/env.sh" ]]; then
        source "$HOME/.local/share/ntv-crt/env.sh"
    fi
    if ! command -v pkg-config >/dev/null || ! pkg-config --print-errors --exists sdl2; then
        echo "Build requires pkg-config, SDL2. See README.md for installation instructions." >&2
        exit 1
    fi
fi

rom=CGA.F08
hash=e1935cd2bfdf0188775e0bcfd9fdc263dcfb17c81fd465ce1c671269f3d6a2a3
if [[ ! -f "$rom" ]]; then
    curl -fsSL https://raw.githubusercontent.com/viler-int10h/vga-text-mode-fonts/master/FONTS/PC-IBM/"$rom" -o "$rom.tmp"
    echo "$hash  $rom.tmp" | shasum -a 256 -c -
    mv "$rom.tmp" "$rom"
fi
echo "$hash  $rom" | shasum -a 256 -c -
{
    echo 'static constexpr unsigned char font[] = {'
    od -An -v -tu1 "$rom" | awk '{for(i=1;i<=NF;i++) printf "%d,", $i; print ""}'
    echo '};'
} >font.inc

out=pc
flags=(-DNTVDM_PC)
if [[ ${1:-} == --smoke ]]; then
    out=$2/pc
    flags+=(-DPC_SMOKE)
fi
${CXX:-c++} -O2 -std=c++17 -DNDEBUG -fsigned-char -pthread -I.. "${flags[@]}" \
    ${CXXFLAGS:-} $(pkg-config --cflags sdl2) pc.cxx ../ntvdm.cxx ../i8086.cxx \
    -o "$out" ${LDFLAGS:-} $(pkg-config --libs sdl2)
