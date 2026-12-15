/* smith_jobs.c: PC-only. Smith Job Timers (port_smith_jobs, the Gameplay page): the smith's Receive list shows every
   item he holds, the ones not finished in grey with the time left (src/game/ui/trade.c, ui.patch).

   Kept out of the game's files so the game's interface for mods (cmake/mod_hookable.cmake: every function defined
   in the game's code) stays the same. Game thread only. */
#include "common.h"
#include "core/game.h"
#include "gfx/gs.h"
#include "player/player.h"
#include "ui/menu.h"
#include "ui/menu_draw.h"
#include "port/host.h"
#include "port/platform.h"
#include <stdio.h>
#include <time.h>

extern LevelRecord weapon_level_records[70];
extern LevelRecord worn_item_level_records[160];
extern LevelDef item_name_defs[380];
extern ColorBytes menu_draw_color;
extern ClockTime current_play_time;
int PlayTime_SecondsBetween(ClockTime start, ClockTime end);

int PlayTime_ToSeconds(ClockTime play_time);
void PlayTime_Update(void);

s32 SmithJobs_SecondsLeft(s32 item_number);
void SmithJobs_DrawTime(s32 item_number, GsPackedWord pen);
void SmithJobs_CatchUp(void);

/* ---- The smith works while away (port_smith_away) -------------------------------------------------------------------
   The game times the smith's work in play time, which stops while the game is paused (GameLoop_UpdatePause) and
   while it is closed. With the option on, an item left with him is ready once its wait has passed in real time too.

   Each job keeps the real time it was started (seconds since 1970, the host's clock) in its LevelRecord's bytes the
   game never uses: last_upgraded's unk0, unk4, mon and year (play times use only sec, min, hour and mday), with a
   16-bit check in pad15 and pad21 that also covers the job's start. The records are saved whole (Game_WriteSaveImage),
   so the stamp goes with the save; a build without this ignores the bytes. A job is stamped the first time
   PlayTime_Update runs after it starts (the smith's screens, a pause, every save and quick save call it), backdated by
   the play time already passed. Then, while the option is on, a job whose real time passed is more than its play
   time has its start moved earlier to match (no further than its wait), so the game's own test finds it ready.

   The trade code copies current_play_time whole into last_upgraded, so its spare bytes are kept 0: a job just
   started has three zero bytes in its stamp, never a real stamp's (a stamp with unk0, unk4 and mon all 0 is refused).
   A fixed clock (--clock: repeatable runs) leaves every job alone. */

#define STAMP_MIN 1577836800u /* 2020-01-01: older is not a stamp */

static u32 stamp_check(const LevelRecord *record, u32 stamp) {
    const ClockTime *start = &record->last_upgraded.time;
    u32 h = stamp ^ 0x9E3779B9u;

    h ^= (u32)start->sec | (u32)start->min << 8 | (u32)start->hour << 16 | (u32)start->mday << 24;
    h *= 0x85EBCA6Bu;
    h ^= h >> 15;
    h *= 0xC2B2AE35u;
    h ^= h >> 13;
    return h & 0xFFFF;
}

static int stamp_read(const LevelRecord *record, u32 *stamp) {
    const char *b = record->last_upgraded.bytes;
    u32 value = (u32)(u8)b[0] | (u32)(u8)b[4] << 8 | (u32)(u8)b[6] << 16 | (u32)(u8)b[7] << 24;
    u32 check = (u32)(u8)record->pad15[0] | (u32)(u8)record->pad21[0] << 8;

    if (((u8)b[0] | (u8)b[4] | (u8)b[6]) == 0 || value < STAMP_MIN || check != stamp_check(record, value)) {
        return 0;
    }
    *stamp = value;
    return 1;
}

static void stamp_write(LevelRecord *record, u32 stamp) {
    char *b = record->last_upgraded.bytes;
    u32 check;

    if ((stamp & 0xFFFFFF) == 0 || (stamp & 0xFF00FF) == 0) {
        stamp++; /* (never the three zero bytes of an unstamped job) */
    }
    b[0] = (char)stamp;
    b[4] = (char)(stamp >> 8);
    b[6] = (char)(stamp >> 16);
    b[7] = (char)(stamp >> 24);
    check = stamp_check(record, stamp);
    record->pad15[0] = (char)check;
    record->pad21[0] = (char)(check >> 8);
}

static void start_set(LevelRecord *record, s32 seconds) {
    ClockTime *start = &record->last_upgraded.time;
    s32 hours = seconds / 3600;

    start->sec = (u8)(seconds % 60);
    start->min = (u8)(seconds / 60 % 60);
    start->hour = (u8)(hours % 99);
    start->mday = (u8)(hours / 99);
}

static void catch_up_job(LevelRecord *record, s32 item_number, u32 now, s32 current) {
    s32 wait = item_name_defs[item_number].upgrade_wait_minutes * 60;
    s32 played = current - PlayTime_ToSeconds(record->last_upgraded.time);
    u32 stamp;
    s32 real;
    s32 start;

    if (record->in_smith_rings == 0 || (item_name_defs[item_number].state & 2) || played >= wait) {
        return;
    }
    if (played < 0) {
        played = 0;
    }
    if (!stamp_read(record, &stamp) || stamp > now) { /* (new, or the clock was set back: from now on) */
        stamp_write(record, now - (u32)played);
        return;
    }
    if (!port_smith_away()) {
        return;
    }
    real = now - stamp > (u32)wait ? wait : (s32)(now - stamp);
    if (real <= played) {
        return;
    }
    start = current - real;
    start_set(record, start < 0 ? 0 : start);
    stamp_write(record, stamp); /* (the check covers the start) */
}

/* From PlayTime_Update (core/play_time.c, core.patch), after current_play_time is worked out. */
void SmithJobs_CatchUp(void) {
    time_t clock_now;
    u32 now;
    s32 current;
    s32 i;

    current_play_time.unk0 = 0;
    current_play_time.unk4 = 0;
    current_play_time.mon = 0;
    current_play_time.year = 0;
    if (port_options.clock_fixed || (clock_now = time(NULL)) < (time_t)STAMP_MIN) {
        return;
    }
    now = (u32)clock_now;
    current = PlayTime_ToSeconds(current_play_time);
    for (i = 151; i < 220; i++) {
        catch_up_job(&weapon_level_records[i - 150], i, now, current);
    }
    for (i = 221; i < 380; i++) {
        catch_up_job(&worn_item_level_records[i - 220], i, now, current);
    }
}

/* The seconds of play time before the smith has finished the item numbered item_number (151 to 219: a weapon, 221
   to 379: worn), from current_play_time; 0 or less: done. The negation of Smith_BuildItemRings's test of the item:
   the wait is upgrade_wait_minutes of play time from LevelRecord.last_upgraded. */
s32 SmithJobs_SecondsLeft(s32 item_number) {
    LevelRecord *record = item_number < 220 ? &weapon_level_records[item_number - 150] :
                                              &worn_item_level_records[item_number - 220];

    return item_name_defs[item_number].upgrade_wait_minutes * 60 -
           PlayTime_SecondsBetween(record->last_upgraded.time, current_play_time);
}

/* A row of Receive's list before its name is drawn: the colour the name takes (the menus' grey, 0x40, while the
   smith is still at work on the item, else menu_draw_color) and the time left, m:ss in the menus' half-width glyphs
   (0x0800 + (character - 0x20): the digits' cells on every disc), at the row's right end (the cursor bar's, less a
   glyph: the names start a glyph in from its left). */
void SmithJobs_DrawTime(s32 item_number, GsPackedWord pen) {
    ColorBytes grey = menu_draw_color;
    char digits[16];
    u16 text[16];
    s32 left;
    s32 length;
    s32 i;

    PlayTime_Update(); /* (the time left counts down while the list is open) */
    if (!port_smith_jobs() || (left = SmithJobs_SecondsLeft(item_number)) <= 0) {
        MenuText_SetColor(menu_draw_color);
        return;
    }
    grey.red = grey.green = grey.blue = 0x40;
    MenuText_SetColor(grey);
    if (left > 999 * 60 + 59) {
        left = 999 * 60 + 59;
    }
    length = snprintf(digits, sizeof(digits), "%d:%02d", (int)(left / 60), (int)(left % 60));
    for (i = 0; i < length; i++) {
        text[i] = (u16)(0x0800 | (digits[i] - 0x20));
    }
    text[length] = 0xFFFF;
    pen.f.lo16 = 0x6FE0 + 0x1240 - 0xA0 - length * 0xA0;
    MenuText_SetPen(pen);
    MenuText_DrawLine(text, 0x1A);
}
