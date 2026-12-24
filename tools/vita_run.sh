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
# A run with no end by its limit is taken for a freeze: the Vita is restarted (vitacompanion's reboot; back in about 20 s),
# its start screen peeled off, which "--peel" does alone or before a run), which VITA_REBOOT=0 leaves out. One that no longer answers at all (a crash of its graphics driver takes the network
# with it) ends the run with exit code 3: it has to be restarted by hand.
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
peel_first=
if [ "${1:-}" = "--peel" ]; then # (alone, or before the rest: the start screen away first)
    peel_first=1
    shift
fi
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

answers() { # whether the Vita is there
    curl -q -s -m 8 --connect-timeout 5 -l "$ftp/data/" > "$work/there.txt" 2> /dev/null
}
restart() { # after a freeze: vitacompanion is the shell's, and answers while an app does not
    echo "restarting the Vita"
    say "reboot" || true
    sleep 10
    tries=0
    until answers; do
        tries=$((tries + 1))
        if [ $tries -ge 30 ]; then
            echo "the Vita did not come back"
            exit 3
        fi
        sleep 3
    done
    sleep 5
    peel
}
peel() { # the system's start screen peeled off by its corner, as by a finger: a Vita that was restarted, or was in
    # standby, shows it behind the app for as long as nobody does, and the system draws it at every vblank, a quarter of
    # the graphics chip (KF4_VITA_CHIP_CHECK, docs/port/VITA.md). One with a passcode asks for it then, and stays locked.
    say "screen on"
    sleep 1
    say "press front-touch 0 1800 160; wait 150ms; press front-touch 0 1510 310; wait 80ms; press front-touch 0 1220 460; wait 80ms; press front-touch 0 930 610; wait 80ms; press front-touch 0 640 760; wait 80ms; press front-touch 0 350 910; wait 80ms; release front-touch 0" > /dev/null
    sleep 3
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
if [ -n "$peel_first" ]; then
    peel
    [ $# -gt 0 ] || exit 0
fi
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
silent=0
while [ $waited -lt "$limit" ]; do
    sleep 5
    waited=$((waited + 5))
    if ! curl -q -s -m 60 --connect-timeout 10 -o "$work/log.txt" "$ftp/data/holyland/log.txt"; then
        silent=$((silent + 1))
        if [ $silent -ge 8 ] && ! answers; then # (some two minutes)
            [ ! -f "$work/log.txt" ] || cat "$work/log.txt"
            echo "the Vita no longer answers: restart it by hand"
            exit 3
        fi
        continue
    fi
    silent=0
    if grep -q '^\[vita\] end\|^\[fatal\]' "$work/log.txt"; then
        break
    fi
done
cat "$work/log.txt"
if [ $waited -ge "$limit" ]; then
    echo "no end after $limit seconds"
    [ "${VITA_REBOOT:-1}" = 0 ] || restart
fi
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
