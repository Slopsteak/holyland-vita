#!/usr/bin/env python3
"""Names the functions in a profiling run's output (a build with -DKF4_VITA_PROFILE=ON; docs/port/VITA.md).

tools/vita_profile.py <what vita_run.sh printed> [--elf out/vita-profile/kf4] [--top 50]

Each line: the share of the samples, ms a vblank (the profiler's own cost included), the function."""
import argparse
import bisect
import collections
import os
import re
import subprocess

parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument("output")
parser.add_argument("--elf", default="out/vita-profile/kf4")
parser.add_argument("--top", type=int, default=50)
parser.add_argument("--skip", default="Packet_SendChain", help="functions left out: by default the wait for the DMA thread")
parser.add_argument("--ms", type=float, default=0, help="the run's ms a vblank, to scale by")
args = parser.parse_args()

samples = collections.Counter()
for line in open(args.output, errors="replace"):
    m = re.match(r"\[profile\] 0x([0-9A-F]+) (\d+)$", line.strip())
    if m:
        samples[int(m.group(1), 16)] += int(m.group(2))
stages = {}
for line in open(args.output, errors="replace"):
    m = re.match(r"\[profile\] (spu2\.c:\d+) (\d+)$", line.strip())
    if m:
        stages["from " + m.group(1)] = int(m.group(2))
tool = os.path.expanduser("~/vitasdk/bin/arm-vita-eabi-")
headers = subprocess.run([tool + "readelf", "-lW", args.elf], capture_output=True, text=True, check=True).stdout
base = int(re.search(r"LOAD\s+\S+\s+(0x[0-9a-f]+)", headers).group(1), 16)
symbols = []
for line in subprocess.run([tool + "nm", "-n", args.elf], capture_output=True, text=True, check=True).stdout.splitlines():
    parts = line.split()
    if len(parts) == 3 and parts[1] in "tTwW" and not parts[2].startswith("$"):
        symbols.append((int(parts[0], 16) & ~1, parts[2]))
starts = [s[0] for s in symbols]
names = collections.Counter(stages)
for offset, count in samples.items():
    i = bisect.bisect_right(starts, base + (offset & ~1)) - 1
    names[symbols[i][1] if 0 <= i and offset < 0x1000000 else "?"] += count
for name in args.skip.split(","):
    names.pop(name, None)
total = sum(names.values())
for name, count in names.most_common(args.top):
    print("%5.1f%% %s %s" % (100 * count / total, "%6.2f" % (args.ms * count / total) if args.ms else "", name))
print("%d samples, %d functions" % (total, len(names)))
