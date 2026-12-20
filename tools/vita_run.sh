#!/bin/sh
# Puts out/vita/kf4.vpk on a Vita that runs vitacompanion, runs it with the options given and prints its log
# (docs/port/VITA.md).
#   VITA_IP=<address> tools/vita_run.sh [--limit SECONDS] --fast --headless --frames 600 ...
# An option NAME=value is an environment variable for the game. With no options at all the app starts as it does by
# hand, but for the player's own args.txt, which a run leaves unread. The disc image has to be on the Vita already, at
# ux0:data/holyland/kf4.iso. KEEP_APP=1 runs the app already there, without sending it again. VITA_BUILD=out/<folder>
# sends another build. A run with options shows the counts on the screen (frames a second, draw calls, the two threads'
# time a frame: KF4_VITA_HUD=1), which VITA_HUD=0 leaves out. After the run the app is started again to wait on a black screen (see the end); "--quit" alone
# closes it.
# "--install" alone installs the whole package over the app there and runs nothing: the Vita takes a new icon, name or
# LiveArea (tools/make_vita_livearea.py) only then, where a run replaces just the program. The saves stay.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
ip=${VITA_IP:?the address vitacompanion shows on the Vita}
ftp=ftp://$ip:1337/ux0:
title=HOLY00001
if [ "${1:-}" = "--quit" ]; then # the app closed (the black screen between runs with it): the Vita goes to standby by itself
    printf '%s\n' "quit $title" | nc -w 5 "$ip" 1338
    exit 0
fi
limit=600
if [ "${1:-}" = "--limit" ]; then
    limit=$2
    shift 2
fi
work=$root/out/vita_run
rm -rf "$work"
mkdir -p "$work"

say() { # a command to the Vita
    printf '%s\n' "$1" | nc -w 5 "$ip" 1338
}
send() { # a file, to a path under ux0:
    curl -q -sS --connect-timeout 10 --ftp-create-dirs -T "$1" "$ftp/$2"
}

install_app() { # the whole package, from an unpacked folder
    (cd "$work/app" && find . -type f) | sed 's|^\./||' | while read -r file; do
        send "$work/app/$file" "data/holyland_app/$file"
    done
    say "promote ux0:data/holyland_app"
    sleep 5
}

say "quit $title" || true
sleep 2
if [ "${1:-}" = "--install" ]; then
    unzip -q "$root/${VITA_BUILD:-out/vita}/kf4.vpk" -d "$work/app"
    say "screen on"
    install_app
    # (the system's own copy of the icon, which the home screen shows. It copies the LiveArea when the app's bubble is
    # next touched, not now, and not for an app launched from here.)
    curl -q -s -o "$work/shown" "ftp://$ip:1337/ur0:/appmeta/$title/icon0.png" || true
    if [ -f "$work/app/sce_sys/icon0.png" ] && ! cmp -s "$work/shown" "$work/app/sce_sys/icon0.png"; then
        echo "the home screen does not have this package's icon" >&2
        exit 1
    fi
    echo "installed"
    exit 0
fi
if [ -n "${KEEP_APP:-}" ]; then
    echo "KEEP_APP: running the app already on the Vita, not this build" >&2
else
    unzip -q "$root/${VITA_BUILD:-out/vita}/kf4.vpk" -d "$work/app"
    if curl -q -s --connect-timeout 10 -l "$ftp/app/$title/" | grep -q eboot.bin; then
        send "$work/app/eboot.bin" "app/$title/eboot.bin"
    else # the first time
        install_app
    fi
    for pad in "$root"/tests/*.pad; do
        send "$pad" "data/holyland/$(basename "$pad")"
    done
fi
: > "$work/run.txt"
for option in "$@"; do
    echo "$option" >> "$work/run.txt"
done
# (the counts on the screen, docs/port/VITA.md: in every run with options unless VITA_HUD=0 or the run says its own)
if [ $# -gt 0 ] && [ "${VITA_HUD:-1}" != 0 ] && ! grep -q '^KF4_VITA_HUD=' "$work/run.txt"; then
    echo "KF4_VITA_HUD=1" >> "$work/run.txt"
fi
echo "[vita] not started" > "$work/log.txt"
send "$work/run.txt" data/holyland/run.txt # (this start's options only: the app removes it; args.txt is the player's)
send "$work/log.txt" data/holyland/log.txt
say "screen on"
say "launch $title"
waited=0
while [ $waited -lt "$limit" ]; do
    sleep 5
    waited=$((waited + 5))
    curl -q -s --connect-timeout 10 -o "$work/log.txt" "$ftp/data/holyland/log.txt" || continue
    if grep -q '^\[vita\] end\|^\[fatal\]' "$work/log.txt"; then
        break
    fi
done
cat "$work/log.txt"
[ $waited -lt "$limit" ] || echo "no end after $limit seconds"
# Until the next run the app waits on a black screen and keeps the Vita awake (port/platform/vita.c): the home screen
# is a still picture, and a Vita in standby locks. VITA_LEAVE=1 leaves the home screen; "tools/vita_run.sh --quit"
# closes the app later.
if [ -z "${VITA_LEAVE:-}" ]; then
    say "quit $title" || true
    sleep 3
    echo "KF4_VITA_WAIT=1" > "$work/wait.txt"
    send "$work/wait.txt" data/holyland/run.txt
    say "launch $title"
    # (the app reads run.txt a few seconds after its launch: a run started before then would have its own run.txt read
    # by this launch or lose it, and wait its whole limit for a log that never comes)
    sleep 8
fi
