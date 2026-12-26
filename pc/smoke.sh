#!/usr/bin/env bash
# Run under X11 or WSLg with xdotool installed.
set -eu
if ! command -v xdotool >/dev/null && [[ -x "$HOME/.local/share/ntv-crt/usr/bin/xdotool" ]]; then
    export PATH="$HOME/.local/share/ntv-crt/usr/bin:$PATH"
fi
app="$(cd "$(dirname "$0")" && pwd)/pc"
tmp=$(mktemp -d)
pid=
cleanup() {
    if [[ -n $pid ]]; then kill "$pid" 2>/dev/null || true; fi
    rm -f "$tmp/TEST.COM"
    rmdir "$tmp"
}
trap cleanup EXIT
cd "$tmp"

# Check the DOS tail, then read a BIOS key and exit with its uppercase ASCII code.
printf '%b' '\xbe\x81\x00\xac\x3c\x20\x74\xfb\x24\xdf\x3c\x41\x75\x0a' \
    '\x31\xc0\xcd\x16\x24\xdf\xb4\x4c\xcd\x21\xb8\x01\x4c\xcd\x21' >TEST.COM
SDL_VIDEODRIVER=x11 "$app" -u -r:. -C:50 TEST.COM ABC &
pid=$!
win=$(timeout 8 xdotool search --sync --onlyvisible --all --pid "$pid" --name '^IBM PC$' | head -1)
[[ -n $win ]]
geometry() { xdotool getwindowgeometry --shell "$win" | grep -E '^(WIDTH|HEIGHT)='; }
sleep .4
before=$(geometry)
xdotool key --window "$win" F11
sleep .5
[[ $(geometry) != "$before" ]]
xdotool key --window "$win" F11
sleep .5
[[ $(geometry) == "$before" ]]
xdotool key --window "$win" k
for i in {1..50}; do
    if ! kill -0 "$pid" 2>/dev/null; then break; fi
    sleep .1
done
if kill -0 "$pid" 2>/dev/null; then echo "Guest did not exit" >&2; exit 1; fi
status=0
wait "$pid" || status=$?
pid=
[[ $status == 75 ]]
echo "PC SDL smoke test passed."
