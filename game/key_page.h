/* key_page.h: PC-only. A console's Key Config page (the System menu's, and the title's Configuration): its rows
   are the console's actions (port/include/port/console.h), drawn in the game's own Key Config frame. Patched into
   ui/menu_screens.c's Menu_UpdateButtonConfig. */
#ifndef GAME_KEY_PAGE_H
#define GAME_KEY_PAGE_H

#include "common.h"
#include "ui/menu_draw.h"

/* The screen's buttons (0 while it takes none); 1 when Circle leaves it */
int KeyPage_Buttons(u16 buttons);
/* whether the screen's own part `index` is drawn (its frame, title and hints are; its PS2 pad and rows are not) */
int KeyPage_PartShown(const SpritePacket *parts, int count, int index);
/* The rows, over the frame: `alpha` the screen's fade (0 to 128), `bar` the cursor bar's */
void KeyPage_Draw(const SpritePacket *parts, int count, float alpha, float bar);
/* the screen opens */
void KeyPage_Open(void);

#endif
