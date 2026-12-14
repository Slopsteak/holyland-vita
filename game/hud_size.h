/* hud_size.h: PC-only. The HUD of the top left at the size the player chose (port_hud_size, port/console.h): the
   sprites Hud_Load set up (ui/hud.c), made larger about the frame's corner; what Hud_Draw fills of the bars it takes
   from the sprites, and so follows. */
#ifndef GAME_HUD_SIZE_H
#define GAME_HUD_SIZE_H

#include "gfx/packet.h"

/* (the end of Hud_Load) the sprites as the game has them */
void HudSize_Loaded(const ScreenSprite *sprites, int count);
/* (the start of Hud_Draw) the sprites at the size chosen now */
void HudSize_Apply(ScreenSprite *sprites, int count);

#endif
