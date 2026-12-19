# tools

| Tool | What |
|---|---|
| `vita_run.sh` | a run on a Vita (`VITA_IP`): the program sent, its options, its log (docs/port/VITA.md) |
| `vita_emu.sh` | the same in Vita3K |
| `vita_session.py` | plays a session recorded on the Vita again there, and sets builds' times side by side |
| `vita_survey.py` | the speed on the Vita at several places of every map, all the way round |
| `vita_tour.py` | every map pictured on the Vita beside a computer's picture of it (a PC build from `main`, `--exe`) |
| `vita_dump.py` | a crash dump: what stopped, and where |
| `vita_profile.py` | the profiles and recordings the Vita writes, read |
| `vita_save_icons.py`, `save_views.txt` | the save points' pictures, and the views they are taken from |
| `patches.py` | the port's edits to the decomp: `apply`, `save`, `upgrade` |
| `port_census.py` | per folder of the game code, the errors and inline asm left |
| `port_abi_check.py` | declarations that disagree with the definition |
| `vu1_disasm.py` | the game's VU1 programs as text |
| `arm32/` | the 32-bit ARM Linux container (`run.sh`) and the comparison with a 64-bit build (`compare.py`, which plays `motion_cases.py`) |
| `map_tour.py` | makes the quick saves `vita_tour.py` visits the maps with (below); by itself it needs a PC build from `main` |
| `own_text.py`, `text_glossary.py` | Holyland's own words and their translations; the discs' own terms side by side (docs/port/DISCS.md) |
| `make_disc_fixes.py` | the data fixes that make every disc play as the North American one (docs/port/DISCS.md) |
| `make_font_letters.py`, `make_full_letters.py`, `make_text_pictures.py`, `make_key_letters.py`, `make_button_pictures.py`, `make_menu_font.py`, `jp_font_cells.py` | the sharper letters, words, keys and buttons in `port/gs/shared/`, and the font they come from |
| `arachnophobia_puppy.py` | the puppy drawn in the spiders' place |
| `ee_libm_ref.py` | the PS2 maths library's results that `libm_test` checks against |
| `build_rev.cmake`, `tsan.supp` | the build's revision; ThreadSanitizer's suppressions |

## map_tour.py

Visits every map of the game (the 64 `NNN.map` files of KF4.DAT) and pictures it, without playing
there: for checking the drawing of places nobody has reached yet, and for a census of what the maps
draw with.

```sh
python3 tools/map_tour.py --disc kfiv_us.iso --out /tmp/tour            # all maps
python3 tools/map_tour.py --out /tmp/tour --maps 0,99,112 --positions 3  # some, more places each
```

How it gets there: a quick save is the game's own save image (docs/port/README.md, "Quick saves"), so
the tool writes one for any map and place.
- It takes a real one once: a new game (`tests/newgame.pad`), `--quick-save-at` in the first map.
- For each view it writes a copy with the image's map tag, position and heading changed (and the
  image's byte sums and the file's hash made again), marked made up: the PC block's flags bit 1. A made-up
  file loads as any quick save, then the game puts the player on the floor nearest under the position
  (`Collision_FindFloorBelow`, as a dropped item is put down; else the nearest over it), and works the
  neighbouring map out from there (`game/quicksave.c`). The game never writes the bit.
- The places come from the map file (read from the disc): the map's own start (`MapSlotUnk08`'s
  `player_start_*`), then its fixed items that lie on a record's floor (where the player can pick them
  up), then the middles of the records' biggest floor triangles. The floors are the records' collision
  meshes (`CollisionMesh` floor strips, as `Collision_RelocateMesh` reads them; records that are turned
  are left out); a place over a hazard strip (lava, poison) is left out, and each is 1500 or more from
  the others. Not the entity spawns: a player put on one dies at once. `--positions` places (2), each
  at `--headings` headings (4).
- Each map is one run: headless with the GS on, `--quick-load A,V:B,...` loads its views one after
  another (100 vblanks each: the load, the fade in, the picture), `--dump-frames` writes each view's
  picture and `--gs-capture-at` captures the first. `kf4-gsreplay --list` lists the capture's draws
  and `--mode vif` runs its VIF1 stream through the VU1 interpreter again (VU1 cycles for the frame,
  and packets that come out otherwise). Maps run `--jobs` at a time (3).

What it writes into `--out` (outside the repository: the pictures, saves and captures are the game's):
- `NNN/sheet.png`: the map's views side by side, each labelled with its place and heading, and in
  yellow what was odd about it;
- `NNN/pictures/`, `NNN/log.txt` (the per-frame log), `NNN/stderr.txt`, `NNN/capture.kf4gs` and
  `NNN/draws.txt` (its `--list`);
- `report.html` (the table and the sheets), `report.md` (the table, then the census: each VU1 program
  and each GS state combination of PRIM, TEX0 PSM, ALPHA, TEST, ZBUF and FRAME, with the maps that
  draw with it), and `report.json` (everything).

A view is flagged when the load did not happen or came late, no floor was found, the player is not on
the map, has a NaN position or is dying (an enemy, a trap), the game's status is not plain play, or the
picture is black or more than half one flat colour (a void, or a dark doorway). The map is flagged for
a `[todo]` the new game did not print, `[fatal]`, a hung kernel, a quick save message, a draw whose
TEX0 names no PSM, more than two frames' worth of VU1 cycles, or VIF1 packets that replay differently.
Flags are leads, not verdicts: look at the sheet.
