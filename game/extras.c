/* extras.c: PC-only. The Extras line and page of the game's System menu, and what its switches do (game/extras.h).

   The System screen's five lines are five sprites of menu/system_para.dat (handler 1, 192 x 48, 48 to 52 lines apart),
   each a word painted on a blue glow. The sixth is made of Quit's: the two ends of its sprite, where only the glow
   is in any language, and its last clear column drawn out between them, with the word in the menus' font over it. It
   pulses and fades as they do. The page lies inside the frame the screen has at its right for the player's figures.
   In English on every disc, as the hands mod's box is: MenuPage_Text knows only the menus' plain letters. */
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
#include "port/platform.h"
#include "port/suspend.h"
#include "extras.h"
#include "menu_page.h"

extern PlayerState player_state;
extern u16 menu_buttons;
extern s8 system_screen_state; /* 0 fading in, 1 shown, 2 and 3 fading out, 4 asking to quit */
extern f32 pulse_sprite_alpha;
extern s8 pulse_sprite_falling;
extern s8 menu_input_enabled;
int Quick_SaveSuspend(void); /* game/quicksave.c */

#define PART_LINE 1 /* SpritePacket.handler_index of a line's sprite (slot: which) */
#define QUIT_LINE 4
#define LINE_STEP 49 /* lines of the menus' 448 from Quit to Extras, as the others have */
/* With seven lines (Extras and Suspend) they are closer, and higher: the game's five from 80 are 50 apart, and the
   seventh came down onto the hints under them (396). Its title ends at 68. */
#define TIGHT_TOP 72
#define TIGHT_STEP 45

static int tight(void) {
    return Extras_LineCount() >= 7;
}

/* the game's lines (the page's parts of PART_LINE) moved to their places when the page has seven */
static void place_lines(SpritePacket *parts, u32 count) {
    u32 i;

    if (!tight()) {
        return;
    }
    for (i = 0; i < count; i++) {
        if (parts[i].handler_index == PART_LINE) {
            TexturedRectDef *rect = (TexturedRectDef *)&parts[i];
            const int height = (int)rect->second.pos_y - (int)rect->first.pos_y;

            rect->first.pos_y = (TIGHT_TOP + TIGHT_STEP * parts[i].slot) * 8 + 0x790 * 16;
            rect->second.pos_y = rect->first.pos_y + height;
        }
    }
}

/* the page, in the menus' 640 x 448 (hands_put.c has the GS's) */
#define PAGE_LEFT 332
#define PAGE_RIGHT 598
#define PAGE_TOP 74
#define PAGE_BOTTOM 372
#define TEXT_LEFT 348
#define TITLE_TOP 88
#define ROWS_TOP 128
#define ROW_HEIGHT 26 /* (five rows above the words about the one chosen) */
#define VALUE_RIGHT 582
#define ABOUT_TOP 274
#define ABOUT_STEP 24
#define FADE_STEP 0.125f /* a menu frame */

static const struct {
    PortExtra which;
    const char *name;
    const char *about[3]; /* what it does, 23 letters to a line */
} rows[PORT_EXTRA_ALL] = {
    {PORT_EXTRA_PERFORMANCE, "Performance Overlay", {"Shows frame rate and", "load on the screen.", ""}},
    {PORT_EXTRA_INVINCIBILITY, "Invincibility", {"You still take damage,", "but never drop below", "1 HP."}},
    {PORT_EXTRA_ONE_HIT_KILLS, "One-Hit Kills", {"Any weapon kills an", "enemy in one hit.", ""}},
    {PORT_EXTRA_UNSEEN, "Unseen by Enemies", {"Enemies go about their", "ways and never notice", "you."}},
    {PORT_EXTRA_RECORD, "Record Session", {"Keeps what you do, so a", "new version can be", "timed on the same play."}},
};

/* the rows on the page: Record Session only where there is a recorder (the Vita's renderer) */
static int row_count(void) {
#ifdef __vita__
    return PORT_EXTRA_ALL;
#else
    return PORT_EXTRA_COUNT;
#endif
}

static struct {
    int open;
    float alpha; /* 0 to 1 */
    int cursor;
    float pulse; /* the cursor bar's alpha, 0x10 to 0x20 and back */
    int pulse_falling;
} page;

/* ---- The buttons ------------------------------------------------------------------------------------------ */

s32 Extras_LineCount(void) {
    return EXTRAS_LINE + (port_extras_shown() != 0) + (port_suspend_shown() != 0);
}

/* ---- Suspend: the line under Extras (port/include/port/suspend.h) ---- */
static int suspending; /* chosen: waiting for the state (in the state: the game brought back waits here too) */

s32 Extras_SuspendLine(void) {
    return port_suspend_shown() ? EXTRAS_LINE + (port_extras_shown() != 0) : -1;
}

void Extras_Suspend(void) {
    if (!Quick_SaveSuspend()) {
        Sound_PlayMenu(MENU_SOUND_BACK);
        return;
    }
    suspending = 1;
    menu_input_enabled = 0;
}

/* (each frame of the System screen) while Suspend waits: on to the title (as Quit's yes) once the state is written, or,
   in the game brought back, the menu ended (the screen's state 6) */
void Extras_SuspendStep(void) {
    int step;

    if (!suspending) {
        return;
    }
    step = port_suspend_step();
    if (step == 0) {
        return;
    }
    suspending = 0;
    system_screen_state = step == 2 ? 6 : 5;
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
    Sound_PlayMenu(MENU_SOUND_CONFIRM);
}

u16 Extras_Buttons(u16 buttons) {
    if (!page.open) {
        return page.alpha > 0.0f ? 0 : buttons; /* fading out: nothing until it is gone */
    }
    if (buttons & PAD_UP) {
        page.cursor = (page.cursor + row_count() - 1) % row_count();
        Sound_PlayMenu(MENU_SOUND_CURSOR);
    } else if (buttons & PAD_DOWN) {
        page.cursor = (page.cursor + 1) % row_count();
        Sound_PlayMenu(MENU_SOUND_CURSOR);
    }
    /* (as the screen reads its own Cross: a press, not the buttons' repeats) */
    if ((Pad_GetReport(0, 0)->pressed & (PAD_CROSS | PAD_LEFT | PAD_RIGHT)) != 0) {
        change(page.cursor);
    } else if (buttons & PAD_CIRCLE) {
        Sound_PlayMenu(MENU_SOUND_BACK);
        page.open = 0; /* fades out in Extras_Draw */
    }
    return 0;
}

/* ---- Drawing ---------------------------------------------------------------------------------------------- */

/* a line of the port's (Extras, Suspend): Quit's glow `own` lines further down (its number on the screen), and the word */
static void draw_line(const SpritePacket *quit, f32 fade, s32 line, s32 own, const char *word) {
    const TexturedRectDef *whole = (const TexturedRectDef *)quit;
    const f32 pulse = pulse_sprite_alpha;
    const s8 falling = pulse_sprite_falling;
    const int chosen = line == own;
    const int down = own - QUIT_LINE;
    const int width = (int)whole->second.pos_x - (int)whole->first.pos_x;
    const f32 across = whole->second_s - whole->first_s;
    /* where each piece is in the sprite, and what of the picture it shows: parts of its width */
    static const f32 places[4] = {0.0f, 0.25f, 0.75f, 1.0f};
    static const f32 pictures[3][2] = {{0.0f, 0.25f}, {0.24f, 0.25f}, {0.75f, 1.0f}};
    const int letters = (int)strlen(word);
    ColorBytes ink;
    int i;

    Menu_SetBlendMode(quit->blend_mode);
    for (i = 0; i < 3; i++) {
        SpritePacket piece = *quit;
        TexturedRectDef *rect = (TexturedRectDef *)&piece;

        piece.slot = own;
        rect->first.pos_x = whole->first.pos_x + (int)((f32)width * places[i]);
        rect->second.pos_x = whole->first.pos_x + (int)((f32)width * places[i + 1]);
        rect->first.pos_y = whole->first.pos_y + (tight() ? TIGHT_STEP : LINE_STEP) * 8 * down;
        rect->second.pos_y = whole->second.pos_y + (tight() ? TIGHT_STEP : LINE_STEP) * 8 * down;
        rect->first_s = whole->first_s + across * pictures[i][0];
        rect->second_s = whole->first_s + across * pictures[i][1];
        if (i > 0) { /* (each call moves the pulse on: once a frame is one line's) */
            pulse_sprite_alpha = pulse;
            pulse_sprite_falling = falling;
        }
        MenuSprite_Draw((sptr)&piece, system_screen_state != 1 ? 1000 + PART_LINE : PART_LINE, line, (int)fade);
    }
    ink = chosen ? MenuPage_Color(0xE8, 0xF0, 0xA8, system_screen_state != 1 ? fade : pulse_sprite_alpha)
                 : MenuPage_Color(0xF0, 0xF0, 0xF0, fade);
    Menu_SetBlendMode(0);
    /* (the painted words' size: their letters are about 13 x 26) */
    MenuPage_GlyphSize(25 * 16, 13 * 16);
    MenuPage_Text(136 - letters * 25 / 4, (int)((whole->first.pos_y / 16 - 0x790) * 2) + (tight() ? TIGHT_STEP : LINE_STEP) * down + 11, ink, word);
    MenuPage_GlyphSize(20 * 16, 11 * 16);
}

static void draw_page(void) {
    const float most = 128.0f * page.alpha;
    int i;

    Menu_SetBlendMode(0);
    MenuPage_Bar(PAGE_LEFT, PAGE_TOP, PAGE_RIGHT, PAGE_BOTTOM, MenuPage_Color(0, 0, 0, most)); /* (over the player's figures) */
    MenuPage_Text(TEXT_LEFT, TITLE_TOP, MenuPage_Color(0x80, 0x80, 0x80, most), "Extras");
    MenuPage_Bar(TEXT_LEFT, TITLE_TOP + 26, VALUE_RIGHT, TITLE_TOP + 28, MenuPage_Color(0x50, 0x68, 0x90, most * 0.6f));
    page.pulse += page.pulse_falling ? -16.0f / 60.0f : 16.0f / 60.0f;
    if (page.pulse >= 0x20) {
        page.pulse_falling = 1;
    } else if (page.pulse <= 0x10) {
        page.pulse_falling = 0;
    }
    MenuPage_Bar(TEXT_LEFT - 6, ROWS_TOP + page.cursor * ROW_HEIGHT - 2, VALUE_RIGHT + 6, ROWS_TOP + page.cursor * ROW_HEIGHT + 24,
        MenuPage_Color(0xFF, 0xFF, 0x78, page.pulse * page.alpha));
    for (i = 0; i < row_count(); i++) {
        const int on = port_extra(rows[i].which);
        const char *value = on ? "On" : "Off";
        const int top = ROWS_TOP + i * ROW_HEIGHT;

        MenuPage_Text(TEXT_LEFT, top, MenuPage_Color(0x80, 0x80, 0x80, most), rows[i].name);
        MenuPage_Text(VALUE_RIGHT - 10 * (int)strlen(value), top, on ? MenuPage_Color(0x80, 0x80, 0x3C, most) : MenuPage_Color(0x50, 0x50, 0x50, most),
                value);
    }
    MenuPage_Bar(TEXT_LEFT, ABOUT_TOP - 14, VALUE_RIGHT, ABOUT_TOP - 12, MenuPage_Color(0x50, 0x68, 0x90, most * 0.6f));
    for (i = 0; i < 3; i++) {
        MenuPage_Text(TEXT_LEFT, ABOUT_TOP + i * ABOUT_STEP, MenuPage_Color(0x68, 0x68, 0x68, most), rows[page.cursor].about[i]);
    }
    if (page.open) {
        MenuPad_PointCursor(page.cursor, MENU_AXIS_VERTICAL);
        MenuPad_PointRows(row_count(), MenuPage_X(TEXT_LEFT - 6), MenuPage_Y(ROWS_TOP), (VALUE_RIGHT - TEXT_LEFT + 12) * 16,
                          ROW_HEIGHT / 2 * 16, ROW_HEIGHT / 2 * 16);
    }
}

void Extras_Draw(SpritePacket *parts, u32 count, const f32 *alphas, s32 line) {
    u32 i;

    if (!port_extras_shown() && !port_suspend_shown()) {
        return;
    }
    place_lines(parts, count);
    for (i = 0; i < count; i++) {
        if (parts[i].handler_index == PART_LINE && parts[i].slot == QUIT_LINE) {
            if (port_extras_shown()) {
                draw_line(&parts[i], alphas[i], line, EXTRAS_LINE, "Extras");
            }
            if (port_suspend_shown()) {
                draw_line(&parts[i], alphas[i], line, Extras_SuspendLine(), "Suspend");
            }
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
    const int on_ground = !((int)(player_state.status_bits >> 34) & 1); /* (set: in the air) */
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
