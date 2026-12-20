#!/usr/bin/env python3
"""The shortcuts' pictures for the HUD (game/shortcuts_hud.c, docs/port/VITA.md "The shortcuts' pictures") from their
artwork: ART/dpad.png (112 x 136) and ART/select.png (64 x 96), and ART/dpad-footprint.png and select-footprint.png, the
panels that light up when a shortcut is used, cut to their own size. Where a footprint belongs is found from the picture's
dark red. Writes assets/hud/{dpad,select}.png and {dpad,select}_flash.png, which CMake packs into the Vita's package.

    tools/make_hud_art.py assets/shortcut-art
"""
import os
import sys

import numpy as np
from PIL import Image

OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "assets", "hud")
SIZES = {"dpad": (112, 136), "select": (64, 96)}


def bled(a):
    """The empty texels by the picture's edge given its colour (still empty), so that filtering does not darken the edge"""
    a = a.astype(float)
    full = a[..., 3:] > 0
    total, count = np.zeros_like(a[..., :3]), np.zeros_like(a[..., 3:])
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            total += np.roll(a[..., :3] * full, (dy, dx), (0, 1))
            count += np.roll(full, (dy, dx), (0, 1))
    a[..., :3] = np.where(full, a[..., :3], total / np.maximum(count, 1))
    return a.round().astype(np.uint8)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    os.makedirs(OUT, exist_ok=True)
    for name, size in SIZES.items():
        picture = Image.open(os.path.join(sys.argv[1], name + ".png")).convert("RGBA")
        panel = np.array(Image.open(os.path.join(sys.argv[1], name + "-footprint.png")).convert("RGBA"))[..., 3] > 0
        if picture.size != size:
            sys.exit("%s.png is %s, not %s" % (name, picture.size, size))
        a = np.array(picture)
        r, g, b = (a[..., i].astype(int) for i in range(3))
        red = (a[..., 3] > 0) & (r < 95) & (g < 45) & (abs(g - b) < 14) & (r > g + 8)
        h, w = panel.shape
        best, x, y = max((int((red[y:y + h, x:x + w] & panel).sum()), x, y)
                         for y in range(size[1] - h + 1) for x in range(size[0] - w + 1))
        print("%s: the panels at %d, %d: %d of their %d texels on the picture's red" % (name, x, y, best, panel.sum()))
        flash = np.full((size[1], size[0], 4), 255, np.uint8)
        flash[..., 3] = 0
        flash[y:y + h, x:x + w, 3] = panel * 255
        Image.fromarray(bled(a)).save(os.path.join(OUT, name + ".png"))
        Image.fromarray(flash).save(os.path.join(OUT, name + "_flash.png"))


if __name__ == "__main__":
    main()
