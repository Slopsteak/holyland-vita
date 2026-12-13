#!/bin/sh
# Runs out/vita/kf4.vpk in the Vita3K emulator with the options given, and prints the log (docs/port/VITA.md).
#   KF4_DISC=<image.iso> tools/vita_emu.sh [--limit SECONDS] --fast --headless --frames 600 ...
# An option NAME=value is an environment variable for the game. Vita3K does not close itself: it is stopped when the app
# has exited, or after the limit.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
vita3k=${VITA3K:-/Applications/Vita3K.app/Contents/MacOS/Vita3K}
ux0=${VITA3K_UX0:-$HOME/Library/Application Support/Vita3K/Vita3K/fs/ux0}
limit=300
if [ "${1:-}" = "--limit" ]; then
    limit=$2
    shift 2
fi
app=$ux0/app/HOLY00001
data=$ux0/data/holyland
rm -rf "$app"
mkdir -p "$app" "$data"
unzip -q "$root/out/vita/kf4.vpk" -d "$app"
if [ ! -f "$data/kf4.iso" ]; then
    cp -c "$KF4_DISC" "$data/kf4.iso" 2>/dev/null || cp "$KF4_DISC" "$data/kf4.iso" # (-c: a clone, no space taken)
fi
cp "$root"/tests/*.pad "$data/"
: > "$data/log.txt"
: > "$data/run.txt" # (this start's options only: the app removes it; args.txt is the player's)
for option in "$@"; do
    echo "$option" >> "$data/run.txt"
done
"$vita3k" --frontend sdl -r HOLY00001 > "$root/out/vita3k.log" 2>&1 &
pid=$!
trap 'kill $pid 2>/dev/null || true' EXIT INT TERM
waited=0
while kill -0 $pid 2>/dev/null && [ $waited -lt "$limit" ]; do
    if grep -q "app exited with code\|app crashed" "$root/out/vita3k.log"; then
        break
    fi
    sleep 1
    waited=$((waited + 1))
done
cat "$data/log.txt"
grep "app exited with code\|app crashed\|\[critical\]\|\[error\]" "$root/out/vita3k.log" | sort | uniq -c | head -20
[ $waited -lt "$limit" ] || echo "stopped after $limit seconds"
