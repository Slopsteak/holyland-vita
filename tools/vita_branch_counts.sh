#!/bin/bash
# How often each branch of the program is taken in play on a Vita, for the compiler (docs/port/VITA.md, "Compiled by what
# runs"). Builds out/vita-counts, plays the sessions (tools/vita_session.py) and the menus with it, and packs what it
# counted as cmake/vita_branch_counts.tar.xz, which the `vita` preset compiles by. To be done again after larger changes:
# a function that changed since is compiled without its counts.
#
#   VITA_IP=<address> tools/vita_branch_counts.sh SESSION...
#
# It leaves the counting build installed on the Vita: the next vita_run.sh without KEEP_APP=1 puts back out/vita's.
set -euo pipefail
cd "$(dirname "$0")/.."
: "${VITA_IP:?the address of a Vita running vitacompanion}"
[ $# -gt 0 ] || { sed -n '2,11s/^# \{0,1\}//p' "$0"; exit 2; }
export VITASDK="${VITASDK:-$HOME/vitasdk}" VITA_BUILD=out/vita-counts VITA_HUD=0
export PATH="$VITASDK/bin:$PATH"
data=ux0:data/holyland ftp="ftp://$VITA_IP:1337"
work="$(mktemp -d)"
trap 'rm -rf "${work:?}"' EXIT

cmake --preset vita -B out/vita-counts -DKF4_BRANCH_COUNTS=ON > /dev/null
cmake --build out/vita-counts -j "${JOBS:-4}" --target kf4.vpk > "$work/build.txt" 2>&1 || { tail -40 "$work/build.txt"; exit 1; }
find out/vita-counts -name '*.gcda' -delete

take() { # (the run's counts, added to those beside the objects; none: the run did not get to its end)
    curl -q -sS --fail "$ftp/$data/branch_counts.bin" -o "$work/$1.bin"
    curl -q -sS -Q "DELE $data/branch_counts.bin" -l "$ftp/" > /dev/null
    arm-vita-eabi-gcov-tool merge-stream "$work/$1.bin"
    echo "$1: $(wc -c < "$work/$1.bin") bytes"
}
keep=
for session in "$@"; do
    # (the pictures between always drawn: the counting makes the game slower, and they would rest)
    python3 tools/vita_session.py run "$session" --name counts $keep --extra="KF4_VITA_BETWEEN_ALWAYS=1" > "$work/run.txt" 2>&1 ||
        tail -2 "$work/run.txt" # (a session with no times to hold it against has no report: the counts are what is wanted)
    keep=--keep-app
    take "$session"
done
# the menu opened, a page of it, closed, and once more
printf '500 CIRCLE 4\n620 CROSS 4\n740 CIRCLE 4\n800 CIRCLE 4\n900 CIRCLE 4\n1020 CIRCLE 4\n' > "$work/counts.pad"
curl -q -sS -T "$work/counts.pad" "$ftp/$data/counts.pad"
KEEP_APP=1 tools/vita_run.sh --limit 200 --no-audio --saves none --frame-rate 60 --invincible --teleport 200:99:0 \
    --input "$data/counts.pad" --frames 1100 KF4_AUDIO_DEVICE_CLOCK=1 > "$work/run.txt" 2>&1
curl -q -sS -Q "DELE $data/counts.pad" -l "$ftp/" > /dev/null
take menus

root="$PWD"
# (packed with no owner and no times: whose computer it was is nobody's business)
(cd out/vita-counts && find . -name '*.gcda' | sort > "$work/files.txt" &&
    python3 - "$root/cmake/vita_branch_counts.tar.xz" "$work/files.txt" <<'PACK'
import sys, tarfile

def bare(entry):
    entry.uid = entry.gid = entry.mtime = 0
    entry.uname = entry.gname = ''
    return entry

with tarfile.open(sys.argv[1], 'w:xz', format=tarfile.GNU_FORMAT, preset=9) as out:
    for name in open(sys.argv[2]).read().splitlines():
        out.add(name, filter=bare)
PACK
)
arm-vita-eabi-gcc -dumpfullversion > cmake/vita_branch_counts.gcc
echo "$(wc -l < "$work/files.txt") files' counts in cmake/vita_branch_counts.tar.xz, $(wc -c < cmake/vita_branch_counts.tar.xz) bytes"
