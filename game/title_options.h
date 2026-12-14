/* title_options.h: PC-only. The rows a console's Settings page has when it is opened from the title screen: HUD size,
   screen mode and turn speed (port/include/port/console.h). The System menu's, in play, is the game's own.

   The page is the game's (Menu_UpdateOptions, ui/menu_screens.c, which calls these); its seven lines, 30 apart, move
   up to 24 apart and the three come under them, in its letters. */
#ifndef GAME_TITLE_OPTIONS_H
#define GAME_TITLE_OPTIONS_H

#include "gfx/packet.h"

#define TITLE_OPTIONS_GAME_LINES 7

/* the page's lines: 7, or 10 from the title screen */
s32 TitleOptions_LineCount(s8 menu_mode);
/* a part of the page where it is to be drawn: itself, or a copy moved to its line's new place (good until the next call) */
SpritePacket *TitleOptions_Place(SpritePacket *part, s32 line_count);
/* Left or Right on one of the port's lines */
void TitleOptions_Step(s32 line, s32 by);
/* the port's lines; `cursor` is the part of the mark before a line, `alpha` the page's */
void TitleOptions_Draw(const SpritePacket *cursor, s32 line_count, s32 chosen, f32 alpha);

#endif
