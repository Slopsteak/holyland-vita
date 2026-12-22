/* shortcuts_hud.c: PC-only. A console's five shortcuts in play (game/shortcuts_hud.h): at the bottom left a d-pad of
   four see-through boxes, each one of its arms (Shortcuts 1 to 4: Up, Right, Down, Left as the Key Config has them by
   default), the arm's outer part holding its item's or spell's picture from the menus (as the hands mod's cards,
   game/hands_cross.c) and its inner part, narrowing to the pad's middle, an item's count; at the bottom right one box,
   the game's own shortcut, "SELECT" above it. A shortcut on another button than its own shows that button's glyph
   (the menus' sheet of buttons, menu/menu.tmx) by its box; with the buttons as they come, none (the pad's shape says
   which is which). The boxes are dark and see-through, so the scene shows behind them; a box glows for a moment when
   its shortcut is pressed. Drawn after the game's HUD as the hands mod's cross is (its packet, game/hud_packet.h),
   marked for --widescreen against the side it keeps to. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "item/item.h"
#include "map/map.h"
#include "player/player.h"
#include "port/console.h"
#include "port/hands.h"
#include "port/hud_fade.h"
#include "port/host.h"
#include "port/platform.h"
#include "port/signs.h"
#include "port/twin_stick.h"
#include "hands_cross.h"
#include "hud_packet.h"
#include "shortcuts_hud.h"

extern u8 item_counts[ITEM_COUNT];
extern char game_options[0x10];
extern MapDrawState map_draw_state;
extern PlayerState player_state;
extern PlayerItemDef weapon_defs[];
void Widescreen_Mark(int what);

#define SLOTS HAND_SLOTS_MAX
#define ARM_W 46.0f        /* an arm's width, in the HUD's 640 x 448: short and wide, as the Vita's own d-pad */
#define ARM_L 54.0f        /* from the pad's middle to an arm's end */
#define GAP 1.5f           /* each arm moved out from the middle by this */
#define REACH (ARM_L + GAP)
#define ICON 28.0f         /* the picture's side, at the arm's end */
#define ICON_IN 3.0f       /* and its distance from the end */
#define COUNT_AT 13.5f     /* the count's middle, from the pad's middle */
#define PAD_SCALE 0.85f    /* the d-pad drawn this much smaller than its numbers say (the Select box not) */
#define BOX 40.0f          /* the Select box's side */
#define EDGE_W 1.8f        /* the boxes' outline, in the HUD's pixels: two of the Vita's, or more with a larger HUD */
#define LABEL_SIZE 0.55f   /* "SELECT" */
#define GLYPH 16.0f        /* a button's glyph */
#define SIDE_MARGIN 18.0f  /* as the hands mod's cross keeps from the edges */
#define END_MARGIN 16.0f
#define PULSE_VBLANKS 12
#define PICTURE_W HUD_IMAGE_W /* as game/hands_cross.c keeps them */
#define PICTURE_H HUD_IMAGE_H
#define PICTURE_TBP 0x3640 /* where gage.tx2 is: the game sends it again each frame before the HUD */
#define MARGIN 0.08f
#define COUNT_SIZE 0.6f
#define COUNT_DIGITS 3
#define SHEET "menu/menu.tmx" /* its block 12: the sheet of buttons, 128 x 64, cells 23 texels across */
#define SHEET_BLOCK 12
#define CELL 23
#define LABEL_W BOX        /* Select's own glyph under its box (a mod's sheet: port_buttons_has_select): as wide as the box, so
                              under its middle */
#define LABEL_TOP 6        /* and the rows of its cell it is drawn from (the sheet's L2 cell, a wide label) */
#define LABEL_BOTTOM 17
#define LABEL_TALL (LABEL_W * (float)(LABEL_BOTTOM - LABEL_TOP) / (float)CELL)
#define LABEL_GAP 2.0f     /* between the box and the glyph */
#define AMMO_GAP 6.0f      /* between the ammo box and the Select box (their outer edges) */

typedef struct {
    int key;
    int loaded;
    int image; /* which of the two it is: a changed picture goes into the other, as the frame before may still be read */
    HudImage images[2];
} Picture;

static Picture pictures[SLOTS];
static Picture ammo_picture; /* the ammo box's (ShortcutsHud_Draw) */
static unsigned long long used_vblank[SLOTS];

void ShortcutsHud_Used(int slot) {
    if (slot >= 0 && slot < SLOTS) {
        used_vblank[slot] = port_vblank_count();
    }
}

static float glow(int slot) {
    unsigned long long now = port_vblank_count();

    if (used_vblank[slot] == 0 || now < used_vblank[slot] || now - used_vblank[slot] >= PULSE_VBLANKS) {
        return 0.0f;
    }
    return 1.0f - (float)(now - used_vblank[slot]) / PULSE_VBLANKS;
}

/* The weapon in hand's ammo while it shoots (a bow's arrows, a crossbow's bolts, Widda's Bow's own): its item, 0 none */
static int ammo_item(void) {
    const int weapon = player_state.weapon;

    if (weapon <= 0 || weapon >= 70 || weapon_defs[weapon].action_handler_index != 2) {
        return 0;
    }
    return weapon_defs[weapon].ammo_item_index;
}

static void update_picture(Picture *p, int key) {
    if (key != p->key) {
        p->key = key;
        p->image ^= 1;
        p->loaded = key != 0 && Hands_ReadPicture(key, p->images[p->image].pixels);
    }
}

static void update_pictures(void) {
    int slot;

    for (slot = 0; slot < SLOTS; slot++) {
        update_picture(&pictures[slot], Hands_HotkeyModelKey(port_hands_state.hands[HAND_HOTKEY].slots[slot]));
    }
    update_picture(&ammo_picture, ammo_item() != 0 ? Hands_HotkeyModelKey(HOTKEY_VALUE(HOTKEY_ITEM, ammo_item())) : 0);
}

/* ---- The sheet of buttons ---------------------------------------------------------------------------------- */

static HudImage sheet;
static int sheet_state;                  /* 0 not read, 1 read, -1 none */

static u32 le32(const unsigned char *at) {
    return (u32)at[0] | (u32)at[1] << 8 | (u32)at[2] << 16 | (u32)at[3] << 24;
}

/* menu/menu.tmx's sheet of buttons (tools/make_button_pictures.py's sheet_picture): PSMT8 with a 32-bit CLUT whose
   rows are stored swizzled (CSM1) */
static void read_sheet(void) {
    uint32_t lsn, size, at, image_size, i;
    unsigned char *file;
    const unsigned char *indices, *clut;

    sheet_state = -1;
    if (!port_disc_find_member(SHEET, &lsn, &size) || size < 0x400 || size > 0x200000) {
        return;
    }
    file = malloc((size + DISC_SECTOR_SIZE - 1) / DISC_SECTOR_SIZE * DISC_SECTOR_SIZE);
    if (file == NULL || !port_disc_read(lsn, (size + DISC_SECTOR_SIZE - 1) / DISC_SECTOR_SIZE, file)) {
        free(file);
        return;
    }
    at = le32(file + 16 + 16 * SHEET_BLOCK);
    if (at == 0 || at > size - 32) {
        free(file);
        return;
    }
    image_size = le32(file + at + 4);
    {
        const u32 tex0 = le32(file + at + 16), tex0_high = le32(file + at + 20);

        if (((tex0 >> 20) & 0x3F) != 0x13 || ((tex0 >> 26) & 15) != 7 || ((tex0 >> 30) | (tex0_high & 3) << 2) != 6 ||
            image_size != PICTURE_W * PICTURE_H || size - at - 32 < image_size + 1024) {
            free(file);
            return; /* not PSMT8, 128 x 64 */
        }
    }
    indices = file + at + 32;
    clut = indices + image_size;
    for (i = 0; i < PICTURE_W * PICTURE_H; i++) {
        const u32 index = indices[i];
        const u32 row = (index & ~0x18u) | (index & 0x08u) << 1 | (index & 0x10u) >> 1;

        sheet.pixels[i] = le32(clut + row * 4);
    }
    free(file);
    sheet_state = 1;
    port_buttons_sheet_sent(sheet.pixels); /* (so a mod's finer sheet is drawn for it: port/include/port/signs.h) */
}

/* where a button's glyph is on the sheet, and whether it is drawn mirrored (the d-pad's Up and Left are its Down
   and Right turned over); 0: none (Select has none) */
static int glyph_cell(unsigned short bit, int *x, int *y, int *flip_u, int *flip_v) {
    *flip_u = *flip_v = 0;
    switch (bit) {
    case 0x4000: *x = 0, *y = 0; return 1;          /* cross */
    case 0x2000: *x = CELL, *y = 0; return 1;       /* circle */
    case 0x8000: *x = 2 * CELL, *y = 0; return 1;   /* square */
    case 0x1000: *x = 3 * CELL, *y = 0; return 1;   /* triangle */
    case 0x0020: *x = 4 * CELL, *y = 0; return 1;   /* right */
    case 0x0080: *x = 4 * CELL, *y = 0, *flip_u = 1; return 1;
    case 0x0040: *x = 0, *y = CELL; return 1;       /* down */
    case 0x0010: *x = 0, *y = CELL, *flip_v = 1; return 1;
    case 0x0400: *x = CELL, *y = CELL; return 1;    /* L: the PS2's L1 */
    case 0x0800: *x = 3 * CELL, *y = CELL; return 1; /* R: R1 */
    case 0x0001: *x = 2 * CELL, *y = CELL; return port_buttons_has_select(); /* Select: a mod's sheet has it as L2 */
    case 0x0008: *x = 4 * CELL, *y = CELL; return port_buttons_has_select(); /* Start: as R2 */
    default: return 0;
    }
}

/* the shortcut's button when it is not its own (Up, Right, Down, Left, Select); 0 when it is */
static unsigned short moved_button(int slot) {
    static const unsigned short own[SLOTS] = {0x0010, 0x0020, 0x0040, 0x0080, 0x0001};
    const unsigned short bit = port_action_button((PortConsoleAction)(PORT_ACTION_SHORTCUT_1 + slot));

    return bit != own[slot] ? bit : 0;
}

/* ---- The d-pad's arms ------------------------------------------------------------------------------------------ */

/* An arm's directions, from the pad's middle: out along its length, side across it (turning clockwise round) */
static const float arm_out[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
static const float arm_side[4][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};

/* a point of arm `slot`, `along` from the middle out and `across` to its side, in the packet's own units */
static void arm_point(int slot, float along, float across, float *x, float *y) {
    *x = REACH + arm_out[slot][0] * along + arm_side[slot][0] * across;
    *y = REACH + arm_out[slot][1] * along + arm_side[slot][1] * across;
}

/* the box between two points of an arm, whichever way it lies */
static HudBox arm_box(int slot, float along0, float across0, float along1, float across1) {
    float x0, y0, x1, y1;

    arm_point(slot, along0, across0, &x0, &y0);
    arm_point(slot, along1, across1, &x1, &y1);
    return (HudBox){x0 < x1 ? x0 : x1, y0 < y1 ? y0 : y1, x0 < x1 ? x1 : x0, y0 < y1 ? y1 : y0};
}

/* how wide the boxes' outline is, in the packet's own units: the same on the screen whatever the packet's scale, and wider
   only with a larger HUD (a line of one unit was about one of the Vita's pixels, and fell between two) */
static float edge_width(const HudPacket *g, float hud_scale) {
    return EDGE_W * (hud_scale > 1.0f ? hud_scale : 1.0f) / g->place.scale;
}

/* The arm's outline, `wide` units inside it: each side of it one piece, cut at the corners where it meets the next, so
   that no part is drawn twice (it is seen through) */
static void arm_outline(HudPacket *g, int slot, float wide, u64 colour) {
    const float w = ARM_W / 2, inner = ARM_W / 2 + GAP, end = REACH;
    const float corners[5][2] = {{end, -w}, {end, w}, {inner, w}, {GAP, 0}, {inner, -w}}; /* along, across */
    float in[5][2], nx[5], ny[5];
    int i;

    for (i = 0; i < 5; i++) { /* each side's direction into the arm */
        const float dx = corners[(i + 1) % 5][0] - corners[i][0], dy = corners[(i + 1) % 5][1] - corners[i][1];
        const float length = __builtin_sqrtf(dx * dx + dy * dy);

        nx[i] = -dy / length;
        ny[i] = dx / length;
    }
    for (i = 0; i < 5; i++) {
        const int before = (i + 4) % 5;
        const float k = wide / (1.0f + nx[i] * nx[before] + ny[i] * ny[before]);

        in[i][0] = corners[i][0] + (nx[i] + nx[before]) * k;
        in[i][1] = corners[i][1] + (ny[i] + ny[before]) * k;
    }
    for (i = 0; i < 5; i++) {
        const int next = (i + 1) % 5;
        float ax, ay, bx, by, cx, cy, dx, dy;

        arm_point(slot, corners[i][0], corners[i][1], &ax, &ay);
        arm_point(slot, corners[next][0], corners[next][1], &bx, &by);
        arm_point(slot, in[i][0], in[i][1], &cx, &cy);
        arm_point(slot, in[next][0], in[next][1], &dx, &dy);
        HudPacket_Triangle(g, ax, ay, bx, by, cx, cy, colour);
        HudPacket_Triangle(g, bx, by, dx, dy, cx, cy, colour);
    }
}

static void draw_arm(HudPacket *g, int slot, float hud_scale, float alpha) {
    const float w = ARM_W / 2, inner = ARM_W / 2 + GAP, end = REACH;
    float warm = glow(slot), ax, ay, bx, by, cx, cy;
    int a = (int)(0x80 * alpha);
    u64 fill = hud_rgba(0x08 + (int)(0x30 * warm), 0x08 + (int)(0x28 * warm), 0x0A + (int)(0x18 * warm), a * (0x48 + (int)(0x20 * warm)) / 0x80);
    u64 edge = hud_rgba(0x60 + (int)(0x40 * warm), 0x60 + (int)(0x30 * warm), 0x5C, a * (0x58 + (int)(0x28 * warm)) / 0x80);

    /* the square part out to the end, and the point in to the middle */
    HudPacket_Rect(g, arm_box(slot, inner, -w, end, w), fill);
    arm_point(slot, inner, -w, &ax, &ay);
    arm_point(slot, inner, w, &bx, &by);
    arm_point(slot, GAP, 0, &cx, &cy);
    HudPacket_Triangle(g, ax, ay, bx, by, cx, cy, fill);
    arm_outline(g, slot, edge_width(g, hud_scale), edge);
}

/* ---- The boxes' pictures ----------------------------------------------------------------------------------------- */

/* The d-pad and the Select box drawn as the HUD's frame is: a picture with the frame's own texels (as wide and tall on
   the screen at the HUD's default size), its frame, stone and dark panels, and a second with the panels alone, which light up. They are the
   project's own art, not in the repository (tools/make_hud_art.py, packed as app0:hud; docs/port/VITA.md); without them
   the arms are the boxes above, and the Select box the one below. */
#define ART_W 112
#define ART_H 136
#define ART_X0 2               /* what is not empty of it: left, bottom */
#define ART_Y1 134
#define ART_TEXEL_X 1.2523f    /* a texel in the packet's own units: gage.tx2's 256 x 128 drawn at 218 x 90, 1.5 times as */
#define ART_TEXEL_Y 1.0340f    /* large, under this packet's scale then (1.2 x PAD_SCALE) */
#define ART_SPLIT 68           /* too tall for one sheet: the first has the rows to here and a few more, the second */
#define ART_SECOND 64          /* the rows from here */
#define ART_HELD 72            /* a sheet's rows of it; the panels are under them */

/* the arms' panels in the picture with an empty texel round them, and where each is in its sheet */
static const struct {
    short x0, y0, x1, y1, sheet, sheet_x;
} panels[4] = {{38, 14, 74, 69, 0, 0}, {56, 46, 100, 90, 1, 38}, {38, 67, 74, 122, 1, 0}, {12, 46, 56, 90, 1, 84}};

#define SELECT_W 64            /* the Select box's: in one sheet, its panel beside it */
#define SELECT_H 96
#define SELECT_X 13            /* the texel the box's top left (0, 0) is at */
#define SELECT_Y 23
#define SELECT_X1 52           /* what is not empty of it: right, bottom */
#define SELECT_Y1 70
#define SELECT_TEXEL_X 1.0645f /* (its packet's scale is the d-pad's without PAD_SCALE) */
#define SELECT_TEXEL_Y 0.8789f
#define SELECT_OUT 1.5f        /* it is this much larger than the box: the words and glyphs by it that much further */

static HudSheet art[2], select_art;
static int art_state, select_art_state; /* 0 not read, 1 read, -1 none */

/* a picture and its panels' from the folder of them: 1 with both, for the caller to free */
static int read_pair(const char *name, int width, int height, uint32_t **picture, uint32_t **lit) {
    const char *folder = getenv("KF4_HUD_ART"); /* (another folder; one that is not there: the boxes) */
    char path[300];

#ifdef __vita__
    folder = folder != NULL ? folder : "app0:hud";
#endif
    *picture = *lit = NULL;
    if (folder == NULL) {
        return 0;
    }
    snprintf(path, sizeof(path), "%s/%s.png", folder, name);
    *picture = port_png_read(path, (uint32_t)width, (uint32_t)height);
    snprintf(path, sizeof(path), "%s/%s_flash.png", folder, name);
    *lit = port_png_read(path, (uint32_t)width, (uint32_t)height);
    if (*picture != NULL && *lit != NULL) {
        return 1;
    }
    free(*picture);
    free(*lit);
    return 0;
}

static void read_art(void) {
    uint32_t *picture, *lit;
    int x, y, i;

    art_state = select_art_state = -1;
    if (read_pair("dpad", ART_W, ART_H, &picture, &lit)) {
        for (i = 0; i < 2; i++) {
            for (y = 0; y < ART_HELD; y++) {
                memcpy(&art[i].pixels[y * HUD_SHEET_SIDE], &picture[(y + i * ART_SECOND) * ART_W], ART_W * 4);
            }
        }
        for (i = 0; i < 4; i++) {
            for (y = panels[i].y0; y < panels[i].y1; y++) {
                for (x = panels[i].x0; x < panels[i].x1; x++) {
                    /* (whose panel: the arms meet on the diagonals) */
                    const int across = abs(2 * x + 1 - ART_W) * 53, down = abs(2 * y + 1 - ART_H) * 43;
                    const int mine = (across > down) == (i & 1);

                    art[panels[i].sheet].pixels[(ART_HELD + y - panels[i].y0) * HUD_SHEET_SIDE + panels[i].sheet_x + x - panels[i].x0] =
                        0xFFFFFF | (mine ? lit[y * ART_W + x] & 0xFF000000u : 0);
                }
            }
        }
        art_state = 1;
        free(picture);
        free(lit);
    }
    if (read_pair("select", SELECT_W, SELECT_H, &picture, &lit)) {
        for (y = 0; y < SELECT_H; y++) {
            memcpy(&select_art.pixels[y * HUD_SHEET_SIDE], &picture[y * SELECT_W], SELECT_W * 4);
            memcpy(&select_art.pixels[y * HUD_SHEET_SIDE + SELECT_W], &lit[y * SELECT_W], SELECT_W * 4);
        }
        select_art_state = 1;
        free(picture);
        free(lit);
    }
}

/* a sheet sent and in use: TEX0 of TBP0, TBW 2, PSMCT32, TW 7 and TH 7 (128), TCC, modulate; bilinear, as the HUD's
   frame is, and clamped */
static void use_art(HudPacket *g, HudSheet *of) {
    HudPacket_Sheet(g, PICTURE_TBP, of);
    HudPacket_Register(g, HUD_GS_TEXFLUSH, 0);
    HudPacket_Register(g, HUD_GS_TEX0_1,
                       (u64)PICTURE_TBP | (u64)(HUD_SHEET_SIDE / 64) << 14 | (u64)7 << 26 | (u64)7 << 30 | (u64)1 << 34);
    HudPacket_Register(g, HUD_GS_TEX1_1, 0x60);
    HudPacket_Register(g, HUD_GS_CLAMP_1, 5);
}

/* (the HUD's frame is drawn darker than its texture: hud_sprites[0]'s colour) */
static u64 art_colour(float alpha) {
    return hud_rgba(HUD_GAGE_GREY, HUD_GAGE_GREY, HUD_GAGE_GREY, (int)(0x80 * alpha));
}

static u64 flash_colour(float warm, float alpha) {
    return hud_rgba(0x60, 0x44, 0x20, (int)(0x48 * warm * alpha));
}

/* texels of the picture as the packet's own units, its middle the pad's */
static HudBox art_box(float x0, float y0, float x1, float y1) {
    return (HudBox){REACH + (x0 - ART_W / 2) * ART_TEXEL_X, REACH + (y0 - ART_H / 2) * ART_TEXEL_Y,
                    REACH + (x1 - ART_W / 2) * ART_TEXEL_X, REACH + (y1 - ART_H / 2) * ART_TEXEL_Y};
}

static void draw_art(HudPacket *g, float alpha) {
    const u64 colour = art_colour(alpha);
    int i, slot;

    for (i = 0; i < 2; i++) {
        const int from = i == 0 ? 0 : ART_SPLIT, to = i == 0 ? ART_SPLIT : ART_H, held = i * ART_SECOND;

        use_art(g, &art[i]);
        HudPacket_Texels(g, 0, (float)(from - held), ART_W, (float)(to - held), art_box(0, (float)from, ART_W, (float)to), colour);
        for (slot = 0; slot < 4; slot++) {
            const float warm = glow(slot);

            if (panels[slot].sheet == i && warm > 0.0f) {
                const float u = panels[slot].sheet_x, v = ART_HELD;

                HudPacket_Texels(g, u, v, u + (float)(panels[slot].x1 - panels[slot].x0), v + (float)(panels[slot].y1 - panels[slot].y0),
                                 art_box(panels[slot].x0, panels[slot].y0, panels[slot].x1, panels[slot].y1),
                                 flash_colour(warm, alpha));
            }
        }
    }
    HudPacket_Register(g, HUD_GS_CLAMP_1, 0);
}

static HudBox select_art_box(void) {
    return (HudBox){-SELECT_X * SELECT_TEXEL_X, -SELECT_Y * SELECT_TEXEL_Y, (SELECT_W - SELECT_X) * SELECT_TEXEL_X,
                    (SELECT_H - SELECT_Y) * SELECT_TEXEL_Y};
}

static void draw_select_art(HudPacket *g, float warm, float alpha) {
    use_art(g, &select_art);
    HudPacket_Texels(g, 0, 0, SELECT_W, SELECT_H, select_art_box(), art_colour(alpha));
    if (warm > 0.0f) {
        HudPacket_Texels(g, SELECT_W, 0, 2 * SELECT_W, SELECT_H, select_art_box(), flash_colour(warm, alpha));
    }
    HudPacket_Register(g, HUD_GS_CLAMP_1, 0);
}

/* how much further out than the plain box's the words and glyphs by the Select box are */
static float select_out(void) {
    return select_art_state > 0 ? SELECT_OUT : 0.0f;
}

/* ---- Pictures, counts, glyphs ---------------------------------------------------------------------------------- */

/* where a slot's picture goes: the arm's end, or the Select box's middle (its packet's own units) */
static HudBox icon_box(int slot) {
    if (slot < 4) {
        return arm_box(slot, REACH - ICON_IN - ICON, -ICON / 2, REACH - ICON_IN, ICON / 2);
    }
    return (HudBox){5, 5, BOX - 5, BOX - 5};
}

static void draw_picture_of(HudPacket *g, Picture *p, HudBox b, float warm, int item, float alpha) {
    int bright = 0x78 + (int)(0x30 * warm);

    if (!p->loaded) {
        return;
    }
    if (item != 0 && item_counts[item] == 0) {
        alpha *= 0.4f; /* (none left: it comes back when more are found) */
    }
    HudPacket_Image(g, PICTURE_TBP, &p->images[p->image]);
    HudPacket_Register(g, HUD_GS_TEXFLUSH, 0);
    /* TEX0: TBP0, TBW 2, PSMCT32, TW 7 (128), TH 6 (64), TCC, modulate */
    HudPacket_Register(g, HUD_GS_TEX0_1,
                       (u64)PICTURE_TBP | (u64)(PICTURE_W / 64) << 14 | (u64)7 << 26 | (u64)6 << 30 | (u64)1 << 34);
    HudPacket_Texels(g, PICTURE_W * MARGIN, PICTURE_H * MARGIN, PICTURE_W * (1 - MARGIN), PICTURE_H * (1 - MARGIN), b,
                     hud_rgba(bright, bright, bright, (int)(0x78 * alpha)));
}

static void draw_picture(HudPacket *g, int slot, float alpha) {
    int value = port_hands_state.hands[HAND_HOTKEY].slots[slot];

    draw_picture_of(g, &pictures[slot], icon_box(slot), glow(slot),
                    HOTKEY_TYPE(value) == HOTKEY_ITEM ? HOTKEY_NUMBER(value) : 0, alpha);
}

/* the Select box: as an arm's, square */
static void draw_select_box(HudPacket *g, float hud_scale, float warm, float alpha) {
    HudBox b = {0, 0, BOX, BOX};
    const float wide = edge_width(g, hud_scale);
    int a = (int)(0x80 * alpha);
    u64 edge;

    HudPacket_Rect(g, b, hud_rgba(0x08 + (int)(0x30 * warm), 0x08 + (int)(0x28 * warm), 0x0A + (int)(0x18 * warm),
                                  a * (0x48 + (int)(0x20 * warm)) / 0x80));
    edge = hud_rgba(0x60 + (int)(0x40 * warm), 0x60 + (int)(0x30 * warm), 0x5C, a * (0x58 + (int)(0x28 * warm)) / 0x80);
    HudPacket_Rect(g, (HudBox){0, 0, BOX, wide}, edge);
    HudPacket_Rect(g, (HudBox){0, BOX - wide, BOX, BOX}, edge);
    HudPacket_Rect(g, (HudBox){0, wide, wide, BOX - wide}, edge);
    HudPacket_Rect(g, (HudBox){BOX - wide, wide, BOX, BOX - wide}, edge);
}

/* where a moved shortcut's glyph goes: on its arm's end's clockwise corner, or above the Select box at its right */
static HudBox glyph_box(int slot) {
    float x, y;

    if (slot < 4) {
        arm_point(slot, REACH, ARM_W / 2, &x, &y);
        return (HudBox){x - GLYPH / 2, y - GLYPH / 2, x + GLYPH / 2, y + GLYPH / 2};
    }
    return (HudBox){BOX - GLYPH, -GLYPH - 2 - select_out(), BOX, -2 - select_out()};
}

static int any_glyph(void) {
    int slot;

    for (slot = 0; slot < SLOTS; slot++) {
        int x, y, fu, fv;

        if (moved_button(slot) != 0 && glyph_cell(moved_button(slot), &x, &y, &fu, &fv)) {
            return 1;
        }
    }
    return 0;
}

/* the sheet sent once for the packet's glyphs (after its pictures, in the same place) */
static void use_sheet(HudPacket *g) {
    HudPacket_Image(g, PICTURE_TBP, &sheet);
    HudPacket_Register(g, HUD_GS_TEXFLUSH, 0);
    HudPacket_Register(g, HUD_GS_TEX0_1,
                       (u64)PICTURE_TBP | (u64)(PICTURE_W / 64) << 14 | (u64)7 << 26 | (u64)6 << 30 | (u64)1 << 34);
}

static void draw_glyph(HudPacket *g, int slot, float alpha) {
    const unsigned short bit = moved_button(slot);
    int x, y, flip_u, flip_v;

    if (bit == 0 || !glyph_cell(bit, &x, &y, &flip_u, &flip_v)) {
        return;
    }
    HudPacket_Texels(g, (float)(flip_u ? x + CELL : x), (float)(flip_v ? y + CELL : y), (float)(flip_u ? x : x + CELL),
                     (float)(flip_v ? y : y + CELL), glyph_box(slot), hud_rgba(0x80, 0x80, 0x80, (int)(0x80 * alpha)));
}

/* (with the font) a count's digits, an arm's in its inner part, the Select box's at its bottom right */
static void draw_count_of(HudPacket *g, int slot, int item, float alpha) {
    char digits[COUNT_DIGITS + 2];
    float width, x, y;

    if (item == 0) {
        return;
    }
    snprintf(digits, sizeof(digits), "%d", item_counts[item]);
    width = hud_text_width(digits, COUNT_SIZE);
    if (slot < 4) {
        arm_point(slot, COUNT_AT, 0, &x, &y);
        x -= width / 2;
        y -= HUD_GLYPH_H * COUNT_SIZE / 2;
    } else {
        x = BOX - 2.0f - width;
        y = BOX - 1.0f - HUD_GLYPH_H * COUNT_SIZE;
    }
    HudPacket_Text(g, digits, x, y, COUNT_SIZE, hud_rgba(0x80, 0x80, 0x80, (int)(0x80 * alpha)));
}

static void draw_count(HudPacket *g, int slot, float alpha) {
    int value = port_hands_state.hands[HAND_HOTKEY].slots[slot];

    draw_count_of(g, slot, HOTKEY_TYPE(value) == HOTKEY_ITEM ? HOTKEY_NUMBER(value) : 0, alpha);
}

/* (with the font) the name of a button that has no glyph (Select) by a moved shortcut's box, and "SELECT" over the
   Select box while it is the game's shortcut's own button: the game's brown */
static void draw_names(HudPacket *g, int select_box, float alpha) {
    const u64 brown = hud_rgba(0x66, 0x4C, 0x2A, (int)(0x80 * alpha));
    int slot;

    if (select_box) {
        if (moved_button(4) == 0 && !port_buttons_has_select()) {
            HudPacket_Text(g, "SELECT", BOX - hud_text_width("SELECT", LABEL_SIZE), -HUD_GLYPH_H * LABEL_SIZE - 1.0f - select_out(),
                           LABEL_SIZE, brown);
        }
        return;
    }
    for (slot = 0; slot < 4; slot++) {
        if (moved_button(slot) == 0x0001 && !port_buttons_has_select()) {
            HudBox b = glyph_box(slot);
            float width = hud_text_width("SELECT", LABEL_SIZE);

            HudPacket_Text(g, "SELECT", (b.x0 + b.x1 - width) / 2, (b.y0 + b.y1 - HUD_GLYPH_H * LABEL_SIZE) / 2,
                           LABEL_SIZE, brown);
        }
    }
}

#define PICTURE_QUADWORDS (HUD_QUADWORDS_IMAGE + 2 + HUD_QUADWORDS_TEXELS)
#define ART_QUADWORDS (2 * (HUD_QUADWORDS_IMAGE + 5) + 6 * HUD_QUADWORDS_TEXELS + 1)
#define ARM_QUADWORDS (HUD_QUADWORDS_RECT + HUD_QUADWORDS_TRIANGLE + 10 * HUD_QUADWORDS_TRIANGLE)
#define SHEET_QUADWORDS (HUD_QUADWORDS_IMAGE + 2 + 5 * HUD_QUADWORDS_TEXELS)
#define CLUSTER_QUADWORDS (2 * HUD_QUADWORDS_USE + ART_QUADWORDS + 4 * (ARM_QUADWORDS + PICTURE_QUADWORDS + HUD_QUADWORDS_TEXT(COUNT_DIGITS)) + \
                           SHEET_QUADWORDS + 4 * HUD_QUADWORDS_TEXT(6))
#define AMMO_QUADWORDS (2 * HUD_QUADWORDS_USE + ART_QUADWORDS + HUD_QUADWORDS_RECT + HUD_QUADWORDS_FRAME + PICTURE_QUADWORDS + \
                        HUD_QUADWORDS_TEXT(COUNT_DIGITS))
#define SELECT_QUADWORDS (2 * HUD_QUADWORDS_USE + ART_QUADWORDS + HUD_QUADWORDS_RECT + HUD_QUADWORDS_FRAME + PICTURE_QUADWORDS + SHEET_QUADWORDS + \
                          HUD_QUADWORDS_TEXT(COUNT_DIGITS) + HUD_QUADWORDS_TEXT(6))

void ShortcutsHud_Draw(void) {
    HudPacket g;
    HudPlace place;
    float alpha;
    /* (a larger HUD, larger boxes: 1x, 1.2 at 1.5x, 1.4 at 2x) */
    const float scale = 1.0f + 0.4f * (float)(port_hud_size() - 100) / 100.0f;
    int slot, glyphs, select_label;

    if (game_options[9] == 0 || map_draw_state.hud_shown == 0 || !port_twin_stick_setting()) {
        return; /* (with the modern controls off there are no shortcuts but the game's own, which shows nothing) */
    }
    update_pictures();
    if (!HudPacket_Fits(CLUSTER_QUADWORDS + SELECT_QUADWORDS + AMMO_QUADWORDS)) {
        return;
    }
    if (sheet_state == 0 && (any_glyph() || port_buttons_has_select())) {
        read_sheet();
    }
    if (art_state == 0) {
        read_art();
    }
    glyphs = sheet_state > 0 && any_glyph();
    /* (Select's own glyph under the box: the box raised by it, the glyph's bottom where the box's was) */
    select_label = sheet_state > 0 && moved_button(4) == 0 && port_buttons_has_select();
    alpha = port_hud_fade() != PORT_HUD_FADE_OFF ? port_hud_fade_alpha() : 1.0f;
    HudPacket_QueueFont();
    Widescreen_Mark(PORT_WIDESCREEN_HUD_LEFT);
    place = (HudPlace){SIDE_MARGIN, HUD_HEIGHT - END_MARGIN - 2 * REACH * scale * PAD_SCALE, scale * PAD_SCALE};
    if (art_state > 0) { /* (the picture's own edge as far in as the HUD's frame) */
        const HudBox b = art_box(ART_X0, 0, ART_W, ART_Y1);

        place.x = HUD_MARGIN - b.x0 * place.scale;
        place.y = HUD_HEIGHT - HUD_MARGIN - b.y1 * place.scale;
    }
    HudPacket_Begin(&g, CLUSTER_QUADWORDS, place);
    if (art_state > 0) {
        draw_art(&g, alpha);
    }
    for (slot = 0; slot < 4 && art_state < 0; slot++) {
        draw_arm(&g, slot, scale, alpha);
    }
    for (slot = 0; slot < 4; slot++) {
        draw_picture(&g, slot, alpha);
    }
    if (glyphs) {
        use_sheet(&g);
        for (slot = 0; slot < 4; slot++) {
            draw_glyph(&g, slot, alpha);
        }
    }
    HudPacket_UseFont(&g);
    for (slot = 0; slot < 4; slot++) {
        draw_count(&g, slot, alpha);
    }
    draw_names(&g, 0, alpha);
    HudPacket_End(&g);
    Widescreen_Mark(PORT_WIDESCREEN_HUD_RIGHT);
    HudPacket_QueueFont();
    place.scale = scale;
    place.x = HUD_WIDTH - SIDE_MARGIN - BOX * scale;
    place.y = HUD_HEIGHT - END_MARGIN - (BOX + (select_label ? LABEL_GAP + LABEL_TALL : 0.0f)) * scale;
    if (select_art_state > 0) {
        place.x = HUD_WIDTH - HUD_MARGIN - (SELECT_X1 - SELECT_X) * SELECT_TEXEL_X * scale;
        place.y = HUD_HEIGHT - HUD_MARGIN -
                  (select_label ? BOX + LABEL_GAP + SELECT_OUT + LABEL_TALL : (SELECT_Y1 - SELECT_Y) * SELECT_TEXEL_Y) * scale;
    }
    HudPacket_Begin(&g, SELECT_QUADWORDS, place);
    if (select_art_state > 0) {
        draw_select_art(&g, glow(4), alpha);
    } else {
        draw_select_box(&g, scale, glow(4), alpha);
    }
    draw_picture(&g, 4, alpha);
    if (glyphs && moved_button(4) != 0) {
        use_sheet(&g);
        draw_glyph(&g, 4, alpha);
    } else if (select_label) {
        /* (Select's own glyph under the box, in place of the word over it) */
        use_sheet(&g);
        HudPacket_Texels(&g, (float)(2 * CELL), (float)(CELL + LABEL_TOP), (float)(3 * CELL), (float)(CELL + LABEL_BOTTOM),
                         (HudBox){BOX - LABEL_W, BOX + LABEL_GAP + select_out(), BOX, BOX + LABEL_GAP + select_out() + LABEL_TALL},
                         hud_rgba(0x80, 0x80, 0x80, (int)(0x80 * alpha)));
    }
    HudPacket_UseFont(&g);
    draw_count(&g, 4, alpha);
    draw_names(&g, 1, alpha);
    HudPacket_End(&g);
    if (ammo_item() != 0) {
        /* The ammo box: while the weapon in hand shoots, its ammo and how much is left, in a box as the Select box's to
           its left, at the same height */
        HudPlace at = place;

        at.x -= (BOX + 2.0f * select_out() + AMMO_GAP) * scale;
        HudPacket_Begin(&g, AMMO_QUADWORDS, at);
        if (select_art_state > 0) {
            draw_select_art(&g, 0.0f, alpha);
        } else {
            draw_select_box(&g, scale, 0.0f, alpha);
        }
        draw_picture_of(&g, &ammo_picture, icon_box(4), 0.0f, ammo_item(), alpha);
        HudPacket_UseFont(&g);
        draw_count_of(&g, 4, ammo_item(), alpha);
        HudPacket_End(&g);
    }
    Widescreen_Mark(PORT_WIDESCREEN_3D);
}
