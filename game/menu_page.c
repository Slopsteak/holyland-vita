/* menu_page.c: PC-only. What the port's own pages in the game's menus are drawn with (game/menu_page.h) */
#include <string.h>

#include "menu_page.h"

static int depth = MENU_PAGE_DEPTH;

void MenuPage_Depth(int z) {
    depth = z;
}

s32 MenuPage_X(int x) {
    return (0x6C0 + x) * 16;
}

s32 MenuPage_Y(int y) {
    return (0x790 + y / 2) * 16;
}

ColorBytes MenuPage_Color(u8 red, u8 green, u8 blue, float alpha) {
    ColorBytes color;

    memset(&color, 0, sizeof(color));
    color.red = red;
    color.green = green;
    color.blue = blue;
    color.alpha = (u8)alpha;
    return color;
}

void MenuPage_GlyphSize(int width, int height) {
    GsPackedWord size;

    size.raw = 0;
    size.f.lo16 = width;
    size.f.mid16 = height;
    MenuText_SetGlyphSize(size);
}

/* `ascii` in the menus' half width letters (0x0800 + the character - 0x20) */
void MenuPage_Text(int x, int y, ColorBytes color, const char *ascii) {
    u16 text[32];
    GsPackedWord pen;
    int i;

    for (i = 0; ascii[i] != '\0' && i < 31; i++) {
        unsigned char c = (unsigned char)ascii[i];

        text[i] = (u16)(0x0800 | (c >= 0x20 && c < 0x7F ? c - 0x20 : '?' - 0x20));
    }
    text[i] = 0xFFFF;
    if (i == 0) {
        return;
    }
    pen.raw = 0;
    pen.f.lo16 = MenuPage_X(x);
    pen.f.mid16 = MenuPage_Y(y);
    pen.f.mid24 = depth;
    MenuText_SetPen(pen);
    MenuText_SetColor(color);
    MenuText_DrawLine(text, 31);
}

void MenuPage_Bar(int x0, int y0, int x1, int y1, ColorBytes color) {
    MenuCursorBar rect;

    memset(&rect, 0, sizeof(rect));
    rect.first.f.lo16 = MenuPage_X(x0);
    rect.first.f.mid16 = MenuPage_Y(y0);
    rect.first.f.mid24 = depth;
    rect.second.f.lo16 = MenuPage_X(x1);
    rect.second.f.mid16 = MenuPage_Y(y1);
    rect.second.f.mid24 = depth;
    rect.red = color.red;
    rect.green = color.green;
    rect.blue = color.blue;
    rect.alpha = color.alpha;
    MenuDraw_Bar(&rect);
}
