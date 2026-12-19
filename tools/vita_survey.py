#!/usr/bin/env python3
"""How fast the game runs on a Vita, map by map, place by place and heading by heading.

    VITA_IP=<address> tools/vita_survey.py --out DIR --disc ISO [--maps 0,9,95] [--places 3]

At each place (tools/map_tour.py's: the map's start, where its items lie, the middles of its biggest floors) the player
is put down by a made-up quick save and turns right round, at the game's real speed with 60 frames a second and 16:9. The
game records every frame (docs/port/VITA.md, "The times"). DIR gets each run's recording and log, and
survey.csv: a line for each place and eighth of the turn. --compare OTHER/survey.csv prints the two side by side;
--report only reads the recordings already in DIR. The base save comes from a run of this computer's build (--exe).
"""
import argparse
import collections
import csv
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import map_tour as mt  # noqa: E402
from vita_tour import ROOT, VITA_FOLDER, fetch, ftp, send  # noqa: E402

FIRST = 130    # the first view's load, on the title screen
SETTLE = 80    # a load and its fade: these vblanks of a view are not counted
HEADINGS = 8
COLUMNS = ["map", "place", "heading", "vblanks", "speed", "pictures", "p95_ms", "game_ms", "render_ms", "wait_ms", "chip_ms",
           "draws", "triangles", "new_texture_kb", "size", "rest", "x", "z"]


def perf_files(ip):
    out = subprocess.run(["curl", "-q", "-s", "--connect-timeout", "10", "-l", ftp(ip, "data/holyland/perf/")],
                         stdout=subprocess.PIPE, text=True).stdout
    return {n.strip() for n in out.splitlines() if n.strip().endswith(".csv")}


def run(args, ip, views, folder):
    """One run on the Vita through the views; the recording in folder/perf.csv, the log in folder/log.txt."""
    os.makedirs(folder, exist_ok=True)
    for v in views:
        send(ip, v["save"], "%s/%s" % (VITA_FOLDER, os.path.basename(v["save"])))
    last = views[-1]["at"] + args.stride
    pad = os.path.join(folder, "survey.pad")
    with open(pad, "w") as f:
        f.write("100 CROSS 4\n%d RIGHT %d     # turning all along\n" % (FIRST + 60, last))
    send(ip, pad, VITA_FOLDER + "/survey.pad")
    loads = ",".join(("%d:" % v["at"] if i else "") + "ux0:%s/%s" % (VITA_FOLDER, os.path.basename(v["save"]))
                     for i, v in enumerate(views))
    before = perf_files(ip)
    cmd = [os.path.join(ROOT, "tools", "vita_run.sh"), "--limit", str(60 + last // 20), "--no-audio", "--frames", str(last),
           "--clock", mt.CLOCK, "--saves", "none", "--invincible", "--input", "ux0:%s/survey.pad" % VITA_FOLDER,
           "--quick-load", loads, "--frame-rate", str(args.frame_rate), "--widescreen=16:9", "--fov", "64",
           "KF4_AUDIO_DEVICE_CLOCK=1", "KF4_EXTRAS=record", "KF4_VITA_GS_PACE=300"] + (args.extra.split() if args.extra else [])
    env = dict(os.environ, VITA_IP=ip, VITA_HUD="0")
    result = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", env=env)
    with open(os.path.join(folder, "log.txt"), "w") as f:
        f.write(result.stdout)
    for line in result.stdout.splitlines():
        if re.search(r"FATAL|\[fatal\]|crash|no memory|no end after|dumped", line):
            print("vita_survey: %s: %s" % (os.path.basename(folder), line[:200]), flush=True)
    new = sorted(perf_files(ip) - before)
    if not new:
        print("vita_survey: no recording from %s" % folder)
        return
    fetch(ip, "data/holyland/perf/" + new[-1], os.path.join(folder, "perf.csv"))


def read(path):
    with open(path) as f:
        for r in csv.DictReader(line for line in f if not line.startswith("#")):
            if None not in r.values():
                yield {k: float(v) for k, v in r.items()}


def rows_of(views, path, stride):
    """The recording's lines put to the views and eighths of the turn: a row for each, the times for each vblank."""
    cells = collections.OrderedDict()
    was = None
    for r in read(path):
        r["span"] = r["vblank"] - was if was is not None and 0 < r["vblank"] - was < 60 else 1
        was = r["vblank"]
        for v in views:
            if v["at"] + SETTLE <= r["vblank"] < v["at"] + stride and int(r["map"]) == v["map"]:
                h = int((r["heading"] % 6.2831853) / 6.2831853 * HEADINGS) % HEADINGS
                cells.setdefault((v["map"], v["place"], h), []).append(r)
    for (number, place, h), rs in sorted(cells.items()):
        span, total = sum(r["span"] for r in rs), sum(r["frame_ms"] for r in rs)
        if span < 10:
            continue
        ms = sorted(r["frame_ms"] for r in rs)
        each = lambda k: sum(r[k] for r in rs) / span  # noqa: E731
        wait = each("waited_ms")
        yield dict(map=number, place=place, heading=h, vblanks=int(span), speed=round(100 * span * 16.683 / total, 1),
                   pictures=round(1000 * sum(r["shown"] + r["between"] for r in rs) / total, 1),
                   p95_ms=ms[min(len(ms) - 1, int(len(ms) * .95))], game_ms=round(each("game_ms"), 2),
                   render_ms=round(each("dma_ms") - wait, 2), wait_ms=round(wait, 2),
                   chip_ms=round(sum(r["to_screen_ms"] for r in rs) / len(rs), 2), draws=int(each("draws")),
                   triangles=int(each("triangles")), new_texture_kb=round(each("new_texture_kb"), 1),
                   size=round(sum(r["size"] for r in rs) / len(rs), 2),
                   rest=round(100 * sum(r["frame_ms"] for r in rs if r["rest"]) / total), x=int(rs[0]["x"]), z=int(rs[0]["z"]))


def report(rows, other=None, worst=25):
    names = mt.map_names()
    key = lambda r: (int(r["map"]), int(r["place"]), int(r["heading"]))  # noqa: E731
    before = {key(r): r for r in other or []}

    def mean(rs, k):
        return sum(float(r[k]) * float(r["vblanks"]) for r in rs) / sum(float(r["vblanks"]) for r in rs)

    shown = ("speed", "pictures", "p95_ms", "game_ms", "render_ms", "wait_ms", "draws", "size", "rest")

    def line(title, rs, was):
        print("%-38.38s" % title + "".join(" %9.1f" % mean(rs, k) for k in shown) +
              ("   was" + "".join(" %6.1f" % mean(was, k) for k in shown[:5]) if was else ""))

    print("%-38s" % "" + "".join(" %9s" % k for k in shown) + "   (ms for each vblank: 16.7 is all there is)")
    maps = collections.OrderedDict()
    for r in rows:
        maps.setdefault(int(r["map"]), []).append(r)
    for number, rs in sorted(maps.items(), key=lambda m: mean(m[1], "speed")):
        line("%03d %s" % (number, names.get(number) or ""), rs, [before[key(r)] for r in rs if key(r) in before])
    print("the slowest views (map / place / eighth of the turn)")
    for r in sorted(rows, key=lambda r: (float(r["speed"]), float(r["pictures"])))[:worst]:
        line("%03d/%s/%s at %s, %s" % (int(r["map"]), r["place"], r["heading"], r["x"], r["z"]), [r],
             [before[key(r)]] if key(r) in before else [])
    line("all %d views" % len(rows), rows, [before[key(r)] for r in rows if key(r) in before])
    print("below 97%% of full speed: %d views; under 55 pictures a second: %d" % (
        sum(float(r["speed"]) < 97 for r in rows), sum(float(r["pictures"]) < 55 for r in rows)))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--out", required=True, help="the output folder (outside the repository)")
    parser.add_argument("--disc", default=os.environ.get("KF4_DISC"))
    parser.add_argument("--exe", default=os.path.join(ROOT, "out", "mac-tests", "kf4"))
    parser.add_argument("--maps", help="map numbers (default: all)")
    parser.add_argument("--places", type=int, default=3, help="places a map (default 3)")
    parser.add_argument("--stride", type=int, default=400, help="vblanks a place (default 400)")
    parser.add_argument("--batch", type=int, default=24, help="places a run (default 24; at most 64)")
    parser.add_argument("--frame-rate", type=int, default=60)
    parser.add_argument("--extra", help="more arguments for each Vita run")
    parser.add_argument("--compare", help="another survey's survey.csv")
    parser.add_argument("--report", action="store_true", help="only read what DIR holds")
    args = parser.parse_args()
    ip = os.environ.get("VITA_IP")
    out = os.path.abspath(args.out)
    if not args.disc or (not ip and not args.report):
        sys.exit("vita_survey: set KF4_DISC (or --disc) and VITA_IP")
    if out == ROOT or out.startswith(ROOT + os.sep):
        sys.exit("vita_survey: --out must be outside the repository (the saves are the game's)")
    if not 1 <= args.batch <= 64:
        sys.exit("vita_survey: --batch is 1 to 64")
    os.makedirs(os.path.join(out, "saves"), exist_ok=True)
    disc = mt.Disc(args.disc)
    numbers = [int(n) for n in args.maps.split(",")] if args.maps else disc.maps()
    views = []
    for n in numbers:
        for i, p in enumerate(mt.map_places(disc.read("%03d.map" % n), args.places)):
            views.append({"map": n, "place": i, "where": p, "save": os.path.join(out, "saves", "s%03d_%d.kf4quick" % (n, i))})
    if not args.report:
        kept = os.path.join(out, "base.kf4quick")
        base = mt.read_base(kept if os.path.exists(kept) else mt.make_base(args.exe, args.disc, out, None)[0])
    rows = []
    for b in range(0, len(views), args.batch):
        batch = views[b:b + args.batch]
        folder = os.path.join(out, "run_%d" % (b // args.batch))
        for i, v in enumerate(batch):
            v["at"] = FIRST + i * args.stride
            if not args.report:
                mt.write_made_up(base, v["save"], v["map"], *v["where"][:4])
        if not args.report:
            run(args, ip, batch, folder)
        path = os.path.join(folder, "perf.csv")
        if os.path.exists(path):
            rows += rows_of(batch, path, args.stride)
            print("vita_survey: run %d of %d read" % (b // args.batch + 1, (len(views) + args.batch - 1) // args.batch), flush=True)
    with open(os.path.join(out, "survey.csv"), "w", newline="") as f:
        w = csv.DictWriter(f, COLUMNS)
        w.writeheader()
        w.writerows(rows)
    if not rows:
        sys.exit("vita_survey: nothing recorded")
    other = list(csv.DictReader(open(args.compare))) if args.compare else None
    report(rows, other)


if __name__ == "__main__":
    main()
