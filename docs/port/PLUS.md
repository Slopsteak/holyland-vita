# King's Field - The Ancient City+

What the PS2 patch of that name (kf4-plus) adds to the game, in the port: New Game Plus, Sorrow Mode, Myu's Ring, the
title's logo. The rules and the numbers are the patch's (its `ps2_patch_modes.py`, `ps2_patch_ring.py`). Its modern
controls, widescreen and the fixes it shares with the port were here already.

`game/plus.c` (`port/include/port/plus.h`) is the game's side, `port/platform/plus_ring.c` what is made of the disc's
files, `mirror_world` in `port/gs/vita/vita_gs.cpp` the picture.

## The title

NEW GAME leads to a screen of two modes, NORMAL MODE and SORROW MODE, each with a line about it; Circle goes back. NEW
GAME PLUS is in the menu while a save of a cleared game is there. The words are made of the letters of the title's own
pictures (`game/title_import.c`); on a disc whose pictures are others they are written in the game's font. Each word has a
palette address of its own, as the title's pictures load a palette only when its address changes (CLD 4).

A scripted run (`--input`) that starts a new game has one press more: `tests/newgame.pad`.

## Saves

What a game is lies in the save, where the patch has it, so saves go both ways between the two:

| Where | What |
|---|---|
| the data, 0x10 + 11, 12 | the patch's "modern controls off", "widescreen off": kept as they are, not used |
| 0x10 + 13 | Sorrow Mode |
| 0x10 + 14 | cleared |
| 0x10 + 15 | New Game Plus |
| the record, 0x2C | of a cleared game: "1KF+", experience, level, HP, MP, power, magic (seven words) |

IMPORT PS2 SAVES copies records and data whole, so a save of the patch's plays on as what it was, and a cleared one
brings NEW GAME PLUS with it. The Vita's list of saves says "Cleared", "New Game Plus" and "Sorrow Mode" under the play
time.

After the ending a save is offered: the game's last save, marked as cleared, with the player's growth as it ended. It
goes on from its save point. NEW GAME PLUS begins with the growth of the cleared save with the most experience, full HP
and MP, and the King's Map.

## Sorrow Mode

The world is seen in a mirror; the arm, the weapon, the HUD and all words are not. The game itself goes on as it was, so
what meets the player is turned instead: the sticks' and the buttons' left and right, the stereo sound, where the weapon
strikes and where its shots leave from, the light on the arm, the King's Map and the paper maps with their buttons, and
the arrows on the signs (only where the sign's picture is the North American one, by its hash). Enemies turn 1.25 times
as fast and strike 1.25 times as hard.

The picture is turned at the mark `PORT_FRAME_INTERP_MIRROR`, sent after the world and before the arm. A world drawn
apart (at 60, dynamic resolution) is turned as it is put into the frame, where it is copied anyway; at the whole size
Sorrow Mode alone has it drawn apart. Otherwise (30, the maps) the picture is copied out and drawn back turned.

After the turn and a clearing of depth the game draws the effects that go over everything (`DrawList` layer 3), then the
arm. The arrow on a drawn bow's string is one: it follows the weapon's tip, which is moved to its mirror image for the
shot to leave from where the weapon is seen, so drawn after the turn it lay across the wrong side of the bow (2026-12-20).
`Plus_MirrorOver` draws that layer by a camera with the mirror in it (the matrices times the mirror about the line the
player faces along), and puts the camera back for the arm.

`KF4_SORROW=1` in a test's options puts any game into it (0: out of it); the log's `[plus]` line says what a game is.

## Myu's Ring

Item 354 is on every disc, with no way to get it, no effect, a Japanese name. It gets a name, a description (not on the
Japanese disc, which has the name), 1 MP every five seconds, and a model to lie in the world, made from the menus'. In New
Game Plus it is in the Treasury's chest that held the King's Map. All of it is made at the start from the disc's files,
before the mods, so a mod can change it. 116.map gets 65 KB longer; the disc's 5 MB of it are still read from the disc
(`port_disc_extend_member`). On the North American disc the four files are the same, byte for byte, as the patch's.

## The logo

Not in the repository: it is an edit of the game's art. With the patch's `assets/logo.png`:

    python3 tools/make_vita_livearea.py --iso kfiv_us.iso --logo <kf4-plus>/assets/logo.png

makes the LiveArea's pictures and the title screen's with it; the next build packs them, and `tools/vita_run.sh --install`
puts them on the Vita. Without `--logo` they are the disc's.

## The title's line

The patch's line on the title screen, "Hack by Slopsteak", is "Port by Slopsteak, 2026." here (`TITLE_WORD_PORT`,
`game/title_import.c`), over the two lines of copyright and in their letters, read from the disc (the P, the k and the y are
drawn in the file; on another disc the line is in the game's font). The logo is 14 lines higher and the choices closer, as
in the patch.
