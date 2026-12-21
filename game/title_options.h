/* title_options.h: PC-only. The rows a console's Settings page has when it is opened from the title screen: HUD size,
   screen mode, modern controls, turn speed and frame rate (port/include/port/console.h). The System menu's, in play, is
   the game's own.

   The page is the game's (Menu_UpdateOptions, ui/menu_screens.c, which calls these): its seven lines, 30 apart, are its
   first page as they always were, and the port's rows a second, in the same places and its letters. The cursor goes
   from one to the other past the last line or the first; a mark under the last line or over the first says there is
   another page. */
#ifndef GAME_TITLE_OPTIONS_H
#define GAME_TITLE_OPTIONS_H

#include "gfx/packet.h"

#define TITLE_OPTIONS_GAME_LINES 7

/* the page's lines: 7, or 7 and the port's from the title screen */
s32 TitleOptions_LineCount(s8 menu_mode);
/* a part of the page as it is to be drawn with the line `chosen` (its page shown): itself, or NULL, a part of one of the
   game's lines on the port's page */
SpritePacket *TitleOptions_Place(SpritePacket *part, s32 line_count, s32 chosen);
/* Left or Right on one of the port's lines */
void TitleOptions_Step(s32 line, s32 by);
/* the port's lines, when theirs is the page shown, and the mark of the other page; `cursor` is the part of the mark
   before a line, `alpha` the page's */
void TitleOptions_Draw(const SpritePacket *cursor, s32 line_count, s32 chosen, f32 alpha);

#endif
