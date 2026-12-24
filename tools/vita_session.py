#!/usr/bin/env python3
"""Plays a session recorded on a Vita again there, as often as wanted, and says how fast each build played it.

    VITA_IP=<address> tools/vita_session.py list
    VITA_IP=<address> tools/vita_session.py fetch [SESSION]
    VITA_IP=<address> tools/vita_session.py run [SESSION] --name BUILD [--keep-app] [--live-enemies] [--extra "..."]
    tools/vita_session.py report [SESSION] [NAME [OTHER]]

A session is recorded by the player: the System menu's Extras page, Record Session (docs/port/VITA.md, "A recorded
session"). SESSION is its folder's name (the last one when left out). Sessions and the runs' times are kept in --dir
(default ~/holyland-perf/sessions): the player's own save and settings are in them, so never in the repository.
`run` builds nothing: it sends out/vita/kf4.vpk as vita_run.sh does. `report` sets two runs side by side, the
recording itself ("recorded") or an earlier run first, over the same frames of play.

Where the player did nothing for IDLE seconds or more (paused, or away), all but the stretch's two ends is left out, of
the run and of the report: the session is played from a copy on the Vita, SESSION_short, with its times closed up (the
player is put on the recorded track at each frame, whatever the game did meanwhile). --whole plays and reports all of it.
"""
import argparse
import os
import re
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from vita_survey import perf_files, read  # noqa: E402
from vita_tour import ROOT, fetch, ftp, send  # noqa: E402

SESSIONS = "data/holyland/sessions"
IDLE, KEPT = 10, 90  # seconds with nothing pressed that are cut, and the vblanks kept at each end
WHERE = 32           # track.bin's record (port/platform/session.c, Where)
FILES = ("start.kf4quick", "hands/quick_start.kf4quick.txt", "settings.json", "input.pad", "track.bin", "perf.csv")


def names(ip):
    out = subprocess.run(["curl", "-q", "-s", "--connect-timeout", "10", "-l", ftp(ip, SESSIONS + "/")],
                         stdout=subprocess.PIPE, text=True).stdout
    return sorted(n.strip() for n in out.splitlines() if re.fullmatch(r"\d{8}_\d{6}", n.strip()))


def fetch_session(ip, session, folder):
    os.makedirs(folder, exist_ok=True)
    for name in FILES:
        path = os.path.join(folder, "recorded.csv" if name == "perf.csv" else name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        if not os.path.exists(path):
            fetch(ip, "%s/%s/%s" % (SESSIONS, session, name), path)


def pad_lines(folder):
    """input.pad's lines: (vblank, the words between, vblanks)"""
    with open(os.path.join(folder, "input.pad")) as f:
        for line in f:
            words = line.split("#")[0].split()
            if len(words) > 2 and words[0].isdigit() and words[-1].isdigit():
                yield int(words[0]), words[1:-1], int(words[-1])


def idle_cuts(folder):
    """What is left out: [(from, to)] in vblanks, inside the stretches with no button held and no stick moved"""
    cuts, start, end = [], None, 0

    def close(at):
        if start is not None and at - start >= IDLE * 60:
            cuts.append((start + KEPT, start + KEPT + (at - start - 2 * KEPT) // 60 * 60))
    for at, words, count in pad_lines(folder):
        sticks = [int(w.split("=")[1]) for w in words[1:] if w[:2] in ("rx", "ry", "lx", "ly")]
        if words[0] != "-" or any(abs(v - 128) >= 40 for v in sticks):
            close(at)
            start = None
        elif start is None:
            start = at
        end = at + count
    close(end)
    return cuts


def closed_up(cuts, vblank):
    """A vblank's place with the cuts left out (one in a cut: where the cut is)"""
    return vblank - sum(min(vblank, b) - a for a, b in cuts if vblank > a)


def send_short(ip, session, folder, cuts):
    """SESSION_short on the Vita: the session with the cuts left out"""
    short = os.path.join(folder, "short")
    os.makedirs(short, exist_ok=True)
    with open(os.path.join(short, "input.pad"), "w") as f:
        for at, words, count in pad_lines(folder):
            a, b = closed_up(cuts, at), closed_up(cuts, at + count)
            if b > a:
                f.write("%d %s %d\n" % (a, " ".join(words), b - a))
    with open(os.path.join(folder, "track.bin"), "rb") as f:
        track = f.read()
    with open(os.path.join(short, "track.bin"), "wb") as f:
        for at in range(0, len(track) // WHERE * WHERE, WHERE):
            vblank = struct.unpack_from("<I", track, at)[0]
            if not any(a <= vblank < b for a, b in cuts):
                f.write(struct.pack("<I", closed_up(cuts, vblank)) + track[at + 4:at + WHERE])
    for name in FILES[:-1]:
        path = os.path.join(short if name in ("input.pad", "track.bin") else folder, name)
        if os.path.exists(path) and os.path.getsize(path):
            send(ip, path, "%s/%s_short/%s" % (SESSIONS, session, name))


# The creatures calm in a replay (--live-enemies: as they were): none notices the player, none is pushed by the player, and
# the player takes no harm, so that each replay's creatures are where the last one's were and the runs of two builds are
# compared on the same pictures. (The player is put on the recorded track either way.)
CALM = ["--invincible", "--enemies-ignore", "--enemies-pass"]


def run(args, ip, session, folder):
    cuts = [] if args.whole else idle_cuts(folder)
    vblanks = closed_up(cuts, max(at + count for at, _words, count in pad_lines(folder)))
    if cuts:
        send_short(ip, session, folder, cuts)
    before = perf_files(ip)
    where = "ux0:%s/%s%s" % (SESSIONS, session, "_short" if cuts else "")
    cmd = [os.path.join(ROOT, "tools", "vita_run.sh"), "--limit", str(90 + vblanks // 15), "--session", where, "--saves",
           "none", "--no-audio", "--clock", "2026-01-01T12:00:00", "--mods", "ux0:data/holyland/mods", "KF4_DATA_DIR=" + where,
           "KF4_READ_SETTINGS=1", "KF4_AUDIO_DEVICE_CLOCK=1", "KF4_EXTRAS=record", "KF4_VITA_CHIP_CHECK=150"] + ([] if args.live_enemies else CALM) + (
               args.extra.split() if args.extra else [])
    env = dict(os.environ, VITA_IP=ip, VITA_HUD="0")
    if args.keep_app:
        env["KEEP_APP"] = "1"
    log = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", env=env).stdout
    with open(os.path.join(folder, args.name + ".log"), "w") as f:
        f.write(log)
    for line in log.splitlines():
        if re.search(r"\[session\]|atal\]|no end after|TIMINGS WILL BE WRONG", line):
            print(line[:200])
    new = sorted(perf_files(ip) - before)
    if not new:
        sys.exit("vita_session: no recording came of it (%s)" % os.path.join(folder, args.name + ".log"))
    fetch(ip, "data/holyland/perf/" + new[-1], os.path.join(folder, args.name + ".csv"))


def seconds_of(path, bucket, cuts):
    """The run by stretches of play: {stretch: [frames]}; the cuts are left out of one that played them"""
    cells = {}
    log = path[:-4] + ".log"
    if os.path.exists(log):
        with open(log, errors="replace") as f:
            if "_short" in f.read():
                cuts = []
    for r in read(path):
        if r["vblank"] < 1e9:  # (the first line may be from before the start)
            if any(a < r["vblank"] <= b for a, b in cuts):
                continue
            # (a pause is one long frame: less the part of it that was cut)
            began = r["vblank"] - r["frame_ms"] / 16.683
            r["frame_ms"] -= sum((b - max(a, began)) * 16.683 for a, b in cuts if began < b < r["vblank"])
            r["vblank"] = closed_up(cuts, r["vblank"])
            cells.setdefault(int(r["vblank"]) // bucket, []).append(r)
    return cells


def line_of(rs, span):
    """A stretch's numbers, for each of the game's vblanks (60 a second at full speed) but the slowest's. The lines are
    no measure: a frame can be two of them."""
    ms = sorted(r["frame_ms"] for r in rs)
    total = sum(ms)
    return dict(speed=100 * span * 16.683 / total, p95=ms[min(len(ms) - 1, int(len(ms) * .95))], worst=ms[-1],
                pictures=1000 * sum(r["shown"] + r["between"] for r in rs) / total,
                game=sum(r["game_ms"] for r in rs) / span, dma=sum(r["dma_ms"] for r in rs) / span,
                draws=sum(r["draws"] for r in rs) / span, size=sum(r["size"] for r in rs) / len(rs),
                wait=sum(r.get("waited_ms", 0) for r in rs) / span,
                rest=100 * sum(r["frame_ms"] for r in rs if r.get("rest", 0)) / total)


COLUMNS = (("speed", "speed %"), ("pictures", "pictures/s"), ("p95", "slowest 5% ms"), ("worst", "worst ms"), ("game", "game ms/vbl"),
           ("dma", "render ms/vbl"), ("wait", "its waits/vbl"), ("draws", "draws/vbl"), ("size", "smaller size"), ("rest", "resting %"))


def report(folder, name, other, bucket, cuts):
    a, b = (os.path.join(folder, n + ".csv") for n in (other, name))
    for path in (a, b):
        if not os.path.exists(path):
            sys.exit("vita_session: no %s" % path)
    was, now = seconds_of(a, bucket, cuts), seconds_of(b, bucket, cuts)
    if cuts:
        print("left out, nothing pressed: " + ", ".join("%d s from %d s" % ((b - a) // 60, a // 60) for a, b in cuts))
    print("%-14s" % "" + "".join(" %15s" % title for _k, title in COLUMNS))
    print("%-14s" % "seconds  map" + (" %7s %7s" % (other[:7], name[:7])) * len(COLUMNS))

    def show(title, x, y):
        print("%-14s" % title + "".join(" %7.1f %7.1f" % (x[k], y[k]) for k, _title in COLUMNS))
    shared = sorted(k for k in was if k in now)

    def span(cells, k):
        return bucket if k != shared[-1] else max(1, int(max(r["vblank"] for r in cells[k])) - k * bucket)
    for k in shared:
        show("%4d     %03d" % (k * bucket // 60, now[k][0]["map"]), line_of(was[k], span(was, k)), line_of(now[k], span(now, k)))
    show("all", *(line_of([r for k in shared for r in cells[k]], sum(span(cells, k) for k in shared)) for cells in (was, now)))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("what", choices=("list", "fetch", "run", "report"))
    parser.add_argument("names", nargs="*")
    parser.add_argument("--dir", default=os.path.expanduser("~/holyland-perf/sessions"))
    parser.add_argument("--name", default="now", help="what this run is kept as")
    parser.add_argument("--keep-app", action="store_true", help="the app already on the Vita")
    parser.add_argument("--whole", action="store_true", help="the stretches with nothing pressed too")
    parser.add_argument("--extra", help="more arguments for the Vita's run")
    parser.add_argument("--live-enemies", action="store_true", help="the creatures as they were, not calm (CALM)")
    parser.add_argument("--seconds", type=int, default=10, help="a line of the report for each of so many (default 10)")
    args = parser.parse_args()
    ip = os.environ.get("VITA_IP")
    if args.what != "report" and not ip:
        sys.exit("vita_session: set VITA_IP to the address vitacompanion shows")
    known = names(ip) if args.what != "report" else sorted(n for n in os.listdir(args.dir) if n[:1].isdigit())
    if args.what == "list":
        print("\n".join(known) or "no session on the Vita")
        return
    rest = list(args.names)
    session = rest.pop(0) if rest and re.fullmatch(r"\d{8}_\d{6}", rest[0]) else known[-1] if known else None
    if session is None:
        sys.exit("vita_session: no session: record one first (System, Extras, Record Session)")
    folder = os.path.join(os.path.abspath(args.dir), session)
    if args.what in ("fetch", "run"):
        fetch_session(ip, session, folder)
    if args.what == "run":
        run(args, ip, session, folder)
        rest = [args.name]
    if args.what != "fetch":
        print("session %s" % session)
        report(folder, rest[0] if rest else "now", rest[1] if len(rest) > 1 else "recorded", args.seconds * 60,
               [] if args.whole else idle_cuts(folder))


if __name__ == "__main__":
    main()
