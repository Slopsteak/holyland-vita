#!/usr/bin/env python3
"""Makes the pictures the Vita shows for the app, from the title's own pictures on the disc: its icon, its LiveArea's
background and start picture, and the picture shown while it starts.

    python3 tools/make_vita_livearea.py --iso kfiv_us.iso [--logo logo.png] [--out assets/livearea]

--logo: another logo in place of the title's, as a picture with alpha twice as wide as high (King's Field - The Ancient
City+'s is kf4-plus's assets/logo.png). It is made into the title screen's too, in assets/title/, which the next build
packs (port/platform/plus_ring.c reads it); without --logo that folder's two pictures are taken away.

They are the game's art, so they are never committed: assets/ is not in the repository. The next build puts them in
kf4.vpk (CMakeLists.txt); without them the app has the system's plain icon. Needs Pillow. The North American disc:
the others' titles are King's Field IV.

The system takes 8-bit PNGs with a palette: icon0 128x128 (shown as a circle), pic0 960x544, the background 840x500, the
start picture 280x158 (with the system's "Start" over its lower part). port/vita/template.xml's style has the start
picture at (520, 155) of the background, so the logo is to the left of it.
"""

import argparse
import os
import struct
import sys

from PIL import Image, ImageChops, ImageDraw, ImageFilter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from make_button_pictures import disc_archives  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BACK, START, SPLASH, ICON = (840, 500), (280, 158), (960, 544), 128
START_AT = (520, 155)
# title/title_logo1.tm2's: its size, TEX0 (PSMCT32, 256 x 256), TEX1
TITLE_HEADER = bytes.fromhex("20000400000000000100000000000000402f0120060000006002000000000000")
SPIDER = (265, 150)  # (the middle of the spider in the relief)


def direct_picture(data):
    """A .tm2 of the title's whose texels are colours (no palette): TEX0 at 16, the texels at 32."""
    tex0, = struct.unpack_from("<Q", data, 16)
    w, h, fmt = 1 << (tex0 >> 26 & 15), 1 << (tex0 >> 30 & 15), tex0 >> 20 & 63
    if fmt == 0:
        return Image.frombytes("RGBA", (w, h), data[32:32 + w * h * 4])
    if fmt == 1:
        return Image.frombytes("RGB", (w, h), data[32:32 + w * h * 3])
    sys.exit(f"a title picture in format {fmt:#x}: not the North American disc's?")


def title_art(iso_path):
    """The title's logo (with its cover) and the stone relief behind it."""
    iso, found = disc_archives(iso_path)
    for _, archive in found:
        members = iso.members(archive)
        if "title/title_logo1.tm2" in members and "title/itimaie_00.tm2" in members:
            break
    else:
        sys.exit("the title's pictures are not on this disc")

    def read(name):
        return direct_picture(iso.read(members[f"title/{name}.tm2"]))

    logo = Image.new("RGBA", (512, 256))
    logo.paste(read("title_logo1"), (0, 0))
    logo.paste(read("title_logo2"), (256, 0))
    logo.putalpha(logo.getchannel("A").point(lambda a: min(255, a * 2)))  # (the GS's 128 is whole)
    relief = Image.new("RGB", (640, 512))
    for i in range(3):
        relief.paste(read(f"itimaie_0{i}"), (256 * i, 0))
    return logo.crop(logo.getbbox()), relief.crop((0, 0, 596, 448))


def title_halves(path, out):
    """The other logo as the title's two pictures: 256x256 of 32-bit colour each, the GS's 128 for a whole alpha, black
    where nothing shows (the edges are filtered with it)."""
    names = [os.path.join(out, f"title_logo{i}.tm2") for i in (1, 2)]
    if path is None:
        for name in names:
            if os.path.exists(name):
                os.remove(name)
        return None
    logo = Image.open(path).convert("RGBA")
    if logo.width != 2 * logo.height:
        sys.exit(f"{path} is {logo.width} x {logo.height}: the logo is twice as wide as high")
    small = logo.convert("RGBa").resize((512, 256), Image.LANCZOS).convert("RGBA") if logo.width != 512 else logo
    alpha = small.getchannel("A")
    shown = alpha.point(lambda a: 255 if a else 0)
    small = Image.merge("RGBA", [ImageChops.multiply(c, shown) for c in small.split()[:3]] + [alpha.point(lambda a: (a + 1) // 2)])
    os.makedirs(out, exist_ok=True)
    for i, name in enumerate(names):
        with open(name, "wb") as f:
            f.write(TITLE_HEADER + small.crop((256 * i, 0, 256 * (i + 1), 256)).tobytes())
        print(name)
    return logo.crop(logo.getbbox())


def part(picture, middle, size, zoom):
    """`size` of a picture around a point of it, so many times as large, black where there is none."""
    w, h = size[0] / zoom, size[1] / zoom
    x, y = middle[0] - w / 2, middle[1] - h / 2
    pad = 400
    wide = Image.new("RGB", (picture.width + 2 * pad, picture.height + 2 * pad))
    wide.paste(picture, (pad, pad))
    return wide.resize(size, Image.LANCZOS, (x + pad, y + pad, x + pad + w, y + pad + h))


def faded_edges(picture, left, bottom):
    """The relief's cut sides (its left and its bottom) faded to black."""
    cover = Image.new("L", picture.size, 255)
    draw = ImageDraw.Draw(cover)
    for x in range(left):
        draw.line((x, 0, x, picture.height), fill=255 * x // left)
    lower = Image.new("L", picture.size, 255)
    draw = ImageDraw.Draw(lower)
    for y in range(bottom):
        draw.line((0, picture.height - 1 - y, picture.width, picture.height - 1 - y), fill=255 * y // bottom)
    return ImageChops.multiply(picture, Image.merge("RGB", [ImageChops.multiply(cover, lower)] * 3))


def lit_spider(relief):
    """The relief with the stone around the spider darker: at an icon's size the two are one grey."""
    light = Image.new("L", relief.size, 70)
    draw = ImageDraw.Draw(light)
    x, _ = SPIDER
    draw.ellipse((x - 62, 10, x + 62, 345), fill=255)
    light = light.filter(ImageFilter.GaussianBlur(26))
    return ImageChops.multiply(relief, Image.merge("RGB", [light] * 3))


def with_logo(picture, logo, middle, width):
    """The logo over a picture, with a soft dark edge around it so that it stands clear of the stone."""
    logo = logo.resize((width, round(logo.height * width / logo.width)), Image.LANCZOS)
    at = (middle[0] - logo.width // 2, middle[1] - logo.height // 2)
    cover = Image.new("L", picture.size)
    cover.paste(logo.getchannel("A"), at)
    dark = cover.filter(ImageFilter.GaussianBlur(14)).point(lambda a: min(255, a * 2) * 4 // 5)
    picture = Image.composite(Image.new("RGB", picture.size), picture, dark)
    picture.paste(logo.convert("RGB"), at, logo.getchannel("A"))
    return picture


def save(picture, path):
    """As the system takes it: a palette of 256, no alpha."""
    picture.convert("RGB").quantize(256, Image.Quantize.MAXCOVERAGE, kmeans=2).save(path, "PNG", optimize=True)
    print(path, picture.size, os.path.getsize(path), "bytes")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--iso", required=True)
    ap.add_argument("--out", default=os.path.join(ROOT, "assets", "livearea"))
    ap.add_argument("--logo", help="another logo, a picture with alpha")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    logo, relief = title_art(args.iso)
    logo = title_halves(args.logo, os.path.join(os.path.dirname(os.path.abspath(args.out)), "title")) or logo
    stone = faded_edges(relief, 40, 60)

    # (the spider in the middle of the page, dark, with the logo over the left of it and the start picture on the right)
    back = part(stone, (SPIDER[0] + 8, 215), BACK, 1.5).point(lambda v: v * 2 // 5)
    save(with_logo(back, logo, (START_AT[0] // 2, START_AT[1] + START[1] // 2), 470), os.path.join(args.out, "bg.png"))
    save(part(lit_spider(relief), (SPIDER[0], SPIDER[1]), START, 0.62), os.path.join(args.out, "startup.png"))
    save(part(lit_spider(relief), (SPIDER[0], SPIDER[1] + 18), (ICON, ICON), ICON / 350), os.path.join(args.out, "icon0.png"))
    save(with_logo(Image.new("RGB", SPLASH), logo, (SPLASH[0] // 2, SPLASH[1] // 2), 620),
         os.path.join(args.out, "pic0.png"))


if __name__ == "__main__":
    main()
