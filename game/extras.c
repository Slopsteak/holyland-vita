/* extras.c: PC-only. The Extras line and page of the game's System menu, and what its switches do (game/extras.h).

   The System screen's five lines are five sprites of menu/system_para.dat (handler 1, 192 x 48, 48 to 52 lines apart),
   each a word painted on a blue glow. The sixth is made of Quit's: the two ends of its sprite, where only the glow
   is in any language, and its last clear column drawn out between them, with the word in the menus' font over it. It
   pulses and fades as they do. The page lies inside the frame the screen has at its right for the player's figures. */
#include <math.h>
#include <string.h>

#include "common.h"
#include "core/game.h"
#include "entity/entity.h"
#include "gfx/gs.h"
#include "gfx/packet.h"
#include "input/pad.h"
#include "player/player.h"
#include "ui/menu.h"
#include "ui/menu_draw.h"
#include "ui/menu_point.h"
#include "port/extras.h"
#include "port/own_text.h"
#include "port/platform.h"
#include "extras.h"

extern PlayerState player_state;
extern u16 menu_buttons;
extern s8 system_screen_state; /* 0 fading in, 1 shown, 2 and 3 fading out, 4 asking to quit */
extern f32 pulse_sprite_alpha;
extern s8 pulse_sprite_falling;
s32 Sound_PlayMenu(s32);
int Menu_SetBlendMode(u8);

#define SOUND_CONFIRM 0 /* Sound_PlayMenu: the menus' Cross */
#define SOUND_CURSOR 1
#define SOUND_BACK 2

#define PART_LINE 1 /* SpritePacket.handler_index of a line's sprite (slot: which) */
#define QUIT_LINE 4
#define LINE_STEP 49 /* lines of the menus' 448 from Quit to Extras, as the others have */

/* the page, in the menus' 640 x 448 (hands_put.c has the GS's) */
#define PAGE_LEFT 332
#define PAGE_RIGHT 598
#define PAGE_TOP 74
#define PAGE_BOTTOM 372
#define TEXT_LEFT 348
#define TITLE_TOP 88
#define ROWS_TOP 130
#define ROW_HEIGHT 30
#define VALUE_RIGHT 582
#define ABOUT_TOP 256
#define ABOUT_STEP 24
#define DEPTH 0xFFFFFF
#define FADE_STEP 0.125f /* a menu frame */

static const struct {
    PortExtra which;
    const char *name;
    const char *about[3]; /* what it does, 23 letters to a line */
} rows[PORT_EXTRA_COUNT] = {
    {PORT_EXTRA_PERFORMANCE, "Performance Overlay", {"Shows frame rate and", "load on the screen.", ""}},
    {PORT_EXTRA_INVINCIBILITY, "Invincibility", {"You still take damage,", "but never drop below", "1 HP."}},
    {PORT_EXTRA_ONE_HIT_KILLS, "One-Hit Kills", {"Any weapon kills an", "enemy in one hit.", ""}},
};

static struct {
    int open;
    float alpha; /* 0 to 1 */
    int cursor;
    float pulse; /* the cursor bar's alpha, 0x10 to 0x20 and back */
    int pulse_falling;
} page;

/* ---- The buttons ------------------------------------------------------------------------------------------ */

s32 Extras_LineCount(void) {
    return EXTRAS_LINE + (port_extras_shown() != 0);
}

int Extras_Taking(void) {
    return page.open || page.alpha > 0.0f;
}

void Extras_Open(void) {
    page.open = 1;
    page.cursor = 0;
    page.pulse = 0x10;
    page.pulse_falling = 0;
}

static void change(int row) {
    port_extra_choose(rows[row].which, !port_extra(rows[row].which));
    port_event("extras: %s %s", rows[row].name, port_extra(rows[row].which) ? "on" : "off");
    Sound_PlayMenu(SOUND_CONFIRM);
}

u16 Extras_Buttons(u16 buttons) {
    if (!page.open) {
        return page.alpha > 0.0f ? 0 : buttons; /* fading out: nothing until it is gone */
    }
    if (buttons & PAD_UP) {
        page.cursor = (page.cursor + PORT_EXTRA_COUNT - 1) % PORT_EXTRA_COUNT;
        Sound_PlayMenu(SOUND_CURSOR);
    } else if (buttons & PAD_DOWN) {
        page.cursor = (page.cursor + 1) % PORT_EXTRA_COUNT;
        Sound_PlayMenu(SOUND_CURSOR);
    }
    /* (as the screen reads its own Cross: a press, not the buttons' repeats) */
    if ((Pad_GetReport(0, 0)->pressed & (PAD_CROSS | PAD_LEFT | PAD_RIGHT)) != 0) {
        change(page.cursor);
    } else if (buttons & PAD_CIRCLE) {
        Sound_PlayMenu(SOUND_BACK);
        page.open = 0; /* fades out in Extras_Draw */
    }
    return 0;
}

/* ---- Drawing ---------------------------------------------------------------------------------------------- */

static s32 gs_x(int x) {
    return (0x6C0 + x) * 16;
}

static s32 gs_y(int y) {
    return (0x790 + y / 2) * 16;
}

static ColorBytes color_of(u8 red, u8 green, u8 blue, float alpha) {
    ColorBytes color;

    memset(&color, 0, sizeof(color));
    color.red = red;
    color.green = green;
    color.blue = blue;
    color.alpha = (u8)alpha;
    return color;
}

static void glyph_size(int width, int height) {
    GsPackedWord size;

    size.raw = 0;
    size.f.lo16 = width;
    size.f.mid16 = height;
    MenuText_SetGlyphSize(size);
}

/* `ascii` in the menus' half width letters (0x0800 + the character - 0x20) */
static void text_at(int x, int y, ColorBytes color, const char *ascii) {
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
    pen.f.lo16 = gs_x(x);
    pen.f.mid16 = gs_y(y);
    pen.f.mid24 = DEPTH;
    MenuText_SetPen(pen);
    MenuText_SetColor(color);
    MenuText_DrawLine(text, 31);
}

static void bar(int x0, int y0, int x1, int y1, ColorBytes color) {
    MenuCursorBar rect;

    memset(&rect, 0, sizeof(rect));
    rect.first.f.lo16 = gs_x(x0);
    rect.first.f.mid16 = gs_y(y0);
    rect.first.f.mid24 = DEPTH;
    rect.second.f.lo16 = gs_x(x1);
    rect.second.f.mid16 = gs_y(y1);
    rect.second.f.mid24 = DEPTH;
    rect.red = color.red;
    rect.green = color.green;
    rect.blue = color.blue;
    rect.alpha = color.alpha;
    MenuDraw_Bar(&rect);
}

/* the Extras line: Quit's glow a line further down, and the word */
static void draw_line(const SpritePacket *quit, f32 fade, s32 line) {
    const TexturedRectDef *whole = (const TexturedRectDef *)quit;
    const f32 pulse = pulse_sprite_alpha;
    const s8 falling = pulse_sprite_falling;
    const int chosen = line == EXTRAS_LINE;
    const int width = (int)whole->second.pos_x - (int)whole->first.pos_x;
    const f32 across = whole->second_s - whole->first_s;
    /* where each piece is in the sprite, and what of the picture it shows: parts of its width */
    static const f32 places[4] = {0.0f, 0.25f, 0.75f, 1.0f};
    static const f32 pictures[3][2] = {{0.0f, 0.25f}, {0.24f, 0.25f}, {0.75f, 1.0f}};
    const char *word = port_own_text(OWN_WORD("Extras"));
    const int letters = (int)strlen(word);
    ColorBytes ink;
    int i;

    Menu_SetBlendMode(quit->blend_mode);
    for (i = 0; i < 3; i++) {
        SpritePacket piece = *quit;
        TexturedRectDef *rect = (TexturedRectDef *)&piece;

        piece.slot = EXTRAS_LINE;
        rect->first.pos_x = whole->first.pos_x + (int)((f32)width * places[i]);
        rect->second.pos_x = whole->first.pos_x + (int)((f32)width * places[i + 1]);
        rect->first.pos_y = whole->first.pos_y + LINE_STEP * 8;
        rect->second.pos_y = whole->second.pos_y + LINE_STEP * 8;
        rect->first_s = whole->first_s + across * pictures[i][0];
        rect->second_s = whole->first_s + across * pictures[i][1];
        if (i > 0) { /* (each call moves the pulse on: once a frame is one line's) */
            pulse_sprite_alpha = pulse;
            pulse_sprite_falling = falling;
        }
        MenuSprite_Draw((sptr)&piece, system_screen_state != 1 ? 1000 + PART_LINE : PART_LINE, line, (int)fade);
    }
    ink = chosen ? color_of(0xE8, 0xF0, 0xA8, system_screen_state != 1 ? fade : pulse_sprite_alpha)
                 : color_of(0xF0, 0xF0, 0xF0, fade);
    Menu_SetBlendMode(0);
    /* (the painted words' size: their letters are about 13 x 26) */
    glyph_size(25 * 16, 13 * 16);
    text_at(136 - letters * 25 / 4, (int)((whole->first.pos_y / 16 - 0x790) * 2) + LINE_STEP + 11, ink, word);
    glyph_size(20 * 16, 11 * 16);
}

static void draw_page(void) {
    const float most = 128.0f * page.alpha;
    int i;

    Menu_SetBlendMode(0);
    bar(PAGE_LEFT, PAGE_TOP, PAGE_RIGHT, PAGE_BOTTOM, color_of(0, 0, 0, most)); /* (over the player's figures) */
    text_at(TEXT_LEFT, TITLE_TOP, color_of(0x80, 0x80, 0x80, most), port_own_text(OWN_WORD("Extras")));
    bar(TEXT_LEFT, TITLE_TOP + 26, VALUE_RIGHT, TITLE_TOP + 28, color_of(0x50, 0x68, 0x90, most * 0.6f));
    page.pulse += page.pulse_falling ? -16.0f / 60.0f : 16.0f / 60.0f;
    if (page.pulse >= 0x20) {
        page.pulse_falling = 1;
    } else if (page.pulse <= 0x10) {
        page.pulse_falling = 0;
    }
    bar(TEXT_LEFT - 6, ROWS_TOP + page.cursor * ROW_HEIGHT - 2, VALUE_RIGHT + 6, ROWS_TOP + page.cursor * ROW_HEIGHT + 24,
        color_of(0xFF, 0xFF, 0x78, page.pulse * page.alpha));
    for (i = 0; i < PORT_EXTRA_COUNT; i++) {
        const int on = port_extra(rows[i].which);
        const char *value = on ? port_own_text(OWN_WORD("On")) : port_own_text(OWN_WORD("Off"));
        const int top = ROWS_TOP + i * ROW_HEIGHT;

        text_at(TEXT_LEFT, top, color_of(0x80, 0x80, 0x80, most), port_own_text(rows[i].name));
        text_at(VALUE_RIGHT - 10 * (int)strlen(value), top, on ? color_of(0x80, 0x80, 0x3C, most) : color_of(0x50, 0x50, 0x50, most),
                value);
    }
    bar(TEXT_LEFT, ABOUT_TOP - 14, VALUE_RIGHT, ABOUT_TOP - 12, color_of(0x50, 0x68, 0x90, most * 0.6f));
    for (i = 0; i < 3; i++) {
        text_at(TEXT_LEFT, ABOUT_TOP + i * ABOUT_STEP, color_of(0x68, 0x68, 0x68, most), port_own_text(rows[page.cursor].about[i]));
    }
    if (page.open) {
        MenuPad_PointCursor(page.cursor, MENU_AXIS_VERTICAL);
        MenuPad_PointRows(PORT_EXTRA_COUNT, gs_x(TEXT_LEFT - 6), gs_y(ROWS_TOP), (VALUE_RIGHT - TEXT_LEFT + 12) * 16,
                          ROW_HEIGHT / 2 * 16, ROW_HEIGHT / 2 * 16);
    }
}

void Extras_Draw(SpritePacket *parts, u32 count, const f32 *alphas, s32 line) {
    u32 i;

    if (!port_extras_shown()) {
        return;
    }
    for (i = 0; i < count; i++) {
        if (parts[i].handler_index == PART_LINE && parts[i].slot == QUIT_LINE) {
            draw_line(&parts[i], alphas[i], line);
            break;
        }
    }
    page.alpha += page.open ? FADE_STEP : -FADE_STEP;
    page.alpha = page.alpha < 0.0f ? 0.0f : page.alpha > 1.0f ? 1.0f : page.alpha;
    if (page.alpha > 0.0f) {
        draw_page();
    }
}

/* ---- In play ---------------------------------------------------------------------------------------------- */

int Extras_KillsInOneHit(const Entity *entity) {
    const int type = entity->params->entity_type;

    if (!port_extra(PORT_EXTRA_ONE_HIT_KILLS)) {
        return 0;
    }
    /* (the people of the world and the dog, as the automap tells them: a stray blow is as it was) */
    return !((type == 15 || type == 81) && entity->spawn_info->talk_script_id != 0);
}

void Extras_KeepAlive(void) {
    if (player_state.hp_now < 1 && player_state.death_timer == 0 && port_extra(PORT_EXTRA_INVINCIBILITY)) {
        player_state.hp_now = 1;
    }
}

int Extras_CatchFall(void) {
    static Vector4 firm, newer;     /* where he stood: newer is firm's next, half a second later */
    static int stood, have_firm;    /* frames on the ground since newer was taken; firm holds a place */
    const int on_ground = (int)(player_state.status_bits >> 33) & 1;
    float dx, dz;

    if (!port_extra(PORT_EXTRA_INVINCIBILITY)) {
        stood = have_firm = 0;
        return 0;
    }
    if (player_state.fall_speed <= 1000.0f) {
        if (on_ground && player_state.ground_kills == 0) {
            if (stood == 0) {
                newer = player_state.position;
            }
            if (++stood >= 30) { /* (not the last step before the edge) */
                firm = newer;
                have_firm = 1;
                stood = 0;
            }
        } else {
            stood = 0;
        }
        return 0;
    }
    if (player_state.death_timer != 0 || !have_firm) {
        return 0;
    }
    dx = player_state.position.x - firm.x;
    dz = player_state.position.z - firm.z;
    if (sqrtf(dx * dx + dz * dz) > 20000.0f) {
        return 0; /* (he was taken elsewhere since) */
    }
    port_event("extras: a fall without ground, back on the last firm ground");
    player_state.position = firm;
    player_state.fall_speed = 0.0f;
    player_state.hp_now = 1;
    stood = 0;
    return 1;
}
