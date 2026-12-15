/* key_page.c: PC-only. A console's Key Config page (game/key_page.h).

   The game's screen is a frame at the left with a line for each of its twelve actions and a PS2 pad at the right
   showing them. Here the frame, the title and the hints stay; the rows are the console's eleven actions and
   Default, at the game's own places (22 lines of the 448 apart), each with its button, the game's own glyph where it
   has one (the d-pad and the four face buttons) and the button's name where it has not (L, R, Select); the pad's
   picture gives way to a line on what the chosen action does. Left and Right change the button: the action that had
   the new one takes the old, so every button does one thing. In English on every disc, as the Extras page. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "input/pad.h"
#include "ui/menu.h"
#include "ui/menu_draw.h"
#include "ui/menu_point.h"
#include "port/signs.h"
#include "port/console.h"
#include "port/platform.h"
#include "port/settings.h"
#include "key_page.h"
#include "menu_page.h"

#define KIND_GLYPH 0x21 /* SpritePacket.handler_index: a line's button glyph (slot: the line) */
#define KIND_GLOW 0x18  /* the pad picture's glows */
#define KIND_ASK 2      /* the boxes asking about a button two actions share */
#define KIND_ASK2 3

#define ROW_COUNT (PORT_ACTION_COUNT + 1) /* and Default */
#define WIDE_TOP 5     /* a mod's sheet's shoulder, Select and Start labels: the rows of their cells they are in */
#define WIDE_BOTTOM 17
#define ROWS_TOP 92
#define ROW_STEP 22
#define BAR_LEFT 62
#define BAR_RIGHT 292
#define LABEL_X 87
#define BUTTON_MIDDLE 242 /* (the glyphs' middle) */
#define ABOUT_LEFT 340
#define ABOUT_TOP 120
#define ABOUT_STEP 24

static int cursor;

static const char *const about[PORT_ACTION_COUNT][3] = {
    {"Swing the weapon in", "your right hand.", ""},
    {"Cast the spell you", "have equipped.", ""},
    {"Open, take, talk and", "look at what is in", "front of you."},
    {"Hold while moving", "to run.", ""},
    {"Turn round to face", "the other way.", ""},
    {"Open the menu.", "", ""},
    {"Use what is put in", "Shortcut 1.", ""},
    {"Use what is put in", "Shortcut 2.", ""},
    {"Use what is put in", "Shortcut 3.", ""},
    {"Use what is put in", "Shortcut 4.", ""},
    {"Use the equipped", "shortcut.", ""},
};

void KeyPage_Open(void) {
    cursor = 0;
}

int KeyPage_Buttons(u16 buttons) {
    if (buttons & PAD_UP) {
        cursor = (cursor + ROW_COUNT - 1) % ROW_COUNT;
        Sound_PlayMenu(MENU_SOUND_CURSOR);
    } else if (buttons & PAD_DOWN) {
        cursor = (cursor + 1) % ROW_COUNT;
        Sound_PlayMenu(MENU_SOUND_CURSOR);
    } else if ((buttons & (PAD_LEFT | PAD_RIGHT)) && cursor < PORT_ACTION_COUNT) {
        port_action_step((PortConsoleAction)cursor, (buttons & PAD_LEFT) ? -1 : 1);
        Sound_PlayMenu(MENU_SOUND_CURSOR);
    } else if ((buttons & PAD_CROSS) && cursor == PORT_ACTION_COUNT) {
        port_actions_default();
        Sound_PlayMenu(MENU_SOUND_CONFIRM);
    } else if (buttons & PAD_CIRCLE) {
        Sound_PlayMenu(MENU_SOUND_BACK);
        port_settings_save();
        port_event("key config: left");
        return 1;
    }
    return 0;
}

int KeyPage_PartShown(const SpritePacket *parts, int count, int index) {
    static int logged;
    const SpritePacket *part = &parts[index];
    const TexturedRectDef *rect = (const TexturedRectDef *)part;
    int x0 = rect->first.pos_x / 16 - 0x6C0, y0 = (rect->first.pos_y / 16 - 0x790) * 2;

    if (!logged && getenv("KF4_KEY_PAGE_PARTS") != NULL) {
        int i;

        logged = 1;
        for (i = 0; i < count; i++) {
            const TexturedRectDef *r = (const TexturedRectDef *)&parts[i];

            fprintf(stderr, "key page part %d: kind 0x%x slot %d, %d,%d to %d,%d, texels %.3f,%.3f to %.3f,%.3f\n", i,
                    parts[i].handler_index, parts[i].slot, r->first.pos_x / 16 - 0x6C0, (r->first.pos_y / 16 - 0x790) * 2,
                    r->second.pos_x / 16 - 0x6C0, (r->second.pos_y / 16 - 0x790) * 2, r->first_s, r->first_t, r->second_s,
                    r->second_t);
        }
    }
    if (part->handler_index != 0) { /* (the buttons' glyphs and glows, and the boxes asking about a shared one) */
        return 0;
    }
    if (x0 >= 85 && x0 <= 90 && y0 >= 88) { /* the actions' names */
        return 0;
    }
    return !(x0 >= 330 && y0 < 390); /* the pad's picture (its frame, at 318, stays) */
}

/* the game's glyph of a button: the screen's choices' order (ui/menu_screens.c's pad_bit_table); -1 none */
static int glyph_of(unsigned short bit) {
    switch (bit) {
    case 0x0010: return 0;
    case 0x0040: return 1;
    case 0x0020: return 2;
    case 0x0080: return 3;
    case 0x1000: return 6;
    case 0x4000: return 7;
    case 0x2000: return 8;
    case 0x8000: return 9;
    case 0x0400: return 4;  /* (the PS2's L1 and R1: the game's own glyphs, for L and R) */
    case 0x0800: return 10;
    case 0x0001: return port_buttons_has_select() ? 5 : -1;  /* (a mod's sheet has Select as L2: port/signs.h) */
    case 0x0008: return port_buttons_has_select() ? 11 : -1; /* (and Start as R2) */
    default: return -1;
    }
}

void KeyPage_Draw(const SpritePacket *parts, int count, float alpha, float bar) {
    const char *names[ROW_COUNT];
    int first_glyph = -1;
    int i;

    for (i = 0; i < count; i++) {
        if (parts[i].handler_index == KIND_GLYPH) {
            first_glyph = i;
            break;
        }
    }
    Menu_SetBlendMode(0);
    MenuPage_Bar(BAR_LEFT, ROWS_TOP + cursor * ROW_STEP, BAR_RIGHT, ROWS_TOP + cursor * ROW_STEP + 20,
                 MenuPage_Color(0xFF, 0xFF, 0x78, bar));
    for (i = 0; i < ROW_COUNT; i++) {
        const int top = ROWS_TOP + i * ROW_STEP;

        names[i] = i < PORT_ACTION_COUNT ? port_action_name((PortConsoleAction)i) : "Default";
        MenuPage_Text(LABEL_X, top - 2, MenuPage_Color(0x80, 0x80, 0x80, alpha), names[i]);
        if (i < PORT_ACTION_COUNT) {
            const unsigned short bit = port_action_button((PortConsoleAction)i);
            const int glyph = glyph_of(bit);

            if (glyph >= 0 && first_glyph >= 0 && first_glyph + 11 - glyph < count) {
                const SpritePacket *part = &parts[first_glyph + 11 - glyph];
                static SpritePacket wide[ROW_COUNT];

                if ((glyph == 4 || glyph == 5 || glyph == 10 || glyph == 11) && port_buttons_has_select()) {
                    /* (the shoulders, Select and Start: the game stretches their cells twice as wide as tall, its own
                       pictures drawn narrow for it; a mod's sheet has them at their own shape, a wide label in the
                       cell's middle rows, which are drawn instead, as wide as that is) */
                    TexturedRectDef *r = (TexturedRectDef *)&wide[i];
                    const float top = (float)(int)(((const TexturedRectDef *)part)->first_t * 64.0f + 0.5f);

                    wide[i] = *part;
                    r = (TexturedRectDef *)&wide[i];
                    r->first_t = (top + (float)WIDE_TOP) / 64.0f;
                    r->second_t = (top + (float)WIDE_BOTTOM) / 64.0f;
                    {
                        const int centre = (int)(r->first.pos_x + r->second.pos_x) / 2;
                        /* (its height in the 448's lines, 12.4 fixed, the frame's rows halved; as wide as 23 to 12) */
                        const int half = (int)(r->second.pos_y - r->first.pos_y) * 2 * 23 / (WIDE_BOTTOM - WIDE_TOP) / 2;

                        r->first.pos_x = (u64)(centre - half);
                        r->second.pos_x = (u64)(centre + half);
                    }
                    part = &wide[i];
                }
                Menu_SetBlendMode(parts[first_glyph].blend_mode);
                MenuSprite_Draw((sptr)part, KIND_GLYPH + 1000, i, (int)alpha);
                Menu_SetBlendMode(0);
            } else {
                const char *name = port_button_name(bit);

                MenuPage_Text(BUTTON_MIDDLE - 5 * (int)strlen(name), top - 2, MenuPage_Color(0x80, 0x80, 0x3C, alpha), name);
            }
        }
    }
    if (cursor < PORT_ACTION_COUNT) {
        for (i = 0; i < 3; i++) {
            MenuPage_Text(ABOUT_LEFT, ABOUT_TOP + i * ABOUT_STEP, MenuPage_Color(0x68, 0x68, 0x68, alpha), about[cursor][i]);
        }
    }
    MenuPage_Text(ABOUT_LEFT, ABOUT_TOP + 4 * ABOUT_STEP, MenuPage_Color(0x50, 0x50, 0x50, alpha), "START: Pause");
    MenuPage_Text(ABOUT_LEFT, ABOUT_TOP + 5 * ABOUT_STEP, MenuPage_Color(0x50, 0x50, 0x50, alpha), "Sticks: Move and look");
    MenuPad_PointCursor(cursor, MENU_AXIS_VERTICAL);
    MenuPad_PointRows(ROW_COUNT, MenuPage_X(BAR_LEFT), MenuPage_Y(ROWS_TOP), (BAR_RIGHT - BAR_LEFT) * 16, ROW_STEP / 2 * 16,
                      ROW_STEP / 2 * 16);
}
