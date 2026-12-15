/* shortcuts_hud.c: PC-only. A console's five shortcuts in play (game/shortcuts_hud.h): at the bottom left four small
   boxes round a d-pad, each direction's arm reaching half into its box, holding Shortcuts 1 to 4 (Up, Right, Down,
   Left as the Key Config has them by default); at the bottom right one box with the Select button's pill at its side,
   the game's own shortcut. Each shows its item's or spell's picture from the menus (as the hands mod's cards,
   game/hands_cross.c) and an item's count. The boxes are dark and see-through, so the scene shows behind them; a box
   glows for a moment when its shortcut is pressed. Drawn after the game's HUD as the hands mod's cross is (its packet,
   game/hud_packet.h), marked for --widescreen against the side it keeps to. */
#include <stdio.h>
#include <string.h>

#include "common.h"
#include "item/item.h"
#include "map/map.h"
#include "port/console.h"
#include "port/hands.h"
#include "port/hud_fade.h"
#include "port/host.h"
#include "port/platform.h"
#include "hands_cross.h"
#include "hud_packet.h"
#include "shortcuts_hud.h"

extern u8 item_counts[ITEM_COUNT];
extern char game_options[0x10];
extern MapDrawState map_draw_state;
void Widescreen_Mark(int what);

#define SLOTS HAND_SLOTS_MAX
#define BOX 40.0f          /* a box's side, in the HUD's 640 x 448 */
#define SIDE_MARGIN 18.0f  /* as the hands mod's cross keeps from the edges */
#define END_MARGIN 16.0f
#define ARM_W 14.0f        /* the d-pad's arms' width */
#define ARM_INTO 10.0f     /* how far each reaches into its box */
#define PULSE_VBLANKS 12
#define PICTURE_W 128      /* as game/hands_cross.c keeps them */
#define PICTURE_H 64
#define PICTURE_TBP 0x3640 /* where gage.tx2 is: the game sends it again each frame before the HUD */
#define MARGIN 0.08f
#define COUNT_SIZE 0.6f
#define COUNT_DIGITS 3

typedef struct {
    int key;
    int loaded;
    u32 pixels[PICTURE_W * PICTURE_H];
} Picture;

static Picture pictures[SLOTS];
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

static void update_pictures(void) {
    int slot;

    for (slot = 0; slot < SLOTS; slot++) {
        Picture *p = &pictures[slot];
        int key = Hands_HotkeyModelKey(port_hands_state.hands[HAND_HOTKEY].slots[slot]);

        if (key != p->key) {
            p->key = key;
            p->loaded = key != 0 && Hands_ReadPicture(key, p->pixels);
        }
    }
}

/* the box of a slot, in its packet's own units (from the cluster's or the Select box's top left) */
static HudBox box_of(int slot) {
    /* the d-pad's middle is at 1.5 boxes from the cluster's top left; Up, Right, Down, Left round it */
    static const float centres[4][2] = {{1.5f, 0.5f}, {2.5f, 1.5f}, {1.5f, 2.5f}, {0.5f, 1.5f}};
    float x = slot < 4 ? centres[slot][0] * BOX : 0.5f * BOX + 12.0f;
    float y = slot < 4 ? centres[slot][1] * BOX : 0.5f * BOX;

    return (HudBox){x - BOX / 2 + 1, y - BOX / 2 + 1, x + BOX / 2 - 1, y + BOX / 2 - 1};
}

static void draw_box(HudPacket *g, int slot, float alpha) {
    HudBox b = box_of(slot);
    float warm = glow(slot);
    int a = (int)(0x80 * alpha);

    HudPacket_Rect(g, b, hud_rgba(0x08, 0x08, 0x0A, a * 0x48 / 0x80));
    HudPacket_Frame(g, b, hud_rgba(0x60 + (int)(0x40 * warm), 0x60 + (int)(0x30 * warm), 0x5C, a * (0x58 + (int)(0x28 * warm)) / 0x80));
}

/* the picture, nudged away from the d-pad so that its arm covers little of it */
static void draw_picture(HudPacket *g, int slot, float alpha) {
    static const float away[5][2] = {{0, -3}, {3, 0}, {0, 3}, {-3, 0}, {3, 0}};
    Picture *p = &pictures[slot];
    HudBox b = box_of(slot);
    float side = BOX - 10.0f;
    float x0 = (b.x0 + b.x1 - side) * 0.5f + away[slot][0], y0 = (b.y0 + b.y1 - side) * 0.5f + away[slot][1];
    int bright = 0x78 + (int)(0x30 * glow(slot));

    int value = port_hands_state.hands[HAND_HOTKEY].slots[slot];

    if (!p->loaded) {
        return;
    }
    if (HOTKEY_TYPE(value) == HOTKEY_ITEM && item_counts[HOTKEY_NUMBER(value)] == 0) {
        alpha *= 0.4f; /* (none left: it comes back when more are found) */
    }
    HudPacket_Image(g, PICTURE_TBP, PICTURE_W, PICTURE_H, p->pixels);
    HudPacket_Register(g, HUD_GS_TEXFLUSH, 0);
    /* TEX0: TBP0, TBW 2, PSMCT32, TW 7 (128), TH 6 (64), TCC, modulate */
    HudPacket_Register(g, HUD_GS_TEX0_1,
                       (u64)PICTURE_TBP | (u64)(PICTURE_W / 64) << 14 | (u64)7 << 26 | (u64)6 << 30 | (u64)1 << 34);
    HudPacket_Texels(g, PICTURE_W * MARGIN, PICTURE_H * MARGIN, PICTURE_W * (1 - MARGIN), PICTURE_H * (1 - MARGIN),
                     (HudBox){x0, y0, x0 + side, y0 + side}, hud_rgba(bright, bright, bright, (int)(0x78 * alpha)));
}

/* The d-pad: four arms and the middle, a dark grey with a lighter edge, the pressed arm brighter */
static void draw_pad(HudPacket *g, float alpha) {
    const float c = 1.5f * BOX, hub = ARM_W / 2, reach = BOX / 2 + ARM_INTO;
    const HudBox arms[4] = {
        {c - hub, c - reach, c + hub, c - hub + 1}, {c + hub - 1, c - hub, c + reach, c + hub},
        {c - hub, c + hub - 1, c + hub, c + reach}, {c - reach, c - hub, c - hub + 1, c + hub},
    };
    int a = (int)(0x80 * alpha);
    int i;

    for (i = 0; i < 4; i++) {
        int lit = (int)(0x38 * glow(i));

        HudPacket_Rect(g, arms[i], hud_rgba(0x2C + lit, 0x2C + lit, 0x30 + lit, a * 0x70 / 0x80));
        HudPacket_Frame(g, arms[i], hud_rgba(0x70, 0x70, 0x74, a * 0x58 / 0x80));
    }
    HudPacket_Rect(g, (HudBox){c - hub + 1, c - hub + 1, c + hub - 1, c + hub - 1}, hud_rgba(0x2C, 0x2C, 0x30, a * 0x70 / 0x80));
}

/* The Select button's pill at the box's left side, half outside it */
static void draw_select(HudPacket *g, float alpha) {
    HudBox b = box_of(4);
    float y = (b.y0 + b.y1) * 0.5f;
    HudBox pill = {b.x0 - 11, y - 4, b.x0 + 11, y + 4};
    int a = (int)(0x80 * alpha);
    int lit = (int)(0x38 * glow(4));

    HudPacket_Rect(g, pill, hud_rgba(0x2C + lit, 0x2C + lit, 0x30 + lit, a * 0x70 / 0x80));
    HudPacket_Frame(g, pill, hud_rgba(0x70, 0x70, 0x74, a * 0x58 / 0x80));
}

static void draw_count(HudPacket *g, int slot, float alpha) {
    int value = port_hands_state.hands[HAND_HOTKEY].slots[slot];
    HudBox b = box_of(slot);
    char digits[COUNT_DIGITS + 2];

    if (HOTKEY_TYPE(value) != HOTKEY_ITEM || HOTKEY_NUMBER(value) == 0) {
        return;
    }
    snprintf(digits, sizeof(digits), "%d", item_counts[HOTKEY_NUMBER(value)]);
    HudPacket_Text(g, digits, b.x1 - 2.0f - hud_text_width(digits, COUNT_SIZE), b.y1 - 1.0f - HUD_GLYPH_H * COUNT_SIZE,
                   COUNT_SIZE, hud_rgba(0x80, 0x80, 0x80, (int)(0x80 * alpha)));
}

#define BOX_QUADWORDS (HUD_QUADWORDS_RECT + HUD_QUADWORDS_FRAME + HUD_QUADWORDS_IMAGE(PICTURE_W, PICTURE_H) + 2 + \
                       HUD_QUADWORDS_TEXELS + HUD_QUADWORDS_TEXT(COUNT_DIGITS))
#define PAD_QUADWORDS (5 * (HUD_QUADWORDS_RECT + HUD_QUADWORDS_FRAME))
#define CLUSTER_QUADWORDS (2 * HUD_QUADWORDS_USE + 4 * BOX_QUADWORDS + PAD_QUADWORDS)
#define SELECT_QUADWORDS (2 * HUD_QUADWORDS_USE + BOX_QUADWORDS + PAD_QUADWORDS)

void ShortcutsHud_Draw(void) {
    HudPacket g;
    float alpha;
    /* (a larger HUD, larger boxes: 1x, 1.2 at 1.5x, 1.4 at 2x) */
    const float scale = 1.0f + 0.4f * (float)(port_hud_size() - 100) / 100.0f;
    int slot;

    if (game_options[9] == 0 || map_draw_state.hud_shown == 0) {
        return;
    }
    update_pictures();
    if (!HudPacket_Fits(CLUSTER_QUADWORDS + SELECT_QUADWORDS)) {
        return;
    }
    alpha = port_hud_fade() != PORT_HUD_FADE_OFF ? port_hud_fade_alpha() : 1.0f;
    HudPacket_QueueFont();
    Widescreen_Mark(PORT_WIDESCREEN_HUD_LEFT);
    HudPacket_Begin(&g, CLUSTER_QUADWORDS, (HudPlace){SIDE_MARGIN, HUD_HEIGHT - END_MARGIN - 3 * BOX * scale, scale});
    for (slot = 0; slot < 4; slot++) {
        draw_box(&g, slot, alpha);
    }
    for (slot = 0; slot < 4; slot++) {
        draw_picture(&g, slot, alpha);
    }
    draw_pad(&g, alpha);
    HudPacket_UseFont(&g);
    for (slot = 0; slot < 4; slot++) {
        draw_count(&g, slot, alpha);
    }
    HudPacket_End(&g);
    Widescreen_Mark(PORT_WIDESCREEN_HUD_RIGHT);
    HudPacket_QueueFont();
    HudPacket_Begin(&g, SELECT_QUADWORDS,
                    (HudPlace){HUD_WIDTH - SIDE_MARGIN - (BOX + 12.0f) * scale, HUD_HEIGHT - END_MARGIN - BOX * scale, scale});
    draw_box(&g, 4, alpha);
    draw_picture(&g, 4, alpha);
    draw_select(&g, alpha);
    HudPacket_UseFont(&g);
    draw_count(&g, 4, alpha);
    HudPacket_End(&g);
    Widescreen_Mark(PORT_WIDESCREEN_3D);
}
