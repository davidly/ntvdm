#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -f "$tmp/TEST.COM" "$tmp/pc"; rmdir "$tmp"' EXIT
bash m.sh --smoke "$tmp"
# DOS tail, F10, Shift+K and the raw key press/release sequence.
while read -r line; do
    for byte in $line; do printf '%b' "\\x$byte"; done
done <smoke.hex >"$tmp/TEST.COM"
(
cd "$tmp"
rc=0
./pc -u -r:. -C:50 TEST.COM ABC || rc=$?
if [[ $rc != 75 ]]; then
    echo "PC smoke test expected guest exit 75, got $rc" >&2
    exit 1
fi
)
echo "PC SDL smoke test passed."
