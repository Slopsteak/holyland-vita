#!/usr/bin/env python3
"""The save points' pictures on a Vita (docs/port/VITA.md, "The save points' pictures").

For each place in tools/save_views.txt, the picture grabbed there (ux0:data/holyland/save_views/grab_MAP_K.raw, from a
run with KF4_SAVE_VIEWS: its .txt beside it gives the place) is made into the icon the system's saved data screens show,
320 x 176, and put at ux0:data/holyland/save_views/icons/MAP.png, where a save made at that statue takes it from.

    VITA_IP=10.0.0.199 python3 tools/vita_save_icons.py [--keep DIR]

--keep DIR also writes the icons and the whole pictures to DIR (never into the repository: the pictures are the
game's). Needs Pillow.
"""
import argparse
import ftplib
import io
import os
import sys

from PIL import Image

ICON_W, ICON_H = 320, 176
SCREEN_W, SCREEN_H = 960, 544
FOLDER = "ux0:/data/holyland/save_views"


def read_places(path):
    places = []
    with open(path) as f:
        for line in f:
            line = line.split("#", 1)[0].split()
            if len(line) >= 7:
                places.append((int(line[0]), [float(v) for v in line[1:4]]))
    return places


def fetch(ftp, name):
    out = io.BytesIO()
    ftp.retrbinary("RETR " + name, out.write)
    return out.getvalue()


def grab_place(text):
    """(map, position) from a grab's .txt"""
    words = {}
    for line in text.decode().splitlines():
        parts = line.split()
        if parts:
            words[parts[0]] = parts[1:]
    return int(words["map"][0]), [float(v) for v in words["position"]]


def icon_of(raw):
    picture = Image.frombytes("RGBA", (SCREEN_W, SCREEN_H), raw).convert("RGB")
    # 960x544 is a little taller than 320:176: the same rows off the top and the bottom
    rows = round(SCREEN_W * ICON_H / ICON_W)
    top = (SCREEN_H - rows) // 2
    return picture, picture.crop((0, top, SCREEN_W, top + rows)).resize((ICON_W, ICON_H), Image.LANCZOS)


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser()
    ap.add_argument("--places", default=os.path.join(here, "save_views.txt"))
    ap.add_argument("--keep", help="also write the icons and the pictures here")
    args = ap.parse_args()
    ip = os.environ.get("VITA_IP")
    if not ip:
        sys.exit("VITA_IP is not set")
    ftp = ftplib.FTP()
    ftp.connect(ip, 1337, timeout=30)
    ftp.login()
    ftp.cwd(FOLDER)
    grabs = {}
    for name in ftp.nlst():
        if name.startswith("grab_") and name.endswith(".txt"):
            grabs[name[:-4]] = grab_place(fetch(ftp, name))
    try:
        ftp.mkd("icons")
    except ftplib.error_perm:
        pass
    missing = 0
    for map_number, position in read_places(args.places):
        found = None
        for base, (grab_map, grab_position) in sorted(grabs.items()):
            if grab_map == map_number and all(abs(a - b) < 0.01 for a, b in zip(position, grab_position)):
                found = base
        if found is None:
            print(f"map {map_number:03d}: no grab taken at {position}")
            missing += 1
            continue
        picture, icon = icon_of(fetch(ftp, found + ".raw"))
        png = io.BytesIO()
        icon.save(png, "PNG", optimize=True)
        ftp.storbinary(f"STOR icons/{map_number:03d}.png", io.BytesIO(png.getvalue()))
        print(f"map {map_number:03d}: {found} -> icons/{map_number:03d}.png ({len(png.getvalue()) // 1024} KB)")
        if args.keep:
            os.makedirs(args.keep, exist_ok=True)
            icon.save(os.path.join(args.keep, f"icon_{map_number:03d}.png"))
            picture.save(os.path.join(args.keep, f"{found}.png"))
    ftp.quit()
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
