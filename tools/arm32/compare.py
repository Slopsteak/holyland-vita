#!/usr/bin/env python3
"""The 32-bit ARM build against a 64-bit one: the same play, log for log (docs/port/VITA.md).

    KF4_DISC=<image> tools/arm32/compare.py --exe out/mac-nogs/kf4 [--maps 0,9,63] [--frames N] [--jobs N] [--only NAME]

Runs every pad script in tests/ and every case of tools/motion_compare.py (or those --only names, comma-separated), and
tests/newgame.pad taken to each map of --maps, headless with nothing drawn and a fixed clock, with the 64-bit program --exe here and with
out/arm32-linux/kf4 in the container (tools/arm32/run.sh), and compares the logs: each vblank's events, the map, the
player's place, heading and HP; and --stats' line for VU1: its cycles and a hash of every geometry packet it made for the
GS. Nothing is drawn, so the picture itself is not compared. A run that was to go to a map and did not is a failure. The
logs stay in out/arm32-compare/.
"""
import argparse
import concurrent.futures
import glob
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import motion_compare  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT = os.path.join(ROOT, "out", "arm32-compare")


ARM_EXE = "out/arm32-linux/kf4"


def last_vblank(pad):
    """The last vblank the script names: each line starts with one"""
    last = 0
    with open(pad) as f:
        for line in f:
            word = line.split("#")[0].split()
            if word and word[0].replace("-", "").isdigit():
                last = max([last] + [int(n) for n in word[0].split("-") if n])
    return last


def run(command, log, env):
    with open(log + ".out", "w") as out:
        return subprocess.run(command, stdout=out, stderr=subprocess.STDOUT, env=env, cwd=ROOT).returncode


def geometry_of(path):
    with open(path, errors="replace") as f:
        return [line.strip() for line in f if "PATH1 hash" in line]


def compare(name, options, fx, exe, disc):
    codes = []
    for side in ("host", "arm32"):
        log = os.path.join(OUT, "%s.%s.log" % (name, side))
        if os.path.exists(log):
            os.remove(log)
        data = tempfile.mkdtemp(prefix="data_", dir=OUT)
        env = dict(os.environ, KF4_DATA_DIR=data, KF4_DISC=disc)
        if fx:
            env["KF4_FX"] = fx
        args = ["--fast", "--headless", "--clock", "2026-01-01T12:00:00", "--saves", "none", "--no-audio", "--stats", "--test-dma-wait",
                          "--log", log] + options
        if side == "host":
            command = [exe, "--disc", disc] + args
        else:
            command = [os.path.join(ROOT, "tools/arm32/run.sh"), "qemu-arm", "-cpu", "cortex-a9",
                       ARM_EXE, "--disc", "/disc.iso"] + args
        codes.append(run(command, log, env))
        if side == "host":
            host_command, host_env = command, env
    texts = []
    for side in ("host", "arm32"):
        path = os.path.join(OUT, "%s.%s.log" % (name, side))
        texts.append(open(path, errors="replace").read().splitlines() if os.path.exists(path) else [])
    if codes != [0, 0]:
        return name, False, "exit codes %s (see %s.*.log.out)" % (codes, name)
    if not texts[0]:
        return name, False, "an empty log"
    if "--teleport" in options:
        number = int(options[options.index("--teleport") + 1].split(":")[1])
        if not any(" map=0:%02X " % number in line for line in texts[0]):
            return name, False, "never reached map %d" % number
    geometry = [geometry_of(os.path.join(OUT, "%s.%s.log.out" % (name, side))) for side in ("host", "arm32")]
    if len(geometry[0]) != 1 or geometry[0] != geometry[1]:
        # (a place whose geometry is not the same from run to run on the 64-bit build alone judges nothing)
        again = os.path.join(OUT, "%s.again.log" % name)
        for _ in range(5 if texts[0] == texts[1] else 0):
            if run([again if word.endswith(".host.log") else word for word in host_command], again, host_env) == 0 and \
                    geometry_of(again + ".out") != geometry[0]:
                return name, None, "the logs are the same; the 64-bit build's own geometry changes from run to run"
        return name, False, "geometry\n    64-bit: %s\n    arm32:  %s" % tuple(geometry)
    if texts[0] == texts[1]:
        return name, True, "%d lines, geometry %s" % (len(texts[0]), geometry[0][0].split()[-1])
    for i, (a, b) in enumerate(zip(*texts)):
        if a != b:
            return name, False, "line %d\n    64-bit: %s\n    arm32:  %s" % (i + 1, a, b)
    return name, False, "%d lines against %d" % (len(texts[0]), len(texts[1]))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", required=True)
    parser.add_argument("--maps", default="")
    parser.add_argument("--frames", type=int, help="vblanks a run (default: the script's last and 300 more; maps 2400)")
    parser.add_argument("--jobs", type=int, default=8)
    parser.add_argument("--only", default="")
    parser.add_argument("--arm-exe", default="out/arm32-linux/kf4", help="another 32-bit build, e.g. one with KF4_VU_FLOAT_CHECK")
    args = parser.parse_args()
    global ARM_EXE
    ARM_EXE = args.arm_exe
    disc = os.environ.get("KF4_DISC")
    if not disc:
        sys.exit("set KF4_DISC to the disc image")
    os.makedirs(OUT, exist_ok=True)
    only = [n for n in args.only.split(",") if n]
    runs = []
    for pad in sorted(glob.glob(os.path.join(ROOT, "tests/*.pad"))):
        name = os.path.basename(pad)[:-4]
        if not only or name in only:
            frames = args.frames or max(3000, last_vblank(pad) + 300)
            runs.append((name, ["--input", os.path.relpath(pad, ROOT), "--frames", str(frames)], ""))
    for case_name, case in motion_compare.CASES.items():
        name = case_name.replace(" ", "_")
        if not only or name in only:
            pad = os.path.join(OUT, name + ".pad")
            motion_compare.write_pad(pad, case)
            frames = args.frames or max(max(case["frames"]), last_vblank(pad)) + 300
            runs.append((name, ["--input", os.path.relpath(pad, ROOT), "--frames", str(frames)] + case["args"], case["fx"]))
    for number in [m for m in args.maps.split(",") if m]:
        runs.append(("map%s" % number.replace(":", "_"), ["--input", "tests/newgame.pad", "--teleport", "1900:%s" % (number if ":" in number else number + ":0"),
                                        "--invincible", "--frames", str(args.frames or 2400)], ""))
    good = varies = 0
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for job in concurrent.futures.as_completed([pool.submit(compare, n, o, fx, os.path.abspath(args.exe), disc) for n, o, fx in runs]):
            name, same, note = job.result()
            good += same is True
            varies += same is None
            print("%-9s %-16s %s" % ({True: "same", False: "DIFFERENT", None: "varies"}[same], name, note), flush=True)
    print("%d of %d the same, %d not judged (varies)" % (good, len(runs), varies))
    return 0 if good + varies == len(runs) else 1


if __name__ == "__main__":
    sys.exit(main())
