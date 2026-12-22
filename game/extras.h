/* extras.h: PC-only. The Extras line and page of the game's System menu, and what its switches do to the game
   (port/include/port/extras.h). Runs on the game's thread. */
#ifndef GAME_EXTRAS_H
#define GAME_EXTRAS_H

#include "common.h"
#include "entity/entity.h"
#include "gfx/packet.h"

/* ---- The menu (Menu_UpdateSystem) ---- */
#define EXTRAS_LINE 5 /* under the game's five */

/* the System menu's lines: the game's five, and Extras where the port has it */
s32 Extras_LineCount(void);
/* (before the screen reads a button) the buttons it sees this frame: none while the page is up */
u16 Extras_Buttons(u16 buttons);
/* 1 while the page is up or fading: the screen's own Cross waits */
int Extras_Taking(void);
/* Cross on the line */
void Extras_Open(void);
/* Suspend's line (-1: none), Cross on it, and each frame of the screen while it waits (port/include/port/suspend.h) */
s32 Extras_SuspendLine(void);
void Extras_Suspend(void);
void Extras_SuspendStep(void);
/* (after the screen's own lines) the Extras line, drawn as Quit's is (`parts`, at `alphas`), and the page */
void Extras_Draw(SpritePacket *parts, u32 count, const f32 *alphas, s32 line);

/* ---- In play ---- */
/* one-hit kills are on and this is not one of the people */
int Extras_KillsInOneHit(const Entity *entity);
/* invincibility: the HP never below 1 (after anything that takes some) */
void Extras_KeepAlive(void);
/* (once a frame, after the player has moved) invincibility: a fall with no ground under it, which the game ends with a
   death, ends on the last firm ground instead. 1 when it did */
int Extras_CatchFall(void);

#endif
