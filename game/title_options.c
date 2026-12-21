/* title_options.c: PC-only. The port's rows of the title screen's Settings (game/title_options.h) */
#include "common.h"
#include "ui/menu_point.h"
#include "port/console.h"
#include "menu_page.h"
#include "title_options.h"

/* menu/option_para.dat, in the menus' 640 x 448 */
#define GAME_TOP 118
#define GAME_STEP 30
#define LINE_HEIGHT 20
#define NAME_LEFT 117
#define VALUE_LEFT 362
#define PAGE_LINES TITLE_OPTIONS_GAME_LINES /* the port's rows, on a page of their own, where the game's lines are */
#define MARK_X 290                          /* the other page's mark: a small triangle under the last line or over */
#define MARK_ABOVE (GAME_TOP - 12)          /* the first (its top, or its point's) */
#define MARK_BELOW (GAME_TOP + PAGE_LINES * GAME_STEP - 4)
#define MARK_ROWS 5

#define MODE_TITLE 2 /* Menu_Run's, from the title screen's Options */
#define PART_CURSOR 4

s32 TitleOptions_LineCount(s8 menu_mode) {
    return TITLE_OPTIONS_GAME_LINES + (menu_mode == MODE_TITLE && port_console() ? PORT_TITLE_ROW_COUNT : 0);
}

static s32 page_of(s32 line) {
    return line / PAGE_LINES;
}

static s32 line_top(s32 line) {
    return GAME_TOP + line % PAGE_LINES * GAME_STEP;
}

static s32 menus_y(const SpritePacket *part) {
    return ((s32)part->xyz0.Y / 16 - 0x790) * 2;
}

static SpritePacket *moved(const SpritePacket *part, s32 by) {
    static SpritePacket copy;

    copy = *part;
    copy.xyz0.Y = (u64)((s32)part->xyz0.Y + by * 8);
    copy.xyz1.Y = (u64)((s32)part->xyz1.Y + by * 8);
    return &copy;
}

SpritePacket *TitleOptions_Place(SpritePacket *part, s32 line_count, s32 chosen) {
    const s32 top = menus_y(part), height = ((s32)part->xyz1.Y - (s32)part->xyz0.Y) / 8;
    /* (the marks are up to 2 lower than their line) */
    const s32 line = (top - GAME_TOP) / GAME_STEP;

    if (line_count == TITLE_OPTIONS_GAME_LINES || top < GAME_TOP || line >= TITLE_OPTIONS_GAME_LINES || height != LINE_HEIGHT) {
        return part;
    }
    return page_of(line) == page_of(chosen) ? part : NULL;
}

void TitleOptions_Step(s32 line, s32 by) {
    port_title_row_step((PortTitleRow)(line - TITLE_OPTIONS_GAME_LINES), by);
    Sound_PlayMenu(MENU_SOUND_CURSOR);
}

/* a small triangle, its point up or down, `top` its top */
static void draw_mark(s32 top, int up, ColorBytes ink) {
    int row;

    for (row = 0; row < MARK_ROWS; row++) {
        const int half = up ? row : MARK_ROWS - 1 - row;

        MenuPage_Bar(MARK_X - half - 1, top + row, MARK_X + half + 1, top + row + 1, ink);
    }
}

void TitleOptions_Draw(const SpritePacket *cursor, s32 line_count, s32 chosen, f32 alpha) {
    const ColorBytes ink = MenuPage_Color(0x80, 0x80, 0x80, alpha);
    const s32 page = page_of(chosen), pages = page_of(line_count - 1) + 1;
    s32 line;

    if (chosen == TITLE_OPTIONS_GAME_LINES + PORT_TITLE_SCREEN_MODE) {
        port_picture_edges_show((int)alpha);
    }
    if (page > 0) {
        draw_mark(MARK_ABOVE, 1, ink);
    }
    if (page < pages - 1) {
        draw_mark(MARK_BELOW, 0, ink);
    }
    for (line = TITLE_OPTIONS_GAME_LINES; line < line_count; line++) {
        const PortTitleRow row = (PortTitleRow)(line - TITLE_OPTIONS_GAME_LINES);
        const s32 top = line_top(line);

        if (page_of(line) != page) {
            continue;
        }
        if (cursor != NULL) {
            SpritePacket *mark = moved(cursor, top - menus_y(cursor));

            mark->slot = (s8)line;
            Menu_SetBlendMode(mark->blend_mode);
            MenuSprite_Draw((sptr)mark, 1000 + PART_CURSOR, chosen, (int)alpha);
            MenuPad_PointLine(line, MenuPage_X(60), (s32)mark->xyz0.Y - 3 * 16, MenuPage_X(520), (s32)mark->xyz0.Y + 12 * 16);
        }
        Menu_SetBlendMode(0);
        MenuPage_Text(NAME_LEFT, top, ink, port_title_row_name(row));
        MenuPage_Text(VALUE_LEFT, top, ink, port_title_row_value(row));
    }
}
