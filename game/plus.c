/* plus.c: PC-only. King's Field - The Ancient City+ (port/include/port/plus.h, docs/port/PLUS.md), after the kf4-plus
   patch for the PS2 (its ps2_patch_modes.py), whose rules and numbers these are. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "core/game.h"
#include "effect/effect.h"
#include "entity/entity.h"
#include "item/item.h"
#include "map/map.h"
#include "player/player.h"
#include "port/host.h"
#include "port/plus.h"
#include "port/save_files.h"
#include "port/twin_stick.h"

#define SAVE_IMAGE_BYTES 0x15400 /* a save image's first word, once it holds a game */
#define KINGS_MAP 5
#define MYUS_RING 354            /* (port/platform/plus_ring.c) */
#define ENEMIES 269              /* param/chr.prm's rows */
#define ENEMY_ROW 0x450
#define ENEMY_TURN 1.25f

extern GameStatus game_status;
extern PlayerState player_state;
extern u8 game_options[0x10];
extern u8 item_counts[ITEM_COUNT];
extern u8 save_image[0x20000];
extern int save_loaded;
extern char current_play_time[8];
extern u16 spell_experience[6][5];
extern u8 spell_levels[6][5];
extern char *entity_params;
extern PlayerArmPoints held_item_arm_points;
extern MapLightBlockHalf held_item_light_blocks[2];
extern f32 weapon_tip_position[4];
extern f32 weapon_tip_angles[4];
extern f32 world_screen_matrix[16];
extern f32 world_view_matrix[16];
void GsDraw_QueueVu1Matrix(void *matrix);

void GameLoop_ResetSystems(int);
void Player_RecomputeStats(void);
void Player_ResetGauges(void);
void Game_WriteSaveImage(void);
void Movie_PlayEnding(void);
void PlayTime_Update(void);
void SaveScreen_Run(void);
int Saves_SystemScreen(int save);
float Angle_Wrap(float);
void GsDraw_QueueFlush(void);
void Packet_BeginGsRegisters(void);
void Packet_AddGsRegister(int, s64);
void Packet_EndGsRegisters(void);

static int chosen_plus;
static int chosen_sorrow;
static int saving_clear;
static s32 best_clear[PLUS_CLEAR_WORDS]; /* of the saves' cleared games, the one with the most experience */
static int clears_looked_for;
static int enemies_quick;

int Plus_Sorrow(void) {
    return game_options[PLUS_OPTION_SORROW] != 0;
}

/* ---- The cleared games ---- */
static void keep_clear(const void *record) {
    s32 words[PLUS_CLEAR_WORDS];

    memcpy(words, (const u8 *)record + PLUS_RECORD_CLEAR, sizeof(words));
    if ((u32)words[0] == PLUS_CLEAR_MARK && ((u32)best_clear[0] != PLUS_CLEAR_MARK || words[1] > best_clear[1])) {
        memcpy(best_clear, words, sizeof(words));
    }
}

int Plus_HasClear(void) {
    static uint8_t record[PORT_SAVE_RECORD_SIZE];
    int i;

    if (!clears_looked_for) {
        memset(best_clear, 0, sizeof(best_clear));
        for (i = 0; i < PORT_SAVE_SLOTS && port_saves_available(); i++) {
            if (port_save_record(i, record) == PORT_SAVE_OK) {
                keep_clear(record);
            }
        }
        clears_looked_for = 1;
    }
    return (u32)best_clear[0] == PLUS_CLEAR_MARK;
}

void Plus_ForgetClear(void) {
    clears_looked_for = 0;
}

void Plus_FillRecord(void *record) {
    s32 words[PLUS_CLEAR_WORDS] = {0};

    if (game_options[PLUS_OPTION_CLEARED] != 0) {
        words[0] = (s32)PLUS_CLEAR_MARK;
        words[1] = player_state.experience;
        words[2] = player_state.level;
        words[3] = player_state.hp_base;
        words[4] = player_state.mp_base;
        words[5] = player_state.power_base;
        words[6] = player_state.magic_base;
    }
    memcpy((u8 *)record + PLUS_RECORD_CLEAR, words, sizeof(words));
}

/* ---- A game starts ---- */
void Plus_Choose(int plus) {
    chosen_plus = plus;
    chosen_sorrow = 0;
}

int Plus_Chosen(void) {
    return chosen_plus;
}

void Plus_ChooseSorrow(int sorrow) {
    chosen_sorrow = sorrow;
}

void Plus_ResetSystems(int arg) {
    const int plus = chosen_plus && (u32)best_clear[0] == PLUS_CLEAR_MARK;

    if (save_loaded != 0) { /* (a save brings its own) */
        GameLoop_ResetSystems(arg);
    } else {
        game_options[PLUS_OPTION_SORROW] = chosen_sorrow;
        game_options[PLUS_OPTION_CLEARED] = 0;
        game_options[PLUS_OPTION_NEW_GAME_PLUS] = plus;
        *(s32 *)save_image = 0; /* no save of this game yet (Plus_Ending) */
        GameLoop_ResetSystems(arg);
        if (plus) {
            player_state.experience = best_clear[1];
            player_state.level = best_clear[2];
            player_state.hp_base = best_clear[3];
            player_state.mp_base = best_clear[4];
            player_state.power_base = best_clear[5];
            player_state.magic_base = best_clear[6];
            Player_RecomputeStats();
            player_state.hp_now = player_state.hp_max;
            player_state.mp_now = player_state.mp_max;
            Player_ResetGauges();
            item_counts[KINGS_MAP] = 1; /* (its chest holds Myu's Ring) */
        }
    }
    chosen_plus = chosen_sorrow = 0;
    if (getenv("KF4_SORROW") != NULL) { /* (a test's: whatever the game is) */
        game_options[PLUS_OPTION_SORROW] = atoi(getenv("KF4_SORROW")) != 0;
    }
    if (game_options[PLUS_OPTION_SORROW] != 0 || game_options[PLUS_OPTION_CLEARED] != 0 || game_options[PLUS_OPTION_NEW_GAME_PLUS] != 0) {
        fprintf(stderr, "[plus] the game:%s%s%s, level %d, %d experience, HP %d, MP %d\n",
                game_options[PLUS_OPTION_NEW_GAME_PLUS] ? " New Game Plus" : "", game_options[PLUS_OPTION_SORROW] ? " Sorrow Mode" : "",
                game_options[PLUS_OPTION_CLEARED] ? " cleared" : "", (int)player_state.level, (int)player_state.experience,
                (int)player_state.hp_base, (int)player_state.mp_base);
    }
}

int Plus_ChestItem(int item, short *held) {
    if (item != KINGS_MAP || game_options[PLUS_OPTION_NEW_GAME_PLUS] == 0) {
        return item;
    }
    if (held != NULL) {
        *held = MYUS_RING;
    }
    return MYUS_RING;
}

/* ---- The ending ---- */
int Plus_SavingClear(void) {
    return saving_clear;
}

/* The last save of this game marked as cleared, with the player's growth as it ended: it goes on from its save point, as
   the ending is nowhere to go on from */
static void mark_image(void) {
    static const struct {
        const void *from;
        int to, bytes;
    } parts[] = {
        {current_play_time, 0x8, 8},
        {game_options, 0x10, 16},
        {spell_experience, 0x117E2, 0x3C},
        {spell_levels, 0x1181E, 0x1E},
        {&player_state.hp_base, 0x13FD0, 16}, /* to magic_base */
        {&player_state.experience, 0x14000, 8},
        {&player_state.hp_max, 0x14008, 8},   /* as hp_now and mp_now */
    };
    const s32 size = *(s32 *)(save_image + 4);
    int i, k;

    for (i = 0; i < (int)(sizeof(parts) / sizeof(parts[0])); i++) {
        memcpy(save_image + parts[i].to, parts[i].from, parts[i].bytes);
    }
    for (i = 0; i < size / 128; i++) { /* the sums after it, a byte for every 128 (Game_WriteSaveImage) */
        int sum = 0;

        for (k = 0; k < 128; k++) {
            sum += save_image[i * 128 + k];
        }
        save_image[size + i] = sum;
    }
}

void Plus_Ending(void) {
    PlayTime_Update();
    Movie_PlayEnding();
    game_options[PLUS_OPTION_CLEARED] = 1;
    if (*(s32 *)save_image == SAVE_IMAGE_BYTES) {
        mark_image();
    } else {
        Game_WriteSaveImage();
    }
    saving_clear = 1;
#ifdef __vita__
    if (!Saves_SystemScreen(1))
#endif
    {
        SaveScreen_Run();
    }
    saving_clear = 0;
    Plus_ForgetClear();
}

/* ---- Sorrow Mode ---- */
void Plus_Frame(void) {
    const int quick = Plus_Sorrow();
    const f32 by = quick ? ENEMY_TURN : 1.0f / ENEMY_TURN;
    int i;

    if (quick == enemies_quick) {
        return;
    }
    enemies_quick = quick;
    for (i = 0; i < ENEMIES; i++) {
        EntityParams *params = (EntityParams *)(entity_params + i * ENEMY_ROW);

        params->turn_step_per_frame *= by;
        params->turn_limit *= by;
    }
}

void Plus_FlipPicture(void) {
    if (!Plus_Sorrow()) {
        return;
    }
    GsDraw_QueueFlush();
    Packet_BeginGsRegisters();
    Packet_AddGsRegister(PORT_GS_REG_FRAME_INTERP, (s64)((u64)PORT_FRAME_INTERP_MIRROR << 32 | 1));
    Packet_EndGsRegisters();
}

/* A place's x and z to the other side of the line the player faces along, or (from no place) a direction's */
static void across(f32 *x, f32 *z, int direction) {
    const f32 twice = 2.0f * player_state.rotation.y, s = sinf(twice), c = cosf(twice);
    const f32 from_x = direction ? 0.0f : player_state.position.x, from_z = direction ? 0.0f : player_state.position.z;
    const f32 dx = *x - from_x, dz = *z - from_z;

    *x = dz * s - dx * c + from_x;
    *z = dx * s + dz * c + from_z;
}

/* The arm is drawn over the mirrored world as it is: what a swing strikes is where the weapon is seen, and the weapon is
   lit from the side the world shows the light on */
void Plus_MirrorArm(void) {
    f32 *lights = (f32 *)held_item_light_blocks;
    int i;

    if (!Plus_Sorrow()) {
        return;
    }
    if (player_state.item_action_step != 0) { /* (no weapon out: the points are 0) */
        for (i = 0; i < 2; i++) {
            f32 *point = (f32 *)&held_item_arm_points.points[i];

            across(&point[0], &point[2], 0);
        }
    }
    for (i = 0; i < 3; i++) { /* three lights' directions, the columns of a matrix */
        across(&lights[i], &lights[8 + i], 1);
    }
}

/* arrows and the weapon's magic leave from where it is seen */
void Plus_MirrorAim(void) {
    if (Plus_Sorrow()) {
        across(&weapon_tip_position[0], &weapon_tip_position[2], 0);
        weapon_tip_angles[1] = Angle_Wrap(2.0f * player_state.rotation.y - weapon_tip_angles[1]);
    }
}

/* The effects drawn over the world after it is flipped (DrawList layer 3: the arrow on the bow's string, what a
   weapon's magic shows on it) are where the mirrored tip put them, for the flipped world; they are drawn after the
   flip, as the arm is, so by a camera with the same mirror in it they land on the weapon. The matrices are mirrored
   about the line the player faces along, as across() does: a point there, by world_screen * R, goes where its
   mirror image would; the water's reflection draws so too (no culling: the winding does not matter). */
void Plus_MirrorOver(int on) {
    static f32 kept_screen[16], kept_view[16];
    static int mirrored;
    f32 r[16], out[16];
    int pass, col, row, k;

    if (!on) {
        if (mirrored) {
            memcpy(world_screen_matrix, kept_screen, sizeof(kept_screen));
            memcpy(world_view_matrix, kept_view, sizeof(kept_view));
            GsDraw_QueueVu1Matrix(world_screen_matrix);
            mirrored = 0;
        }
        return;
    }
    if (!Plus_Sorrow()) {
        return;
    }
    {
        const f32 twice = 2.0f * player_state.rotation.y, s = sinf(twice), c = cosf(twice);
        const f32 px = player_state.position.x, pz = player_state.position.z;

        memset(r, 0, sizeof(r)); /* columns: x, y, z, the translation (sceVu0's order) */
        r[0] = -c;
        r[2] = s;
        r[5] = 1.0f;
        r[8] = s;
        r[10] = c;
        r[12] = c * px - s * pz + px;
        r[14] = -s * px - c * pz + pz;
        r[15] = 1.0f;
    }
    memcpy(kept_screen, world_screen_matrix, sizeof(kept_screen));
    memcpy(kept_view, world_view_matrix, sizeof(kept_view));
    for (pass = 0; pass < 2; pass++) {
        f32 *m = pass ? world_view_matrix : world_screen_matrix;

        for (col = 0; col < 4; col++) {
            for (row = 0; row < 4; row++) {
                f32 sum = 0.0f;

                for (k = 0; k < 4; k++) {
                    sum += m[k * 4 + row] * r[col * 4 + k];
                }
                out[col * 4 + row] = sum;
            }
        }
        memcpy(m, out, sizeof(out));
    }
    GsDraw_QueueVu1Matrix(world_screen_matrix);
    mirrored = 1;
}

int Plus_Pan(int pan) {
    return Plus_Sorrow() && pan >= 0 && pan < 127 ? 126 - pan : pan;
}

int Plus_EnemyDamage(int damage) {
    return Plus_Sorrow() ? (damage * 5 + 2) >> 2 : damage;
}

int Plus_SwapButtons(int buttons, int left, int right) {
    if (!Plus_Sorrow()) {
        return buttons;
    }
    return (buttons & ~(left | right)) | (buttons & left ? right : 0) | (buttons & right ? left : 0);
}

int Plus_StickAcross(int x) {
    return Plus_Sorrow() ? stick_byte_inverted((unsigned char)x) : x;
}

/* The signs with arrows (msg/mNNNN.tm2, 512 x 256 in 4 bits): the line's rows; its first column, where the arrow and the
   words meet (the space between them goes with the arrow), the column after its last; the arrow's side; and the North
   American picture's hash: another disc's, or a mod's, is left as it is */
static const struct {
    s16 id, top, bottom, left, middle, right, arrow_left;
    u64 hash;
} sign_arrows[] = {
    {10, 124, 161, 83, 382, 441, 0, 0xD676F0F845FD8C91ull},
    {11, 115, 154, 157, 278, 357, 0, 0x27E4CD0E769829B9ull},
    {14, 67, 117, 91, 170, 407, 1, 0x02214ADC796A8B29ull},
    {14, 139, 189, 65, 358, 433, 0, 0x02214ADC796A8B29ull},
    {33, 118, 154, 92, 315, 406, 0, 0x36C1E6234AA923F0ull},
    {34, 116, 152, 84, 175, 396, 1, 0x393E8E941BE0051Aull},
    {36, 130, 167, 74, 155, 428, 1, 0x761A1073EC02A7A3ull},
    {77, 123, 156, 70, 144, 429, 1, 0xF31B1769048EDFB2ull},
    {78, 119, 152, 72, 357, 435, 0, 0xE44254F67AA4154Bull},
    {80, 117, 150, 121, 320, 401, 0, 0x6FB99F61BABD54C7ull},
    {90, 129, 156, 34, 105, 482, 1, 0x50932CAB9624AED8ull},
    {91, 127, 155, 99, 172, 388, 1, 0xB99FD7C49E16EEF9ull},
    {94, 123, 156, 102, 173, 372, 1, 0xD57A8E6A46B47068ull},
    {95, 122, 156, 117, 316, 390, 0, 0x7BB31F3B79C0D269ull},
    {97, 123, 156, 120, 191, 387, 1, 0x6B7DFBDB933F2039ull},
    {98, 123, 157, 131, 327, 399, 0, 0x201A63D9444B88BFull},
    {100, 123, 156, 127, 197, 368, 1, 0x43200010F4160AAEull},
    {101, 121, 155, 133, 304, 377, 0, 0x1BEDD6D5FB3B8699ull},
    {103, 124, 157, 124, 191, 374, 1, 0xE3AAF35F1DF08FCBull},
    {104, 123, 156, 112, 295, 368, 0, 0x751B536823E578F2ull},
};

void Plus_TurnSign(int id, void *file) {
    u8 *texels = (u8 *)file + 32;
    u64 hash = 0;
    int i, y, x, k;

    if (!Plus_Sorrow()) {
        return;
    }
    for (i = 0; i < (int)(sizeof(sign_arrows) / sizeof(sign_arrows[0])); i++) {
        const int left = sign_arrows[i].left, middle = sign_arrows[i].middle, right = sign_arrows[i].right;
        const int first = sign_arrows[i].arrow_left ? left : middle, end = sign_arrows[i].arrow_left ? middle : right;
        const int move = (sign_arrows[i].arrow_left ? left : right) - middle;

        if (sign_arrows[i].id != id) {
            continue;
        }
        if (hash == 0) { /* (before its first line is changed: a sign may have two) */
            hash = 0xCBF29CE484222325ull;
            for (k = 0; k < 0x10000; k++) {
                hash = (hash ^ texels[k]) * 0x100000001B3ull;
            }
        }
        if (hash != sign_arrows[i].hash) {
            return;
        }
        for (y = sign_arrows[i].top; y < sign_arrows[i].bottom; y++) {
            u8 *row = texels + y * 256, was[256];

            memcpy(was, row, sizeof(was));
            for (x = left; x < right; x++) {
                const int texel = was[x / 2] >> (x & 1) * 4 & 15;
                const int to = x >= first && x < end ? left + right - 1 - x : x + move;

                row[to / 2] = to & 1 ? (row[to / 2] & 0x0F) | texel << 4 : (row[to / 2] & 0xF0) | texel;
            }
        }
    }
}
