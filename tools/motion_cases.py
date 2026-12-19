"""The moving scenes tools/arm32/compare.py plays on both builds: each a pad script played after tests/newgame.pad
(tests/motion/*.pad, vblanks counted from the start of the run), with the options and KF4_FX it needs.
"""
import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def r(a, b, step=1):
    return list(range(a, b + 1, step))


# name -> pad (tests/motion/NAME.pad, or None: newgame.pad alone), args, fx (KF4_FX), vblanks worth a look.
EQUIP = "equip"  # tests/motion/equip.pad: a club put on, then play
CASES = {
    # the logos, the title, Press Start, New Game, the opening movie's end and its messages, the fade into play
    "title": dict(pad=None, args=[], fx="", frames=r(300, 311) + r(400, 411) + r(500, 520, 2) + r(745, 756) +
                  r(800, 811) + r(1500, 1520, 2) + r(1700, 1711)),
    # every page of the menu (tests/motion/menus.pad)
    "menus": dict(pad="menus", args=["--cheats", "all"], fx="",
                  frames=r(1800, 1823) + [1910, 1970, 2030, 2210, 2270, 2450, 2510, 2570, 2630, 2840, 3020, 3080,
                                          3320, 3500, 3590] + r(2400, 2423)),
    # walking to the herb by the start and picking it up: the item drawn large, turning, flying to the player
    # (tests/motion/herb_pickup.pad)
    "pickup": dict(pad="herb_pickup", args=[], fx="", frames=r(1820, 1843) + r(1880, 1903)),
    # the club put on (tests/motion/equip.pad), map 002 (the teleport's fade), a Maneater before the player,
    # swings (the weapon's trail), its attacks, hits, its death or the player's
    "combat": dict(pad="combat", args=["--cheats", "all", "--teleport", "2200:2:0"], fx="creature=0:400",
                   frames=r(2200, 2211) + r(2290, 2301) + r(2500, 2523) + r(2640, 2663) + r(2800, 2823)),
    # A Fireball kills the Maneater on map 002. Keep drawing through the death and reward sequence.
    "first kill": dict(pad="first_kill", args=["--cheats", "all", "--invincible", "--teleport", "2200:2:0",
                                              "--clock", "2026-11-18T18:00:00"],
                       fx="creature=0:180,spell=3",
                       frames=r(2438, 2453) + r(2588, 2623) + r(2640, 2659)),
    # spells cast (KF4_FX=spell=N, TRIANGLE every 120 vblanks from 1900; tests/motion/cast.pad). 36, 61 and 76
    # showed nothing in these vblanks (2026-11-11): only those seen cast are kept
    **{"spell %d" % s: dict(pad="cast", args=["--cheats", "spells,magic"], fx="spell=%d" % s,
                            frames=r(1900, 1923) + r(1940, 1963) + r(2020, 2031))
       for s in (3, 16)},
    # creatures' own effects: teleported, then put before one (KF4_FX=creature=ROW), --invincible, standing
    "fire elementals": dict(pad="stand", args=["--invincible", "--teleport", "1800:102:0"], fx="creature=67:700",
                            frames=r(2100, 2123) + r(2300, 2323)),
    "fire genie": dict(pad="stand", args=["--invincible", "--teleport", "1800:25:0"], fx="creature=74:800",
                       frames=r(2100, 2123) + r(2300, 2323)),
    "salamanders": dict(pad="stand", args=["--invincible", "--teleport", "1800:16:2"], fx="creature=16:900",
                        frames=r(2100, 2123) + r(2300, 2323)),
    "watchers": dict(pad="stand", args=["--invincible", "--teleport", "1800:22:0"], fx="creature=30:700",
                     frames=r(2100, 2123) + r(2300, 2323)),
    # under water and the MP drain, forced (KF4_FX), walking forward in the first map
    "underwater": dict(pad="walk_on", args=[], fx="water", frames=r(1800, 1823) + r(1900, 1911)),
    "drain": dict(pad="walk_on", args=[], fx="drainramp", frames=r(1800, 1823) + r(1900, 1911)),
}


def write_pad(path, case):
    with open(path, "w") as f:
        f.write(open(os.path.join(ROOT, "tests", "newgame.pad")).read() + "\n")
        if case["pad"]:
            f.write(open(os.path.join(ROOT, "tests", "motion", case["pad"] + ".pad")).read() + "\n")
