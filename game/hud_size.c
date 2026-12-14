/* hud_size.c: PC-only (game/hud_size.h) */
#include "common.h"
#include "port/console.h"
#include "hud_size.h"

#define SPRITES_MAX 10
/* the frame's corner in the GS's 12.4: 16 from the picture's top and left (Hud_InitSprite) */
#define CORNER_X ((0x6C0 + 16) * 16)
#define CORNER_Y ((0x720 + 16) * 16)

static ScreenSprite loaded[SPRITES_MAX];
static int applied; /* the percent the game's sprites have now */

void HudSize_Loaded(const ScreenSprite *sprites, int count) {
    int i;

    for (i = 0; i < count && i < SPRITES_MAX; i++) {
        loaded[i] = sprites[i];
    }
    applied = 100;
}

static u16 sized(u16 at, int corner, int percent) {
    return (u16)(corner + ((int)at - corner) * percent / 100);
}

void HudSize_Apply(ScreenSprite *sprites, int count) {
    const int percent = port_hud_size();
    int i, v;

    if (percent == applied) {
        return;
    }
    for (i = 0; i < count && i < SPRITES_MAX; i++) {
        for (v = 0; v < 2; v++) {
            sprites[i].vertex[v].x = sized(loaded[i].vertex[v].x, CORNER_X, percent);
            sprites[i].vertex[v].y = sized(loaded[i].vertex[v].y, CORNER_Y, percent);
        }
    }
    applied = percent;
}
