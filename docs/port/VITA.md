# The PS Vita port

A port to the Vita, in progress. Status (2026-12-13): the game builds with VitaSDK, starts from the Vita's home screen
and plays there: the title, a new game or a save, with the Vita's buttons, sticks and front screen ("Playing", below).
Its renderer draws the menus, the maps, the creatures, the effects, the shadows, the water and its reflection, and the
screen passes (see "The renderer"), at 4:3 or over the whole screen. The menus, the title and the first map's start run
at full speed (16.7 ms a vblank); the first cave, with its fire, at about 20. The sound chip runs on its own thread into
the Vita's sound output (written and measured; nobody has listened to it yet). Saves are the Vita's own saved data
("Saves", below).
There is no menu of the port's own (the PC's F1): settings are a file.
This branch is the Vita's alone since 2026-12-19: the PC version, where this page speaks of the PC renderer, the menu (F1)
or paraLLEl-GS, is on `main`.

Not checked by a person yet: the buttons and the front screen by hand, the sound by ear, a save made at a save point.

## The order of work

1. The game's logic on 32-bit ARM Linux, its logs and geometry the same as a 64-bit build's (this page).
2. The same on a Vita with nothing drawn: does it start, what memory does it take, and how long is a game frame. The
   speed is judged here, before a renderer is written.
3. A renderer for the Vita's GPU; then the pad, sound, saves and the menus.

## Building and running for the Vita

VitaSDK in `~/vitasdk` (or where `VITASDK` says). The build makes `out/vita/kf4.vpk`, title ID HOLY00001:

```sh
cmake --preset vita
cmake --build --preset vita
KF4_DISC=<image.iso> tools/vita_emu.sh --fast --headless "--frames 600" ...   # in Vita3K
VITA_IP=<address> tools/vita_run.sh --fast --headless "--frames 600" ...      # on a Vita that runs vitacompanion
```

Everything is in `ux0:data/holyland/`: the disc image (`kf4.iso`; an image over 2 GB is read with the system's own calls,
since the C library's offsets stop there), the options (as there is no command line; a line NAME=value is an
environment variable) and `log.txt` (what the program prints). The options are two files: `args.txt` is the player's
own, read at every start; `run.txt` is read in its place by the one start that finds it, which removes it. Both scripts
write `run.txt` and print the log, so a test leaves the player's options alone.
The first `vita_run.sh` installs the app; later ones replace its program. A run that has not ended by its limit is taken for a
freeze and the Vita is restarted (vitacompanion's `reboot`: back in about 20 s with its plugins loaded, where Ensō is
installed), unless `VITA_REBOOT=0`. A crash of the graphics driver takes the Vita's network with it: the run ends with exit
code 3, and only a hand on the power button brings it back.

On the home screen the app is "King's Field IV+", as a longer name is cut short there (its title ID and data folder keep their names, so the saves
do too). Its icon, its LiveArea and the picture shown while it starts are the title's own art, which is the game's and so
not in the repository:

```sh
python3 tools/make_vita_livearea.py --iso <North American disc.iso>   # to assets/livearea/, which git ignores (--logo: PLUS.md)
cmake --preset vita && cmake --build --preset vita                    # kf4.vpk with them; without them, a plain icon
VITA_IP=<address> tools/vita_run.sh --install                         # the whole package over the app; the saves stay
```

The system takes a new name and icon only from an install, not from a replaced program. It copies the LiveArea to
`ur0:appmeta/HOLY00001/livearea` when the bubble is opened by hand.

On the player's Vita that did not happen: the app had first been installed and opened without a LiveArea, and the page
stayed the system's white one through every install over it (with VitaShell's own LiveArea files too). The home screen's
database, `ur0:shell/db/app.db`, had the value 4096 for the app at `tbl_appinfo`'s key 1363286379, which no other app there
had. Set to 0 (2026-12-19, by a one-off program on the Vita with the system's SQLite, after a copy was taken), the LiveArea
came in the next time the bubble was opened. A Vita whose first install has the LiveArea should not need it; that has not
been tried. Do not call `scePromoterUtilityUpdateLiveArea` for it: it refuses a folder, takes an archive of a format nobody
has described, and the Vita restarted itself while archives made by guess were being tried. The layout is
`port/vita/template.xml`.

After a run `vita_run.sh` starts the app again with `KF4_VITA_WAIT=1`: it draws nothing (a black screen, for an OLED) and
keeps the Vita from locking, so that the next run needs nobody there. `tools/vita_run.sh --quit` closes it, and the Vita
goes to standby by itself: do that when the runs are over. `VITA_LEAVE=1` leaves the app closed after a run. Do not edit
the script while a run of it is going (the shell reads it as it goes).

The renderer compiles its shaders on the Vita, which needs the system's compiler at `ur0:data/libshacccg.suprx` (most
homebrew set-ups have it). Vita3K needs the same file in its `fs/ur0/data/`.

What the Vita needs of its own is in `port/platform/vita.c` and behind `__vita__`:

- Game RAM is a memory block of its own, wherever the system puts it. There are no fixed addresses, so no save states
  (quick saves do not need them).
- The EE threads' stacks are cut from the first thread's own stack. The kernel ends a thread that makes a system call with
  its stack pointer outside its own stack (the dump's stop reason 0x10006); Vita3K does not check.
- A thread starts with denormals flushed and default NaNs (FPSCR 0x03000000 in Vita3K): the game's and the DMA thread set
  their mode themselves.
- No mod plugins.

In Vita3K the new game's first 2400 vblanks, with map 9 teleported to, log the same as on the Mac, byte for byte. VU1 runs
the same instructions, but the geometry's hash differs (610ed7d6dd4e17e1 for 918e9a203073d10a, which 32-bit ARM Linux also
gives). Vita3K 0.2.1 was seen to keep an old rounding mode after FPSCR changes (a division in round-to-nearest gave the
truncated result); a Vita gives the Mac's hash.

Memory, in Vita3K: 94 MB of main memory are free with the game running, after game RAM (64 MB) and a 96 MB C heap of
which 4.5 MB are used.

`KF4_TIME_VBLANKS=N` prints every N vblanks the mean time of one: the game's own work, its waits for the DMA thread, and
VU1 (needs `--stats`; the waits are complete only with `--test-dma-wait`). On an M4 Max at map 9 the game's own work is
1.3 ms a vblank. Vita3K's times say nothing about a Vita's.

### First timings on a Vita

Nothing drawn, ms a vblank (a game frame at 30 a second is two vblanks: 33 ms):

| | the game's thread, its own work | VU1 |
|---|---|---|
| the logos (sound chip only, nearly) | 16 to 17 | 0 |
| a new game's opening | 24 to 30 | 92 to 132 |
| map 9, standing at its start | 89 to 91 | 461 to 471 |

- VU1's work cannot stay on the CPU: it is the GPU renderer's.
- The software SPU2 runs on the game's thread, even with `--no-audio` (`port_audio_sync`): nearly all of the logos' time.
  It can go to the third core.
- Where map 9's 90 ms go was only measured on the Mac (its profile, the waits left out): about 60% drawing
  (`GameLoop_DrawFrame`: `Map_DrawRecords` projects and clips the map's triangles with VU0's maths in C), 10% sound, the
  rest the game's objects, creatures and collision. Most of it all is the VU0 maths (`Vu_MaddA`, `sceVu0ApplyMatrix`).
- Reading the clock takes 0.8 us there.
- These runs wrote `--log`, a line to the memory card each vblank. A run without it (nor `--input` and `--test-dma-wait`) took
  12.7 ms instead of 18.6 at vblank 201, both meant to be at 444 MHz: the game's times above are probably about 6 ms too
  high. Time without `--log` from now on.
- 444 MHz was asked for. An earlier run was 1.11 times faster from just before map 9 on: PSVshellPlus, which that Vita has,
  can set 500 MHz. `KF4_TIME_VBLANKS` now prints the clock with each line.
- The whole run (a new game, then map 9: 2400 vblanks) is the Mac's, byte for byte: its log, and the hash of every geometry
  packet (918e9a203073d10a). So the different hash in Vita3K is the emulator's.
- The program resets the system's idle timers each vblank (`port_vita_stay_awake`). A run before that stopped at vblank 2375
  with no crash dump: the Vita had probably locked, which pauses the program.

### Less work on the game's thread (2026-12-13)

The same run and options as the table above (`--log` in both), 444 MHz, ms a vblank:

| | before | after |
|---|---|---|
| the logos | 16 to 17 | 8 to 10 |
| a new game's opening | 24 to 30 | 13 to 18 |
| map 9, standing at its start | 89 to 91 | 30 to 32 |

Without `--log`: 12.6 before and 5.0 after on the logos, 23 and 11 in the opening; map 9 was not timed without it. A
game frame is two vblanks, so map 9 still needs about 62 ms (with `--log`) of the 33 there are, before any drawing. The
log is the Mac's byte for byte and the geometry's hash is the same (918e9a203073d10a).

- The VU's float maths (`port/include/port/vu_float.h`) uses the float unit in the code that always runs in the EE's
  float mode (the game's files and libvu0, `KF4_EE_FLOAT_MODE`), with the exact version for what the unit does differently
  (exponent 255, results too large). `Vu_FTransform` does a whole matrix times a vector. NEON only checks the operands'
  size: its maths always rounds to nearest.
- `vu_float_test` compares both versions. `-DKF4_VU_FLOAT_CHECK=ON` compares every operation while the game plays (slow).
- The float mode must be set for any new code that gets `KF4_EE_FLOAT_MODE`. Code in the host's mode must not have it.
- The software SPU2 no longer decodes a block again when the voice's last decode read the same block and history
  (`cmake/ico_audio_edits.cmake`): 95% of the silent voices' decodes. Not decoding silent voices at all is wrong: a write to
  ENVX makes a voice sound again with no key on, and `ico_spu2_render_crc` catches it.
- The SPU2 still runs on the game's thread. `KF4_SKIP_VU1=1` runs no VU1 program, to time the rest sooner.
- An inline assembly operand with a missing `&` passed `vu_float_test` and the `arm32-linux` build's tests, and crashed on
  the Vita and in the `KF4_VU_FLOAT_CHECK` build, where the compiler chose other registers. Run both before trusting any.
- `KEEP_APP=1` runs the app already on the Vita. Leave it out after a build.

### A second round, and what is left (2026-12-13)

Map 9 without `--log`, 444 MHz, the game's own work in ms a vblank (`KF4_SKIP_VU1=1`, so a run is 3 minutes): 26.5
before, 20.1 after. The logos went from 5.0 to 3.4. With `--log` and VU1 on, map 9 is 23 to 26 (90 at the very start), and the
log and the geometry's hash are still the Mac's.

| | ms a vblank |
|---|---|
| `-O3` for `-O2` (both 32-bit toolchain files; `-marm` made no difference) | 1.6 |
| the reverb's filters in NEON, and the SPU2 compiled with `-O3` (`cmake/ico_audio_edits.cmake`) | 1.4 |
| the search for triangles to cut (`port/include/port/clip_quick.h`), and `sqrtf` by the float unit (`port/sdk/libm_ps2.c`) | about 3.3 |

Where map 9's 20.1 ms go now:

| | ms a vblank | |
|---|---|---|
| the SPU2 | 4.8 | on its own thread in play; on the game's only on the game's clock (`--fast`, `--input`, `--no-audio`) |
| `ModelScreen_CutClippedTriangles` | 4.3 | cuts up triangles the GS could not draw; a renderer that clips does not need it |
| the rest | 11 | many functions, none above 1 ms |

So about 11 ms a vblank, 22 of a game frame's 33, should be left for the game's thread with sound and cutting gone. That
is a sum, not a measurement, and the renderer's own CPU work comes on top.

- A block of vertices is skipped when an approximate projection, with a bound on its error, shows that none of its triangles can need cutting:
  73% of them. With `KF4_VU_FLOAT_CHECK` the exact search runs anyway and a cut in such a block ends the program.
- GCC makes scalar code of NEON's float comparisons (no `-funsafe-math-optimizations`): the first version was slower than the
  code it replaced. Compare outside the loop.
- The PS2's `sqrtf` rounds to nearest, unlike everything else there.

**The profiler**: `cmake --preset vita -B out/vita-profile -DKF4_VITA_PROFILE=ON`, build `kf4.vpk` there, run it with
`VITA_BUILD=out/vita-profile tools/vita_run.sh KF4_PROFILE_FROM=<vblank> ... > out.txt`, then `tools/vita_profile.py out.txt
--ms <ms a vblank>`. The game's functions note that they started or returned, and a thread on the third core looks every 0.1 ms
which one it is. It adds about 1.5 ms a vblank. Platform code counts for the function that called it, and a function inlined into
another can show as `__call_exitprocs`.

## Playing

A start from the home screen with no `args.txt` plays the game: the title, sound, saves in the Vita's saved data.

- **Buttons** (`port/sdk/libpad.c`, `vita_read`; `game/console_controls.c`, `game/key_page.c`): the Vita's buttons
  are the PS2 pad's of the same name (L and R are L1 and R1), both sticks are read, and the front screen is not
  (`KF4_VITA_TOUCH=1` reads it as before: its corners L2, R2, L3, R3, its middle held the quick saves). In play the
  sticks walk, turn and look (twin-stick, on by default here) and each button does one thing, as the game's Key Config
  page (the System menu's and the title's Configuration, redrawn for a console) sets it, in `settings.json`'s
  `vita_buttons`: Attack Square, Magic Triangle, Event Cross, Run L (held), Quick Turn R (half a turn in nine game
  frames, eased), Menu Circle, Shortcuts 1 to 4 the d-pad's Up, Right, Down, Left, Shortcut 5 Select (the game's own
  shortcut); Start pauses. A button chosen for an action that has one already swaps with it. The game's own button
  settings are set from these each frame of play (a save loaded writes its own over them); the walking buttons keep
  the game's usual bits unless an action has one, so the game's other screens read them as before. Run, Quick Turn and
  Shortcuts 1 to 4 the port does itself. Only with twin-stick on, so a pad script (twin-stick off) plays as the PS2's.
- **Shortcuts** (`game/shortcuts_hud.c`, the hands mod's hotkeys, `port/include/port/hands.h`): five, kept with each
  save as the hands mod keeps its hotkeys (on by itself on a console, its weapon and spell hands unused). On the
  equipment screen Cross on a Shortcut row's item opens the "Put in" box, its lines named by their buttons; Shortcut
  5 is the game's own shortcut. In play a see-through d-pad at the bottom left (short wide arms, as the Vita's own, at 85% of the HUD's size), each of its four arms a box (pointed
  to the pad's middle, a small gap between them), holds Shortcuts 1 to 4: the picture (the menus' models, as the hands
  mod's cards) in the arm's outer part, an item's count in the narrowing inner part; a box at the bottom right with
  "SELECT" over it (the game's brown; with a mod's sheet of buttons, Select's own glyph under the box at its right,
  1.5 times the sheet's, the box raised by it) holds Shortcut 5. A picture is dimmed when none are left; a box glows when used.
  A shortcut put on another button in Key Config shows that button's glyph (the menus' sheet of buttons, block 12 of
  `menu/menu.tmx`, read from the disc; Select, which has none, as its word) at its arm's end or over its box; with the
  buttons as they come there are none. They grow with the HUD size (1x, 1.2x at 1.5x, 1.4x at 2x). Their
  outlines are two of the screen's pixels wide at the smallest (2026-12-19; one unit of the HUD was about one, and broke up). Key Config shows
  L and R with the game's own L1 and R1 glyphs.
- **The shortcuts' pictures** (2026-12-20): the d-pad and the Select box are drawn from the project's own art, not in the
  repository: `tools/make_hud_art.py assets/shortcut-art` makes `assets/hud/{dpad,select}.png` and `*_flash.png` of it,
  packed at configure as `app0:hud` (a new one needs `tools/vita_run.sh --install`). Without them, plain boxes. The d-pad's
  are 112 x 136 and the Select box's 64 x 96, a pixel for each of the HUD frame's texture's (`gage.tx2`, 256 x 128 drawn
  at 218 x 90); the `_flash` ones are the panels alone, which light up when a shortcut is used. Drawn as the HUD's frame
  is: bilinear, at its colour, 0x5A of 0x80, and as far from the edges. `KF4_HUD_ART=<folder>` reads them from elsewhere;
  a folder that is not there gives the boxes.
- **Modern controls off** (the title's Settings, Modern Controls; `"controls": {"twin_stick"}` in `settings.json`): the
  PS2's controls, with the game's own buttons (the shoulders step, the right stick looks). The
  d-pad walks and turns, shortcuts 1 to 4 do nothing, and the HUD shows neither the d-pad nor the Select box. Select is
  still the game's own shortcut.
- **Gyro aiming** (the title's Settings, Gyro Aiming, on at first; `"controls": {"gyro_aim"}`; `port/platform/gyro.c`,
  `Hands_GyroAim` in `game/hands.c`): while a weapon that shoots is drawn (a bow drawn back, a crossbow loaded: its
  second step, Attack held), the console's turning turns the view too, one for one, as the mouse's turn is added in
  Player_Move; it stops as Attack is let go. The camera's stick and Attack are under the right thumb. Left and right is
  the turn about the world's up (against the accelerometer's gravity, smoothed), not the console's own axis, so it is
  the same however far back the screen is tipped; up and down the turn about the console's x, its top tipped back
  looking down (as a flight stick does: the player's choice). Sorrow Mode turns it left
  for right as it does the sticks. The sensor reads exactly 0 still (Sony's library corrects its drift). Off under a
  pad script; `KF4_GYRO_TEST=1` has it on there too and writes each turn and the gravity to the log.
- **Loading screen** (`port_loading_begin`/`_end` in `port/platform/console.c`, `loading_vblank` in `vita_gs.cpp`):
  while the game loads with nothing on the screen (the start, a save loaded or a new game begun, the way back to the
  title) the Idol of Sorrow (its menu model's picture, the statue's middle half) stands at the bottom right of the
  frame, fading in after 0.3 s and rising and falling in brightness every 1.6 s. The game's vblanks stop while it
  loads, so the DMA controller's thread draws it when it has no work (`port_gs_idle`), about 60 times a second; loads
  that follow one another within 0.25 s are one. Warps are the game's own (a fade to black and back) and show nothing.
  `KF4_VITA_LOADING_LOG=1` logs it, `KF4_VITA_LOADING_SHOT=1` writes the screen as it draws (`shot_9000_<i>.raw`).
- **The start**: from the home screen to the game's first code takes 0.75 s. It took 11.6 s while the data fixes for
  the other releases' discs (`port/platform/disc_fixes.c`) read and hashed their 48 members, about 100 MB, on the
  North American disc too, where none can apply; they are now left out there (an European or Japanese disc still
  takes them: those 10 s are left to do, a list of the members' hashes kept beside the disc would do).
- **Settings**: `ux0:data/holyland/settings.json`, the other hosts' file, read by a start with no pad script and
  written with the defaults when it is not there; edit it by hand (there is no menu). The Vita's own defaults: the
  picture 16:9 (`"widescreen": "off"` for 4:3 with bars), the sky `"modern"`, twin-stick on. What only a PC has (the
  window, the presenter, the screen shaders, key bindings) is read and ignored.
- **Leaving**: the PS button, then closing the app.

## Saves (2026-12-14)

**The system's screen of saved data** (2026-12-15, `port/platform/vita_save_dialog.c`): a save point's save and the
title's and System menu's load show the Vita's own list (sceSaveDataDialog) in place of the game's three saves, so there
can be up to 100 (`PORT_SAVE_SLOTS`). Saving lists "New Saved Data" (the first free slot) and every save, the newest
first; then the system's overwrite question, its "saving" message while the save is written, and its "complete" one.
Loading lists the saves, shows "loading" and the game loads it as after a card's load (no save: the system's "no saved
data"). The game's screens open as before and, as they open, hand over (`Saves_SystemScreen`, game/saves.c; patched in
ui/trade.c's `SaveScreen_UpdateCardSelect` and ui/menu_screens.c's `Menu_UpdateCardSlot`), then leave as Circle would.

- The SDK has no header for the dialog: its types are in vita_save_dialog.c, as the system takes them (the layouts
  the Vita3K emulator has).
- While it is up the game's thread waits a vblank at a time; the renderer copies the picture that was on the screen
  into the buffer that is not, the system draws its dialog there (`sceCommonDialogUpdate`) and that buffer goes on
  the screen (`dialog_vblank`, `vita_gs_dialog`). `KF4_VITA_DIALOG_SHOT=N` (a test) writes its picture after N
  vblanks to `dialog.raw` in the data folder (1024 pixels across).
- That picture's 2 MB are a memory block of their own (`kf4_dialog`), made once and kept, not the C heap's: after 35
  minutes of play the heap was 90 of its 100 MB and in pieces, the 2 MB could not be found, and the game waited on a
  dialog that never came (2026-12-20). Should even the block fail, the dialog is drawn over black.
- A slot's words are UTF-8 (the SDK's header has them as 16-bit characters): the builds before wrote them as 16-bit
  characters, which the list showed as their first letter; a start describes those slots again (their date then
  the start's). A slot with no save in it is not listed.
- The spinning "saving"/"loading" message is closed (`sceSaveDataDialogSubClose`) before the next page: without it
  the system refuses the "complete" message (0x80020410) and the spinner stays. After a load the title's and System
  menu's screens are told the load happened (`card_screen_state.save_loaded`), as their own list does.
- The system's dialogs leave the controller read without its sticks (mode 0, buttons only: no walking or looking
  after a save or a load, or after the load list was only opened): as each closes the sticks are read again
  (`port_pad_vita_sticks`, port/sdk/libpad.c; the log says "[pad] the sticks read again").
- A script cannot press the system's buttons: `KF4_VITA_DIALOG_SLOT=N` (a test) skips the list as if slot N were
  chosen (on the load screen it loads it), and `KF4_VITA_DIALOG_FINISHED=1` shows the "complete" message after a
  load too.

The saves are the Vita's own saved data (`port/platform/vita_savedata.c`): `savedata0:`, which the system
keeps in `ux0:user/00/savedata/HOLY00001`, one of the system's slots a save, so the Content Manager copies them as an
official game's. The files are the PC's
(`port/include/port/save_files.h`): `saveN.kf4save`, with `saveN.kf4save.bak`, the save it replaced.

- **Written by the system's save call** (`sceAppUtilSaveDataDataSave`), which replaces the files it is given whole or not
  at all: a plain write into `savedata0:` is refused (0x80010001). They are read as plain files. Each slot's title,
  place, level, HP, MP, gold and play time are set from the game's record of the save (the place from `font.txc`; with a
  language whose letters are not the English font's, "Save N"), for the system's own screens.
- **For a PC**: each save is copied to `ux0:data/holyland/export/` as it is written (and at a start, when the copy is
  missing). A save put in `ux0:data/holyland/import/` (`save1.kf4save`, 2 or 3) replaces that save at the next start;
  the save it replaces goes to `export/saveN-replaced.kf4save` first, and the file is renamed `.imported`.
- **From a PS2** (2026-12-19, `port/platform/import_saves.c`): a memory card's file put in `ux0:data/holyland/import/`,
  under any name (PCSX2's `.ps2`, the `.mcd` of a MemCard PRO or PSxMemCard Gen2, with or without the ECC bytes; or a
  PCSX2 folder card), is known by its first bytes, and while one is there the title's menu has a fifth choice, **IMPORT
  PS2 SAVES**. It brings in every whole save of the North American game, each into a free slot: none is replaced, and one
  that is already here, the same to the byte, is left. A box of the system's says how many came in, or what is wrong with
  the card. Their place in the system's list reads "Village Ruins (imported)", with the picture of their map's save point,
  dated when they were imported (so first in the list), until the slot is saved over. A card that gave all it had is
  renamed `.imported`, and the choice goes. The folder is made by the first title screen.
  - The choice's picture (`game/title_import.c`) is put together from the letters of the disc's own four; the V and the 2,
    which they lack, are drawn. A disc with other title pictures has it in the game's font (not yet seen on one).
  - `KF4_VITA_BOX_CLOSE=N` (a test) closes the box after N vblanks.
- **The saves of the builds before** (`ux0:data/holyland/saves/`) are copied in once, into the slots that are empty, and
  left where they are, with `MOVED.txt` beside them saying so (it marks the move as done).
- `--saves DIR` still names a folder of files (the tests' `--saves none`: no saves).
- **No memory card notice** (2026-12-15): the game's check of the two card slots as it starts (`Menu_UpdateCardCheck`,
  ui/menu_screens.c) asks about a missing card when the first slot has none, which here is when the saved data cannot
  be opened, and every test run's `--saves none`. On the Vita it is told the first slot is there and the second
  empty, so it goes on to the title with no question.
- **A load from the System menu** (2026-12-15) ends the menu as soon as the system's screen closes (`Menu_UpdateSystem`,
  ui/menu_screens.c: the menu's last step, as Quit), for the load to go on; it was left on the menu's first page, and
  the load went on only once the player left it.
- **Each save's picture** is its save point's: see "The save points' pictures".
- **Suspend** (2026-12-21; `port/platform/suspend.c`, `game/extras.c`, title.c in ui.patch): the System menu's last
  line. It writes a quick save to `<data folder>/suspend.kf4quick` and asks for an exact state beside it
  (`suspend.kf4state`), waits until the state is written or refused, and goes to the title, where **RESUME** is the first
  choice, and the chosen one, while the file is there. RESUME loads it (the state when there is one, else the quick
  save's image), pauses the game on its first frame (the game's own pause, `GameLoop_UpdatePause`), and removes both
  files. A Vita has no exact states (game RAM cannot be at a fixed address there, above), so on it the game comes back
  from the quick save: where the player stood and faced, what they carry, the map's creatures and items alive or taken,
  but not a creature's place in a fight or the time of an effect. With seven lines the System menu's lines are 45 apart
  from 72 (the game's five are 50 apart from 80), so the last stays above the hints. `KF4_SUSPEND=1` shows it on a
  computer.

**The Auto-Upload warning** (`port/platform/vita_dialog.c`): PS Plus's Auto-Upload may send saved data to PlayStation
Network storage, and this is not an official title. With a PSN account on the Vita, a start shows, before the title, the
system's message box: "If PS Plus Auto-Upload is turned on, saves may be sent to PlayStation Network storage. This game
is not an official PlayStation Vita title. Uploaded data may be rejected, and could even result in a ban." Its buttons:
**Proceed** (again at the next start), **Turn Off Auto-Upload** (where it is, Settings > PS Plus > Auto-Upload, then
Settings opened; again at the next start), **Don't Warn Me Again** (`"vita": {"upload_warning": false}` in
settings.json).

- Whether Auto-Upload is on is not known to the game, so the text says "if": the registry, where the setting would be,
  is closed to an application like this one (every `sceRegMgrGetKeyStr` gives 0x80010058, even the system's language),
  and the owner's Vita has no PS Plus to look for it. Whether there is an account is the PSN library's
  (`sceNpManagerGetNpId`), which answers offline.
- The box is drawn by the system into buffers of the warning's own, before the game's renderer starts; GXM is let go
  (`sceGxmTerminate`) before the renderer takes it again.
- A scripted run reads no settings and shows no warning; `KF4_VITA_UPLOAD_WARNING=N` (a test) shows it, saves its
  picture after N frames to `warning.raw` in the data folder (960 by 544, RGBA) and closes it.
- Not tried: Settings opened by **Turn Off Auto-Upload** (`sceAppMgrLaunchAppByUri`, `settings_dlg:`), which needs a
  person at the Vita.

## Movies (2026-12-15)

A mod's `movies/<NAME>.mp4` (`KF4OP`, `KF4ED`, `KF4STAFF`: the disc's `<NAME>.PSS`) plays in place of the disc's movie,
its picture and its sound both, on the Vita's movie player (sceAvPlayer: H.264 and AAC on the media hardware, on its
own clock), to the file's own end (`port/platform/vita_movie.c`); with widescreen off, `<NAME>-4x3.mp4` where there
is one (either name serves when it is the only one). Without one, or if the player cannot start it, the
game's own movie plays as before. The owner's 16:9 and 4:3 sets (made from 1280 by 720 and 1280 by 896 masters) are game
data, never in the repo; both are the mod `widescreen-movies` on their Vita, the 4:3 files as `<NAME>-4x3.mp4`.

- **The game's player does not run**: gfx/movie.c's `Movie_Play` calls `port_movie_replace_play`, which plays the
  whole movie a vblank at a time (`sceGsSyncV`, so the game's display goes on) and returns 1; the PSS is not read and
  its sound not played. START, where the game lets it skip (the opening: `Movie_PollSkip`), stops the player, from
  the start (the game's own waits for its eleventh decoded picture, a moment in).
- **The picture**: the renderer (`movie_over` in `vita_gs.cpp`) takes the player's newest at each vblank and draws it
  over the whole screen, its shape kept (within 2% of the screen's it fills it), black beside or above it (drawn: a
  YUV texture repeats its edge past it rather than giving the border's black), and no bars beside the 4:3 frame in
  that scene. The player gives YUV 4:2:0, U before V (GXM's `YVU420P2`), made colours by the texture unit with BT.709
  (`CSC1`): within 0.2 of 255 of ffmpeg's BT.709 colours on the screen; its pictures are bit for bit ffmpeg's.
- **The size**: the player gives pictures padded to whole macroblocks and their padded size (726 by 544 as 736 by
  544, 960 by 540 as 960 by 544); the size shown is the video track header's (`tkhd`), which is also how an
  anamorphic file's shape is known.
- **The sound**: a thread takes the player's (AAC frames of 1024) and puts it on a sound port of its own, at the F1
  volume (`port_audio_device_gain`) and the game's for the movie; silent with `--no-audio` or `KF4_VITA_AUDIO_SILENT`.
- **Memory**: the player's pictures are in video memory, else the main memory's physically contiguous part (18 MB
  at most for 960 by 544, 4 pictures out); what it lets go while the GPU may still read it is freed by the renderer
  after waiting for the GPU (`port_vita_movie_released`), as the movie ends on the game's thread, the renderer's too.
- **Checked** on the owner's Vita: the 16:9 opening whole (2772 pictures, 92.4 s of sound, 16.7 ms a vblank), the
  16:9 ending and staff roll whole in the opening's place (4420 pictures, longer than the disc's 2772, and 2250), a
  START skip (memory back as it was), the 4:3 opening (726 wide, centred). Not checked: a person watching with sound,
  the ending reached in play (the same call, with no skip).
- **The credits black after play (fixed 2026-12-19)**: the disc's movies are uploaded where the game's second screen buffer
  was (FBP 140), so a picture goes through that buffer and is read back from it. `surface_bind` kept its textures by the
  buffer's number; pictures between frames swap the memory under a number (`begin_scene`, `swap_world`), and the read was of
  another buffer. The memory is now part of the key.
- `KF4_VITA_MOVIE_DUMP=N` (a test) writes picture N as the player gave it, YUV, to `movie_<NAME>_N.yuv` in the data folder.

## The renderer

`port/gs/vita/vita_gs.cpp` (library `kf4_vita_gs`, behind `port/platform/gs_api.h` like the others; `port/platform/gs.c`
starts it when the build has it). It is GXM directly, 960 by 544, the game's frame 726 pixels wide in the middle. Like the
scene renderer it reads the GS's packets with `GifFrontEnd`, takes textures from `TextureStore` and the native draws from
`port/render` (`rd_fetch`), all on the DMA thread. Shaders are Cg text in the file, compiled on the Vita by vitaShaRK and
kept in `ux0:data/holyland/shaders/`.

Drawn: the GS's own triangles and sprites (the menus, the HUD), and native draws of program 0x000 (the maps' records and
objects, the sky) with their lights, point lights and fog. With this renderer every native kind is on, so VU1 emulates
nothing, and the game leaves out the CPU's cutting of near triangles (`port_native_clips`, `patches/game/map.patch`): the
GPU clips.

Skinned models (program 0x280: creatures, people, the player's arm and weapon) are drawn too, since 2026-12-13 ("The
skinned models", below).

Also drawn, since 2026-12-13 ("The rest of the picture", below): effects (0x700), shadows (0x5A0), the weapon's
trail, the buffers the game draws into and reads as textures (scrolling textures, the water's reflection, a frame's
copy), the water, the screen passes (brightness, tint, fills, the fade), pictures uploaded into a frame (logos, loading
screens), and the 16:9 picture.

Not drawn yet, each counted in `--stats`: points and lines, mipmaps, flat shading (drawn smooth), two of the alpha
tests. Not met in any run yet, so not checked: the weapon's trail, the heat haze and the other screen effects that read
a frame, movies.

### The rest of the picture (2026-12-13)

- **Buffers the game draws into**: beside the three screens the renderer keeps a buffer for each place of the GS's
  memory the game draws into (`surface_of`: 128 by 128 for the scrolling textures, 256 by 256 for the reflection), and
  a texture read from such a place is the buffer itself (`source_surface`, the shaders' `SURF`: its alpha is kept as
  twice the GS's). Draws for a buffer whose scene is not open are held and drawn when it opens (GXM has one scene at a
  time). A draw that reads the frame it is drawn into reads a copy made then (`copy_surface`); so does the game's copy
  of a frame by BITBLT.
- **Water** (the game's ripple program, 0x10001): its strips are made on the CPU into the GS's own packets, as the
  game's VU1 program makes them, and culled by each mesh's box. A map draws its water's surface mesh after the strip in
  the same plane; on the GS both have the same Z, so the strip's is lowered by 16 here.
- **The reflection**: the mirror image is cut at the water by a clip plane (second copies of the vertex programs with
  `CLP0`: `mirror_cut`), as the PC renderers do. Drawing the mirrored world costs as much as the world, so it is left
  out while its water is not seen (`reflection_unseen`): when no water triangle's box reached the frame for three shown
  frames, or when the chip says so. For the second the water's batches are drawn again, writing nothing, under GXM's
  visibility test (index 1 with the depth test, 2 without; the bars beside the picture at index 3 prove the chip
  counted), and the answer is read when the scene is done. They are drawn again before the first draw that writes its
  depth over whatever is there (the depth cleared before the arm), or at the scene's end, and for the depth test as a
  copy 48 above the water's surface (the strips are 16 below it). Until 2026-12-21 they were asked at the scene's end,
  of the cleared depth, at the strips' own Z: the answer was all or none, and the reflection was left out with its
  water in front of the eye and flickered as the camera moved (the Heart of the Forest's pool, map 14).
- **Uploads named**: a texture is known by the names of the uploads that own its blocks. An upload of a block the port
  named is that; any other is named by a hash of its bytes, whatever its size (four 32-bit sums side by side: a Vita
  multiplies 32 bits at a time), and a large one's bytes sent again a moment later are kept, not copied. Before this
  the maps' textures loaded at their start went to the texture store at every use: 15431 resolves in a run for 157 now.
- **Pictures uploaded into a frame** (`frame_upload`): a PSMCT32 upload as wide as a frame, into a frame's memory, is
  drawn over that frame's buffer, which stays what the GS's memory holds there; so a logo or a loading picture is shown,
  and the fade from the title to the first loading picture, which reads it as a texture of 1024 by 1024, reads the
  buffer.
- **16:9** (`--widescreen`, or the settings'): the game draws its frame for a 16:9 picture and squeezes its 2D
  (`port/platform/gs.c`); the renderer only shows the frame 960 pixels across. The squeeze works on a copy of each feed;
  on the Vita the copy is made as the feed is read, without the IMAGE data that gets a name
  (`pcr_known_uploads_rewrite_from`), since copying a full map's 10 MB of textures a frame took half as long again as
  the frame. On every host a feed that is all the data of an IMAGE tag met earlier is no longer copied.
- **The King's Map** (2026-12-17; `KF4_FX=mapview=5` on map 29): until 2026-12-19 ("The menus' models drawn whole") it
  drew the maps around as primitives, about 11,000 triangles at map 29, more than one block of primitives' memory (1 MB) holds. What came after the
  block's end was not drawn: part of the map, its gold tint, its frame and its panel. The memory now grows by blocks
  while a scene needs them and gives them back after (`take_prims`). Its second picture is blended by the frame's alpha
  (ALPHA 0x54, the game's only one), which `gs_blend` took for the source's. With widescreen its frame is squeezed as
  its panel is, so that the ring is round, with black beside it (`MapViewer_CoverKingsMapSides`, on every host).
- **The textures' memory** (32 MB) full: everything kept is let go between two scenes and kept again as it is drawn.
  The menus draw one field while the other is shown, so a scene is open at every vblank there: after three vblanks the
  open scene is ended for it.

Speed, `--fast --no-audio` with a new game's pad script, ms a vblank (16.68 is full speed):

| | 4:3 | 16:9 |
|---|---|---|
| the title screen (a plain start, with sound) | 16.7 | 16.7 |
| the first map's start (vblanks 1000 to 1800) | 13.2 to 17.3 | 13.7 to 17.3 |
| the first cave, map 9 place 0 (vblanks 2000 to 2400) | 30 to 35 (20 since the mirrored world is left out by the game, below) | 30 to 34 |

Of the cave's time the DMA thread's renderer was 19 ms a vblank (8.5 ms of native draws a scene, 1.5 scenes a vblank) and
the game's thread 33, with the mirrored world still handed over by the game (354 native draws a vblank) and then left out.

**The mirrored world left out by the game** (later the same day): the renderer tells the game at each vblank whether the
reflection's water was in sight (`vita_gs_water_unseen`, `port_reflection_unseen`), and `GameLoop_DrawFrame`'s mode 2
(`patches/game/core.patch`) then only clears the reflection's buffer. The cave without `--stats`: 26.7 ms a vblank
before, 20.1 after, the same picture. Only drawing is left out: with `KF4_REFLECTION_SOURCE=always` (any host) the
game's log of a run through map 9 is the same byte for byte. `KF4_REFLECTION_SOURCE=0` turns it off. Not done: drawing
every other game frame.

### Memory across maps, and the menus' two fields (2026-12-13)

- **The heap ran out after about twelve maps** loaded one after another (`tools/vita_tour.py`). Nothing leaked: three
  stores, each inside its own limit, were together more than the 96 MB heap. The meshes parsed from the game's blocks
  (`port/render/render.cpp`) stay 600 game frames after their last use, and twelve maps' were 25 MB; the copies of
  upload blocks kept to name them (`known_uploads.cpp`) were allowed 24 MB; the texture store has 16. Now: past 8 MB the
  meshes stay 96 frames, the upload blocks have 12 MB, and the heap is 112 MB (46 MB of main memory were free). The same
  twelve maps end at 67 MB. `KF4_VITA_GS_MEMORY=N` prints what holds the heap every N scenes; an allocation that fails
  prints it too, and `[fatal] out of memory`, which ends `tools/vita_run.sh`'s wait.
- **The menus shook**: the title and the menus are drawn as fields, every other one half a line higher
  (`sceGsSetHalfOffset`), which shown one after the other is 1.2 of the Vita's lines up and down. Both fields are drawn
  at the upper one's place (`steady_fields_`; `KF4_VITA_GS_FIELDS=1` for the game's places): two frames in a row of the
  title are now the same picture.
- **Saving a frame** (`--dump-frames`) stops the game for about a fifth of a second on a Vita: a run that saves many in
  a row jerks, and its timings mean nothing.

### Every map (2026-12-13)

`tools/vita_tour.py` loads a made-up quick save at each map's start, on the Vita and on this computer, and puts the two
pictures side by side (`VITA_IP=<address> tools/vita_tour.py --out <folder outside the repository> --disc <image>`; on
macOS `--exe out/macos-clang/kf4`). All 64 maps load one after another, the heap staying near 63 MB, and the
pictures are this computer's: a mean difference of 0.6 to 2.7 of 255 a channel against paraLLEl-GS (the first 22 maps)
and the PC renderer (the others); map 35's lava floor was the next map's
(4.6: "The flowing lava, drawn over in its own frame"). What the tour found:

- The heap running out, above.
- **Map 29, under water, was black.** The game copies its frame to 0x2BC0 and draws it back through a wobbling grid
  (`GsDraw_CopyFrame`, also the MP drain's tint and a map change's fade). The copy's TRXPOS has bit 60 set, the order
  the pixels are copied in, and the renderer took only a TRXPOS of 0 for a frame's copy: the grid read memory nothing
  had been uploaded to. `--stats` counts the copies of a frame it does not make.
- **Map 38 (The Dark Sanctuary) was garbage, and a quick load asked for there never ended**, on the Mac as on the Vita.
  Its start shows a message picture ("Nobody may pass here until the Dark one awakens..."), as every sign in the game
  does: `Splash_BuildImagePacket` builds the picture's upload 0x80000 into `file_load_buffer` and rounds the palette's
  packet up to 16 bytes **by its address**. The PS2's linker has that buffer on a 64-byte boundary (0x249680); a
  compiler for ARM puts a `char` array anywhere, and here it was 8 bytes off one (x86-64 puts a large array on 16
  bytes, which is why Linux and Windows never showed it). So the palette's packet came 8 bytes late, the DMAC started
  the transfer 8 bytes early (it drops an address's low four bits), and path 2 read what followed the picture as a tag
  of 19589 loops and took everything after it for its data: the PC renderer showed black, the Vita's drew the garbage,
  paraLLEl-GS did not come back from it, and the next load's `sceGsExecStoreImage` waited for a FINISH that had been
  taken as data. The buffer has its alignment now (`patches/game/core.patch`, `core/load_buffer.c`), and the DMAC says
  so when a tag names an address off a quadword (`[dma] channel N: the tag at ... names ..., which is not on a
  quadword`): that is a global the game means to be on 16 bytes, to be given the alignment in a patch. None was said
  through the title and maps 0, 14 and 37 to 40 after it; the menus and the rest of the game were not watched for it.
- The Mac's scene renderer makes no pipelines in a headless run (`Failed to create graphics pipeline`): the tour's
  reference is `--renderer pc`, or `gs`.

The time a vblank in the tour's sheets is taken over the 50 vblanks around each picture, with the map's load in some:
the slowest starts (maps 0, 8, 9, 98, 110: about 30 ms) are worth timing on their own.

### What the game does to the GS's memory, and what that costs a Vita

- At map 9 the game sends 128 uploads a frame, 10 MB: texture packs of up to 458 KB swapped in and out of the same
  places. `TextureStore` takes 0.6 ms an upload and 0.3 ms to find a texture there.
- So the renderer keeps what each block of the GS's memory holds as a token: an upload the port has a name for
  (`known_uploads.h`), or a small one by its bytes, gives its blocks a token; an upload over blocks that hold its token
  already is dropped; a texture is known by its blocks' tokens and its palette's, and found again in a table
  (`by_content_`). The store is given the uploads, in their order, only when a texture not met before is drawn.
- TEX0's palette load (CLD 2 and 4 with CBP0, as the game uses them) is kept as owed in the same way.
- A map's water scrolls its texture with copies inside the GS's memory: the texture sent again, copied whole to a spare
  place and back in two parts, a pixel further each time (map 9: six copies a frame). The store makes a copy as a read and
  an upload: 3 ms each. A copy whose source is known by tokens is now kept like an upload, named by what it reads.
- A 16-colour palette is an upload of 8 by 2 pixels, a part of a block. It is named too, when what the block held is known;
  a second upload to the same place stands on what the block held before the first.
- On the Vita `KnownUploads::same_bytes` checks an upload's bytes against its name's only now and then: once in 128
  names, 16 bytes at 16 places, and all of it every 64th of those looks (every 16th cost map 9 1 ms a vblank). **Not
  exact**, unlike every other host.
- On the Vita the game's code asks for a model part's meshes through `rd_meshes_from_blocks` (`port/render/render.cpp`;
  on other hosts it is the loop over `rd_mesh_from_block` it replaced, and exact). There a part's list of meshes is
  kept, and given again while the sum of its blocks' first 0x80 bytes (the GS words the game's code writes) is the
  same; one frame in 8, and for 64 frames after a change, every block is looked up by its hash as elsewhere. **Not
  exact** either: a change deeper in a block is seen up to 8 frames late. `KF4_ND_LISTS=0` looks every block up at
  every call. It takes 1.7 ms a vblank off the game's thread at map 9, which does not show in the vblank yet (below).
- The draw records keep 8 frames on the Vita (`SLOTS`, `port/render/render.cpp`), not 128: a frame's are 350 KB.

### Timings (2026-12-13)

Map 9 standing at its start, the pad script, sound chip on the game's thread, ms a vblank (16.7 is full speed). The
clock was not read in these runs (PSVshell can change it).

| | ms a vblank |
|---|---|
| the first version that drew the map (every upload through the store) | not timed by vblank: the DMA thread needed 84 ms a scene, and a run of 3100 vblanks took 230 s |
| uploads and palettes kept by token | 39.6 (the run 117 s) |
| the hash of the models' blocks in NEON (`hash_bytes`, 32-bit ARM) | about 35.5 |
| that hash one frame in 8 (2.4 MB a vblank were hashed) | 33.5 |
| copies inside the GS's memory kept by token | 26.7 |
| 16-colour palettes named | 26.7 (map 22: 28.7 to 25.5) |
| an upload's bytes compared whole every 64th look, not every 16th | 25.4 |
| the program's locks and shared counts made real ("Two threads, and a C++ library that saw one") | 27.2 |
| a lock that spins for the frames' draw records (`SlotsLock`) | 26.1 |

These are runs with `--stats` and `--fast`: the timers of `--stats` read the clock some thousands of times a vblank and
cost about 3 ms of it. At real speed without `--stats`:

| | ms a vblank |
|---|---|
| the last row above (the sound chip on the game's thread, as in every test run) | 23.2 to 23.8 |
| the sound chip on its own thread ("Sound") | 17.4 to 18.2 |

The menus run at full speed. The opening's logos do not (40 to 80 ms: whole pictures uploaded each frame, through the
store).

Where map 9's time goes (a trace of both threads' events, 2026-12-13; with `--stats`, a game frame of two vblanks took
49.4 ms). The two threads work one after the other for a part of each frame:

- The game's thread sends a frame's VIF1 chain and builds the next frame meanwhile (about 32 ms). The DMA thread needs
  38 ms for the chain: about 20 of them in the renderer, 3 naming uploads, 6 in VU1, and 9 in the rest of the hand-off
  and of VIF1. The game's thread then waits about 6 ms for it in the game's own loops (`Packet_WaitForSend`, `Packet_SwapBuffers`, which poll the channel).
- Then the game's thread waits for two vblanks, and with the sound on the game's clock each of them renders the sound
  chip first: 2 times 5.5 ms during which the DMA thread has nothing to do. Only then is the next chain sent.

So a frame is the DMA thread's 38 ms plus 11 ms of sound and vblank handlers on the game's thread, and what the game's
thread saves while it builds a frame does not show: four such changes measured no gain. What shows: the sound chip on
its own thread ("Sound", below: 6 ms a vblank), and anything off the DMA thread's 19 ms a vblank.

Tried with no gain: the game's thread and the DMA thread each put on its own core (they are not on the same one), the
mesh look-up reading less memory (the head kept in the cache's entry, one look-up by id for a draw), and the parts'
lists above.

Checks: the pictures at vblanks 650 (a menu) and 2300 (map 9) stayed the same byte for byte through all of the above; the
menu's picture looks as the Mac's does (compared by eye). A run with `--headless` (no renderer) still gives the Mac's log and geometry
(918e9a203073d10a). On the other hosts, whose shared code changed too (`rd_meshes_from_blocks`): the Mac's tests pass,
its pictures at 650 and 2300 with `--renderer pc` are the same byte for byte as before, and `tools/arm32/compare.py`
finds the 32-bit ARM Linux build's runs the same as the Mac's.

### The skinned models (2026-12-13)

`draw_skinned` and `skin_vertex_source` in `vita_gs.cpp`: VU1's program 0x280 (`port/platform/vu1_hle_280.c` is its
specification, `port/render/shaders/vu1_280_maths.h` the PC renderers' shader) in plain floats.

- A mesh is kept in the chip's memory as four inputs of four floats a vertex (64 bytes). A vertex is placed and lit
  by one of two matrix sets, its part's or the part's parent's; the point lights use a set of their own per vertex.
- A batch's second pass (the sphere-mapped shine) is drawn after the first with its own registers, its texture place
  from the normal. The chip interpolates it with perspective, where the GS (Q of 1) does not.
- VU1 gives a vertex the colour `first * scale + bias`, carried on from vertex to vertex. The game's models all keep a
  scale of 0 (`Model_Init`), so the shader takes the bias alone; a draw with another scale is counted in `--stats`.
- VU1 leaves out a triangle with a corner past its guard band; here the chip cuts it, as for the maps.
- Flat-shaded triangles are drawn smooth, as the maps' are (counted).

Checked at map 9's place 2 (`--teleport 1900:9:2 --invincible`, the pad script): creatures walk up and attack.
The Vita's pictures at vblanks 3100, 3300 and 3650 show them as the Mac's do with `--renderer pc --native-draw on`,
compared by eye (the Mac's also have the shadows, the effects and the brightness pass). Timings there, ms a vblank:
18.4 to 20.6 with `--stats --fast` (112002 skinned draws in the run), and 16.68 at real speed with the sound chip on
its own thread, which is full speed. The menu's picture did not change. Map 9's start did: a pulley and its rope
there are a skinned model too, of many parts (320 skinned draws a frame, most of them out of view), and that place
went from 17.4-18.2 ms a vblank at real speed to 23.3-23.9. "Out of view", below, brought it back.

A run at real speed (the sound on the device's clock) does not play out as a `--fast` run does: at the same vblank
the fight is at another moment. Pictures are compared between runs of the same mode only.

### Out of view (2026-12-13)

The game hands over far more than the view holds: at map 9's start about 2700 meshes a frame, of which about 200
are in view by the test below (VU1 would have run them all). Each mesh not drawn still cost
its look-up, its registers and a draw's set-up.

- A mesh keeps a box around its vertices (`Run::box`, `GpuMesh::box`; for a skinned mesh one for each matrix set). A
  draw makes the view's edges as five planes in the mesh's own space (`view_planes`: the window's four sides by
  XYOFFSET with two pixels more, and the eye's plane), and a box wholly outside one of them is not drawn
  (`ViewPlanes::outside`). The far and near planes are left to the chip. Exact: such a box has no pixel in the frame.
- A mesh left out still writes the GS's registers as its runs would have left them (`GpuMesh::net`): every write to
  TEX0, TEX2 and TEXCLUT in order (a palette load depends on those before it), then the last value of each other
  register. A run left out of a mesh partly in view writes its own, as before.
- The lights' part of a draw's set-up is made when its first run in view needs it.
- `KF4_VITA_GS_CULL=0` draws everything.

Map 9's start, ms a vblank at real speed (the sound chip on its own thread): 23.3-23.9 with everything drawn, 18.7-19.0
with a first test (a box's eight corners taken to the screen), 17.8-18.2 with the planes. With `--stats --fast`:
26.4-28.3, as before the skinned models (26.2-28.0), where everything drawn gave 32.1-33.9. At place 2 with the
creatures: 15.5-18.3 with `--stats --fast` (18.4-20.6 before), 16.68-16.70 at real speed. The pictures at 650, 2300,
and place 2's 3100, 3300 and 3650 are the same byte for byte with and without it (runs with `--fast`).

The timers of `--stats` cost more with more draws handed over: read speeds from runs without it.

### Creatures behind walls (2026-12-21)

In the Underground Jail (map 36) facing a cell's bars, about 230 of the chip's draws a frame: 97 of skinned models (the
creatures, and objects such as the cells' gates), 48 of shadows, 57 of the world. The chip's visibility test, one count
for each skinned draw, found two thirds of the skinned draws with no pixel on the screen: creatures in the other cells,
behind walls. The world's meshes were already left out well by the view's edges; doors and portals would gain little.

- Before a creature's or a map object's skinned draw drawn whole (`SkinList`) in a screen's scene, a box around it (10%
  larger) is drawn writing nothing, under a count of its own (`occl_box`, `occl_ask`, from `OCCL_FIRST` of the
  visibility buffer, which is now 1024 counts a core). Its answer comes a frame or two later (`occl_answer`, from
  `vis_poll`). A draw known by its identity (kind, `id`, camera, which of the frame's draws of it) whose box showed
  nothing twice running is left out. Its shadow (the same `id[0]`) is left out while none of the model's boxes were
  seen in the last two answers. Not the reflection's draws (the mirror camera's).
- Not after the camera jumped (`cams_cut_`), nor with an answer more than 4 frames old, nor when the eye is in the box.
  What comes out from behind a wall is drawn a frame or two late.
- The chip's test is on only around each single draw that asks, in the scene that asked (`occl_before`), and is
  turned off at every scene's start; the water's two draws the same (a draw's set-up can end the scene, and the
  scenes of the pictures between have no buffer of counts). A box whose scene ended before it was drawn is taken as
  seen.
- **The models' own draws are not counted.** The first builds counted them, and the chip crashed (the Vita needing a
  restart) within a minute or so at the Heart of the Forest's water, map 14 place 3, in either mode, with the water's
  own test off as well; never in the jail or at map 63's start. Counting only, nothing left out, crashed too; with the
  old visibility buffer's size too; with the culling off it ran 6 minutes. A log of the counted draws there: mostly
  creatures' draws with the alpha test on their colour's alpha, not the texture's (variant 0x51), which the jail has
  none of. The boxes are drawn as the water's test is, untextured with no alpha test: 400 s there without a crash.

- `KF4_VITA_OCCLUSION=0` turns it off. `--stats`: "hidden behind walls".

Checked on the owner's Vita: the jail's bars view, a walk along the cells (33 pictures) and a turn at map 63's start
are the same pixel for pixel with it off and on (but the torches' flames). The bars view: 116k chip draws to 62k,
6.7 million triangles to 4.3 million. `tools/vita_survey.py --maps 36`, two runs each: two views from 39-45 and 50-54
pictures a second to 56 and 60; the slowest views stay at 24-30, held by the game's own 13-15 ms and the render
thread's walk over about 650 skinned models a frame, most of them out of view (14-18 ms), which this does not shorten.

### The water's reflection, and creatures out of view (2026-12-22)

The owner's walk from the Holy Forest's save to the Heart of the Forest (map 13 to 14, a recorded session) fell to about
24 pictures a second by the water. Without the reflection (`KF4_REFLECTION_SOURCE=always`) the same replay ran 57-60. The
game draws the whole world a second time for it, through the mirror camera, into a 256 by 256 buffer. Of that second
world's draws over the walk (269 thousand), 231 thousand were creatures' parts, and 63% of those were wholly out of the
mirror camera's view: the renderer left them out, but only after the game had sent them, their textures included, and
the DMA thread had read them. The stage sampler put the reflection at 2.7 ms a vblank on the DMA thread, the most of it
the textures sent again (0.6) and the skinned models' walk (0.4).

- **Creatures out of view are not sent.** `Entity_DrawAll` (patches/game/entity.patch) asks
  `NativeDraw_SkinnedOutOfView` (game/native_draw/nd_entities.c) before a creature's draw, for both cameras: the main
  one and the mirror's. The renderer keeps each skinned list's boxes (`make_skin_list`: `rd_skin_box_put`, keyed by its
  meshes) and the window each camera drew the creatures into this scene (`publish_window`: `rd_view_window_put`). The
  game's thread tests every drawn part's box, by the part's matrix and its parent's, against the camera's matrix and
  that window (2 pixels and 2% more), and leaves the creature out when all are outside. Any part with no box yet, or
  no window yet, and it is drawn. In the main camera with pictures between it must be outside the frame before's
  camera too (they move the frame's vertices toward it). `KF4_SKIN_SKIP`: 0 off, 1 the mirror only, 2 both, 3 (the
  default) the shadows too ("Fewer matrix products").
- **The water looked down at.** Looking down at the water at one's feet, every triangle of the water near the eye has a
  point past the GS's range and is not drawn (as on the PS2), and now and then none of those in the frame is: both of
  `water_unseen`'s rules then said the water was not seen, and after 3 frames the mirrored world was left out, to come
  back from a cleared buffer: the water flickered at some angles. A block in view with such points is now taken as seen
  (`water_near_`) by both rules.
- Tried and left out: drawing the mirror camera only into the box of the water on the screen (every water block drawn in
  the last 8 frames, projected and clipped at the eye): correct, but only 1% more of the mirrored world left out at the
  pond.

Checked on the owner's Vita: with the skip on and off, the pond (10 pictures, 60 a second, with pictures between), the
jail's walk (11) and a turn at map 13 (7) are the same pixel for pixel. (With the creatures calm, `--enemies-ignore
--enemies-pass`, two runs of the pond alike differ from each other by specks on its walls, whichever the skip.) Looking down at the pond in steps (160
pictures), the water is the same as with the reflection never left out (`KF4_VITA_GS_REFLECTION=1`). The walk replayed
with the creatures calm, skip on against off: 53.0 pictures a second against 51.1 over the whole; at 40 s by the water
44.8 against 39.0, at 60 s 59.4 against 54.2, at 80 s 31.2 against 28.8.

**The water stood still in every other picture (2026-12-23).** The reflection's strips are placed on the screen by the CPU
and are the GS's own primitives, which the pictures between left where they are, while the walls and the water's surface
mesh moved with the camera: the reflection shook from side to side as the player walked or turned. A corner's place and
depth on the screen are enough to move it as the models are moved (`water_move`, `water_between`): the tape is given
corners of its own for the same draw. The mirror image is still the frame's, and what is mirrored is farther off than the
water, so S and T are moved as if it were twice as far. The near water, strafing past it in map 14, frame to picture
between to frame: 6.4 and 0.5 pixels before, 4.7 and 4.5 now; the game's own frames are the same to the pixel.
`KF4_VITA_BETWEEN_WATER=0`: as it was; `KF4_VITA_BETWEEN_WATER_DEPTH=N`: how many times as far (2; 1: on the surface).

**The mirrored world every other game frame** (`NativeDraw_KeepReflection`), only while the camera stands still. Walking
too, the walk above ran at 56.2 pictures a second against 52.9, but the old picture is looked up where the frame before saw
the water's point, and what is mirrored does not move with the water: every other frame was off, and the reflection
shook. The maps' moving textures are moved a step by each world drawn, two a frame on the
PS2: a frame that leaves the mirrored world out moves them all the same (`MapScroll_StepUndrawn`). `KF4_REFLECTION_EVERY=1`: every frame; `=3`: every other frame walking too. (The cameras of two frames are paired
by their kind now, not their number alone: with the mirror's left out of one of them the world's camera was paired
with the mirror's, which made no picture between at all.)

**The water worked out in plain floats (2026-12-23).** The strips' corners were made as the EE makes them, in VU0's arithmetic
bit by bit in whole numbers (`ripple_place`), two places a corner. The stage sampler counted that under "native: record and
matrices", 2.5 ms a vblank over the whole walk; its own stage is "the reflection's water" now. In plain floats a place is at
most a sixteenth of a pixel from the EE's: 15 pictures of map 14's water, walking, were the same byte for byte. The walk
replayed: 50.2 pictures a second before, 55.6 after; pictures that stayed for three vblanks 63 before, 19 after.
`KF4_VITA_WATER_EXACT=1`: the EE's.

Other ways to a cheaper reflection, not done: fewer of its kinds (its effects are about a tenth of its draws); a smaller
buffer (the chip's time is not what holds it: the game's and the DMA thread's are).

### Two threads, and a C++ library that saw one (2026-12-13)

GCC's C++ library decides whether a program has threads by whether `pthread_cancel` is linked into it. Nothing here
calls it, so in the Vita build every `std::mutex` locked nothing and a `shared_ptr`'s count was not atomic, while the
game's thread and the DMA thread share the meshes (`shared_ptr`) and the frames' draw records (a `std::mutex`). It showed
once in some tens of runs here: a run stopped at map 9's load with the heap damaged (a count taken down on a block already
freed). The link now names `pthread_cancel`, `pthread_once` and `pthread_cond_destroy` (`-Wl,--undefined`, in
`CMakeLists.txt`); `arm-vita-eabi-nm out/vita/kf4 | grep " w pthread"` must print nothing.

With real locks map 9 lost 1.8 ms a vblank: the two threads meet at the draw records' lock 1500 times a vblank, and a
`std::mutex` that is held puts the other thread to sleep in the kernel. That lock spins on the Vita (`SlotsLock`,
`port/render/render.cpp`), which gave 1.1 ms back; the other 0.7 ms were not looked into (the atomic counts are the likely part).

The end of a run was the other half: `exit()` ran the C++ objects' destructors on the game's thread while the DMA thread
still used them, which left a crash dump at the end of many runs (some 35 of them on 2026-12-13). The Vita build now
ends the process (`sceKernelExitProcess`) once every `atexit` function has run (`print_end`,
`port/platform/vita.c`).

`cmake/vita_gap.ld`: `vita-elf-create` puts the module's tables in the gap between the code and the data, which start
at a 64 KB line, and fails when the code ends within a few KB of the line ("Cannot allocate ... for SCE data at end of
segment 0"). The script keeps the gap at 4 KB or more.

### Sound (2026-12-13)

On the Vita the sound chip has the sound device's clock (`port/audio/output.c`): a thread of its own renders the SPU2,
runs the driver's tick, and hands 256 frames at a time to the Vita's sound output (`sceAudioOutOutput`, 48 kHz stereo,
which is the SPU2's rate), whose call paces it. The rule for when is the other hosts': not with a pad script, `--fast`,
a WAV dump, a recording or `--no-audio`, unless `KF4_AUDIO_DEVICE_CLOCK=1`. A run on the game's clock (every test run)
has no sound on the Vita.

- `KF4_AUDIO_DEVICE_CLOCK=1 --no-audio`: the thread with no output, paced by the clock.
- `KF4_VITA_AUDIO_SILENT=1`: the output opened at volume 0 and given silence, to test at night.
- `--audio-dump FILE` with `KF4_AUDIO_DEVICE_CLOCK=1`: what the thread makes, to a WAV (writing it holds the thread up).

What native sound (the Vita's NGS) could gain, measured 2026-12-14 (1500 vblanks at a map's quick save, output
silenced): the sound thread renders the SPU2 for 36% of one core (Village Ruins 11.5 s of 31.7, Lower Mines 10.7 of 29.3,
the Old Battlefield 10.9 of 28.3), the reverb 2.6 to 3.0 s of it, about a tenth of a core. With the reverb left out
(`KF4_AUDIO_REVERB_SKIP=1`, a test: `cmake/ico_audio_edits.cmake`) the game ran no faster (Lower Mines 29.34 s against
29.31, the Old Battlefield 28.52 against 28.28): the sound thread has a core of its own, so what NGS could take off it
is that core's time, not the game's speed.

The SPU2's reverbs are made by the Vita's own sound library, NGS (`port/audio/vita_ngs.c`, since 2026-12-14;
`KF4_VITA_NGS_REVERB=0` leaves the SPU2's own). A core whose mode NGS matches (room, studios B and C, hall, space) gives
its reverb's input to a tap (`cmake/ico_audio_edits.cmake`) and makes no reverb; studio A, echo, delay and pipe stay
the SPU2's. Each buffer's input is played by an NGS voice (a ring of four 512-frame granules, each written just before
the update that plays it: passed through with no reverb, the output is the input within one bit, no frame late) into a
reverb buss, on a thread of its own while the sound thread makes the next buffer, and what comes out is added to that
next buffer, with the volumes the SPU2 would give it (EVOL, the master volume, and for core 0 the way through core 1).
So the reverb is a buffer (21.3 ms) late, and each setting's first echo is that much sooner than the PS2 mode's.

The settings (I3DL2) were made to match the PS2's modes, measured with a click through each (the SPU2's `spu2_render`
of one voice into its reverb; NGS's through `KF4_VITA_NGS_TEST=<48 kHz stereo WAV>,<outputs' prefix>[,<settings file>
| stream[<mode>]]`): room 0.8 s, studios B and C 0.95 and 2.25, hall 2.05, first echoes 35 to 39 ms, the same tone,
unrelated left and right. NGS keeps its highs no longer than its middle, so space rings 4.5 s, not the PS2's 3.9, for
its highs to last as long: the owner heard the shorter one as shorter and duller than the PS2's, and the others as the
same. Their levels are measured on the game's music (`KF4_VITA_NGS_COMPARE=1`: the SPU2's reverb heard, core 0's made
by NGS as well and only measured; a click put them 1.4 to 2.5 times too low): room 1.05, studio B 1.39, studio C 1.98,
hall 2.15, space 2.67. At the Old Battlefield the two reverbs then measure 2394, 2363, 2129, 2781 against 2331, 2476,
2120, 2254, four seconds at a time.

An NGS update of 512 frames takes 4.6 ms but its thread runs a tenth of that: the reverb is made off the ARM. The sound
thread's rendering at the Old Battlefield went from 10.75 s to 8.5 s in a 28 s run; its gaps are the same (during the
map's load). NGS's structures are declared by hand (the SDK has only `psp2/ngs_internal.h`): vita-headers' `psp2/ngs.h`
upstream, the Minecraft PE port's and Vita3K's `reverb.h`. Three of the test's early runs with 20 s clips stopped inside
a rendering, each after many voices were killed and started again (the game never does); not seen since.

Measured with the output silenced: map 9 went from 23.5 to 17.5 ms a vblank; the thread made 74.6 s of sound in a
74.8 s run; the first second of sound in its WAV is the Mac's sample for sample. Nobody has listened to it yet. While
the game runs slower than the PS2 (the opening's logos), a sound the game stops after a number of frames plays for
longer, as on any host with this clock.

### Where the DMA thread's time goes (2026-12-13)

At real speed (`--no-audio KF4_AUDIO_DEVICE_CLOCK=1 KF4_VITA_GS_PACE=300`, no `--fast`, no `--stats`), standing where
the tour's quick save of each map starts, maps 8, 9, 25 and 33 hold 16.7 ms a vblank (full speed) and map 98 17.6. The
slow ones were map 110 (24.2), map 116 (24.8 for its first 700 vblanks, then 16.7) and map 0 (28 to 29, measured after
seven other maps had loaded in the same run).

`--stats` and `KF4_VITA_GS_TIMES` cannot say where that goes: they read the clock some thousands of times a frame at
0.8 us a read, and the parts with many small steps look far larger than they are. `KF4_VITA_STAGES=<vblank>` can: from
that vblank on, a thread on the third core reads two bytes 10000 times a second, one saying what the DMA thread is
doing and one what the game's thread is doing (`port/include/port/stage.h`: `PORT_STAGE`, a byte written; nothing off
the Vita), and the run's end prints each stage's share and its ms a vblank (`[stages]`).

What it showed at map 110: the DMA thread waits for work 2% of the time and the game's thread sleeps until a vblank 1%
of it. The DMA thread (the PS2's DMA controller, VIF1, VU1, the GIF and the whole renderer, in a row) is the limit, the
game's thread and the GPU are not, and no one stage is more than an eighth of it:

| ms a vblank at map 110 | before | after |
| --- | --- | --- |
| VIF1 | 2.30 | 1.96 |
| VU1 | 1.42 | 0.47 |
| the GIF's paths, naming uploads, the renderer's packet reader | 2.37 | 1.95 |
| native draws: the record fetched, the matrices | 2.94 | 1.82 |
| native draws: meshes found | 0.76 | 0.66 |
| native draws: out-of-view tests, and a mesh out of view's registers | 3.09 | 2.94 |
| native draws: register writes | 1.90 | 2.26 |
| native draws: set-up from the registers, the texture found | 2.86 | 2.35 |
| native draws: set-up given to the chip | 1.42 | 0.82 |
| native draws: uniforms, the draw call | 2.31 | 2.41 |
| uploads and copies | 1.65 | 1.58 |
| the whole vblank | 24.23 | 20.13 |

(A stage's number moves by a tenth or two between runs; "register writes" did not get slower.) Map 0, on its own in a
run, is at 24.0 after. What changed between the columns, none of it changing a picture (the tour's pictures of maps 37
to 40 are byte for byte the ones before):

- **VU1 program 0x276 run directly.** A native draw's mark reaches the renderer as a GS register sent by this
  six-instruction program (`xtop`, `xgkick`), some 600 times a frame; the interpreter took 1.1 us a run setting up and
  ending. `hle_276_run` (`port/platform/vu1.c`) does what the six instructions do, when the program at 0x276 is that
  one. `--vu1 check` on the Mac: 254471 runs compared with native draws and 945546 without, 0 differ.
- **No divisions in the paths met thousands of times a frame.** A Vita's Cortex-A9 has no divide instruction: `/` and
  `%` are library calls of 30 to 100 cycles. VIF1's unpack divided twice a quadword (now a copy for whole V4-32
  quadwords, a counter for the rest), and each `unordered_map` find divides by its count of buckets: `Recent`
  (`vita_gs.cpp`) keeps the last finds of the bound textures, the pixel programs and the meshes by a few of the key's
  bits, in front of the maps.
- **The draw records' lock by frame.** `rd_fetch` on the DMA thread took the one lock the game's thread holds for
  every `rd_draw` of the frame it is building; each frame's slot has its own now (`Slot::lock`, `render.cpp`).
- **The clock read only when times are asked for** (`clock_us()`: `--stats` or `KF4_VITA_GS_TIMES`), and
  `KF4_VITA_GS_SLOW`'s sums only with it.

These are all small costs taken off a fixed design. What was left was the design's own: every mesh's registers
written and read back into a set-up every frame, every mesh tested and fetched one by one, all of it one thread's work.

### Set-ups kept, and what a Vita's memory costs (2026-12-13)

The second round changed what a native draw does, not how fast it does it. Map 110 went from 20.1 to 16.8 ms a vblank
(full speed is 16.7) and map 0, on its own in a run, from 24.0 to 20.6. `KF4_VITA_GS_KEEP=0` turns the first three
off: the pictures of 40 maps' tour saves are byte for byte the same with and without.

- **A run's register writes, sorted once** (`RegOp`, `Renderer::put_ops`). A run's A+D writes and a mesh's net writes
  are sorted when the mesh is made: most are registers the front end stores as they are, and go into the register
  file with a compare and a store (`GifFrontEnd::put`), the renderer doing once for the run what the event did for
  each. TEX0 and TEX2, which load a palette, go as before.
- **A run's set-up kept** (`Renderer::setup_of`). A set-up is made from twelve registers, the PRIM in effect and the
  palette loaded, and a run's are the same frame after frame; so the last set-ups made are kept with what they were
  made from, and a run looks for its own. FRAME's FBP is left out of the comparison: the game draws each frame into
  the other of its two, and nothing of a set-up but the screen's number follows it. Looked at again each time: the
  buffer drawn into, that the texture's memory is not a buffer the game drew into, and the texture's contents after
  the uploads since. At map 110, 98% of the runs' set-ups are kept ones.
- **A draw's meshes kept as a list** (`DrawList`, `Renderer::list_of`). A model part's meshes are the same frame
  after frame: the list holds each one's box, w and net writes side by side, and, when every mesh can be left out by
  its box, the box around them all and what they all leave in the registers. A part wholly out of view is one test
  and one list of writes: 44% of the draws at the tour's views.
- **A draw's record read where it is** (`rd_hold`, `render.cpp`). The DMA thread holds the frame's slot for the draw
  and reads the record, camera and meshes in place; copying them, and counting each mesh in and out, read thirty
  cache lines that another core wrote, of which a draw out of view needs four.
- VIF1 passes its NOP codes without a call each: a model's packets pad every UNPACK to its quadword with them, ten
  thousand a frame at map 110.

What the first try of the kept set-ups taught: it kept a record of 230 bytes for each run, 98% of them were found
again, and the stage took longer than making the set-up had. A Vita's Cortex-A9 has 32 KB of first cache, lines of 32
bytes and a small table of pages, and reading memory that is in neither takes a quarter of a microsecond, the price of
a hundred instructions. So the kept things are shared and small: the runs of one material have one list of writes
(`OpPool`) and one set-up (1024 places), which a map's few hundred materials keep in the cache. For the same reason the
box test with NEON (five planes at once) was no faster than plain C and was taken out: the time is in reaching the
box. Whatever is tried next on this thread should be judged by the memory it reads for each mesh and run, not by its
instructions.

| ms a vblank at map 110 | first round | now |
| --- | --- | --- |
| VIF1 | 1.96 | 1.74 |
| VU1, the GIF's paths, naming uploads, the packet reader | 2.42 | 2.32 |
| native draws: the record fetched, the matrices, meshes found | 2.48 | 1.00 |
| native draws: out-of-view tests, and a mesh out of view's registers | 2.94 | 1.9 |
| native draws: register writes | 2.26 | 1.49 |
| native draws: set-up from the registers, the texture found | 2.35 | 1.8 |
| native draws: set-up given to the chip, uniforms, the draw call | 3.23 | 3.61 |
| uploads and copies | 1.58 | 1.56 |
| the whole vblank | 20.13 | 16.77 |

(The stages' edges are where the memory is first read, so a stage can grow when the one before it stops reading
something: the register writes now pay for reaching the run.) What is left on this thread is the same list, shorter:
the mark of every native draw still goes down VIF1, VU1, the GIF and the packet reader; a mesh in view is still
reached through its own memory and its runs'; and the chip's calls (the set-up given, the uniforms, the draw) are now
the largest part. At map 0 the DMA thread now waits for work 6% of the time, so the game's thread is next to it there.

### Register packets taken whole (2026-12-13)

Every register packet of the game's (`Packet_EndGsRegisters`: a material's few registers, and with them every native
draw's mark) is the same shape: three NOPs, an UNPACK of a GIF tag and its A+D registers at TOPS, MSCALF 0x276, FLUSHA.
A frame at map 110 has 400 of them, and each went word by word through VIF1's codes, into VU1's memory, through a VU1
run that kicks it, out of VU1's memory into a buffer, through the GIF's walk and the widescreen's copy, and through the
renderer's reader: 10 us a packet on a Vita, 2 ms a vblank (sampled with VIF1's stage split by the kind of packet).

`port_vif1_feed` now knows the shape (`register_packet`, `vif1.c`) and takes the packet at once: VIF1 and VU1 are left
as the long way leaves them (the packet in VU1's memory at TOPS, the buffers turned over, the run counted, VI05, the
cycles and the program counter: `port_vu1_kick_packet`), and the GS is handed the packet from where it is in the
game's memory (`port_gs_registers`, `vita_gs_registers`, `GifFrontEnd::feed_registers`). A capture, `--vu1 check` or
`interp`, pictures between frames and a packet with a vertex in it go the long way; `KF4_REGISTER_PACKETS=0` sends them
all that way. It is on for every host: the PC's renderers take the packet through `port_gs_gif` as before.

Checked: on the Mac, four maps' pictures, VU1's runs, instructions and cycles and the hash of all PATH1's bytes are the
same with it and without (`--stats`: `VU1 cycles`, `PATH1 hash`, and `VIF1: N register packets taken whole`); on the
Vita, 40 maps' pictures and the same two numbers against the build before.

| ms a vblank at map 110 | before | now |
| --- | --- | --- |
| the DMA controller, VIF1, VU1, the GIF's paths, the packet reader | 3.65 | 2.67 |
| waiting for work | 0.30 | 1.13 |

Map 110 runs at full speed with a millisecond to spare on this thread. Map 0 is where it was, 20.6 ms a vblank, with the
DMA thread waiting for work 2.9 ms of it: there the game's own thread is the limit now (20.0 ms of its code a vblank),
and nothing done to the renderer's thread will show until that is shorter.

### Where the game's thread's time goes (2026-12-13)

With the DMA thread waiting for work at map 0, the game's thread was profiled there: the profiling build ("The
profiler", above; `cmake --build out/vita-profile --target kf4.vpk`, the whole build does not link there) for the
functions, then the stage sampler with stages inside the port's record layer (`port/render/render.cpp`) for its parts.
The profiling build counts every thread that runs counted code as one, so the sound's thread shows in it (`from
spu2.c`, 15% of the samples), and its small functions are overcounted: it ranks, it does not measure.

- The profile's first entry is `part_meshes` (16%), which is the port's own: the look-up of a model part's meshes
  (`rd_meshes_from_blocks`). After it come the game's matrix and collision code (`sceVu0ApplyMatrix` 6%, `ecossin` 4%,
  `Collision_TransformPoint`, `sceVu0MulMatrix`, `Matrix_Multiply` 3% each) and the native draws' own functions.
- Of the game thread's 21.9 ms a vblank at map 0, 9.1 were the record layer: 3.9 summing the first 0x80 bytes of every
  block of every part (7200 blocks a frame; each block's size is in its own header, so each read waits for the one
  before), 2.3 looking up the blocks whose turn it is (one frame in 8: 6 us a block), 2.0 recording the draws and 0.9
  beginning a frame.

The last two were one thing: a frame's slot held a `shared_ptr` for every mesh of every draw, copied in by `rd_draw`
after two look-ups by id and let go when the slot was taken again, each a cache line of another mesh's. A slot now
names its meshes by address (`Slot::meshes`, `RdHeld::meshes`); a mesh that leaves the cache is kept (`retired`) until
every frame that could name it has had its slot taken again, as the slots' own holds kept it; a reader that keeps a
mesh takes its own hold (`shared_from_this`: `rd_fetch`, the Vita renderer's kept lists); and the ids last asked for
are found in a small table (`mesh_by_id`). This is every host's code. Recording the draws went from 2.0 to 0.8 ms a
vblank, beginning a frame from 0.9 to 0.04, and map 0 from 20.6 to 18.7 ms a vblank; 40 maps' pictures on the Vita
and four on the Mac are the same.

Then the sum and the look-ups, 6.2 ms a vblank, with nothing they catch given up (`PartList`, the Vita only):

- A part's list keeps each block's place, so the sum does not read a block's size to find the next one and asks for
  the lines of the blocks three ahead while it sums this one. The sum is four steps of the hash's kind in NEON.
  3.9 to 1.5 ms a vblank.
- The list keeps each block's hash. One frame in 8, as before, every block is hashed whole; one that hashes as it did
  is the mesh it was, with no look-up in the cache, and one that does not is looked up alone. That is the cache's own
  test, and what else the cache tests ends the mesh, which the list sees. The cache is asked all the same every 200
  frames (every 32 with more than 8 MB of meshes held), which is what keeps a mesh in use from its sweep. A look-up is
  6 us a block, of which the hash is one. The hash asks for its lines four ahead.
- A list is one of two at its place (`part_list`). With one, two parts of a map that shared a place took it from each
  other at every call, and a list taken is every block looked up: a third of map 0's look-ups.

Hashing and looking up went from 2.3 to 0.7 ms a vblank, the record layer as a whole from 9.1 to 3.0, and map 0 from
18.7 to 17.8 ms a vblank; maps 110 and 9 are at full speed with the game's thread asleep for 1.1 and 4.2 ms of a
vblank. 40 maps' pictures on the Vita are the same, and the VU1's cycles and the PATH1 hash of those runs.

Map 0 is now the DMA thread's again: it waits for work for 0.2 ms of a vblank's 17.8, and the game's thread waits for
it (in the game's own loops on a channel, which the sampler counts as the game's code). Its 17.6 ms are, by stage:
the native draws' tests for being out of view 2.2, the draw call 1.9, the set-up from the registers 1.4 and given to
the chip 1.2, uniforms 1.4, register writes 1.1, VIF1 1.1, uploads and copies 1.4, naming uploads 0.8, the record
fetched 0.8, and twenty smaller ones. Not done on the game's thread: the sum's 1.5 ms could go if the game's own
writers said what they wrote (`Model_SetTexture`, `Model_SetPrimBits`, `Model_SetAlphaBlend`, `Model_SetVertexColour`,
`Model_SetBlockGsWords`, `Model_SetUvsFromScreen`: in `patches32/`).

### What the game's thread touches, and its turns by nothing (2026-12-23)

In the recorded sessions the game's own code is 8.5 ms a vblank in full places, 17 of a game frame's 33. Which code was
worked out on a computer, from two of those sessions replayed by the 32-bit ARM build under qemu (native draws and the
near cut as on the Vita): every block of instructions counted and put through a model of the Cortex-A9's timing, and
every read and write put through a model of its caches (32 KB, and 1 MB of the second). These rank; they are not times
on a Vita. Of the 17 ms, about 6 are instructions and most of the rest is waiting for memory (the lines: 26 frames over
the whole session; the instructions: 4 at its start):

| a game frame of the session at maps 13 and 14 | before | after |
| --- | --- | --- |
| lines fetched from memory (32 bytes) | 78,100 | 26,800 |
| of these, by clearing the packet buffer | 41,000 | 3,600 |
| instructions, the sound's left out | 6.0 ms | 4.4 ms |

- **The packet buffer's clear.** `Packet_SwapBuffers` cleared 1.25 MB each game frame, of which the last use had
  written some 130 KB. That emptied the second cache, so the game then fetched everything it touches again. It clears
  what was written now (`Packet_ClearBuffer`); an overflow or the menus, which borrow the area (`Packet_AreaTaken`),
  clear it whole. `KF4_PACKET_CHECK=1` looks at the whole buffer after each clear and ends the program at a word that
  is not zero.
- **VU1's memory after a native draw.** Each model drawn natively still sent VU1 what the game's near cut reads there.
  The Vita's renderer cuts at the near plane itself, so nothing read it (`NativeDraw_Vu1Unread`): 300 packets of some
  450 bytes a frame, that the DMA thread unpacked too. `KF4_ND_VU1_STATE=1` sends them.
- **Turns by an angle of zero** are 1,800 of a frame's 2,100 (`sceVu0RotMatrixX` and the others). Their sine and cosine
  and the products give the matrix back, with its zeros and denormals as +0: `turn_by_zero` does that. A division by a
  scale of 1.0 likewise.
- **One look at several results.** Each `Vu_F*` looks at its result, and each look moves it from the float unit to the
  integer side. The vector operations, the cross products and the triangle's edges in the collision code work
  everything out and look once (`Vu_F*Lanes*`, `Vu_FTriangleEdges` ...); when any of it is suspect it is done again an
  operation at a time. A ray against a triangle went from 325 cycles to 193.
- **The draw lists** (40 KB of buckets for some hundred models) have a bit for each bucket in use.

The bits are the same: `vu_float_test` and `libvu0_test` hold every one of these against single operations, edge values
included. Save states of the old and the new ARM build (`--state-save-at`), 19 pairs from both sessions, hold the same
game memory, VU0 and variables, but for the host's own addresses, the draw lists' empty buckets, and, with the Vita's
paths, the packets and VU1's memory. How much of this shows on a Vita is not measured yet.

Left: `rd_draw` writes a record of 624 bytes for each of 370 draws into a ring of 8 frames, always out of the cache
(9,300 lines a frame: the largest single thing now); the register packets (2,900 registers a frame in 760 lists, 0.6 ms).

### Fewer matrix products (2026-12-24)

In a nest of a dozen creatures (map 43 place 1, map 36 place 1) the game's thread was at 23 to 31 ms of a game frame's 33,
and the matrices of the creatures were the most of it: `Matrix_Multiply` 2.2 ms a game frame at map 43, the turns that make
a part's matrix (`rotate`, `turn_by_zero`, `ecossin`, `sceVu0CopyMatrix` ...) 2.4, the poses 0.8, the tests for being out
of view 0.9. Loading and storing the products' values another way gained nothing. So there are fewer of them:

Calls a game frame before and now (100 game frames stood through, counted on a computer with one camera's test):

| | map 43 place 1 | map 36 place 1 | map 0 |
|---|---|---|---|
| products of two matrices (`Matrix_Multiply`, `multiply_by_parent`) | 3093 to 46 | 3012 to 85 | 1331 to 60 |
| in their place, products of 36 multiplications for 64 | about 790 | about 860 | about 900 |
| turns of a matrix (`rotate`) | 4046 to 120 | 3893 to 168 | 3049 to 311 |
| in their place, matrices made in one go | 1309 | 1242 | 914 |
| angles whose cosine and sine are worked out | 1457 to 1612 | 1390 to 1733 | 859 to 1357 |
| copies of a matrix (`sceVu0CopyMatrix`) | 1678 to 343 | 1602 to 309 | 1365 to 446 |
| curves (`Vector_Hermite`) | 1049 to 108 | 1506 to 0 | 463 to 9 |
| in their place, poses in one go (two curves each) | 470 | 753 | 227 |
| boxes held against the view, now the shadows' too | 922 to 1419 | 688 to 1467 | 188 to 263 |
| lists of GS registers opened | 655 to 167 | 982 to 229 | 667 to 574 |

The angles are more since a part that turns about any of x and z has all three taken; on the Vita that is one run of
instructions for the three.

- **A part's matrix in one go** (`port_part_matrix`, port/math/model_maths.c). `ModelMatrix_BuildPartLocal` made it by three
  turns, each a copy and two rows' products, most of them with zeros. It is now written out: the three cosines and sines
  together, then the 21 products that are not with a zero. A part turned about y alone, or not at all, takes 4 or none;
  the last 256 angles' cosines and sines are kept, as the things of a map stand at the same ones. `ModelMatrix_Build` the
  same for a model's.
- **Products of matrices that turn, scale and move** (`port_affine_products`): the last column is 0, 0, 0, 1, so 36 of the
  64 multiplications are left, and a model's parts are done together, the operands looked at once for all.
- **A pose in one go** (`port_pose`): the curve's four weights once for a part's turn and place, not twice, and no
  division for an angle within pi.
- **Out of view** (`NativeDraw_BoxUnseen`, game/native_draw/nd_entities.c): the edges of the view are taken into the
  model's space once and each part's box is held against the edge the last one was outside of. It took two matrix
  products a box. The part last found in view is looked at first, and both cameras' views in one pass, so that a part's
  meshes and box are found once.
- **Shadows out of view are not sent** (`NativeDraw_Shadow`), by the same test: the renderer threw them away, after the
  game had made and sent a draw for each part. It tells their boxes as it does the creatures' (`tell_box`).
  `KF4_SKIN_SKIP=2`: they are sent.
- A model's meshes are found once for the check that it can be drawn and the draws, not twice.

The bits are the same. What is done in one go is checked against the operands' sizes first (an angle within pi, no value
of 2^62 or more, a last column of 0, 0, 0, 1) and else done the long way, which `KF4_MODEL_MATHS=0` takes always.
`model_maths_test` holds each against the calls it stands for, over 5.7 million random and awkward cases, here and as ARM
code. A build with `-DKF4_MATRIX_CHECK=ON` does the long way too while the game plays, compares, and ends the program at the
first bit that differs; it also makes nonsense of what the long way would have left in VU0's registers (vf1 to vf4, vf16,
vf22 to vf25, ACC) and the scratchpad, to show that nothing reads it. `KF4_ND_HASH=FILE` (not on a Vita) writes hashes for each
frame of all that the native draws hand over, and `KF4_ND_BOXES=1` gives the out-of-view tests the boxes with nothing
drawn: the files of a build before and after are the same, but for the shadows left out, and so are the 32-bit ARM build's
and a 64-bit one's. 

On a Vita, ms a game frame, the camera turning in the two nests (the build before, and this one):

| | game's thread | drawing thread |
| --- | --- | --- |
| map 43, place 1 | 23.8 to 16.6 (20.5 with `KF4_MODEL_MATHS=0 KF4_SKIN_SKIP=2`) | 14.6 to 11.5 (15.4) |
| map 36, place 1 | 23.9 to 15.6 (20.8) | 18.1 to 12.2 (19.0) |

### Only the triangles near enough to be hit (2026-12-24)

Maps 43 and 36 at place 1 are nests of a dozen creatures that walk into each other, and the game's thread took 23 to
31 ms a game frame there. Each creature was tested, every frame, against every triangle of every wall and floor of each
piece of the map it stood in. Of what was tried hardly anything was near:

| a game frame, standing at | 43:1 | | 36:1 | | 9:0 | | 0:0 | |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| | before | after | before | after | before | after | before | after |
| triangles tested | 4286 | 104 | 3283 | 126 | 1611 | 47 | 1808 | 40 |
| distances over the ground with a root | 2959 | 31 | 668 | 39 | 374 | 28 | 374 | 16 |
| distances to lights with a root | 2112 | 1 | 1494 | 22 | 2478 | 43 | 658 | 18 |

- **Boxes** (`game/collision_near.c`). A mesh found twice in the same place gets a box around each triangle, in 16-bit
  whole numbers, eight looked at at once by NEON's integer side. The collision code's loops ask for the next triangle
  (`Collision_WalkNext`, `port/include/port/collision_near.h`) and get those whose box is near, in the old order, their
  corners placed in the world then; the mesh's other points are not placed at all. A creature pushed by a wall looks
  again from there on. Walking, falling, the player, rays through the map, hits of weapons and magic on it, and the map
  objects with a mesh go this way. The boxes take 380 KB; for a new map they are worked out at some 500 triangles a game
  frame, and until then, and for what moves, every triangle is tested as before.
- **The same results, not nearly the same.** A test can call a hit what lies a little outside the triangle, by its
  rounding. How far is worked out in the file's head, and the boxes are larger by more than that; a sliver, whose
  rounding is large, is always tested. What a miss leaves in the scratchpad and in VU0's registers is not left any more
  for the triangles passed over, nor are the mesh's points at `COLLISION_WORLD_POINTS`; nothing reads them.
- **Not done** for the creatures' own rays and flying creatures' spheres (`EntityCollision_RayTriangle`,
  `EntityCollision_SphereTriangle`): they go by the signs of cross products, and rounding can turn one for a point far
  off along an edge's line. No box is proof there.
- **Distances without their root** (`port/include/port/reach.h`). Creatures against map objects, and models against
  point lights: further off along x or z alone than the reach, with room for the rounding, and the comparison is known.
- **A record's model** is looked at only after the record's box, in the loops over a map's records: it was one more line
  from memory for every record of the map.

`KF4_COLLISION_NEAR=0`: every triangle tested, as before. `KF4_COLLISION_CHECK=1` tests the triangles passed over as
well and ends the program at one that is hit; `=2` also writes rubbish wherever a miss would have left something, so
that a reader of it would show. Both say at the end how many there were.

Checked: the logs and the geometry of the build before and the one after are the same on all 64 maps, the player walking
about and fighting for 2,400 vblanks, with the check at 2 (137.5 million triangles passed over and tested there, none
hit), and those of the 64-bit and the ARM build in the 27 runs of `tools/arm32/compare.py`. Save states of the ARM build
with the switch at 0 and at 1, four each at 43:1, 36:1, 9:0 and 13:0: game RAM, VU0 and the game's globals are the same,
the boxes' own arrays aside. So is the scratchpad at the first three; at 13:0 three points of a mesh
(`COLLISION_WORLD_POINTS` 124 to 126) differ, the old way's leftovers. The check at 2 spoils such points as well, and
map 13 played the same. `collision_near_test` asks both ways about made meshes, slivers and corners on one spot among
them; `reach_test` does the distances. On an M4 Max these loops take a sixth of the time they did (sampled at 43:1, 52
samples for 318). On a Vita, ms of the game's thread a game frame: map 43's nest 16.6 to 12.1, map 36's 15.9 to 12.5
(`KF4_COLLISION_NEAR=0` against the default).

### Pictures between the game's frames (2026-12-14)

The game makes 30 frames a second. With `--frame-rate 60` (a line of `args.txt`) the Vita shows a picture between each
two: the newer frame's draws again, with the camera halfway back to the frame before's. Without the option none of
this runs and a frame is drawn as before. It is the PC's idea ("Concepts that span files" in `CLAUDE.md`) made another
way: the PC keeps the game's packets and moves their vertices, which a Vita has no time for (`port_interp_packets()`
is 0 there, so the game's thread and VIF1 work as at 30).

- **The draws kept.** While a screen's scene is drawn, each call to the chip is also written to a list of words (the
  programs, the uniforms' values, the textures, the vertex streams, the stencil and depth set-ups, the draw calls:
  `tape_*` in `vita_gs.cpp`), about 40 KB a frame at map 9 and 320 KB at map 0. The vertices and the indices are the
  frame's own, still in memory. A draw of the world also keeps where its matrix is in the list.
- **The picture.** At the first vblank after the frame's packets the list is played into a buffer of its own with each
  world matrix times the move from this frame's camera to the camera halfway (`interp_camera_between`: the PC's code;
  a camera that jumped makes no picture). It is shown at the next vblank and the game's frame at the one after, so
  what the player sees is one vblank later than at 30.
- **What moves and what does not.** The map's meshes and the skinned models move with the camera. Their own motion
  (a creature's step, a door) is the newer frame's. The interface, the game's 2D primitives, the effects' own pictures
  and the small buffers the game draws into (the reflection, the textures that scroll) are the newer frame's as they
  are (but the reflection's water is moved: "The water's reflection"). The pieces the game marks as of one frame only and the questions asked of the chip (the water's) are left out.
- **The arm and what it holds** (2026-12-21; `arm_between`) are drawn half way between their places before the eye in the
  two frames: the turn by its quaternion, the place straight, and the view's own projection half way too (a bow drawn
  zooms in). Moved with the world's camera, as before, they kept their place on the screen for two pictures and jumped
  every other one while walking with a weapon swung or a bow drawn; a bow held still while walking was 5 pixels off
  in each picture between. Paired by draw and order in the frame; a draw not in the frame before stays where it is.
  The arm alone makes no picture between (standing still, it moves at the game's 30). `--stats`: "draws of the arm half
  way".
- **Out of view.** A mesh is left out only when it is out of this frame's view and the frame before's.
- **The screen's turns.** In this mode the renderer does not give the chip's sync objects to its scenes: a game's frame
  begun in a buffer that is still on the screen would wait for it, 9 to 12 ms a vblank when first measured. It counts
  itself which buffers are on the screen or queued, shows them through two sync objects of its own, and begins such a
  frame in a spare buffer, with the buffer's old pixels copied in as the scene's first draw (the game leaves some
  pixels as they were: the first row, cracks between meshes). The chip draws that copy only where nothing solid
  covers it; a run shows no cost.
- **When there is no time.** A picture is not made when the screen is two buffers behind (the chip is late); four of
  those in 64 frames and none are made for 240 vblanks. When 60 vblanks take over 2.5% longer than the PS2's twice in
  a row, none are made for 300 vblanks, then 600 and so on up to 1800 if the next try is slow at once
  (`between_pace`). While none are made nothing is kept either. So a heavy place plays at 30 as it would without the
  option, after about two seconds in which the option cost it speed. (Since 2026-12-23 the rests go by the threads' own
  times: "Rests by the threads' own times".)

Two things found on the way cost the chip more than the picture's triangles, and the first is now gone at 30 too:

- **The walls were blended.** The game draws nearly all of a map with blending on and an alpha of 1. The chip cannot
  leave out what is behind a blended draw, so every wall behind a wall was drawn in full: 5 ms of the chip's time for a
  picture at map 9, and 0.5 ms now. A run of a map's mesh whose vertices' alphas are all 0x80 and over, with the plain "source over" blend, no
  fixed alpha and no alpha from its texture, is now drawn with no blend (`solid_of`; `KF4_VITA_SOLID=0` for the old
  way). The pixels are the same: 40 maps' pictures on the Vita. `--stats` counts the runs made solid and, by reason,
  the ones left blended (at map 0 half the world's triangles: an alpha under 0x80 at a vertex, or a texture's).
- **A scene that draws anything costs about 3 ms before its first triangle**, for the depth and stencil read and written
  for every tile. The pictures between have a depth buffer of their own that is neither read nor kept (1.5 ms for
  the first draw in place of 3.9). The game's frames need theirs kept from scene to scene, and a frame is several
  scenes (one more each time the game draws into a small buffer and comes back).

| the chip's time for one picture between at map 9 (`KF4_VITA_BETWEEN_PROFILE=N`) | ms |
| --- | --- |
| no draws | 0.9 |
| the first draw (the bars beside the frame), the frames' depth buffer | 3.9 |
| the first draw, its own depth buffer | 1.5 |
| a whole picture before these, in the same walk | 10.8 to 18.7 |
| all 98 draws now | 8.1 |

Measured at the game's real speed, 1300 vblanks of a pad file that walks and turns (ms a vblank over three
stretches of 300; 16.68 is full speed):

| map | at 30 | with `--frame-rate 60` | pictures between made, of about 500 frames |
| --- | --- | --- | --- |
| 9 | 16.67 16.70 16.66 | 16.66 16.80 16.58 | 246 (two rests for a late chip, in the view of the fire) |
| 110 | 16.62 17.28 16.09 | 16.08 18.70 16.40 | 228 (two rests for a slow game) |
| 0 | 18.20 19.76 17.00 | 20.40 21.34 17.17 | 61 (it is under full speed without them) |

So a place that runs at full speed with time to spare gets 60 pictures a second, and a place that does not gets 30
after a slow two seconds. Map 0 has to be faster at 30 before the option is of use there.

Checked: with the option off, 40 maps' pictures on the Vita and the VU1's cycles and PATH1's hash are the build
before's. With it on (`KF4_VITA_BETWEEN_ALWAYS=1`, a picture between whatever the pace), the game's own frames at 14
vblanks of the pad file's walk are the same bytes as with it off, at maps 9 and 110. Pictures between were looked at
at map 9 (`KF4_VITA_BETWEEN_DUMP=1` makes `--dump-frames` take the picture on the screen): each is whole and differs
less from the frames on its two sides than they do from each other. Not checked: a picture between by eye for a
whole play of a map, and what a creature's own motion looks like at 60.

Switches, all tests': `KF4_VITA_BETWEEN=0` (no pictures with the option on), `KF4_VITA_BETWEEN_ALWAYS=1`,
`KF4_VITA_BETWEEN_COPY=0` (a frame begun in the spare buffer without the old pixels), `KF4_VITA_BETWEEN_LOG=N` (the
cameras and the pace), `KF4_VITA_BETWEEN_PROFILE=N` and `KF4_VITA_GPU_TIME=1` (the chip's time), `KF4_VITA_BETWEEN_DUMP=1`,
`KF4_VITA_BETWEEN_PIECES=1` (the one-frame pieces kept), `KF4_VITA_BETWEEN_EMPTY=1` (a picture of no draws),
`KF4_VITA_SCENES=N` (the chip's scenes a frame: 8 with the option, 2 without).

### The flowing lava, drawn over in its own frame (2026-12-26)

In the Fire Lord's Domain (map 25) the river flickered at Frame Rate 60: flat orange in every picture between, right in the
game's own frames. The lava pools beside it were right in both.

- A moving texture is drawn by the game into 128 by 128 pixels of the GS's memory (`MapScroll_UpdateDraw`). Map 25 does
  it twice a frame for the river's (block 0x3B40): the lava before the world is drawn, and one flat colour over all of it
  before the map's late records. No other map draws one place in both halves of its frame.
- The second draw is kept until the frame's scene ends, so as not to cut the scene in two: the game's frame had read the
  lava by then. The picture between is drawn after that, from the same memory, and read the flat colour.
- Now contents drawn over the whole of what the frame has already read go into a buffer of their own (`redrawn`), and
  each draw, the picture between's too, reads what was there when the game drew it. They are counted from each frame's
  start (the game marks its end), so it is the same buffer every frame. A draw that blends with what is there, or covers a
  part of it, stays where it was. At most 4 more buffers, made when first needed; map 25 has two (its other is the pools'
  texture, which the map loaded beside it draws as well).

Checked on the recording it was seen in, the size held, with and without: the game's 10 frames are the same byte for byte,
and the river is as bright in the pictures between as in the frames beside them (173.6 and 173.6; before, 173.6 and 139).
The recording runs at the same speed either way: 58.6 and 58.7 pictures a second, the slowest twentieth 34.8 and 34.7 ms.
Of the 28 maps with moving textures, each pictured at its start with and without, 27 are the same (three of them differ as
much between two runs alike), and map 35's floor is another texture: it was the lava of the map loaded beside it, whose
draw into the same place came last, and is its own now, as in paraLLEl-GS's picture. (The tour above had taken it for the
lava's movement.)

`KF4_VITA_REDRAWN=0`: as it was. (`--dump-frames` pictures the game's frames only; `KF4_VITA_BETWEEN_DUMP=1` for what is on
the screen, without which this cannot be seen.)

### The disc's reads (2026-12-14)

(Since 2026-12-19 a thread reads: "Standing still less often while walking".) A read is done on the thread that asks, from `kf4.iso` on the memory card (`sceIoPread`), with no cache of the port's
own and nothing read ahead. `KF4_HITCH_MS=N` prints each vblank of over N ms with the time and the bytes read in it.
From the start to standing in map 0 or 110 by a quick load, 20 s in all: 17 MB read in 1.4 to 1.6 s (11 to 12 MB a
second), of which the map's own 11 MB took 0.7 to 0.9 s in one vblank. Most of the other 18 s is the logos and the
title, which last as many vblanks as they do on a PS2. No read in the 1000 vblanks of walking after it.

### The small effects drawn together (2026-12-20)

Spores, sparks, flames and the like are the game's particles: each is a whole small model of its own (VU1 program 0x700)
in a draw of its own, and map 95's plumes are over 500 of them. `effect_vertex_source` takes each vertex already in its
place, so those one after another with the same set-up go in one draw (`effects_flush`). Ones that only add light to the
picture may also join a group that is not the last, the order of those being no matter. Left as they were: a model over 96
triangles, the mirrored world's, and those in between which another kind of draw comes. `KF4_VITA_EFFECTS_TOGETHER=0` turns
it off; `--stats` counts them.

| where | effects | draws for them |
| --- | --- | --- |
| map 95, its plumes (30 fps mode) | 46.9 ms a frame before, 45.4 after | 661 draws a frame in all before, 152 after |
| map 102, its start | 18735 | 1157 |
| a fireball at map 0 | 15253 | 3866 |
| map 25, under its lava | 36334 | 21267 |

Where few can join (map 25) it gains nothing: 1.54 ms a scene against 1.39. The pictures of maps 25 and 102 are the same
with and without to within 3 of 255; the fireball's are the same but for the plants' swaying and the sparks' places, which
go by chance.

### Models made ready ahead (2026-12-20)

A model's blocks are parsed, and put in the chip's memory, the first time it is drawn: a frame in which much of a map came
into view at once took 110 to 160 ms. `game/native_draw/nd_ahead.c` goes through a loaded map's models in the frames after
its load, 1.5 ms a frame, 16 blocks a step. A whole map is 1.1 to 2.7 MB of blocks.

A recorded session of 3 minutes, played again (frames of the 5572 shown):

| | over 45 ms | over 60 ms | pictures a second |
| --- | --- | --- | --- |
| without | 31, 39 | 8, 9 | 53.9, 53.0 |
| with | 27, 25 | 5, 5 | 54.8, 54.9 |

The two of 138 and 157 ms, at a map change, are gone. The two left over 100 ms are the next map switched on and seen in the
same frame, over half of it textures: the game sets a neighbour up only when the player stands where it is seen.

**The models' memory filled up** in one of these runs, and the frame in which all of it was let go and made again took
307 ms. Creatures' parts joined as one model are kept by a hash with two places for each; three that fell on the same two
were made again every frame, each time in new memory (6354 made in a run, against 326). There are eight places now
(`skin_list_of`). It was there before the models were made ahead, for anyone unlucky in the same way. What does not fit the
24 MB of video memory goes to 12 MB of main memory, which the C heap gave (100 MB now; 63 are the most seen used).

**The C heap ran out** (2026-12-20) after those 12 MB were taken from it: its stores' own limits (the game's meshes 20
MB, the copies of known uploads 20, the textures about 20, the renderer's tables) add up past it after enough maps, and
a map's load brings 10 MB at once. A survey of every map ran it out after 16; a player's game reached 90 MB in 35
minutes. `heap_valve` (vita_gs.cpp) looks every 64 scenes: past 65% used, the meshes keep at most 12 MB and are let go
sooner, and the copies 8 (`rd_heap_tight`); past 78%, all the renderer keeps is let go between two scenes, as when the
models' memory is full, at most once in 300 scenes. The survey of 40 maps then went to at most 75 MB, with two of
those let-gos. About 11 MB the memory report does not name grow over the maps and are still to be found.

### The next map made ready (2026-12-23)

The two frames left above, at a map's edge, were the next map's models and textures all at once: a neighbour's file is read
long before (map_load.c's step 5, the file in memory and not set up), but the game sets it up only when the player stands
where it is seen, and draws it in that frame. `NativeDraw_NextMap` (nd_ahead.c), called from `Map_DrawRecords` and
`Map_DrawLateRecords` in the place of the slot that is not loaded, goes through the waiting file in the frames before:

- Each block's mesh is made from a copy of the block with the changes the set-up will make in it (the palette's load flag,
  PRIM's bits, the blend), so that the mesh the first draw asks for is the one that is kept.
- The textures are sent as the first draw would send them and read for the chip (`textures_ahead`), at most 64 KB of new ones
  a frame (one that is larger goes alone). The list is gone through again every 1800 frames, as what is not used is let go.
- A waiting file can be replaced by another request while a frame that names its textures is still being drawn:
  `NativeDraw_NextMapInUse` makes the load wait for two frames.
- In a frame that sent some, the textures of the map the player is in are sent again after them: a few of its objects and
  records have none of their own and take what is there (maps 6, 17 and 23; found by reading every map's data).
- What was made ready is forgotten when the file area is cleared for another file (`NativeDraw_NextMapForget`).

`NativeDraw_NextMap` only notes the map since 2026-12-24; the work is done at the frame's end (the next section).

The walk replayed: entering map 14 took 131 ms for a frame before, and no frame of the walk took over 63 after. Map 6 is made
ready in about 92 frames (46 textures, 2.6 MB), map 14 in 50 (13 textures, 1.8 MB). The 3-minute session above: 52.2 pictures a
second before, 56.9 after. 22 pictures of the walk,
on against off, differ no more than two runs alike do (7 and 9 of them by specks, the rest the same). `KF4_VITA_NEXT=0`: off; `KF4_VITA_NEXT_TEXELS=KB`: the textures a frame; `KF4_AHEAD_LOG=1`: when a map
is ready.

### When the work ahead is done, and how much of it is kept (2026-12-24)

What the two sections above make ready was made at a frame's beginning, before the frame's own draws. That held the frame's
picture up by as much as 12 ms, and the picture size control, which goes by how late the pictures are, took it for a slow
chip. Four changes:

- **At the frame's end.** The game's loop says when a frame begins and when all of it is written (`NativeDraw_FrameBegins`,
  `NativeDraw_FrameWhole`, game_loop.c). At the end the game's thread names what comes next, for as long as is left of the
  frame's 33.4 ms less 2.5 (`ahead_budget`; at most 10 ms), and stops while 14 ms of it wait to be made.
- **In the DMA thread's idle time.** The meshes named wait in a list (`Renderer::ahead_`), and the DMA thread makes one when
  it has nothing to do and there is time for it before the next vblank (`ahead_some`). `KF4_VITA_AHEAD_IDLE=0`: at once.
- **A frame's scene ended as its last draw is in** (`frame_whole`), not at the vblank after: the chip starts on it sooner.
  `KF4_VITA_END_EARLY=0`: as before. Not when the frame's buffer is still on the screen or queued for it (no spare was free):
  the chip would begin on it at once, so that one is left to its vblank.
- **Meshes in one piece, their vertices in 16 bits where they fit**: map 0's take 3.2 MB for 8.7. They had not stayed until
  they were seen: with 12 MB held, 1200 of map 0's were let go and made again as it came into view.

The creatures' skinned parts and their shadows are made ahead too (`KF4_VITA_AHEAD_SKINNED=0`, `KF4_VITA_AHEAD_LISTS=0`:
not). On the way a fault turned up in the table the game's thread asks for a creature's box: one place for each hash, and of
some 150 parts two always fell on one, so that the one put first was never known again and its creature was sent every
frame, seen or not. It has eight places now.

The first and last lines of the picture (`edges`) are taken from the frame before. A frame ended early still had its own
buffer counted as the one shown, found no other, and drew them black; so did every frame at Frame Rate 30. They are taken
from the last other buffer drawn into.

| recorded sessions, 60 frames a second | before | after |
| --- | --- | --- |
| 186 s: the DMA thread, ms a game frame | 11.3 | 9.4 |
| 186 s: frames over 45 ms, of 5400 | 23 | 11, 13 |
| 186 s: pictures between left out while moving | 32, 34 | 18, 26 |
| map 0's entry: draws in the frame it comes into view | 4386 | 778 |

What is still made in the frame that first shows it: a few creatures' parts and silhouettes the lists do not name, 50 to 340
meshes at three places of the 186 s.

### The chip taken by the start screen (2026-12-24)

From one run to the next the same session had its smallest picture size in 60 to 90% of its pictures instead of 5 to 10. The
Vita had been restarted in between (`tools/vita_run.sh`, after a run with no end). A restarted Vita, or one back from
standby, is on the system's start screen until somebody peels it off, and the system goes on drawing it behind an app
started from the network: 4.7 ms of the chip at every vblank, 27% of it. Nobody who plays has it, as they have peeled it
off to get to the game; half a night's timings did.

- `KF4_VITA_CHIP_CHECK=MS`: before anything is drawn, empty scenes of 32x32 one after another for so long, and how much of the
  chip something else had (`chip_check`). `tools/vita_session.py` asks for 150 ms and prints "TIMINGS WILL BE WRONG" when
  it is over 5%. A Vita on its own has 0 to 2%.
- `tools/vita_run.sh` peels the start screen off after a restart, with a touch sent through vitacompanion; `--peel` does
  only that. One with a passcode stays locked.

### The frame's depth not read back (2026-12-24)

The frames' depth buffer keeps 4 samples a pixel, and each scene read all of it from the video memory and wrote it back. The
first scene of a frame has no use for what it reads: the game clears its depth before anything else. It is not read then
(`afresh` in `begin_scene`; `KF4_VITA_DEPTH_READ=1`: as before). A frame's scene taken up again after something was drawn
elsewhere in its middle still reads it, so it is still written: that happened once in 5264 frames, and writing it costs 0.2 ms.

| | before | after |
| --- | --- | --- |
| the world's scene at the smallest size, ms of the chip | 10.8 | 9.5 |
| the 186 s session: pictures with the world at its full size | 39, 53, 59% | 79% |

Checked with the depth not read taken as the nearest there is (`KF4_VITA_DEPTH_NEAR=1`), so that whatever leaned on it would be
missing: 27 pictures of the 186 s session the same to the last bit, and the walk's 22 at two sizes.

### Models let go with room to spare, and a sweep every two seconds (2026-12-24)

The 530 s session had five frames over 52 ms, in three places, all of them areas come back to after some minutes. Their
models had been let go after 80 s unseen, with 3 to 5 MB held where 11 may be. Now nothing goes for its age below 8 MB
(`rd_begin_frame`, render.cpp; `KF4_MESHES_BY_AGE=1`: as before). Coming back to map 100 after 194 s:

| | before | after |
| --- | --- | --- |
| the game's thread, ms in the frame of the change | 45.4 | 23.5 |
| the DMA thread, ms in the frame after | 58.0 | 19.5 |

The sweep itself went through every mesh in one frame of 64: 3.4 to 5 ms more on the game's thread every two seconds, found
by folding a session's frame times over each possible period. A 64th of the table is looked at each frame now (0.7 ms left).

### The chip's memory let go a piece at a time (2026-12-24)

The models' memory (36 MB) and the textures' (32 MB) were only added to, and when one was full everything in both was let go
between two scenes. The survey of every map met it in five of its eight runs, after some eight maps each: a frame of 150 to
240 ms in the middle of a turn, with up to 3900 draws, everything in view made again. The recorded sessions, nine minutes at
most, never reached it.

Both are given out and back in any order now (`chip_store.h`; its test: `chip_store`), and each mesh, merged list, creature's
part, texture and palette knows the scene it was last asked for in. With more than 20 MB of either used, what was not drawn for
the longest goes until 14 MB are left, nothing that was drawn in the last 600 scenes: the chip is long done with it, and the
frame kept for the pictures between does not name it. The textures are looked through at one vblank (2 ms); the models in 75
steps, one a vblank (at once it was 10 to 12 ms, now 4 at most). Over the same sixteen maps: no such frame, and of the first
eight none of 166 views under 97% of full speed. All is still let go at once if there is no gap for what is asked for, or the
C heap is nearly full; the log then says so.

`KF4_VITA_LET_GO=MB`: with so much used, for 20; 0: never, as before. `KF4_VITA_LET_GO_LOG=1`: a line each time. Checked with
1 MB, which has something let go every three seconds: the walk's 22 pictures the same to the last bit as with 0.

### Where the day's work left the three sessions (2026-12-24)

ms a game frame, and pictures while moving, at the start of the 24th and at its end:

| session | game's thread | drawing thread | pictures a second | frames over 45 ms |
| --- | --- | --- | --- | --- |
| 530 s | 17.0 to 9.1 | 14.3 to 10.3 | 59.4 to 59.5 | 47 to 7 |
| 186 s | 9.8 to 6.6 (the last changes alone) | 9.1 to 7.7 | 59.8 | 12 to 8 |
| the walk, 89 s | 13.5 to 10.2 (the last changes alone) | 17.4 to 15.5 | 59.7 | 2 to 1 |

Left: in map 101 the chip, not the threads, is what takes the size down (43% of the 530 s session at 640x368); a picture that
stays four vblanks as a shop's menu closes.

### Compiled by what runs (2026-12-24)

The program is 4.6 MB of code, run through an instruction cache of 32 KB. `tools/vita_branch_counts.sh SESSION...` builds
one that counts how often each branch is taken (`KF4_BRANCH_COUNTS`, `out/vita-counts`; it still plays at 57 pictures a
second), plays recorded sessions and the menus with it on a Vita, and keeps the counts in `cmake/vita_branch_counts.tar.xz`
(130 KB, numbers only). The `vita` preset compiles by them (gcc's `-fprofile-use`): what runs is laid out together, calls in
it are inlined, what never ran is compiled as before (`-fprofile-partial-training`). `-DKF4_BRANCH_USE=OFF`: without.

| ms a game frame | game's thread | drawing thread |
| --- | --- | --- |
| the 186 s session, which was not counted | 9.74 to 9.58 | 9.21 to 8.40 |
| the walk | 13.50 to 13.22 | 17.40 to 15.94 |
| the creatures' nest of map 43 | 23.98 to 23.76 | 16.49 to 14.60 |
| ... and of map 36 | 23.94 to 23.88 | 19.35 to 18.13 |

- The pictures are the same: 22 of the walk and 16 of the two nests (one of these differs by a value of 8 in places, as it
  does by 21 between two runs of one build).
- The vitasdk's libgcov has no files of its own: the counters' places are gathered in a section (`-fprofile-info-section`),
  written out at the run's end by `counts_print` (`port/platform/vita.c`) and read by `gcov-tool merge-stream`. It has not
  the counters of values either, so branches alone are counted (`-fprofile-arcs`).
- **Again after larger changes.** A function that changed is compiled without its counts, and so are those after it in the
  file when one was put in between (they go by their number in it). Another gcc's counts cannot be read: the build then
  says so and does without.

### The smallest size only where it helps (2026-12-24)

Half of the 530 s session was drawn at 640x368, the walk 71% (`KF4_VITA_SIZE_LOG=1` over runs held at each size, and the rule
played over them on a computer). Three pictures in a second that the chip had ready less than 4 ms before their vblank took
the size down, and from 720x408 that was seldom the size's doing: there were as many at 640x368 (138 on the walk, 87 at
720x408), by how the pictures lay to the screen. From the middle size on, only pictures that did miss their vblank count, and
two of them are needed. (`KF4_VITA_SIZE_LAST=0`: as before.)

| of the time, on a Vita | full size | 720x408 | 640x368 |
| --- | --- | --- | --- |
| the walk | 16% to 22% | 45% to 73% | 39% to 4% |
| the 186 s session | 61% to 51% | 29% to 46% | 10% to 3% |

Pictures a second, and those that stayed too long, as they were (59.7 and 59.8 while moving). By the computer's reckoning one
more picture misses a vblank every 40 s.

### Back at 60 sooner, and the size down at once (2026-12-24)

What the survey still found under 60 were mostly rules that waited too long, in places like the passage of map 43:

- **A rest of the pictures between** that came soon after another lasted for 120 vblanks and more, whatever was seen: two
  seconds at 30 facing a wall, with a third of the time left. With a seventh left it ends after 24 now
  (`KF4_VITA_REST_SOON=0`: not). Two views of map 43 and one of 36 went from 30 pictures a second to 51 to 57.
- **What is made ahead** on the game's thread counted as the game's work, though it gives way to anything: beside a passage
  the map behind it is made ready for seconds, and there was "no room" for the pictures. It counts as time left over.
- **The size** went down one step for each three late pictures, and then waited for eight more. A heavy view come upon at the
  whole size had a dozen frames of 65 to 75 ms. A picture that took the chip more than its vblank counts as two late ones, and
  one that took half as long again is enough alone, for the smallest size (`KF4_VITA_SIZE_FAST=0`: as before). In the 186 s
  session 72% of the pictures have the world at its full size, 25% the middle one.

Not everything there is at 60: some views of maps 36 and 43 are at 40 to 50, a dozen creatures moving and running into each
other, 24 ms of the game's thread with nothing drawn. Tried for it: the matrices' product and the copies to the EE's vector
registers by the float unit's own loads and stores (`Matrix_Multiply`, the longest of its functions). 1.12 ms a vblank
before, 1.17 after: taken out again.

### Frames held from the first still one (2026-12-24)

While no camera moves there are no pictures between, and a frame is held on the screen for its two vblanks (`FlipPace`). That
began at the eighth such frame, so each short stop had a quarter of a second of frames that stayed one vblank or three. It
begins at the first now: the frame is then on the screen as long after its vblank as those before it
(`KF4_VITA_EVEN_STILL=8`: as before). And where frames take 28 ms and 38 in turns, a reflection being drawn in every other one,
they are counted one vblank and three apart: two counts are taken together (`KF4_VITA_EVEN_PAIRS=0`: not). In the first
236 s of the 530 s session 14 frames stayed for three vblanks before, none now. Two stay for four, as a shop's menu closes.

### Large textures read a block at a time (2026-12-23)

A texture is often a part of a larger upload in another format (a 4-bit one of 256 by 256 inside a 32-bit picture of 128 by
896), and each of its texels was looked up in the GS's memory alone: 50 to 310 ns a texel, 13 ms for one of 512 by 512, in the
frame that first shows it. `gsn_vram_read_indices_rect` reads a block's 256 bytes with NEON's table look-ups, and
`write_whole_blocks` lays a 32-bit upload's blocks out whole. The walk's 158 textures took 351 ms before and 115 after (512 by
512: 13.2 and 4.2 ms; 256 by 256: 4.1 and 1.2). A 24-bit picture is taken as it was sent (23.3 and 4.8 ms).
`tests/pcr_textures_test.cpp` (`whole_blocks_same`) compares both with the texel-by-texel reader; `KF4_DECODE_LOG=1` prints each
texture's time.

### What a load is, and why the game's files are not converted ahead (2026-12-20)

Measured for the question whether a step that turns the disc's models and textures into the Vita's own form once, kept
on the card, would make loads shorter. A jump into maps 0, 9, 95 and 110:

- One long frame of 0.85 to 1.17 s, of which 655 to 969 ms is the card: 10 to 11.5 MB at 12 to 15 MB/s.
- Then the first two frames drawn, 264 to 542 ms together, in which what they see is made: blocks parsed on the game's
  thread 59 to 138 ms, models put in the chip's memory 66 to 166 ms, textures about 50 to 200 ms.

What a view needs in the Vita's form is 7 to 8 MB (map 95: 2.1 MB of models, 5.7 MB of textures), about 0.5 s to read:
as long as making it. So no such step was made. (Judged from these sizes and times; no converted file was tried.)

**Textures in the chip's own order of texels** ("swizzled") instead of in rows, tried and taken out again: the pictures
were right, the chip's time the same to 1% (map 9 14.65 to 14.58 ms, map 95 15.41 to 15.31, map 110 13.79 to 13.77).

### The frame's first row and column, the title's pictures, the menus' backdrop, the movies (2026-12-14)

Four things reported from play.

**A line of changing colours along the top and the left of the picture.** The GS takes a pixel's colour at its whole
coordinates, so a draw begins half a GS pixel into the frame here; a Vita's pixel is smaller than the GS's (726 across
for 640, 544 down for 448 or 224), so the middle of the first row and of the first column is before that and nothing
the game draws covers them: they held whatever the buffer's memory had last. `edges()`, with the bars, fills them from
the second row and column of the frame on the screen (the frame before: a scene cannot read its own buffer), black
when there is none. Black always was tried first and showed in the screen passes that read the frame: a little of the
line went into the pixels beside it. `KF4_VITA_GS_EDGES=0` leaves them. 40 maps' pictures against those from before:
none differs past the second row and column, one in the second (a screen pass's read of the first).

The last column had the same (2026-12-23): in some places nothing drawn reaches its middle, so at full size it held what
was in memory, and a smaller size drawn larger mixed it into the column beside it. `edges()` gives it the last but one's of
the frame before as well. 22 pictures of the walk at full size: 11 had such a column, 1 has now (at vblank 3380 both side
columns are too bright, drawn over by something else; not looked into).

**The title screen at four fifths of its speed, its music broken up.** The title sends its pictures with the SDK's
`sceGsExecLoadImage` every vblank, 2 MB of them from files it read once: the tag in one packet, the pixels in the next
from where the game keeps them. Only uploads whose tag and data are in one feed were known by their place
(`known_uploads.h`); these the renderer named by a hash of their bytes, at 106 MB a second: 17.4 ms of the DMA thread
in every vblank of 16.7, and the game's thread waits for the DMA thread at each send. The sound thread keeps the
clock's time whatever the game does, so the music's stream ran dry. Now `pcr_known_uploads_name_data` names such a
feed as a block too (`vita_gs_gif_image_known` hands the renderer the name in place of the data). It is compared whole
when first met, when last sent more than half a second ago, and when a read of the disc was written over it since
(`port_disc_wrote_over`: the disc's last 64 writes into memory, noted by `port_disc_read` and by the readers that copy
on from a buffer of their own; a save state loaded counts as one over all of memory); in a steady run only at 64
places and 4 KB of it in turn. Not exact, as the other known uploads on a Vita are not: a picture the game's own code
rewrote between two sends 1/60 s apart, alike at every place looked at, shows a few frames late. Title screen after:
16.69 ms a vblank (19 to 31 before), 0.55 ms naming and 0.80 ms in uploads. `KF4_KNOWN_UPLOADS=0` turns all of it off.
Nobody has listened to it yet.

**The menus over black, not over the game's picture; wrong pictures for a few vblanks as a menu opens and closes.**
Four causes:
- The menus grab the frame into a buffer of their own (FBP 402, 224 rows) as the first thing they draw, while no
  scene is open. A batch for a buffer whose scene is not open is kept for that scene, and no scene of that buffer's
  ever began: now a draw that reads a buffer with kept batches has them drawn first (not a small buffer's: those stay
  a frame behind on purpose).
- The buffer was taken to hold a whole frame's 448 rows of the GS's memory, which reach the menus' textures at
  0x3B40: each upload of one marked the grab as written over. A buffer now holds the rows of its draws' scissors.
- The menus' and the title's depth is of 32 bits, and the menus draw their backdrop at Z 1 and its shade at Z 2 with
  a test of "greater than" over a depth cleared to 0. The chip's depth has 2^24 steps as it is used here, so a Z under
  256 was 0's step and neither passed. For a depth of 32 bits a primitive's Z under 4096 now has a step of its own
  and the others share the rest in their order (`KF4_VITA_GS_Z32=0`: as before). The game's own depth is of 16 bits
  and is not touched; the title's pictures are the same with and without.
- The game says how a frame is read (448 lines, or the menus' fields of 224) in the display's registers, written when
  a frame is shown: after it is drawn. So a menu's first two frames were drawn into the top half of a frame of 448
  lines, and the game's frame put back as a menu closes was drawn as a field, its top half over the whole screen.
  `frame_lines_of` takes the lines from the draws first: into FBP 140 or with a scissor of over 256 rows, a frame;
  into FBP 70, or the grabbed frame drawn with a scissor of a field's rows, a field. The display's registers are
  taken when they change (`KF4_VITA_GS_LINES=0`: the display's only).
Checked against this computer's pictures of the same vblanks (opening, the menu, closing, pause and back): the same
but for the Vita's sharper scale, and this computer's one black frame as the menu opens, which the Vita does not have.

**The movies, at four pictures a second.** The opening (`KF4OP.PSS`, 86 MB, 2772 pictures) first stopped the game for
7.5 s, then showed a picture every 380 ms where 33 are there, its sound long over before its end. Five causes, each
mended (`KF4_MOVIE_TIMES=1` prints a picture's time in the decoder, in the conversion and outside them):
- *The decoder.* `port/sdk/mpeg2.c` was a plain, exact one: a bit reader a byte at a time through a callback, an
  inverse DCT of 1024 multiplies a block (64-bit in its columns), a prediction that asked its four cases at every
  sample, coefficient tables of 256 KB looked up all over. 67 ms a picture. It is rewritten for speed with the same
  pictures bit for bit: a picture's slices are gathered to memory first and read from there 32 bits at a time; the
  tables are 5 KB each; the inverse DCT is the same sums in 22 multiplies a row of 8, in 32 bits, with a block of one
  coefficient or one row done at once; the prediction and the samples' writing are NEON's (C beside each, the same
  results). And a picture's slices are decoded on three threads (`mpeg2_set_runner`; libmpeg.c's "Threads",
  `KF4_MOVIE_THREADS=N` anywhere, 3 on a Vita and 1 elsewhere): a slice is one row of macroblocks, it begins at a
  start code with its predictions reset, and it writes its own rows. 12 to 16 ms a picture, 2.5 of them still the
  stream's callback, a quadword at a time.
  Checked against the first version (`git show bfc90095:port/sdk/mpeg2.c`) by a program that decodes a stream with
  each and fingerprints every picture's three planes: the disc's three movies, 9432 pictures, are the same from the
  old one, the new one, the new one on three threads and the new one without NEON, on this computer and (the first
  300) built for a Cortex-A9; and the game's own pictures of the opening on this computer are the same files.
  One thing found on the way: picture 1099 of the opening has a damaged macroblock (a coefficient's run goes past its
  block's end), which the first version left half written, with what the buffer held before in the rest. The new one
  does exactly that too (a macroblock's coefficients are read before any of it is written).
- *The conversion to RGB*, 26 ms: NEON's (every luma and chroma value checked against the C), its rows shared among
  the same threads. 4.2 ms.
- *The vblank that never came.* The movie's threads do nothing but hand the CPU round (`RotateThreadReadyQueue`), each
  turn worth 256 cycles of the EE's time, and their work takes none: a vblank is 19,000 turns. A PC makes those in a
  millisecond and waits; a Vita, with a picture to decode on the way, took 380 ms. There, while a movie plays, a
  vblank the clock says is due comes at the next turn (`KF4_MOVIE_VBLANK_DUE=0`: as on a PC).
- *The game's thread waiting for each picture's upload*, 10 ms of the DMA thread for 1.1 MB: a transfer's end is told
  at the first kernel call after its start, waited for if need be, so that it falls at the same place on every run.
  While a movie plays on a Vita it is told when it has ended (`KF4_MOVIE_DMA_WAIT=1`: waited for), and the next
  picture is decoded meanwhile: the movie's player is written for a transfer that takes time.
- *The 7.5 s before the first picture*: the whole file read once for its sound (`port_mpeg_load_pcm`), 7 s of it the
  card's. On a Vita a thread reads it as the movie plays, back after the first second of sound and kept ten seconds
  in front of what is played (`port_mpeg_stream_pcm`; `KF4_MOVIE_PCM_STREAM=1` anywhere, `=0` on a Vita for the old
  way). 0.14 s.
After: 16.7 ms a vblank from the movie's first to its last, its 2772 pictures in 5555 vblanks (92.6 s, the sound's
length), no vblank over 100 ms after the start. Left: the DMA thread's 15 ms a picture on its own core (the upload
named, kept and copied three times over: `known uploads`, the packet reader, the texture), and a picture's 24 ms or so
of the game's thread out of 33.

**The title's music full of noise, the movie's sound broken up.** Not the sound itself: `--audio-dump` on the Vita
(what its thread hands the output, as made) is this computer's file sample for sample, moved in time. It was late: the
output holds one buffer of 256 frames, 5.3 ms, and a buffer that comes after the one before it has played leaves a
gap, a crackle. The sound thread now counts them (`[audio] of its N buffers ... came over 0.5 ms late`, and with
`KF4_VITA_AUDIO_LATE=1` where its time went and each second's gaps; `KF4_VITA_AUDIO_SILENT=1` opens the output and
gives it silence, so a run is paced as a played one and heard by nobody). Two causes:
- *A stream's refill from the disc, inside the rendering.* The music is a stream (`fsiopsnd.c`'s ADS): when the SPU2
  has read half of its ring, the other half is read from the disc, on the thread that renders, with the lock held,
  a sector at a time: 16 calls to the system for 32 KB, 45 ms of a Vita's card, six times a second. On the title
  screen 105 of 5766 buffers were late, 0.6 s of gaps in the music's 18 s. Now the whole sectors of a read are one
  read (everywhere: the same bytes), and on a Vita a thread reads what a file's next read will ask for
  ("Reading ahead"; `KF4_AUDIO_READ_AHEAD=1` anywhere, `=0` for none), with a file's first big read kept for a
  stream's loop. 2 late buffers, 13 ms, both before the music starts.
- *The sound thread waiting its turn.* A thread made with `pthread_create` starts at the lowest priority a program has
  on a Vita (191; the game's own thread is above it), and during a movie three threads decode: 1026 of 19867 buffers
  late, 5.7 s of gaps in the opening's 92. The sound thread now puts itself 32 above where it starts
  (`KF4_VITA_AUDIO_PRIORITY=0`: left). It works a quarter to a third of the time (13.7 s of 36 walking map 0: the
  SPU2's mixing is not cheap there) and sleeps in the output for the rest. The opening after: 2 late buffers, 17 ms,
  before the movie; walking map 0 and 9: one of 2 ms.
On this computer the sound file of the title and what follows it (66 s) is the same bytes before and after, with the
reading ahead and without.

**Still distorted when listened to: the output plays a buffer in place.** `sceAudioOutOutput` is given a pointer, and
the sound plays from that memory after the call returns. The sound thread had one buffer and mixed the next piece over
the one playing. None of the checks above could show it: the recording is written before the output, and the runs on the
output gave it silence. SDL's own Vita output keeps two buffers on 64 bytes and swaps them; here there are four, in turn.
- *The buffer is 1024 frames now* (21.3 ms, as the other hosts' device). The output has nothing beyond the buffer it
  plays. Measured by holding buffers back on purpose: at 256 frames a hold of 4 ms lost nothing and 6 ms did, at 512
  8 ms and 12, at 1024 16 ms and 24.
- *It is made in quarters, 3 ms apart*, done by the middle of the last one's playing. Made at once, its 5 to 8 ms above the
  other threads cost walking map 0 about 0.7 ms a vblank; in quarters it costs nothing against the 256 frames.
- The late count is taken at the output's call now, after a recording's write to the card (which itself loses time:
  1.5 s over the opening with `--audio-dump`); the thread's total against the clock shows any loss the count misses.
  Title and
  walking map 0: no buffer late, and the sound made is the time that passed plus the first buffer; the opening's 106 s:
  one, 7.9 ms.
- The opening's sound on the Vita is this computer's sample for sample from its 14th second to the end.
Listened to on the Vita on 2026-12-14 (title and opening): clean.

### Drawn over while it was shown, and frames shown unevenly (2026-12-14)

Two faults in when a frame is put on the screen, reported from play as tearing and shimmering: the whole screen at its
worst after the tunnel left of the start, and some of it everywhere. Neither is in a picture that `--dump-frames`
writes, which waits for the chip first.

- **Drawn over.** The chip's display queue hands the buffer that leaves the screen back as soon as
  `display_callback` returns, but the screen only changes buffers at its next vblank. Without a wait there the next
  frame was drawn over the one still shown, for up to a vblank. How much of that showed was how the game's
  vblanks lie to the screen's, which a load or a long frame moves and a menu moves back. The wait was there for
  `--frame-rate 60` only; it is always there now (`KF4_VITA_FLIP_WAIT=0`: as it was). In runs with
  `KF4_VITA_TEAR=1` the opening movie was drawn over in a third of the screen's vblanks before and in none after. The
  walk through the tunnel showed none before or after in those runs, so for that place the word is the player's, who
  found it better.
- **Unevenly.** At 30 frames a second each frame has two of the screen's vblanks. Shown as soon as the chip was done,
  one that was done just before a vblank and one just after had one vblank and three: 1 to 3 frames in 25 in most
  stretches of the walk and 10 in some, with the game at full speed. A moving view shakes with that, most where the
  nearest things are. `FlipPace` holds a frame that is early until its turn (`KF4_VITA_EVEN=0`: not). Now 25 in 25 have two
  vblanks wherever the game keeps its speed; the open ruins of map 1, 20 to 27 ms a vblank, are uneven still because they
  are slow. With `--frame-rate 60` frames are held only while no pictures between are made: a held buffer counted as
  the screen being behind, and the pictures were then given up for most of the walk.

With `--frame-rate 60` the first version of that made tearing, seen by the player as a flight of stairs from the top
left to the bottom right, which is the edge of the chip's tiles drawn so far. A game's frame is kept out of a buffer
that is on the screen by the renderer there, not by the chip's sync objects, and that guard was only on while pictures
between were being made. With the frames held for their turn, 1194 of 3358 of the screen's vblanks in the walk showed a
frame being drawn over (38 of 3337 before). It is on always now: 0 of 4513, and 0 of 4228 at 30.

| the walk from the start to the ruins | ms a vblank, the walk | the ruins |
| --- | --- | --- |
| shown as they came | 16.88, 16.99 | 22.1, 22.5 |
| held for their turn | 17.05, 17.06 | 22.5, 22.6 |

A third way to the same stairs was left where the game draws into another buffer in the middle of its frame (fire, water,
scrolled textures), seen at map 9's big fire in 46 to 49 of 50 of the screen's vblanks, at 30 and at 60. The game says
which buffer is shown just after a vblank and then draws into the other one. The renderer took that at the next vblank, so
every frame was begun in the buffer still on the screen. One that is a single scene waited for the chip's sync object and did
not show; one that is cut in two by the other buffer had its first half drawn over the picture shown. `show_swapped` now
asks for the registers as they are when a frame is begun (`port_gs_shown_now`), and shows the finished buffer first; with pictures
between, the frame goes into the spare buffer instead (`KF4_VITA_FLIP_EARLY=0`: neither). At the fire: 0 of 1372 at 30 (135 of
1352 before) and 0 of 1382 at 60 (147 of 1397). In the walk 0 of 4225 and 0 of 4361. The 40 maps' pictures are the same
bytes as before, and the walk at 60 takes 17.54 ms a vblank (18.15 before).

What the screen shows was compared with what was drawn: `KF4_VITA_SHOTS=N,N,...` copies 8 buffers in a row off the
screen with the DMA controller while the game runs at full speed. 71 of them at 9 places of the walk, beside the frames
of a run with `--dump-frames`: the same pixels but for up to 1500 in the sky (its clouds; not looked into), and none
below row 160.

- `KF4_VITA_TEAR=1` with `KF4_VITA_GS_PACE=N`: every N vblanks, in how many of the screen's the buffer on it was drawn
  into, and how many frames stayed for 1, 2, 3 and more vblanks. A thread reads 192 pixels of the screen's buffer again and
  again.
- The boot notice and the title are drawn by the game into the buffer it shows, so the first of those counts them.

### Late for ever, and the rests (2026-12-19)

A player's recording had most of its time at 30 pictures a second where the game kept its full speed. Two causes, found by
playing one session again and again:

- **The rests were long.** Two slow seconds stopped the pictures between for 5 s, and each try that failed doubled that, up to
  30 s; four pictures late in 64 frames stopped them for 4 s. A late picture is now only left out, which is what lets the
  screen catch up; 24 in 64 rest them, for 1 s. The slow rests are 2 s, up to 8. (`KF4_VITA_BETWEEN_OLD=1`: as before.)
- **Late for ever.** After one long frame the game was late by its clock and ran without waiting for its vblanks, to catch up.
  It cannot: the screen takes a picture a vblank and no more. So it did two vblanks at once, filled the screen's queue, and
  waited 34 ms for a buffer in every second frame, for good, with three pictures queued (50 ms between a button and
  the picture). The renderer now says how long it waited for the screen or the chip, and the game lets go of that much of its
  lateness (`port_vita_screen_waited_us`, `port/platform/kernel.c`; `KF4_VITA_LATE=1`: not).

| the same 26 s of play, map 96 | pictures a second | the slowest 5% of frames | waiting, ms a vblank |
| --- | --- | --- | --- |
| before | 47.0 | 52.5 ms | 4.8 |
| short rests | 56.0 | 51.6 | 4.1 |
| and lateness let go | 55.8 | 36.1 | 0.2 |

`KF4_VITA_FLOW=FROM,TO` writes a timeline of the buffers between two of the game's vblanks into the log: each one drawn, queued,
on the screen, waited for.

### Rests by the threads' own times (2026-12-23)

Two recordings had stretches of 30 to 45 pictures a second with time to spare on both threads. A second there is not one
thing, and four were told apart:

- **A size too big, for a second.** 186 s session, 20 s in, map 0: the dynamic resolution tried the whole size as the
  view filled up. The chip was late with every second picture, the DMA thread waited 20 ms for it in every second frame (59 ms,
  24 ms, 59 ms), and it took the second's end to go back. The wait had by then made two slow seconds, so a rest of two more
  came 0.7 s after the load had gone (DMA thread 18 to 20 ms of 33.4 all through it).
- **A rest longer than what it was for.** 89 s walk, 58 to 60 s, map 14: the DMA thread at 34.5 ms, too much. It rested at
  59.8 s, had 20 ms at 60.5 s, and rested on until 61.8 s.
- **Late from before.** The same walk at 8 to 12.5 s, 34 to 39 s and 45 to 50 s: a real overload (34 to 39 ms), then
  30 to 32 ms and no picture between for another second or more, the last of it not resting, until the game had made up what
  it was late by.
  Meanwhile the draws were kept for pictures that were not drawn (0.7 ms a frame, up to 2: at 59.8 s the frame went from 34.5 to
  32.5 ms as the rest began), and the frames were not held for their turn.
- **Nothing moves.** 140 to 144 s in map 96 and 185 s on in map 0 of the first, 84.5 s on in the second: the player stands
  still or is in a menu. No camera moves, so there is no picture between to make. 30 is right there.

Now (`pace_frame`, `between_room`, the late rule in `between_vsync`; `KF4_VITA_BETWEEN_ROOM=0`: all of it as it was):

- **Room.** Of the last twelve game frames, less the longest, the DMA thread's work (its waits left out) with a picture
  between added, and the game's thread's. What a picture takes is measured as they are drawn, as a part of its frame's work. The
  threads' times are the performance recording's; they are now counted whenever the frame rate is 60.
- **A rest begins** after five frames in a row late with no room (or more than one in five for a while), not after two slow
  seconds. The two slow seconds still rest them where the threads' times do not say why, but only if the last twelve frames
  were slow too.
- **A rest ends** when there is room, with 1.5% to spare: half a second at the soonest, twice as long each time it comes again
  within three seconds, up to 8 s.
- **Late with room** (up to the 2.5% over that does not count as slow): the lateness is let go, as what was waited for the screen
  is, and the picture drawn. The game's clock is then behind by that much for good, where before it ran fast to catch up.
- **Sizes**: the third late picture in a second makes the world smaller at once; the next 8 pictures are not counted.

**Computed first.** The code of the rule, compiled for a computer, was run over the frames of 19 recordings (57
minutes). It takes each frame's work from the recording, less what keeping the draws (1.8 us a draw) and the picture (6 us a
draw) took, both read from the recordings' own changes; a frame lasts as long as its slower thread; the chip's waits are the
recording's, but for a size too big being left at once. The old rule run so gives 0.2 pictures a second more than the
recordings on average, 0.9 at most. (Six recordings more, of 2026-12-19's earlier builds and of a test, are left out: the old
rule run over them does not give what was recorded.)

| 19 recordings | recorded | the old rule, computed | the new, computed |
| --- | --- | --- | --- |
| pictures a second while moving | 56.0 | 56.2 | 56.6 |
| a picture left out or back again | 2720 | 1921 | 415 |
| stretches at 60 under a second long | 121 | 109 | 17 |
| the game's speed | 99.4% | 99.5% | 99.2% |
| 186 s session, 20 to 25 s | 45.0 | 44.7 | 59.0 |
| 89 s walk, 45 to 50 s | 32.5 | 32.7 | 37.2 |
| 89 s walk, 60 to 65 s | 49.0 | 49.0 | 56.7 |

The mean hardly moves: most of what is under 60 is work that does not fit, and only less work changes that. What changes is
how often the rate does. `KF4_VITA_BETWEEN_LOG=N` writes each rest's beginning and end with the threads' times into the log.

**Measured on the owner's Vita** (the same build, `KF4_VITA_BETWEEN_ROOM=0` and 1; while the player moves):

| | 89 s walk, old | new | 186 s session, old | new |
| --- | --- | --- | --- | --- |
| pictures a second | 56.5 | 57.5 | 58.9 | 59.6 |
| a picture left out or back again | 71 | 13 | 72 | 46 |
| stretches at 60 under a second long | 25 | 2 | 8 | 5 |
| lines with a picture that stayed three vblanks or more | 15 | 13 | 19 | 3 |
| the game's speed | 99.9% | 99.6% | 99.5% | 99.8% |

(A menu timed with `--no-audio` alone waits 31 ms for the screen in every sixth frame, whichever the rule: the game's clock
is then not the sound's. `KF4_AUDIO_DEVICE_CLOCK=1` gives it the one it has in play, and the menu runs at 60.)

### Frame Rate 30, and frames held while no camera moves (2026-12-24)

The 89 s walk at Frame Rate 30 ran at 79% of its speed, 23.7 pictures a second: worse than at 60. Three causes, all from the
renderer's having been worked on at 60 since:

- **The world was always drawn whole.** The size (`frame_size`) goes down only in frames in which the game marks its world's
  end, and the marks were sent at 60 only: 40 ms of the chip's time a frame beside map 14's water. The end is marked at 30 as
  well now (`game/frame_interp.c`; `KF4_VITA_END_AT_30=0`: not). `DynRes` also held a picture at 30 to the one vblank it has
  at 60, and asked for the smallest size with nothing late; it has two there, and a size up is tried as at 60.
- **Three buffers.** With one frame late, the screen a frame behind and the next held for its turn (`FlipPace`), all three of
  the game's buffers were in use, and the DMA thread waited up to 33 ms for one in every other frame (`KF4_VITA_FLOW`). The
  two for the pictures between are lent to the game's frames while no such pictures are made: at 30, in a rest, with a still
  camera (`between_making`; `KF4_VITA_LEND=0`: not).
- **Frames as they came.** They were held for their turn only in a rest of the pictures between. Now also while none
  are wanted: at 30, and at 60 while no camera moves (someone spoken to; `KF4_VITA_EVEN_STILL=0`: not). It began at the
  eighth such frame at first, at the first since ("Frames held from the first still one"). In the 530 s
  session, 182 to 184 s, beside a shopkeeper: 12 pictures that stayed three vblanks before, 1 now.

| the walk at 30 | before | now |
| --- | --- | --- |
| pictures a second | 23.7 | 30.0 |
| the game's speed | 79% | 100% |
| lines with a picture that stayed three vblanks or more, of 2630 | 930 | 3 |
| the world's size | the smallest asked for, the whole drawn | whole |

### Dots and stripes in the walls, and pictures between at 16:9 (2026-12-14)

- **Two layers of the same triangles.** Some surfaces of the maps are two layers: the second is the same triangles with
  their corners in the opposite order. Both depths are the same numbers on a PS2. The chip's depth between the corners
  differs in its last bits with the order of the corners, so the layers showed through each other in patches of
  dots and stripes, each a tile of 32 pixels, that changed as the view moved (the rock on the right at the walk's vblank
  3316). `mesh_of` puts each triangle's corners in one order, by their places (`KF4_VITA_CORNERS=0`: as the game has
  them). 40 maps' pictures standing still are the same bytes with and without it; in the walk's 225 frames only those
  of that rock changed.
- **Squeezed pictures.** With `--frame-rate 60` and a 16:9 picture, the pictures between were drawn at 4:3's
  width in the middle of the screen, and so lay over the game's frames, one and the other by turns. Only the game's
  own buffers had been given the wide view. (The checks of the pictures between had all been at 4:3.)

### The fog, made at the corners (2026-12-24)

In rooms with near, thick fog its edge was a straight line across the floor (map 41, the room with what hangs from its
ceiling: clear to 450 units, full at 600; map 7's long hall: 1600 to 3200). The renderer made the fog at each pixel from its
depth, so on a floor it began at one row of the screen. On a PS2, VU1 makes it at a triangle's corners (`A + B / w`, held
to 0 to 255) and the GS runs it evenly over the screen between them: a large triangle that reaches into the fog grows
dark from its near corner on, and the edge follows the triangles.

GXM has no fog of its own for either. The vertex programs now make a corner's fog as VU1 does (`vertex_fog_source`) and
give it times w, and w; the fragment program divides the one by the other, which is even on the screen as the GS's is.

- **Triangles that reach behind the eye.** The game cuts those into 16 on a PS2, each piece's corners with their own fog; the
  chip draws them whole. Such a corner gives `A w + B / 2` instead, which puts the fog about where the pieces have it, and
  comes in from twice the range on, so that nothing jumps as the player walks.
- **Checked** against the game's own way (`--native-draw off`: VU1's code run, every triangle cut as on a PS2), in four views of
  map 41: the two of the floor differ by at most 2 levels of 255 (by up to 23 with the fog at each pixel); the others differ
  in a few hundred pixels, most of them the HUD's orb, which moves. Against the fog at each pixel, 13 views of maps 0, 6,
  7, 13, 17, 41 and 43 and 22 pictures of the Holy Forest walk, water and all, have the same models in the same places, and
  the fog is up to 11 levels apart in the walk.
- **The edge has the triangles' shape**, as on a PS2: across the corners of map 41's floor it is a row of low peaks.
- **vPos is not to be read in a vertex program.** With `fog_of(vPos)` the Vita's compiler made skinned models' places
  wrong: a door near the eye was gone, another far behind the fog was drawn bright, a knight was missing. With the same dot
  products written out again for the fog they are right, and views the fog does not reach are the same bytes as before.
- **The time**: none that can be seen. The Holy Forest walk of 89 s, the picture held at 960x544, twice each: the chip 6.0 and 6.1 ms
  past its turn on average (5.8 and 6.3 at each pixel), 57.4 to 57.6 pictures a second while moving (57.7). With the size left
  to itself 59.2 and 59.7 (59.1).
- `KF4_VITA_FOG=0`: at each pixel, as before.

### Fewer draw calls for the walls (2026-12-14)

A map is drawn as lists of small meshes, and at map 0 85% of their draw calls had the set-up of the call before.

- **Merged lists.** A list drawn in 20 scenes has its meshes' vertices and indices copied one after the other in the
  order they are drawn, at most 4 lists a scene. Stretches with one set-up are then drawn in one call; they are kept in
  pieces of up to 128 triangles, each with its box, so what is out of view is still left out. `--stats`: "lists of
  meshes merged". `KF4_VITA_GS_MERGE=0` turns it off; the pictures are the same bytes either way.
- **Uniforms** are written to their place in the buffer, not through the library's call, after a check of each one when
  its program is made that both give the same bytes. The matrices' products are done four numbers at a time. Its
  rounding is always to the nearest, so a few pixels differ by a level or two from before.
- **Skinned models** keep their registers' lists and set-ups as the maps' meshes do.

In the walk at map 0 a vblank takes 16.8 ms on average at 30 (18.2 to 19.8 in the table above, "Pictures between"), and
17.2 with `--frame-rate 60`.

### The Extras page of the System menu (2026-12-14)

The game's System menu has a sixth line on a Vita, Extras, which opens a page of three switches in the frame at its
right (`game/extras.c`, `port/include/port/extras.h`; patches in `ui.patch` and `player.patch`). Up and down choose, Cross
(or left and right) switches, Circle leaves. They are kept in `settings.json`'s `"extras"` as they are changed.

- **Performance Overlay**: the counts of `KF4_VITA_HUD=1`, now turned on and off while the game runs. Turned off in the
  menu, a dark copy of them stays in the menu's backdrop until it closes: that is the last frame played, with them in it.
- **Invincibility**: what hurts still hurts, but 1 HP stays. `Extras_KeepAlive` is where HP is taken and where dying starts,
  so it holds for hits, poison, deadly ground and scripts. A fall with no ground under it, which the game ends by killing
  the player, puts him back where he last stood for half a second. (`--invincible`, the tests', loses no HP at all.)
- **One-Hit Kills**: a hit of the player's weapon (bare hands, arrows and thrown items too) takes all the HP of what it
  hits; its magic is as it was. People are left out, as the automap tells them, and the last boss, which counts three
  hits and not HP, takes one.

Checked: the page on the Vita, its switches kept over a restart. In play on the Mac: at map 27's start a new character
dies within 15 seconds and with Invincibility fights on at 1 HP; with One-Hit Kills six enemies of 1500 to 4000 HP at maps
21, 25, 26, 28 and 35 fell to bare hands at a blow, and none of the six without it; the fall, with the player put 60000
units under the world. The last boss was not tried.

`KF4_SYSTEM_EXTRAS=1` gives any host the page (the overlay is then the frame-rate counter), and
`KF4_EXTRAS=performance,invincibility,one_hit` turns any of them on for a run.

### 4x MSAA, and where the frames' depth buffer is (2026-12-15; both on by default since)

4x multisampling (`KF4_VITA_MSAA=0` for none, `2` for 2x) multisamples the screens' scenes: their render target takes 4
samples a pixel, their colour surfaces resolve them as a scene ends (`SCALE_MSAA_DOWNSCALE`), the frames' depth buffers
(`depth_`, `between_depth_`) keep all of them, and each pixel program is made for its scene's mode (`ms_for`). The
other buffers the game draws into (the scrolling textures', the reflection's) stay at one sample. Edges are smoothed
(the HUD frame's diagonals, the meshes' outlines). A scene taken up again (the frame copied for a draw into it, 111 of
about 1200 frames at map 9) loads the resolved colour back, so those edges lose their samples there; the depth's are
kept.

The frames' depth buffer is in video memory (`KF4_VITA_DEPTH_CDRAM=0`: the main memory's, as it falls back to when
there is no room). The pictures between frames' depth buffer, never loaded or stored, is in the main memory's contiguous part
(10 MB of it with 4x MSAA), where the main memory's own was too short for the replacement movies' player at 60 fps. The frames'
was loaded and stored whole at every scene when this was measured, four times the bytes with MSAA; since 2026-12-24 a frame's
first scene does not load it ("The frame's depth not read back"). ms a vblank at real speed, `--frame-rate 60`,
the walk of `walk_tour.pad` from the tour's quick saves (four stretches of 300; 16.68 is full speed):

| map | depth in main memory | with 4x MSAA | depth in video memory | with 4x MSAA |
| --- | --- | --- | --- | --- |
| 9 | 17.75 16.84 16.90 17.03 | 18.26 18.22 18.31 18.34 | 17.68 16.74 16.85 17.30 | 18.02 17.13 16.85 17.58 |
| 110 | 18.94 19.07 20.10 20.16 | 21.48 21.53 22.60 22.64 | 18.34 18.46 19.50 19.59 | 18.50 18.61 19.66 19.73 |
| 0 | 21.93 21.95 19.73 19.24 | 23.98 24.14 21.98 21.19 | 22.14 22.03 19.46 18.76 | 21.75 21.78 19.54 18.84 |

So MSAA's cost is the depth buffer's traffic in main memory (8 to 12% slower there), and with the depth in video
memory it is about nothing, and that alone is 0.6 ms a vblank faster at map 110. What it costs is video memory: free
after everything is opened, 22.5 MB as it was, 20.5 with the depth there, 12.3 with MSAA too. Every map
(`tools/vita_tour.py`, at 30 and 60 frames a second) drew with no texture or mesh refused and its pictures as before
(they differ from this computer's by 5.28 on average against 5.31); the replacement opening played whole at 60 frames
a second with pictures between (2772 pictures, to its end).

The vertex work, at the same time: the maps' meshes and the skinned models are placed, lit and skinned by the chip's
vertex programs (the native draws: 600,000 of them in 1190 frames at map 0, 17.5 million triangles); what VU1 still
runs on the CPU, by its HLE, is 0.9 ms a vblank at map 9 and 1.3 at map 0. What the CPU spends on the draws is handing
them to the chip: 10 to 13.5 ms a vblank there (the out-of-view tests, the set-up from the registers, uniforms and the
draw calls: "Where the game's thread's time goes").

### The font's page named, not hashed (2026-12-15)

Profiled again (`KF4_VITA_STAGES`, the walk of `walk_tour.pad`), the CPU's time for the draws is now spread over a dozen
stages of 0.3 to 1 ms a vblank. "Uploads and copies" was the largest, and is now split in three (`ST_HASH`, `ST_STORE`):
1.4 ms a vblank at maps 0 and 110 went to hashing one picture, the font's 512x512 16-colour page, which the game sends
twice a frame (its texture tables' packets and `MenuTexture_Upload`), 128 KB each time. It is kept in the menus' heap,
`menu_heap_area`, a static array of the program, not EE RAM, so the known uploads (`port/gs/shared/known_uploads.h`)
never named it and the renderer hashed it whole. On the Vita a feed from the program's own memory is now named as one
from EE RAM is (`program_address_of` in `port/platform/gs.c`): not path 1 (VIF1's buffer of VU1's output) and not
libgraph's copy of a picture from off the game's memory (`port_libgraph_copy`), which hold other bytes each time.
`KF4_VITA_NAME_PROGRAM=0`, a test: as before.

| | before | after |
| --- | --- | --- |
| uploads hashed, ms a vblank, maps 0 and 110 | 1.41, 1.34 | 0.00, 0.00 |
| map 0 at 30, ms a vblank over 1200 vblanks | 17.61 | 17.26 (full speed in the last 300) |
| map 0 at 60, four stretches of 300 | 19.89 19.83 18.43 17.22 | 19.30 19.25 18.79 16.89 |
| map 110 at 60 | 20.35 16.89 16.85 16.85 | 19.30 16.85 16.87 16.85 |
| map 9 at 60 | 19.32 17.92 16.31 18.57 | 19.25 17.83 16.43 18.56 |

Checked: the menus' pictures the same bytes with it and without; every map drawn, none refused, differing from this
computer's by 5.28 on average as before.

What is left, at 60 frames a second:

- Map 9 is the chip's: the DMA thread waits for work 3.9 ms a vblank and the game's thread sleeps, while "scenes begun
  and ended" (where the CPU waits for the chip to give back a memory of primitives) is 4.3 ms. Twice the primitives'
  memories (12) made no difference at maps 0, 9 or 110. (A frame is not 8 of the chip's scenes, as this said at first:
  8 is `KF4_VITA_SCENES`, a setting of the stage sampler's. What the chip's time goes to: the next section.)
- The texture store is given the uploads in bursts, 178 times in 1800 vblanks at map 0 and 1.2 MB each (51 for the
  game's reads of the GS's memory, 127 for textures not met before): 0.9 to 1.1 ms a vblank on average. Giving it only
  what a read or a texture needs would take the order of the uploads kept by place.

### The chip's time is its pixels; the pixel programs in half precision (2026-12-15)

A frame at map 9 is one scene of the screen's, one of the 256x256 buffer the game draws into (what was drawn into it
while the screen's was open, drawn at that scene's end: `held_`), and the picture between's: no scene is begun again
in the middle (`KF4_VITA_GS_LOG_SCENES`). The chip's time for the screen's scene is 17 ms at map 9
(`KF4_VITA_SCENE_TIME=1`, which waits for the chip before and after each), and the profile of a picture between
(`KF4_VITA_BETWEEN_PROFILE`) shows where it goes: 1.9 ms with every pixel cut to one corner's tile, 19 ms drawn, so the
vertices are nearly nothing and the pixels nearly all. About 10 ms of it is the last 60 draws, a few dozen blended
quads of the game's own (the fire's glow, over much of the screen); without textures the scene is 14.3 ms, without
blending 14.5, without 4x MSAA 15.7.

- **Half precision.** The pixel programs did their sums in 32-bit floats; the chip does 16-bit ones faster, and a
  colour of 8 bits a channel cannot tell them apart. The colour, the texel, the fog's colour and the alpha test's
  values are now `half` (the texture's coordinates and the fog's depth stay floats). The same picture between: 15.4
  ms, from 19.0.
- **The depth not loaded at a frame's first scene.** Tried, with the frame's first scene found as one in the other
  screen after a vblank: 0.2 ms of the chip's 17. Not kept, for a gain that small against a frame the game might draw
  over the depth of the one before.

ms a vblank at real speed, `--frame-rate 60`, the walk of `walk_tour.pad` (four stretches of 300; 16.68 is full speed):

| map | before | half precision |
| --- | --- | --- |
| 9 | 19.89 18.07 17.35 17.63 | 19.87 16.41 16.75 16.74 |
| 110 | 20.27 16.87 16.85 16.83 | 20.39 16.79 16.83 16.87 |
| 0 | 19.56 19.23 17.83 16.59 | 19.47 19.24 17.82 16.87 |

Map 9 is at full speed at 60 after the first stretch; maps 110 and 0 are the CPU's and are as they were.
Checked: every map (`tools/vita_tour.py`) drew with none refused; the Vita's pictures against the build before's differ
in a few thousand pixels each, none by more than 16 of 255, the rounding of 16-bit sums. The first map of each run of
32 differed more, caught in its fade-in; drawn again alone, map 35 differs from this computer's by 10.6 with half
precision and with floats alike. `KF4_VITA_HALF=0` (a test): the floats.

### The menus at 60 (2026-12-15)

The game's menus run a step a vblank (`Menu_Run`, `Menu_EndFrame`: 60 a second, each a field of 224 lines, drawn into
FBP 0 and 70 in turn), where play runs a frame every two. On the Vita the System menu over play stepped at 30 (33.37 ms
a vblank, `KF4_VITA_GS_PACE`), and at 40 with `--frame-rate 60` (25.02): the game's thread waited for the DMA thread
71% of the time, and that one for the chip's memories of primitives (22 s of a 1300-vblank run).

The cause was the last draw of each field, the brightness (`Menu_DrawBrightness`): a sprite of the field drawn over
itself, texel for pixel, times the brightness's grey, with no blend. A draw that reads the frame it is drawn into
meant a copy of the frame (a scene of its own) and the frame's scene begun again after it, so each field was three
scenes, and with two buffers that take turns at every vblank the chip was a vblank behind. It is now the frame times
the colour as the in-game brightness pass already was (`frame_times_colour`, add_primitive: blended `2 Cs Cd`, the
colour's channels only), and nothing at all at 128.

| ms a vblank in the System menu over map 9 | before | after |
| --- | --- | --- |
| at 30 | 33.37 | 16.68 |
| `--frame-rate 60` | 25.02 | 16.68 |
| waiting for the chip's memories of primitives, the whole run | 22017 ms | 52 ms |

The title's menus were at 16.68 before and after. Checked: the menu's picture against the old way differs only in the
lower half's rows, which the copy (the field read back through the frame's 544 rows) had moved a row; the new one is
the frame's own pixels times the colour. `KF4_VITA_SELF_PRODUCT=0` (a test): the copy, as before. `--stats` counts them
("frames times a colour read from themselves").

### Dynamic resolution (2026-12-15)

With `--frame-rate 60`, where the chip is late with pictures the world is drawn smaller, 720x408 or 640x368, as
Killzone: Mercenary and WipEout 2048 did, and the HUD, the menus and the text stay at the whole size
(`port/gs/vita/vita_gs.cpp`, `world_`, `finish_split`, `composite`, `DynRes`):

- **The split.** The game marks the world's end (`FrameInterp_EndWorld`, after the hands, before `Hud_Draw`). A frame of
  play's world is drawn into a buffer of its own (`world_[0]`, swapped into the frame's place, so that what reads the
  frame reads it), in its top left at the smaller size; at the mark its scene ends, and the frame's own buffer is drawn
  into at the whole size: the world scaled up (each pixel the four nearest blended), then the rest. A picture between
  does the same at the tape's `T_SPLIT` (`world_[1]`). A frame with no mark (the title, a menu that draws no world)
  is drawn whole.
- **The rest** is drawn with no multisampling (its sprites have no edges of their own to smooth: the chip's time for
  it at map 9 2.8 ms against 3.8) and neither reads nor writes the world's depth (10 MB each way with 4x).
- **The choice** (`DynRes`, on the display's thread): a picture is late when the chip still drew it to within 4 ms of
  the vblank it was due at (it is queued once all of it is sent, so only the chip holds it). Three late in a second: a
  size smaller, at the third (at the second's end until 2026-12-23; to the smallest size by another rule, "The smallest size
  only where it helps"). A second with none, for 5 seconds while the pictures between are drawn: a size bigger tried, and if
  that is late again at once, the next try waits twice as long (up to a minute).
- Map 9 at 720x408: the chip's time for a frame 13.0 ms against 15.5 at the whole size (the world 10.2, the rest 2.8,
  of which 0.5 the scaling up). With the pictures between always drawn (`KF4_VITA_BETWEEN_ALWAYS=1`), map 0's pictures
  the chip was late with in the pace run: 302 at the whole size, 87 at 640x368, 99 chosen as it went. Map 0 is still
  not at 60 (20 ms a vblank): its frames are the game's time, not the chip's. Map 9 and map 110 hold 60 at any size.
- The two buffers take 4.4 MB of the video memory (11 MB was free); without it, the whole size only.
- Switches: `KF4_VITA_DYNRES=0` (always the whole size), `KF4_VITA_SIZE=0|1|2` (always that size, a test),
  `KF4_VITA_SIZE_WHOLE=1` (a test: the whole picture drawn smaller and scaled up by the display, HUD included, which costs
  the chip nothing more), `KF4_VITA_REST_MSAA=1` (the rest with multisampling), `KF4_VITA_SPLIT_NOSCALE=1` (a test: the
  rest's cost alone). `--stats`: the pictures at each size, the steps, the late pictures; with `KF4_VITA_SCENE_TIME=1`
  the world's and the rest's scenes timed apart.

### The clocks after the Vita sleeps (2026-12-15)

The game asks for the fastest clocks at its start (processor 444 MHz, bus 222, GPU 222). The system puts its own back
when the Vita wakes from its sleep, and nothing asked again: a session reported at 12 to 15 frames a second, where every
map tried (0, 9, 12, 27, 99, 110, the village, with the player's settings and the overlay) played at 30. Now
`port_vita_stay_awake` looks at them once a second and sets them again where they are lower, with a line in the log
("the clocks were lowered").

### The menus' packets, and the Equipment page (2026-12-15)

The Equipment page ran at 20.6 ms a frame (48 pictures a second; the menus ask for 60, the first page holds them). The
world is not drawn behind a menu: the backdrop is a picture of the last frame, and no native draw is made while one is
open. The page's cost is its figure: about 2,400 primitives in 350 draws a frame, each body part twice (flat, then its
texture over it), sent by the game as about 330 packets (222 KB) on the GIF channel, a packet at a time, each waited
for (`menu_draw.c`'s `send_packet`, `pc_wait_packet_sent`). The DMA controller finished each transfer, the renderer's
work on it included, before clearing STR, so the game and the renderer took turns: in the profiling build the game's
thread waited 55% of the time. Now (`port/platform/dmac.c`, "The GIF channel's small transfers, copied") a channel 2
transfer is copied as it is read and the game let go, and while the renderer is given the copies the game's next start
is read too, between pieces and every 32 qwords the renderer's reader reads. The Equipment page is 19.0 to 19.6 ms
(about 52 pictures a second); its pictures are the same, byte for byte, with `KF4_DMA_GIF_COPY=0` (as before) and
without. What is left is the renderer's own time on that thread, all but 1.4 ms of the frame: 7.4 ms reading the
packets and 7.7 ms making the primitives, spread over the GIF front end and `add_primitive` with no one place most of
it (a profile of the renderer's functions: `-DKF4_VITA_PROFILE_RENDERER=ON` with `KF4_VITA_PROFILE`, in a build
folder of its own). Writing the vertices into cached memory and copying them out whole changed nothing.

### The menus' models drawn whole (2026-12-19)

The figure above is the bare one. In full armour the page was at 52 ms a vblank: 901 packets (795 KB) and 1,539 draws. Now:

- **A strip read whole.** A PACKED tag of ST, RGBAQ and XYZF2 that is one strip of triangles is taken at once and each of
  its vertices made once (`GifEvents::strip`; `KF4_VITA_STRIPS=0`: as before). The pictures are the same to the bit; the
  bare figure went from 19.1 to 16.7 ms. What is still sent as packets goes this way.
- **A part given whole** (`game/native_draw/nd_menu.c`, `port/include/port/menu_model.h`): the three drawers of
  `menu_draw.c` (`PoolPart_Draw`, `PoolPart_DrawTinted`, `PoolSlot_Draw`: the figure, the items, the key items) hand the
  renderer a part with its matrix and its parent's, by a register write the GS does not have (0x79). The part is a mesh in
  the chip's memory, kept by what is in it; the chip moves the points. Strips with the same registers are one draw, and
  the shines come after them; a part that is seen through somewhere keeps the game's order. A part with a fog, flat
  strips of several colours or a w that is not 1 goes by packets. `KF4_VITA_MENU_MODELS=0`: all do.

| Equipment, a vblank | before | after |
| --- | --- | --- |
| the bare figure | 19.1 ms | 16.7 ms |
| full armour | 51.7 ms | 16.7 ms |
| full armour: the game's thread | 50.4 ms | 8.6 ms |
| full armour: draws | 1,539 | 209 |

At most 0.3% of the picture's pixels differ by more than 8 of 255, at the models' edges: the GS's points were whole
sixteenths of a pixel. These screens have a depth of 32 bits, whose steps are not spread evenly (`add_primitive`): a model
placed by the chip must use the same steps, or the panels cover it.

**The King's Map** (`NativeDraw_ViewerFrame`) is a loop of the game's own with its own camera, and drew every map record
through VU1, which was imitated: 182 ms a vblank at map 29. Its models are native draws now. It shows 30 pictures a second,
as the game has it, and the game's thread needs 11 to 17 ms of each 33 (maps 29, 37, 43, 97, 101, 115). At most 0.15% of
the pixels differ by more than 8 of 255.

### The fires' glow at half size: not done (2026-12-15)

Tried for map 9's glow (draws 64 to 112 of a picture, 6.6 ms of its 15): light added (blend `141f`, the GS's sprites)
and taken away (`143f`, the effect models' quads) could be gathered apart, at half size, and added and taken from the
frame after, were the draws free of the world. They are not: counted at map 9, the added light's draws test the depth
(GEQUAL) 16,000 times to 3,700 not, the light taken away's 15,000 to none, and left out (those that do not test it)
they cost 0.4 ms. A buffer of half the size has no depth of the world to test against: the glow would show through the
walls and the hands, or each glow program would test a depth buffer read as a texture and throw its pixels away, which
turns off the chip's own hidden surface removal for those draws and costs about what the smaller size saves. Dynamic
resolution draws the glow smaller with the rest of the world where the chip is late. `KF4_VITA_BETWEEN_PROFILE` now
shows each draw's depth test (`z`: the function, 6 GEQUAL, 7 always; 0x10 written).

### Shadows, the reflection and the effects: the chip's time (2026-12-15)

`KF4_VITA_SCENE_TIME=1` now also times the scenes of the game's own buffers. The pace run at 60 (walk_tour.pad from the
tour's quick saves), the chip's time for a screen's scene, with `KF4_VITA_GS_LEAVE` leaving parts out:

| map | all | no shadows (2) | no effect models (1) | the game's own buffers' scene |
|---|---|---|---|---|
| 9 (the fire, the reflection) | 15.54 ms | 15.54 | 12.98 | 0.82 ms (the reflection: the world mirrored into the 256x256 CT16S target at FBP 350) |
| 110 | 12.16 | 12.51 | 12.16 | none |
| 0 (outdoors) | 16.65 | 16.36 | 16.43 | none |

- The shadows cost nothing to speak of (within the runs' spread), and the reflection's scene under a millisecond (its
  256x256 pixels are few): neither is worth drawing smaller.
- The effects are map 9's cost: the effect models (program 0x700) 2.6 ms, and the GS's own blended sprites of the fire's
  glow (`v9` in `KF4_VITA_BETWEEN_PROFILE`) about 4.5 more. A glow drawn at half size would serve the maps with such
  fires only: map 0 is over 16 ms with no effects to speak of, its walls and sky alone.

### The save points' pictures (2026-12-15)

A save shows, on the system's screens of saved data, a picture of the place of the save point it was made at: views
chosen by hand at the Vita, one for each of the 19 save points (The Forge's three maps, its ice, its magma and the third,
one each). What is kept in the repository is where the player stood for each (`tools/save_views.txt`: map, position,
look and heading); the pictures are the game's, and stay on the Vita.

- **Choosing them** (`game/save_views.c`): `KF4_SAVE_VIEWS=MAP[:N],MAP[:N],...` takes the player, once in play, to each
  map's start (the teleport) and then a few steps from its N'th save point (map objects of kind 20), on a floor
  (`Collision_FindFloorBelow`, 8 ways round it), facing it; a map whose script puts the player back at its start (map
  99's opening, behind its door) is overruled for 30 seconds. The HUD fades when idle and the counts are off, for the run.
  Files dropped in `ux0:data/holyland/save_views/` over FTP are its commands: `grab` (the screen, 960x544 RGBA, as
  `grab_MAP_K.raw`, and where the player stands and looks as `grab_MAP_K.txt`), `next`, `back`, `again`, `turn` (a
  quarter further round the statue) and `clear` (the enemies within 4000 of the statue put to death: the Widda Queen
  stands in front of hers). The log lists the map's save points and its spawns by type. `KF4_SAVE_GRAB=1` alone takes only
  `grab`, wherever the player plays (a picture of a fault). The screen is read on the
  renderer's thread, at a vblank (`port_screen_grab`, port/platform/gs.c): read from the game's thread while the
  renderer drew, it crashed the chip and the Vita had to be restarted.
- **The icons**: `tools/vita_save_icons.py` finds the grab taken at each place of `tools/save_views.txt`, cuts it to
  320x176 (8 rows off the top and the bottom) and puts it at `ux0:data/holyland/save_views/icons/MAP.png`.
- **A save takes its picture** (`port/platform/vita_savedata.c`): as a save is written, the save point nearest the
  player, among those of both loaded maps (a statue by a map's edge can belong to the next map), names the map
  (`SaveViews_StatueMap`), and that map's icon is written into the save beside it (`iconN.png`, the slot's `iconPath`
  `savedata0:iconN.png`), so the save shows it wherever it goes. No icon for the map: the slot has none, as before.

**All of them** (2026-12-15, a survey of every map on the Mac with `KF4_SAVE_VIEWS`, whose log now gives each save point's
area as the save list names it, `kind_param_0`): the save list knows 20 areas (messages 400 to 419), and their save
points stand on 22 maps, the Refinery's on The Forge's three. The views were first chosen for 19 maps; three were missed,
as Prima's guide marks no save point on them, and chosen the same day: **005** "Palace Underground" (the Catacombs, the
Giant Spider's lair, at -1900 0 -2100), **102** "City Lvl 3, South" (480 0 -11250) and **113** "Graveyard" (-11750 6550
-650). All 22 have their place in `tools/save_views.txt` and their icon on the player's Vita. Map 38 (The Dark
Sanctuary) could not be teleported to, but every area is accounted for without it.

Left for later: another Vita has no grabs, so no icons. The game could take the pictures itself, from the places in
`tools/save_views.txt` (the position, look and heading are exact; the light, the enemies and the moving water are
not), at the first start or from the Extras page.

**Unseen by Enemies, the enemies that went by their own checks** (2026-12-15): the Slashers (map 20) wake when the player
comes within their reach (`Slasher_WaitForPlayerNear`), and the Stone Guardians (map 15 and others) chase anyone inside
the ground they keep (the zones of `StoneGuardian_ThinkMode*`); with the switch, neither (`enemy.patch`). And a passing
player was still swung at, by any enemy, since whether to attack is asked apart from whether the player was seen
(`EntityAi_CanAttack`, which now says no: `entity.patch`).

### The MP bar, a quick turn on a ladder (2026-12-15)

- **The MP bar** (the "C" at the left of the HUD) was never drawn on the Vita. `Hud_Draw` draws it in three steps: the
  bar's shape in black, writing the frame's alpha (ATST NEVER, FB_ONLY); the shape again where its alpha is under the
  MP's share (ATST LESS, AREF the share) with FBA, which sets the top bit of the frame's alpha; and its colour with DATE
  where that bit is 1. The renderer stood the stencil in for that bit only for the creatures' shadows (DATE with FBA),
  so the colour's test met a cleared stencil and drew nothing. A draw with FBA and no DATE now sets the stencil
  (`Setup::stencil` 4: always, REPLACE with 1), and a run of such draws starts with the clear, as the shadows' do.
- **The quick turn** neither starts nor goes on while the player is on a ladder (`Ladder_Start`'s status bit 36), where
  the game holds the view to the ladder (`game/console_controls.c`).

### A freeze (2026-12-15)

The player saw the game stop twice after standing a long while at a busy place: the picture still, the HUD gone, the
music playing on. Nothing was left to read: log.txt is written again at each start.

- **log_before.txt**: each start keeps the run before's log beside the new one.
- **The freeze watch** (`port/platform/vita.c`): a thread of its own looks every second at the pictures given to the
  screen (`port_vita_flips`, counted by the display's callback, each movie picture and the error dialog). When none has been for 20
  seconds, it writes `[vita] FREEZE` into the log, with whether the game's vblanks went on and the memory left, and then
  stops the program with a fault of its own: the system's crash dump (`ux0:data/psp2core-*.psp2dmp`, `tools/vita_dump.py`)
  shows where every thread stood. `KF4_VITA_FREEZE_DUMP=0`: only the line. A suspended program's threads all stand
  still, the watch too, so the time away is not counted.
- From 2026-12-15 to 12-19 it did not count movies, which are drawn into the one buffer on the screen: it took the
  opening movie for a freeze and stopped the game 20 seconds into it. It also stopped a game left paused for 20 seconds:
  pausing leaves one picture on the screen. Now a game that reads the pad and draws nothing is taken to be waiting for
  the player and left alone, with one line in the log.
- The line itself goes to the memory card. A card that does not take it within 5 seconds is the likelier reason that the
  game stands still: then the watch writes that down and waits for the card, and stops nothing (2026-12-19).
- Every 5 minutes it writes the memory left (`free memory after N minutes`), which a leak would show going down.

### A recorded session (2026-12-19)

The System menu's Extras page has **Record Session** (never kept in settings.json, so each is started by hand). Turned on,
the game waits for the menu to close, is quick saved into `ux0:data/holyland/sessions/<date>_<time>/` and loaded from
there at once (the picture fades and comes back). From the first frame of play on it keeps what the pad sends, where the
player is and each frame's times, until it is turned off or the game is closed (the last few seconds may be lost then).
The player's quick saves and saves are not touched.

`--session FOLDER` plays it again on any build: the same start, settings and random numbers, the same input at the same
vblanks (the game counts its time in vblanks, however long each takes). The enemies' ways can still differ a little, so
each game frame the player is put where they were then; the log says how often that was needed (`port/platform/session.c`).

```sh
VITA_IP=<address> tools/vita_session.py run --name before       # the last session on the Vita, with out/vita/kf4.vpk
VITA_IP=<address> tools/vita_session.py run --name after        # ... and after a change
tools/vita_session.py report after before                       # the two side by side, every 10 seconds of play
```

Where nothing is pressed for ten seconds or more (the game paused, the player away) the run and the report leave all but
its two ends out: the session is sent to the Vita again as `SESSION_short` with its times closed up. The player is put on
the recorded track at each frame, so the rest of play is the same but for what the creatures did meanwhile. `--whole`
plays all of it.

**The first one the player recorded** (290 s, 100 of them away; maps 0, 96, 95) had 11 stops of 190 to 400 ms, one every 10
to 25 s of walking. The textures' memory (32 MB) filled and everything in it was thrown out and made again in one frame. What filled it
was the HUD's shortcuts: each item's picture (32 KB) was copied into the HUD's packet each frame, so to the known uploads,
which go by address, it was a new texture each time. They are now sent from one place (`HudImage`, game/hud_packet.h):

| The same play | Recorded | Before | After |
| --- | --- | --- | --- |
| New textures | 362 MB | 227 MB | 8 MB |
| All of it made again | 11 times | 7 times | never |
| Speed | 98.1% | 99.2% | 99.8% |
| Pictures a second | 52.2 | 55.0 | 56.6 |
| The slowest 5% of frames | 42 ms | 38 ms | 36 ms |

(Speed and pictures with the idle stretches left out. The replay before had only the Select shortcut filled: a session did
not keep its shortcuts then. It does now, in its `hands/`, and the one after had all that the player had.)

Sessions hold the player's save and settings: they are kept in `~/holyland-perf/sessions`, never in the repository.
`KF4_SESSION_RECORD_AT=VBLANK` records a pad script's play, to test the recorder.

For places nobody has played, `tools/vita_survey.py` puts the player at several places of each map, turns them right round
at real speed and lists the maps and the views by speed; `--compare` sets it beside an earlier survey.

Every map, some 1,237 views (2026-12-19, before and after the day's work; a vblank is 16.7 ms):

| | first | after the creatures' parts | after the new textures and the late pictures |
| --- | --- | --- | --- |
| the game's speed, mean | 96.8% | 99.0% | 99.6% |
| pictures a second, mean (some maps rest at 30 or 40) | 48.7 | 57.0 | 58.3 |
| 95th percentile of a frame | 47.6 ms | 40.1 ms | 38.5 ms |
| views under 95% of the speed | 257 | 73 | 18 |
| views under 80% | 34 | 8 | 2 |

The slowest views of the last one are single long frames, which come at other places the next time: five maps measured again
(15, 20, 44, 103, 111) had none of their worst five again under 96%.

### The freeze, found (2026-12-19)

In a survey of every map the game stood still twice, for 3 and 34 seconds, and both times its thread was inside a `printf`:
the log went to the memory card a line at a time, and a card can take that long to take a write. The same happens to
anything the game writes while it is played. So the log, the explored maps and the hands' file are now given to a thread
of their own (`port/platform/vita_card.c`), which writes them when the card lets it. A write that took more than a quarter
of a second is a line in the log, `the memory card took N ms`.

This fits the freezes met while playing (the picture stands, the music goes on), but none of those left a log, so it is not
proven to be all of them. The freeze watch (above) stays.

### A second freeze, caught by the watch (2026-12-19)

The player's game stopped after 15 minutes, with a log and a dump: `sceGxmBeginScene: 0x805b0003` (a value refused), every
draw after it 0x805b0006 (no scene), then the renderer waiting in `begin_scene` for the number of a scene the chip was never
given.

- **Why**: with the world drawn small (dynamic resolution) the frame's slot holds the small world's buffer until the world
  is whole. A frame can be left in the middle and gone back to, when a vblank falls before its world is whole. If its own
  buffer was still on the screen then, `begin_scene` moved it into the spare, and so left the small size on the spare. A later
  frame took that buffer as its own at the whole size, and the chip's library refused a scene of 640x368 over a target of 960x544.
  It takes a frame that is late just as the pictures between start again, so it was rare.
- **Now**: a frame half drawn is not moved (it moves as its second half begins) and no picture between is made of one; a
  frame's buffer is set to the whole size as it begins; and a scene that is refused is dropped, with nothing left waiting
  for it: one frame is lost, and the game goes on.
- **Tests**: `KF4_VITA_TEST_REOPEN=N` leaves and takes up again each frame after the Nth (before the fix: the player's
  errors, in their order, and the freeze), `KF4_VITA_TEST_SCENE_FAIL=N` has one scene in N refused.

### A third freeze: the player put at no place at all (2026-12-26)

Met while playing map 105 (Sorrow Mode), six minutes in. The watch faulted for its dump, but the system never finished the
file (a `.tmp` of 4 KB, whose start could still be unpacked): the main thread was at work in `Player_Move`, with the player
at x = 2.6e21 and two thousand million steps of 25 units left to walk him back.

- **What put him there**: a gate of map 105 that has swung up on its side. `Collision_CylinderEdge` pushes the player out of
  each side of a gate as seen from above, and two of this one's sides then have no length: 0 / 0. On the PS2 that is its
  largest number, "past the side's end", a miss. Here it is no number at all, and every comparison let it through as a hit.
- **The fix** (`patches/game/collision.patch`): a side with no length is a miss, as on the PS2; a player exactly on a side
  is pushed out by its front (0 / 0 again). `Player_Move` also puts the player back where he was, with a `[player]` line in
  the log, should anything else ever put him past a million units or at no number.
- **How it was found and checked**: on a computer, the game played at random from quick saves, the player put beside doors,
  gates and creatures every second or two. Map 105 threw him within 6500 frames, and the next frame hung just as the
  dump shows (the same height, 81.66666); with the fix the same play goes on past it, and 2600 frames on each of the other
  63 maps saved put him nowhere. `collision_near_test` has the gate's own side.

### Standing still less often while walking (2026-12-19)

- **Textures made.** Half of a map's textures are one upload's picture as it was sent: taken as they are
  (`decode_straight`). The rest are read out of the GS's memory a block at a time, not a texel at a time.
- **The uploads given to the texture store.** The store is given the uploads only when a texture not met before is drawn,
  and was given all of them: a map's packs go to the same places in turn, and each block of each was written down as its
  upload's, 15 ms for each new texture. Now an upload is given with the blocks still its own (`BlocksHeld`), and a known
  block's bytes are not hashed to name them.
- **The uploads compared.** A map's uploads are named once and compared with their bytes from time to time. All were compared
  in one frame, every two seconds: 35 to 55 ms. Now 4 KB at a time, each block in its own turn.
- **The disc read by a thread** (`port/sdk/libcdvd.c`). The game starts a read, goes on, and asks each frame whether it is
  done; that is how it streams creatures and the next map. The port read where it was asked, and the game stood still for
  it: 35 to 65 ms for half a megabyte. Not with `--fast`, whose pictures are compared; `KF4_VITA_DISC_THREAD=0`: as before.
- **Models that do not change** are looked at less often (`rd_meshes_from_blocks`): after 256 frames a part's blocks' headers
  are summed one frame in 4, and the blocks hashed one in 32. A block changed after that can show up to 32 frames late.
- **The button pictures** are unpacked by a thread at the start, not when the first menu opens.

**The game's speed before the pictures between** (`between_vsync`): no picture between is drawn while the game is more than
4 ms late by its clock (`port_vita_late_us`). Before, the rests (above) came only after two seconds of it: in the fullest
rooms the game ran at 60 to 80% of its speed with two thirds of the pictures. `KF4_VITA_BETWEEN_LATE=0`: as it was. (Since
2026-12-23 only where the threads have no room for it: "Rests by the threads' own times".)

`KF4_VITA_STAGES_SLOW=MS`, with `KF4_VITA_STAGES`, writes what each vblank longer than that was made of.

### A creature's part in a few draws (2026-12-19)

The game's models are strips of about ten triangles, each drawn with its texture and then, for many, with its shine, the
state changed at every one. Where there are creatures that was 70 to 90% of the draw calls, and a draw call costs the CPU
10 to 15 us. Now a part's strips are kept as one mesh, those of one set-up together (`SkinList`, `make_skin_list`).

The order of the pieces matters where one is seen through. A part's groups are drawn solid ones first, then their shines,
then those with a texture whose alpha is under 1 somewhere, each with its shine. Drawn in the order they came, a beard's
edge was drawn before the face behind it, and had the wall behind the head in it. A texture is known to be soft from the
palette's entries its texels use. Creatures that are faded or glow as a whole are drawn as before, strip by strip.

Six maps with many creatures (97, 43, 17, 44, 37, 34), three places each, eight headings: 392 to 237 draws a vblank, and with
the disc's thread 47.4 to 54.8 pictures a second. 27 pictures are the same with `KF4_VITA_SKIN_MERGE=0`, but for two in which
the world had been drawn at another size.

**Hidden behind walls: not done.** Counted with the chip's visibility test in six heavy maps, under 2% of what is drawn is
behind something else: the game already leaves out the rooms that cannot be seen.

### Pictures that stay, other than while walking (2026-12-23)

Three recorded sessions' pictures that stayed for 4 vblanks or more, set beside what the player pressed (`input.pad`):

- **The longest are the game's own pause.** START holds the last picture until START again (`GameLoop_UpdatePause`): the
  picture that stays for 22 vblanks, and the one for 206, begin at a START and end at the next. perf.csv has them as one
  long frame with little work in it.
- **A real save** (only in a session's `recorded.csv`: a replay has `--saves none`): 193 vblanks of choosing in the
  system's screen, and about 1.5 s in which the game's thread was at work and no vblank passed. That was the list and the
  write ("Saves", above).
- **The save, shop and smith screens closing**: 5 vblanks. The screen waited for a field, then for one more, and the first
  frame after it needs the other field, so for two more. The menu (`Menu_Run`) ends without the one more; now these three
  do too (ui/trade.c in ui.patch), and it is 3. The fields come in the same order, so the game's frames fall on the same
  ones as before.
- **The first of these screens in a run** makes the button hints' sheet for the chip as it is first drawn: 4 MB with
  hints drawn 1024 pixels across, about 50 ms on the DMA thread. **The first frame of the world after a shop** has cost the
  DMA thread 120 ms. Both are the renderer's, and still there.

### An upload sent again, by place (2026-12-23)

Map 13 sends 110 to 120 uploads a game frame, nearly all the frame before's, and the DMA thread took 1.73 ms a vblank
for them ("uploads and copies"), 0.67 to name them and 0.29 to find their textures again. Few change nothing at all: two
packs of 458 KB take turns at each of two places, and the models' textures and palettes go over their ends, so 61% of the
uploads put back what another had written over. The time was the count of blocks. An upload that changes a place wrote each
of its blocks into three tables of 64 KB, and a texture read there after it went through all of its own again. The player's
session of 89 s, its uploads and TEX0 writes taken from the same session played on a computer, a game frame:

| | by block | by place |
|---|---|---|
| blocks written into the tables | 20,400 | 4 |
| blocks read for the textures' signatures | 17,700, and the palettes' | those of 0.5 signatures |
| numbers looked at instead, one a rectangle | | 11 or 12 an upload |
| the session's uploads, palettes and textures on an M4 Max | 153 ms | 37 ms |

- **Which upload wrote each block last** is `port/gs/shared/block_owners.h` now, out of `vita_gs.cpp`, so that a computer
  can test it. An upload over whole blocks only leaves its name and its number with its rectangle. The rectangles that
  share a block are listed once, when each is first met. An upload is already there when its rectangle's last write has its
  name and none of the list has a higher number; a texture's signature is kept by the last write that covers it (or two
  that do together: textures lie across the two packs) and those since, in their order.
- The tables by block are still there, written when something has to look at them: a signature not met, a copy, an upload
  over parts of blocks, the store given the uploads. A block keeps the write of the highest number, whatever the order
  they are written in. The names, the tokens and the signatures are the ones there were, so a texture is found or made
  exactly when it was before.
- An upload not in the tables yet has its known block's id only, so the front end says when a block is about to be
  forgotten (`known_upload_forgotten`) and all are written first. `--stats` counts uploads lost, which should be 0.
- **TEX0's palette**: the same words as the last load's, with nothing uploaded since, end there.
- **Naming**: what is compared is what was (`KnownUploads::same_bytes`), with fewer waits for memory. The kept copy's 16
  places are side by side (8 cache lines, not 16 apart), the game's 16 are asked for together, and a small block or a 4 KB
  part is compared with what comes next asked for ahead. The front end keeps the blocks it named last, in front of
  `KnownBlocks`' lock.
- **Tests**: `pcr_textures_test` plays frames of packs, textures, palettes, copies and pictures with no name by place, by
  block and into a plain GS memory; `known_uploads_test` holds the two ways to look against each other.
  `block_owners_bench` (built by name, not one of ctest's) tells times for a pattern like map 13's.
- **On a Vita** (the same build, both switches at 0 and as built; the 89 s walk): the DMA thread's work in a game frame of
  map 13 with 230 to 260 uploads, 32.1 ms before and 28.0 now, over the whole walk 24.2 and 21.0; 56.1 pictures a second
  before and 58.0 now, a picture between left out or back again 19 times before and 7 now, lines with a picture that
  stayed three vblanks 9 and 1. 22 pictures of the walk the same, the frame's last column aside (below); 0 uploads lost.
  `KF4_VITA_BY_PLACE=0` and `KF4_VITA_NAME_PLACES=0` are the ways before.

### Textures straight from their uploads (2026-12-24)

On a Vita the menu's first frame takes 24 to 31 ms (six runs), 73 with `KF4_VITA_STRAIGHT=0` (three runs; 1 MB of new textures,
the DMA thread's time 22 to 29 and 72; earlier builds had 52, below): the picture before it stays no longer than it should.

The first frame of the menu took 52 ms, 38 of them the DMA thread's for its ten textures: 10 the store given the 92 uploads
that had waited (the menu's file is sent all at once, 84 uploads and 1 MB, in the frame before), 19 the texels read out of
them, 9 the texels put into the chip's memory. Each texel went through the caches five or six times: into the GS's memory by
block, out of it into a vector, a look for a mod's finer picture (a hash of every 512 by 512 texture of palette entries with a
blank top, the letters' too, mod or none), the copy to the chip, and a look at which of the palette's entries are used.

- **`port/gs/shared/straight_texels.h`** writes a texture's rows into the chip's memory from its uploads' bytes, in the
  memory's order, and the store is given nothing. `BlockOwners::uploads_of` says which upload each block is of. Taken: 8, 4,
  32 and 24 bits out of any number of uploads of their own format, and 8 and 4 bits out of 32-bit pictures (each block's 256
  bytes put in order with NEON). A palette is read so too (`straight_palette`).
- **What is refused is the store's as before**: a block that a copy, a picture with no name or nothing wrote, another format,
  an upload that covers a part of a block, a texture read only in part. The uploads that wait are given to the store then.
- **One answer is another than the store's**: after a copy inside the GS's memory of something never uploaded, the store takes
  the whole 8 KB page it wrote to as drawn over, and has no texture for an upload in the page's other blocks. Straight, that
  texture is read, and is what the GS's memory holds. Random runs found it, not the recordings.
- **The palette's entries**: a texture is drawn blended when a texel's alpha is under 0x80. All the entries a texture uses
  were counted. Now only the palette's entries with such an alpha are looked for, up to the first texel that has one, as the
  rows go by; what is learnt is kept with the texels, and another palette looks only for what is not known.
- **A mod's finer pictures**: nothing is hashed when no mod has one (`port_buttons_any`). The North American disc's hints
  are known by a hash of 64 bytes at a time.
- **Naming**, the copy kept of a new upload (some 9 ms of that frame): tried 1 KB at a time, the next 1 KB asked for
  meanwhile. No faster on a Vita (28 to 30 ms for the frame, 24 to 31 without) and taken out: the C library's.
- **On an M4 Max**: `straight_texels_bench` (built by name), from the uploads there to the texels in the chip's memory, and
  the bytes gone through:

| | by the store | straight | times less, time and bytes |
|---|---|---|---|
| 8 bits, 512 by 512, of two uploads (the hints) | 0.490 ms, 1536 KB | 0.030 ms, 768 KB | 16, 2.0 |
| 24 bits, 512 by 256, of one | 0.183 ms, 2944 KB | 0.022 ms, 896 KB | 8, 3.3 |
| 4 bits, 512 by 512, of one | 0.349 ms, 1408 KB | 0.008 ms, 384 KB | 44, 3.7 |
| 4 bits, 512 by 512, in a 32-bit picture | 0.150 ms, 1472 KB | 0.012 ms, 384 KB | 12, 3.8 |

- **Four recordings of what the game sends** (maps 9, 13, 14 and 25: a load, a walk into the map, the menu), played through
  both: 543 of 544 textures and 409 of 541 palettes straight, every texel, palette and blended or not the same. The menu's
  first frame 9 to 12 times less, the frames that enter a map 4 to 6, without the look for a mod's picture and the copy to the
  chip that only the store's way had besides. The palettes left are read where nothing in the recordings, which begin at vblank 1700,
  had written yet; the texture left has an upload of another format over a part of it.
- **Tests**: `pcr_textures_test` holds the texels, the looks and the palettes against a plain GS memory, over the kinds
  above and over random uploads cut anywhere and over one another; `pcr_textures_plain` is the same without NEON.
- `BlockOwners::rect` wraps an upload's coordinates at 2048, as the GS does. (The random uploads found it; nothing in the
  recordings goes there.)
- `--stats` counts them; `KF4_DECODE_LOG=1` prints each with its uploads and its time. `KF4_VITA_STRAIGHT=0`: all by the
  store.

### The times (perf.csv)

While a session is recorded or `KF4_EXTRAS=record` is on, the renderer writes a line for each frame shown into the session's
`perf.csv`, or `ux0:data/holyland/perf/perf_<date>_<time>.csv`. The lines go into a ring on the renderer's thread and a low
thread writes them twice a second. A game frame can be two lines: sum them over the `vblank` column, as both tools do.
(Before 2026-12-19 the frames shown early, `show_swapped`, had no line of their own: while the pictures between rested, whole
stretches of up to 20 s were one line.)

| column | what |
|---|---|
| ms, frame_ms | the time since the start, and since the frame before (33.4 at the game's full 30 a second) |
| shown | 1 (a frame of the game's went on the screen; the renderer's thread meets the vblanks in bursts, so a line a frame) |
| game_ms | the game's thread at work in the frame (not asleep, not waiting for the DMA thread) |
| dma_ms | the DMA thread (the renderer's CPU side) at work |
| chip_ms | the longest the display waited for the chip to finish a picture (with pictures between only; else 0) |
| to_screen_ms | the longest a picture took from being handed to the chip until the display took it (the chip's work, and any picture queued before it) |
| disc_ms | the disc image's reading |
| draws, triangles | the chip's draw calls and the native meshes' triangles |
| uploads, new_texture_kb | the textures the game sent, and the texels made for the chip of those not kept already |
| resets | the meshes' and textures' memory let go, all of it, to be made again (full) |
| between | pictures between shown (--frame-rate 60) |
| size, mhz | the world's size (dynamic resolution: 0 whole) and the CPU's clock |
| map, x, z, heading | where the player was |
| vblank | the game's vblanks so far (a session's: from its start); 60 a second is full speed |
| waited_ms | of dma_ms, waiting for the screen's buffers or the chip, not work |
| rest | why no pictures between are made: 1 no room on the threads, or the game was slow; 2 the screen was behind |
| stayed | the most vblanks any one picture of the line stayed on the screen: 1 at 60 pictures a second, 2 at 30, 3 and more a hitch that can be seen |
| flips | the pictures put on the screen in the line |

What the player sees is `stayed`, not `frame_ms`: a frame can take long to make and still be shown in time, and one with a
large `waited_ms` only waited for its turn. `to_screen_ms` is a wait in the queue, not a time on the screen.

### Crash dumps

A crash writes `ux0:data/psp2core-<time>-<address>-eboot.bin.psp2dmp` (the system shows an error message too). `tools/vita_dump.py <dump>` prints each thread's stop reason, where it was and the callers found on its stack,
by the functions and lines of `out/vita/kf4`, which must be the build that crashed.

### Looking into it

`--dump-frames N,... --dump-dir ux0:data/holyland` writes pictures (fetch them by FTP, port 1337). Environment variables,
as `NAME=value` options of `vita_run.sh`:

- `KF4_VITA_GS_PACE=N`: every N vblanks, the ms a vblank took; with `--stats` also the DMA thread's ms in
  `port_gs_gif`, in naming uploads and in VU1, the game thread's wait for it, the packets by path, and the DMA thread's
  whole work by kind (VIF1's transfers, GIF's, calls from the game, the GS's vsync).
- `KF4_VITA_HUD=1`: the counts on the screen, four lines in the top right corner, each the average of the second
  before (`Renderer::hud_sample`, `port/include/port/stage.h`). `tools/vita_run.sh` turns them on in every run with
  options; `VITA_HUD=0` leaves them out.
  - `FPS`: frames shown a second, a frame being a vblank at which the game had drawn into the buffer on the screen;
    `VBLANK`: the ms a vblank took (16.7 is full speed).
  - `DRAW CALLS`: the chip's draw calls a frame (`sceGxmDraw`; the counts' own draw is not one of them).
  - `LOGIC`: the game's loops for each ms its thread was at work, and that work for one loop. At work is not asleep
    until a vblank and not in the port's waits for the DMA thread; the game's own loops on a DMA channel count as work.
  - `FRAME DRAW`: the DMA thread's work for one frame, which is the frame drawn: VIF1, VU1, the GIF and the renderer.
  - The text is drawn into the frame, as the last draw of each of a screen's scenes, so a frame the game reads back
    has it. It is left out of the frames drawn in the 12 vblanks before `--dump-frames` writes a picture, so pictures
    compare as without it (16 maps' did); `KF4_VITA_HUD=2` leaves it in them. Its box only grows and moves a pixel a minute, for the OLED
    (every second left an edge of the copy in a menu's frozen backdrop blinking beside it).
  - Its cost: a clock read at each of the threads' waits, and one draw call of some thousands of small triangles.
- `KF4_VITA_GS_KEEP=0`: every run's registers written one by one, its set-up made from them, and a draw's meshes
  fetched and tested one by one ("Set-ups kept").
- `KF4_VITA_BY_PLACE=0`: each upload written into the tables by block at once, and TEX0's palette looked at each time;
  `KF4_VITA_NAME_PLACES=0`: an upload's bytes compared with the kept copy where it is ("An upload sent again, by place").
- `KF4_VITA_STRAIGHT=0`: every texture and palette read by the texture store ("Textures straight from their uploads"). `KF4_DECODE_LOG=1`: each texture read, from what and
  how long it took.
- `KF4_REGISTER_PACKETS=0` (any host): the game's register packets through VIF1, VU1 and the GIF code by code
  ("Register packets taken whole").
- `KF4_VITA_WATCH=N[,M]`: from vblank N to M, every picture put on the screen held against the one before: what changed for
  a frame and went back. For a menu, which should stand still (`watch_thread`).
- `KF4_VITA_STAGES=N`: from vblank N, where the DMA thread's and the game thread's time goes, sampled ("Where the DMA
  thread's time goes"). The one to trust for shares: it costs the two threads a byte written a stage.
- `KF4_VITA_GS_TIMES=N`: every N scenes, the renderer's time by part and the longest packet. Reading the clock takes
  0.8 us, so these add about 8 ms a scene at map 9.
- `KF4_VITA_GS_LOG=N`, `KF4_VITA_GS_LOG2=N`, `KF4_VITA_GS_LOG_COPIES=N`: from scene N, the primitives' batches; the
  uploads and the textures the store was asked for; the copies inside the GS's memory.
- `KF4_ND_LISTS=0`: every block of a model part looked up at every call (the parts' lists off).
- `KF4_MODEL_MATHS=0` (any host): the models' matrices and poses the long way ("Fewer matrix products").
  `KF4_ND_HASH=FILE`, `KF4_ND_BOXES=1` (not on a Vita, `--headless --native-draw on`): the native draws' hashes, and the
  creatures out of view left out.
- `KF4_COLLISION_NEAR=0` (any host): every triangle of a collision mesh tested. `KF4_COLLISION_CHECK=1`, `=2`: those
  passed over tested too, and what they leave behind spoilt ("Only the triangles near enough to be hit").
- `KF4_PACKET_CHECK=1` (any host): the packet buffer looked at whole after each clear. `KF4_ND_VU1_STATE=1`: native
  draws send VU1 what the near cut reads ("What the game's thread touches").
- `KF4_VITA_GS_CULL=0`: meshes out of view drawn too ("Out of view").
- `KF4_VITA_GS_LOG_TARGETS=1`: once each, the frames shown, the buffers drawn into, the large uploads and textures, the
  uploads and palettes with no name, a picture into a frame not taken.
- `KF4_VITA_GS_LOG_SCENES=N`: from scene N, each scene's buffer and draws.
- `KF4_VITA_GS_SLOW=us`: the native draws slower than that, by program and mesh.
- `KF4_VITA_FOG=0`: the fog made at each pixel, not at the corners.
- `KF4_VITA_REDRAWN=0`: a moving texture drawn twice in a frame has one buffer (the river of lava flickers).
- `KF4_VITA_EFFECTS_TOGETHER=0`: each small effect in its own draw. `KF4_VITA_AHEAD=us`: the time a frame for making models
  ready ahead (by what is left of the frame when not given; 0: none); `KF4_AHEAD_LOG=1` says when a map is done.
- `KF4_VITA_FLOW=FROM,TO`: between two vblanks, a line for each step of a frame on each thread, and for the moment the chip is
  done with each scene (`chip:`). `KF4_ENTER_LOG=1`: what a map's entry had to make. `KF4_VITA_SIZE_LOG=1`: for
  each picture its vblank, size and the chip's time past its turn (`SizeLog`).
- `KF4_VITA_GS_LEAVE=bits`: 1 the effects, 2 the shadows left out. `KF4_VITA_GS_REFLECTION=1`: the mirrored world
  drawn whether its water is seen or not.
- `KF4_VITA_GS_DUMP_BUFFERS=1`: with a picture, the small buffers the game draws into, as raw files.
- `KF4_READ_SETTINGS=1`: a run with a pad script reads `settings.json` too.
- `KF4_VITA_GS_FORCE=bits` (1 no blending, 2 no texture, 4 no depth test, 8 no alpha test), `KF4_VITA_GS_TEST=1` (a green
  square), `KF4_VITA_GS_MEMORY=N` (the memory left, every N scenes).

## Building and running for 32-bit ARM

The container (`tools/arm32/Dockerfile`) has GCC for 32-bit ARM with hardware floats, as VitaSDK has, and qemu to run what
it makes. The code is compiled for the Vita's CPU (`cmake/toolchains/arm32-linux.cmake`: a Cortex-A9 with NEON).

```sh
tools/arm32/run.sh cmake --preset arm32-linux
tools/arm32/run.sh cmake --build out/arm32-linux
tools/arm32/run.sh ctest --test-dir out/arm32-linux
```

`libm_test`, `vu1_test` and `int_divide_test` are not in ctest: run them by hand
(`tools/arm32/run.sh qemu-arm -cpu cortex-a9 out/arm32-linux/libm_test`).

### Comparing with a 64-bit build

`tools/arm32/compare.py` plays the pad scripts and goes to any maps asked for on both builds, and compares the logs and the
hash of every geometry packet VU1 made. Its 64-bit side is a build without the renderer, as the 32-bit one is:

```sh
cmake --preset mac-tests
cmake --build out/mac-tests
KF4_DISC=<image> tools/arm32/compare.py --exe out/mac-tests/kf4 --maps 0,9,22
```

The speed under qemu says nothing about a Vita's.

Result (2026-12-12, and again 2026-12-13 after the speed work, against arm64 macOS): the logs and the geometry are the same, byte for byte, in all 83 runs: the 6
scripts in `tests/`, the 13 cases of `motion_cases.py`, and all 64 maps stood in for about 500 vblanks.

Both sides run with `--test-dma-wait`. Without it a few maps (27, 29, 34, 39, 42) do not have the same geometry from run to
run, on any build: the game sends a frame, then writes the next frame's wave coordinates (`Wobble_ApplyWaveUvs`) into the
blocks the DMA thread may still be reading. On map 39 every word that differed was a texture coordinate. It is the PS2
path's known race (`NativeDraw_TestDmaWait`, `game/native_draw/native_draw.c`); the native draws, which players get, do not
have it. With the PC renderer, 25 pictures of maps 29, 39 and 42 were the same in six runs with native draws; without them,
4 to 8 of map 39's 25 differed.

Map 40 had a different hash with every compiler. Its sleeping creatures (entity type 74) have animation keys that take no
time, and `model/motion.c` divided 0 by 0 to place 22 of their 38 parts. The PS2 gets a number from that; here it is a NaN,
whose bits depend on the compiler. A key of length 0 is now its own pose (`patches/game/model.patch`). What a PS2 shows there
is not known; no picture changed in a full turn at six places of the map.

### Where the time goes

On an M4 Max at map 9, with nothing drawn, a game frame takes about 11 ms: 8.5 ms of it VU1's programs on the DMA thread.
The game's own thread works for about 3.7 ms of it and waits for the DMA thread for the rest. VU1's work has to go to the
Vita's GPU. How long the game's own part takes on a Vita is step 2's question.

## What 32 bits needed

- **Structs**: none by hand but one check. The decomp's runtime structs are written with `sizeof` and `offsetof`, so with
  4-byte pointers they are the PS2's sizes again.
- **128-bit integers**: the compiler has none for 32-bit ARM. The game only copies and clears its `Uint128`, so there it is
  a struct of four words, and `UINT128_LOW` and `UINT128_TOP` (`port/host.h`) write its constants.
- **`patches32/headers.patch`**: what the game's headers need on 32 bits, applied by this build alone, after `patches/`. The
  ID that mods are checked against is a hash of the headers as `patches/` leaves them: a change there would warn every PC
  player about their mods. Keep 32-bit changes to headers here.
- **The EE's float mode**: round toward zero, denormals flushed, in FPSCR (`PORT_MXCSR_*`, `port/platform.h`). Only the VFP
  unit follows it. NEON's float maths always rounds to nearest, so the game's floats must never go to NEON: GCC gives it
  none without `-funsafe-math-optimizations` (or `-ffast-math`, which turns that on). Do not build with either.
- **Threads**: a fiber switch of its own (`port/platform/fiber.c`).
- **Division**: the Cortex-A9 has no divide instruction. The compiler calls `__aeabi_idiv`, and a division by zero ends the
  program where the PS2 stops, as on the other computers (`port/platform/int_divide.c`).
- **`char`** is unsigned on ARM by default: the whole build has `-fsigned-char`.
- **Fixed addresses**: game RAM at 0x60000000 and the threads' stacks at 0x80000000. Save states have not been tried.

## Known to be left for the Vita

- 64 MB of game RAM, twice the PS2's.
- VU1's programs run their exact, slow way on ARM (the fast way is written for x86's SSE).
- Plugins and function hooks (mods) are x86-64 only.

## The title's Frame Rate, and its picture at 16:9 (2026-12-15)

The title's Settings have a fourth row of the port's, Frame Rate (30 or 60), beside Screen Mode, Turn Speed and HUD Size:
the title's alone, as those are. It is saved in the settings (`display.frame_rate`) and takes effect at the next vblank
(`port_console_vblank`), with no restart: the renderer is now always made for pictures between (unless
`KF4_VITA_BETWEEN=0`), and at 30 keeps no frame's draws, so a frame at 30 costs what it did. Its memory is taken either
way (the video memory free at 30 is what 60's was). At 30, maps 0, 110 and 9 played at full speed as before
(16.7 to 17.9 ms a vblank against 16.7 to 17.8 with `KF4_VITA_BETWEEN=0`). Set to 60 on the title and then loaded,
map 9 drew pictures between as a start at 60 does.

The title's Settings has two pages (2026-12-21): the game's seven lines where the PS2 has them, 30 apart, and the port's
rows (HUD Size, Screen Mode, Modern Controls, Turn Speed, Frame Rate) in the same places on the second
(`game/title_options.c`). Down past the last line or up past the first turns the page; a small triangle under the last
line or over the first says there is another. A line not on the page shown is not drawn, nor pointed at.

At 16:9 the title's picture had a black bar on its right, a piece of it flickering in about once a second: its right
part was squeezed as the menus are. The game turns the picture's fill on around its three parts and off after the
third, which it waits for (`port_widescreen_fill`). Since the GIF channel's transfers are let go once they are copied
(above), and the next one is read while the GS has the copies, the third part was squeezed after the fill was off. Now the
fill waits for the controller's thread before it is turned off; and `KF4_DMA_GIF_COPY=0` stops reading the next
transfer early too, as it said.
