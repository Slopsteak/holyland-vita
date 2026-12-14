#!/usr/bin/env python3
"""The map tour (tools/map_tour.py) on a PS Vita: every map pictured there, beside this computer's picture of it.

    VITA_IP=<address> tools/vita_tour.py --out DIR [--disc ISO] [--exe PATH] [--maps 0,9,...] [--batch 32]
                                         [--extra "ARGS"] [--no-vita]

For each map one quick save is made here, at the map's own start (map_tour.py's made-up saves). This computer's
build then loads them one after another, headless, and pictures each; the Vita does the same from the same files
(sent to ux0:data/holyland/tour/, run by tools/vita_run.sh, --batch maps a run), and DIR/sheet_N.png shows the two
pictures of each map side by side, with the time the Vita took a vblank while each was shown. DIR/report.txt lists
the maps whose pictures differ most.

The saves and pictures hold the game's data: --out must be outside the repository. docs/port/VITA.md.
"""
import argparse
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import map_tour as mt  # noqa: E402

ROOT = mt.ROOT
VITA_FOLDER = "data/holyland/tour"


def run_here(args, views, last, pad, folder):
    """This computer's pictures of the views: folder/frame_NNNNNN.png."""
    os.makedirs(folder, exist_ok=True)
    loads = ",".join(("%d:%s" % (v["load_at"], v["save"])) if v["load_at"] else v["save"] for v in views)
    cmd = [args.exe, "--disc", args.disc, "--no-audio", "--fast", "--headless", "--frames", str(last), "--clock", mt.CLOCK,
           "--saves", "none", "--input", pad, "--quick-load", loads,
           "--dump-frames", ",".join(str(v["picture_at"]) for v in views), "--dump-dir", folder, "--renderer", args.renderer]
    env = dict(os.environ, KF4_DATA_DIR=os.path.join(folder, "data"))
    try:
        result = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", env=env,
                                timeout=900)
    except subprocess.TimeoutExpired as e:
        with open(os.path.join(folder, "log.txt"), "w") as f:
            f.write(e.stdout if isinstance(e.stdout, str) else (e.stdout or b"").decode(errors="replace"))
        return -1
    with open(os.path.join(folder, "log.txt"), "w") as f:
        f.write(result.stdout)
    return result.returncode


def ftp(ip, path):
    return "ftp://%s:1337/ux0:/%s" % (ip, path)


def send(ip, local, remote):
    subprocess.run(["curl", "-q", "-sS", "--connect-timeout", "10", "--ftp-create-dirs", "-T", local, ftp(ip, remote)],
                   check=True)


def fetch(ip, remote, local):
    return subprocess.run(["curl", "-q", "-s", "--connect-timeout", "10", "-o", local, ftp(ip, remote)]).returncode == 0


def run_vita(args, ip, views, last, folder, pace):
    """The Vita's pictures of the views, and its log: folder/frame_NNNNNN.png, folder/log.txt."""
    os.makedirs(folder, exist_ok=True)
    for v in views:
        send(ip, v["save"], "%s/%s" % (VITA_FOLDER, os.path.basename(v["save"])))
    loads = ",".join(("%d:" % v["load_at"] if v["load_at"] else "") + "ux0:%s/%s" % (VITA_FOLDER, os.path.basename(v["save"]))
                     for v in views)
    cmd = [os.path.join(ROOT, "tools", "vita_run.sh"), "--limit", str(args.limit), "--fast", "--no-audio", "--frames", str(last),
           "--clock", mt.CLOCK, "--saves", "none", "--input", "ux0:%s/title.pad" % VITA_FOLDER, "--quick-load", loads, "--stats",
           "--dump-frames", ",".join(str(v["picture_at"]) for v in views), "--dump-dir", "ux0:data/holyland",
           "KF4_VITA_GS_PACE=%d" % pace] + (args.extra.split() if args.extra else [])
    result = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace",
                            env=dict(os.environ, VITA_IP=ip))
    with open(os.path.join(folder, "log.txt"), "w") as f:
        f.write(result.stdout)
    for v in views:
        name = "frame_%06d.png" % v["picture_at"]
        if not fetch(ip, "data/holyland/" + name, os.path.join(folder, name)):
            print("vita_tour: no picture %s from the Vita" % name, flush=True)
    return result.stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--out", required=True, help="the output folder (outside the repository)")
    parser.add_argument("--disc", default=os.environ.get("KF4_DISC"))
    parser.add_argument("--exe", help="this computer's build (default: one found under out/)")
    parser.add_argument("--maps", help="map numbers, e.g. 0,9,14 (default: all)")
    parser.add_argument("--batch", type=int, default=32, help="maps a run (default 32; at most 64)")
    parser.add_argument("--limit", type=int, default=1500, help="seconds a Vita run may take (default 1500)")
    parser.add_argument("--renderer", default="pc", choices=("gs", "pc", "scene"),
                        help="this computer's renderer (default pc; gs is the accurate one)")
    parser.add_argument("--extra", help="more arguments for each Vita run")
    parser.add_argument("--no-vita", action="store_true", help="only this computer's pictures")
    args = parser.parse_args()
    ip = os.environ.get("VITA_IP")
    if not args.disc:
        sys.exit("vita_tour: pass --disc or set KF4_DISC")
    if not ip and not args.no_vita:
        sys.exit("vita_tour: set VITA_IP to the address vitacompanion shows")
    args.exe = args.exe or mt.find_exe("kf4")
    if not args.exe:
        sys.exit("vita_tour: no built program under out/; build one or pass --exe")
    out = os.path.abspath(args.out)
    if out == ROOT or out.startswith(ROOT + os.sep):
        sys.exit("vita_tour: --out must be outside the repository (the saves and pictures are the game's)")
    if not 1 <= args.batch <= 64:
        sys.exit("vita_tour: --batch is 1 to 64")
    os.makedirs(os.path.join(out, "saves"), exist_ok=True)

    disc = mt.Disc(args.disc)
    numbers = disc.maps()
    if args.maps:
        wanted = {int(n) for n in args.maps.split(",")}
        numbers = [n for n in numbers if n in wanted]
    # Map 38 comes last: a quick load asked for there never ends, on any host. Arriving at its start by a made-up save
    # (or --teleport) sends a texture packet 8 bytes out of step, which the GIF's path 2 reads as a tag of 19589 loops
    # that never ends, and the next load's sceGsExecStoreImage waits for a FINISH that is taken as its data (2026-12-13).
    numbers = [n for n in numbers if n != 38] + [n for n in numbers if n == 38]
    names = mt.map_names()
    base_path, _ = mt.make_base(args.exe, args.disc, out, None)
    base = mt.read_base(base_path)
    pad = os.path.join(out, "title.pad")
    with open(pad, "w") as f:
        f.write("100 CROSS 4     # the notice that there is nowhere to save; the first view loads on the title screen\n")
    if not args.no_vita:
        send(ip, pad, VITA_FOLDER + "/title.pad")

    from PIL import Image, ImageChops, ImageDraw, ImageStat
    pace = 50
    report = []
    for b in range(0, len(numbers), args.batch):
        views = []
        for i, n in enumerate(numbers[b:b + args.batch]):
            place = mt.map_places(disc.read("%03d.map" % n), 1)[0]
            save = os.path.join(out, "saves", "%03d.kf4quick" % n)
            mt.write_made_up(base, save, n, place[0], place[1], place[2], place[3])
            views.append({"map": n, "save": save, "load_at": mt.FIRST_LOAD + i * mt.STRIDE if i else 0,
                          "picture_at": mt.FIRST_LOAD + i * mt.STRIDE + mt.SETTLE})
        last = views[-1]["picture_at"] + 2
        number = b // args.batch
        here = os.path.join(out, "here_%d" % number)
        there = os.path.join(out, "vita_%d" % number)
        if run_here(args, views, last, pad, here) != 0:
            print("vita_tour: this computer's run of batch %d did not end well: %s" % (number, os.path.join(here, "log.txt")))
        log = "" if args.no_vita else run_vita(args, ip, views, last, there, pace)
        # (the Vita's time a vblank, every `pace` vblanks, and what it could not do)
        paces = {int(v): float(ms) for v, ms in re.findall(r"\[vita gs\] vblank (\d+): ([0-9.]+) ms a vblank", log)}
        for line in log.splitlines():
            if re.search(r"FATAL|\[vita\] the app|crash|not made|no memory|0x8[0-9a-f]{7}", line):
                print("vita_tour: batch %d: %s" % (number, line[:200]), flush=True)
        columns = 4
        tile = (320, 240)
        rows = (len(views) + columns - 1) // columns
        sheet = Image.new("RGB", (columns * tile[0] * 2, rows * (tile[1] + 14)), (40, 40, 40))
        draw = ImageDraw.Draw(sheet)
        for i, v in enumerate(views):
            name = "frame_%06d.png" % v["picture_at"]
            x, y = (i % columns) * tile[0] * 2, (i // columns) * (tile[1] + 14)
            pictures = []
            for folder in (here, there):
                path = os.path.join(folder, name)
                if not os.path.exists(path):
                    pictures.append(None)
                    continue
                picture = Image.open(path).convert("RGB")
                if picture.size == (960, 544):  # (the Vita's: the game's frame is its middle 726 pixels at 4:3)
                    picture = picture.crop((117, 0, 843, 544))
                pictures.append(picture.resize(tile))
            for k, picture in enumerate(pictures):
                if picture is not None:
                    sheet.paste(picture, (x + k * tile[0], y + 14))
            ms = paces.get((v["picture_at"] // pace) * pace)
            difference = None
            if pictures[0] is not None and pictures[1] is not None:
                difference = sum(ImageStat.Stat(ImageChops.difference(pictures[0], pictures[1])).mean) / 3.0
            draw.text((x + 2, y + 1), "map %03d %s   here | Vita%s%s" % (
                v["map"], names.get(v["map"]) or "", "  %.1f ms a vblank" % ms if ms else "",
                "  differ by %.1f" % difference if difference is not None else ""), fill=(255, 255, 255))
            report.append((difference if difference is not None else 999.0, v["map"], names.get(v["map"]) or "", ms))
        path = os.path.join(out, "sheet_%d.png" % number)
        sheet.save(path)
        print("vita_tour: batch %d: %d maps, %s" % (number, len(views), path), flush=True)
    report.sort(reverse=True)
    with open(os.path.join(out, "report.txt"), "w") as f:
        for difference, n, name, ms in report:
            f.write("map %03d %-28s differ by %6.1f%s\n" % (n, name, difference, "  %5.1f ms a vblank" % ms if ms else ""))
    print("vita_tour: %d maps; %s" % (len(report), os.path.join(out, "report.txt")))


if __name__ == "__main__":
    main()
