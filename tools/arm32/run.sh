#!/bin/bash
# Runs a command in the 32-bit ARM build's container, at this checkout (docs/port/VITA.md). The disc image of KF4_DISC is
# /disc.iso in it, read-only.
#   tools/arm32/run.sh cmake --preset arm32-linux
#   tools/arm32/run.sh cmake --build out/arm32-linux
#   tools/arm32/run.sh qemu-arm -cpu cortex-a9 out/arm32-linux/kf4 --disc /disc.iso --headless ...
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
docker image inspect holyland-arm32 >/dev/null 2>&1 || docker build -t holyland-arm32 "$root/tools/arm32"
args=(--rm -v "$root:$root" -w "$root" -u "$(id -u):$(id -g)" -e HOME=/tmp -e QEMU_LD_PREFIX=/usr/arm-linux-gnueabihf
      -e GIT_OPTIONAL_LOCKS=0 -e GIT_CONFIG_COUNT=1 -e GIT_CONFIG_KEY_0=safe.directory "-e" "GIT_CONFIG_VALUE_0=*")
# (a worktree's git folder is the main checkout's)
git_dir="$(cd "$root" && cd "$(git rev-parse --git-common-dir)" && pwd)"
[ "$git_dir" = "$root/.git" ] || args+=(-v "$git_dir:$git_dir:ro")
[ -z "${KF4_DISC:-}" ] || args+=(-v "$KF4_DISC:/disc.iso:ro")
for name in $(env | sed -n 's/^\(KF4_[A-Z0-9_]*\)=.*/\1/p'); do
    [ "$name" = KF4_DISC ] || args+=(-e "$name")
done
exec docker run "${args[@]}" holyland-arm32 "$@"
