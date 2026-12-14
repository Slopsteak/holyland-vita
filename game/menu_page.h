/* menu_page.h: PC-only. What the port's own pages in the game's menus are drawn with (game/extras.c,
   game/title_options.c, game/key_page.c): letters of the menus' font and flat bars, placed in the menus' 640 x 448
   (the screens' part files are in the same). */
#ifndef GAME_MENU_PAGE_H
#define GAME_MENU_PAGE_H

#include "common.h"
#include "gfx/gs.h"
#include "ui/menu.h"
#include "ui/menu_draw.h"

#define MENU_PAGE_DEPTH 0xFFFFFF

/* Sound_PlayMenu's */
#define MENU_SOUND_CONFIRM 0
#define MENU_SOUND_CURSOR 1
#define MENU_SOUND_BACK 2
s32 Sound_PlayMenu(s32);
int Menu_SetBlendMode(u8);

/* the GS's 12.4 coordinates of a place in the 640 x 448 */
s32 MenuPage_X(int x);
s32 MenuPage_Y(int y);
ColorBytes MenuPage_Color(u8 red, u8 green, u8 blue, float alpha); /* (0x80 is full) */
void MenuPage_GlyphSize(int width, int height); /* (12.4; the menus' lines are 20 x 11 of them) */
/* `ascii` in the menus' half width letters (0x0800 + the character - 0x20), 10 across each, 31 at most */
void MenuPage_Text(int x, int y, ColorBytes color, const char *ascii);
void MenuPage_Bar(int x0, int y0, int x1, int y1, ColorBytes color);
/* the depth of what follows: MENU_PAGE_DEPTH, over everything, unless set */
void MenuPage_Depth(int z);

#endif
