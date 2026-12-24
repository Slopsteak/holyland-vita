# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

Holyland for the PS Vita: a native port of King's Field IV, built from the
[kfiv-decomp](https://github.com/Voicedrew11/kfiv-decomp) decompilation of the PS2 game. The game's own C is compiled as is
(with patches); `port/` stands in for the PS2 beneath it. Any of the North American, European or Japanese discs plays
(docs/port/DISCS.md). No game data is in the repo: running needs the owner's disc image.

This branch is the Vita only. The PC version (its renderers, menu, launcher, releases) is on `main`, and is where this
branch came from; comments may still mention it.

## Build, test, run

```sh
git submodule update --init                # decomp/
export VITASDK=$HOME/vitasdk PATH=$HOME/vitasdk/bin:$PATH
cmake --preset vita && cmake --build --preset vita      # out/vita/kf4.vpk
VITA_IP=<address> tools/vita_run.sh ...                 # on a Vita (vitacompanion); tools/vita_emu.sh: Vita3K

cmake --preset mac-tests && cmake --build out/mac-tests # this computer (macOS, Linux): no window, nothing drawn
ctest --test-dir out/mac-tests -j8                      # the unit tests (names: add_test in CMakeLists.txt)
```

- `docs/port/VITA.md` is the port's own document: building, running, the renderer, timings, how to look into things.
- A test's options go in `run.txt` (the scripts write it); the player's own are `args.txt`. When runs are over:
  `tools/vita_run.sh --quit`.
- Speed: `tools/vita_session.py` plays the player's recorded session again on a build; `tools/vita_survey.py` measures every
  map, place and heading.
- The `vita` preset compiles by branch counts taken in play (`cmake/vita_branch_counts.tar.xz`); after larger changes take
  them again: `tools/vita_branch_counts.sh SESSION...` (VITA.md, "Compiled by what runs").
- `tools/vita_tour.py` pictures every map on the Vita beside a computer's pictures. That side needs a PC build from `main`
  (`--exe`): the one here draws nothing. `tools/vita_dump.py` reads crash dumps.
- 32-bit ARM Linux in a container (`tools/arm32/run.sh`, the `arm32-linux` preset; `tools/arm32/compare.py` against
  `out/mac-tests/kf4`): the game's logic on the Vita's CPU. 32-bit changes to the game's headers go in `patches32/`.
- Sanitizers: `-DKF4_SANITIZE=address,undefined` (or `thread`) with the `mac-tests` preset: `docs/port/SANITIZERS.md`.
- Useful run options for testing without playing: `--headless`, `--teleport [VBLANK:]MAP[:PLACE]` with `--invincible`,
  `--input FILE` (`tests/*.pad`), `--dump-frames`. Many `KF4_*` environment variables switch debug paths (grep
  `getenv("KF4_`).
- No `.clang-format` or `.clang-tidy` in the project.

## The decomp is read-only

- `decomp/` is a submodule pinned to one commit and must not be edited (configure fails if it is).
- The port's edits to game code are patches in `patches/` (`patches/game/<folder>.patch`, `_top.patch`,
  `nonmatching.patch`). At configure, CMake copies the decomp, applies the patches, and compiles the copy
  in `out/<preset>/decomp_src/`. Compiler errors point there, but those files are read-only and
  regenerated each configure.
- To change game code: `python3 tools/patches.py apply` (builds the `work/` git copy), edit in `work/`,
  then `python3 tools/patches.py save` to write `patches/`. `upgrade` moves the decomp pin and carries the
  patches along.
- `tools/port_census.py` (what still stops each folder compiling) and `tools/port_abi_check.py`
  (declarations that disagree with definitions).
- Fixes to the reconstruction itself belong upstream in kfiv-decomp.

## Layout

- `game/`: new game-side features in C that live with the game code (quick save, automap, cheats, widescreen, frame
  interpolation, screen effects, stats, hands and hotkeys, the title's and System menu's own pages) and
  `game/native_draw/` (draws the game's models directly instead of through its VU1 packets).
- `port/platform/`: the PS2 under the game: kernel and threads (`fiber.c`), memory and EE addresses, DMA, VIF1, VU1
  (interpreter `vu1.c` plus HLE per VU1 program `vu1_hle_*.c`), disc, pacing and `main_host.c` (options). The Vita's own:
  `vita*.c` (start, saved data, dialogs, movies) and `console.c` (the settings and buttons).
- `port/gs/vita/`: the Vita's renderer, on GXM. `port/gs/shared/`: what it draws from: the GIF front end (`pcr_gif`), the
  texture store (`pcr_textures`), the GS's memory formats, the sharper letters and button pictures. `port/gs/scene/` is one
  header.
- `port/sdk/`: the PS2 SDK libraries the game links against (libgraph, libpad, libcdvd, libc/libm with PS2-exact
  results, MPEG). `port/include/`: their headers. `port/audio/`: the IOP sound side and `vita_ngs.c`.
- `port/render/`: CPU-side records for the renderer (VU1 recording, part moves for pictures between game frames).
- `port/overlay/`: the settings file (`settings.c`). `port/text/`: Holyland's own words in the discs' languages.
- `cmake/mod_hookable.cmake`: run on the patched decomp at configure; it decides how the game's code is compiled.

## Concepts that span files

- The game runs at the PS2's rates (30/60 game frames a second); at 60, pictures between game frames are drawn by moving
  the kept frame's vertices to the picture's time (`frame_interp.c`, `part_moves`).
- EE addresses stay 32-bit integers in game structs; the port maps them to host memory
  (`port/platform/ee_address.c`, `memory.c`).
- Discs (`docs/port/DISCS.md`): `port/platform/disc_release.c` picks the archive and maps the game's names to it;
  `port/platform/disc_fixes.c` makes every member that is not language the North American one's, from hashes and small
  edits made by `tools/make_disc_fixes.py`.
- The Ancient City+ (docs/port/PLUS.md): New Game Plus, Sorrow Mode (the world mirrored), Myu's Ring: `game/plus.c`,
  `port/platform/plus_ring.c`; what a game is lies in its save's option bytes 13 to 15, as the PS2 patch has it.
- Mods (`port/platform/mods.c`, `docs/port/MODS.md`): `<data folder>/mods/<mod>/files/` (whole KF4.DAT members) and
  `text.json` (messages, item and spell names), read after the disc opens. No mod plugins on the Vita.
- Saves: the save points' saves are the Vita's saved data (`port/platform/vita_savedata.c`); `game/saves.c` stands in for
  the game's card layer.
