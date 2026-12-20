/* The PS Vita's own saved data (savedata0:, which the system keeps in ux0:user/00/savedata/HOLY00001): the game's three
   saves there, each in its own slot of the system's, so that the Content Manager copies them as an official game's. docs/port/VITA.md, "Saves".

   - Written only by the system's save call (sceAppUtilSaveDataDataSave): a plain write into savedata0: is refused.
     It replaces the files it is given whole or not at all. Read as plain files.
   - The files are the PC's (port/include/port/save_files.h): saveN.kf4save, and saveN.kf4save.bak, the save it replaced.
   - ux0:data/holyland/export/ holds a copy of each save as it is written, for a PC; a save put in
     ux0:data/holyland/import/ is taken in at the next start (the save it replaces goes to export/ first).
   - The saves of the builds before this one, in ux0:data/holyland/saves/, are copied in once, into slots that are
     empty, and left where they are. */
#include "vita_savedata.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <psp2/apputil.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/rtc.h>

#include "port/own_text.h"
#include "port/settings.h"
#include "port/platform.h"
#include "port/plus.h"
#include "port/save_files.h"

#define SAVEDATA "savedata0:"

static int ready = -1; /* -1 not tried, 0 failed, 1 the library is up */

int port_vita_apputil_init(void) {
    if (ready >= 0) {
        return ready;
    }
    SceAppUtilInitParam init;
    SceAppUtilBootParam boot;
    memset(&init, 0, sizeof(init));
    memset(&boot, 0, sizeof(boot));
    const int err = sceAppUtilInit(&init, &boot);
    ready = err >= 0;
    if (!ready) {
        fprintf(stderr, "[saves] the Vita's application library did not start (0x%08x)\n", (unsigned)err);
    }
    return ready;
}

int port_vita_savedata_is(const char *folder) {
    return strcmp(folder, SAVEDATA) == 0;
}

/* ---- What the system shows of a save --------------------------------------------------------------- */
/* The place a save was made, from the game's messages (font.txc: a table of 0x2000 offsets, the first its size; the
   English font's letters are 0x0800 + (ASCII - 0x20), 0xFFFF the end). "" for a language whose letters are others. */
static void place_name(int area, char *out, size_t room) {
    static unsigned char *table;
    static uint32_t size;
    out[0] = '\0';
    if (table == NULL) {
        uint32_t lsn;
        if (!port_disc_find_member("font.txc", &lsn, &size) || size < 0x8000) {
            return;
        }
        table = malloc((size + DISC_SECTOR_SIZE - 1) / DISC_SECTOR_SIZE * DISC_SECTOR_SIZE);
        if (table == NULL) {
            return;
        }
        if (!port_disc_read(lsn, (size + DISC_SECTOR_SIZE - 1) / DISC_SECTOR_SIZE, table)) {
            free(table);
            table = NULL;
            return;
        }
    }
    if (area < 0 || area + 1 >= 0x2000) {
        return;
    }
    const unsigned char *p = table + (area + 1) * 4;
    uint32_t at = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
    size_t n = 0;
    for (; at != 0 && at + 1 < size && n + 1 < room; at += 2) {
        const unsigned code = table[at] | table[at + 1] << 8;
        if (code == 0xFFFF) {
            break;
        }
        if (code == 0x8000) { // (a new line)
            out[n++] = ' ';
            continue;
        }
        if (code < 0x0800 || code > 0x0800 + 0x5E) {
            out[0] = '\0';
            return;
        }
        out[n++] = (char)(code - 0x0800 + 0x20);
    }
    while (n > 0 && out[n - 1] == ' ') {
        n--;
    }
    out[n] = '\0';
}

/* The slot's words are UTF-8 (the SDK's header has them as 16-bit characters, the same bytes: 64 for the title, 128
   the subtitle, 512 the detail), which the system's screens show; ours are ASCII */
static void put_text(SceWChar16 *to, size_t characters, const char *from) {
    char *bytes = (char *)to;
    const size_t room = characters * sizeof(SceWChar16);
    size_t i = 0;
    for (; from[i] != '\0' && i + 1 < room; i++) {
        bytes[i] = from[i];
    }
    memset(bytes + i, 0, room - i);
}

static int importing, importing_map = -1;

void port_vita_savedata_importing(int on, int map) {
    importing = on;
    importing_map = map;
}

static int32_t word(const uint8_t *record, int at) {
    return (int32_t)(record[at] | record[at + 1] << 8 | record[at + 2] << 16 | (uint32_t)record[at + 3] << 24);
}

/* The slot's title, place and detail, from the game's record of the save (save/save_card.h, SaveInfo: numbers[] at
   0x04, the save area's message and the player's experience, level, HP, MP and gold; the play time at 0x178), and what
   kind of game it is (port/plus.h): cleared from the record too, the rest from the save's data, NULL when not at hand */
static void describe(SceAppUtilSaveDataSlotParam *param, int index, const uint8_t *record, const uint8_t *data) {
    char text[256], place[96];
    memset(param, 0, sizeof(*param));
    put_text(param->title, 32, "King's Field: The Ancient City");
    place_name(word(record, 0x04), place, sizeof(place));
    if (place[0] == '\0') {
        snprintf(place, sizeof(place), "Save %d", index + 1);
    }
    snprintf(text, sizeof(text), "%s%s%s", place, importing ? " " : "", importing ? port_own_text("(imported)") : "");
    put_text(param->subTitle, 64, text);
    const uint8_t *time = record + 0x178;
    const int hours = time[3] + time[5] * 99;
    snprintf(text, sizeof(text), "Level %d   HP %d/%d   MP %d/%d   Gold %d\nPlay time %d:%02d:%02d", word(record, 0x0C),
             word(record, 0x10), word(record, 0x14), word(record, 0x18), word(record, 0x1C), word(record, 0x28), hours,
             time[2], time[1]);
    const uint8_t *options = data != NULL ? data + PLUS_DATA_OPTIONS : NULL;
    const char *const kinds[] = {
        (uint32_t)word(record, PLUS_RECORD_CLEAR) == PLUS_CLEAR_MARK ? "Cleared" : NULL,
        options != NULL && options[PLUS_OPTION_NEW_GAME_PLUS] ? "New Game Plus" : NULL,
        options != NULL && options[PLUS_OPTION_SORROW] ? "Sorrow Mode" : NULL,
    };
    const char *before = "\n";
    for (int i = 0; i < 3; i++) {
        if (kinds[i] != NULL) {
            const size_t length = strlen(text);
            snprintf(text + length, sizeof(text) - length, "%s%s", before, kinds[i]);
            before = "   ";
        }
    }
    put_text(param->detail, 256, text);
    sceRtcGetCurrentClockLocalTime(&param->modifiedTime);
}

/* ---- Writing --------------------------------------------------------------------------------------- */
int SaveViews_StatueMap(void); /* (game/save_views.c) */

/* The picture for a save made now (its PNG's bytes in out), 0: none (no save point near, or no picture of it) */
static size_t save_icon(uint8_t *out, size_t room) {
    const int map = importing ? importing_map : SaveViews_StatueMap();
    char path[512];
    if (map < 0) {
        return 0;
    }
    snprintf(path, sizeof(path), "%s/save_views/icons/%03d.png", port_data_dir(), map);
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        fprintf(stderr, "[saves] no picture of map %03d's save point (%s)\n", map, path);
        return 0;
    }
    const size_t size = fread(out, 1, room, f);
    const int whole = feof(f) || fgetc(f) == EOF;
    fclose(f);
    if (!whole) {
        fprintf(stderr, "[saves] %s is over %u KB: left out\n", path, (unsigned)(room / 1024));
        return 0;
    }
    return size;
}

int port_vita_savedata_write(int index, const uint8_t *record, const char *name, const void *file, size_t size,
                             const char *backup, const void *old, size_t old_size) {
    if (!port_vita_apputil_init()) {
        return 0;
    }
    static SceAppUtilSaveDataSlotParam param;
    /* (the file: a header, the record, the data) */
    const size_t at = PORT_SAVE_FILE_HEADER + PORT_SAVE_RECORD_SIZE;
    describe(&param, index, record, size >= at + PLUS_DATA_OPTIONS + 16 ? (const uint8_t *)file + at : NULL);
    SceAppUtilSaveDataSlotParam was;
    int err = sceAppUtilSaveDataSlotGetParam((unsigned)index, &was, NULL);
    if (err < 0) {
        err = sceAppUtilSaveDataSlotCreate((unsigned)index, &param, NULL);
        if (err < 0) {
            fprintf(stderr, "[saves] save %d: the Vita's slot was not made (0x%08x)\n", index + 1, (unsigned)err);
            return 0;
        }
    }
    SceAppUtilSaveDataFile files[3];
    memset(files, 0, sizeof(files));
    unsigned count = 0;
    /* the picture of the save point's place (tools/vita_save_icons.py put it in save_views/icons/), written into the
       save beside it, so that the save shows it wherever it goes */
    static uint8_t icon[256 * 1024];
    static char icon_name[32];
    const size_t icon_size = save_icon(icon, sizeof(icon));
    if (icon_size > 0) {
        snprintf(icon_name, sizeof(icon_name), "icon%d.png", index + 1);
        snprintf(param.iconPath, sizeof(param.iconPath), "savedata0:%s", icon_name);
        files[count].filePath = icon_name;
        files[count].buf = icon;
        files[count].bufSize = icon_size;
        files[count].mode = SCE_APPUTIL_SAVEDATA_DATA_SAVE_MODE_FILE;
        count++;
    }
    files[count].filePath = name;
    files[count].buf = (void *)file;
    files[count].bufSize = size;
    files[count].mode = SCE_APPUTIL_SAVEDATA_DATA_SAVE_MODE_FILE;
    count++;
    if (backup != NULL) {
        files[count].filePath = backup;
        files[count].buf = (void *)old;
        files[count].bufSize = old_size;
        files[count].mode = SCE_APPUTIL_SAVEDATA_DATA_SAVE_MODE_FILE;
        count++;
    }
    SceAppUtilSaveDataFileSlot slot;
    memset(&slot, 0, sizeof(slot));
    slot.id = (unsigned)index;
    slot.slotParam = &param;
    SceSize need = 0;
    err = sceAppUtilSaveDataDataSave(&slot, files, count, NULL, &need);
    if (err < 0) {
        fprintf(stderr, "[saves] save %d: the Vita's save call failed (0x%08x, %u KB more needed)\n", index + 1,
                (unsigned)err, (unsigned)need);
        return 0;
    }
    return 1;
}

/* ---- The export and import folders ---------------------------------------------------------------- */
static void folder_path(char *out, size_t room, const char *which) {
    snprintf(out, room, "%s/%s", port_data_dir(), which);
}

static int write_file(const char *path, const void *data, size_t size) {
    char temp[512];
    snprintf(temp, sizeof(temp), "%s.tmp", path);
    FILE *f = fopen(temp, "wb");
    if (f == NULL) {
        return 0;
    }
    int ok = fwrite(data, 1, size, f) == size;
    ok = fclose(f) == 0 && ok;
    if (ok) {
        sceIoRemove(path);
        ok = sceIoRename(temp, path) >= 0;
    }
    if (!ok) {
        sceIoRemove(temp);
    }
    return ok;
}

void port_vita_savedata_export(const char *name, const void *file, size_t size) {
    char path[512];
    folder_path(path, sizeof(path), "export");
    sceIoMkdir(path, 0777);
    snprintf(path + strlen(path), sizeof(path) - strlen(path), "/%s", name);
    if (!write_file(path, file, size)) {
        fprintf(stderr, "[saves] %s: the copy for a PC was not written\n", path);
    }
}

static int exists(const char *path) {
    SceIoStat st;
    return sceIoGetstat(path, &st) >= 0;
}

/* Copies save `index` of `from` (a folder of .kf4save files) into the saved data. 1 when it was copied. */
static int take_in(const char *from, int index) {
    static uint8_t data[PORT_SAVE_DATA_MAX];
    uint8_t record[PORT_SAVE_RECORD_SIZE];
    size_t size = 0;
    port_saves_open(from);
    const PortSaveState state = port_save_read(index, record, data, sizeof(data), &size);
    port_saves_open(SAVEDATA);
    if (state != PORT_SAVE_OK) {
        fprintf(stderr, "[saves] %s/save%d.kf4save: %s, not taken in\n", from, index + 1,
                state == PORT_SAVE_EMPTY ? "not there" : "damaged");
        return 0;
    }
    if (!port_save_write(index, record, data, size)) {
        fprintf(stderr, "[saves] %s/save%d.kf4save was not copied: %s\n", from, index + 1, port_saves_message());
        return 0;
    }
    fprintf(stderr, "[saves] %s/save%d.kf4save copied into the Vita's saved data\n", from, index + 1);
    return 1;
}

/* A save of the saved data exported as it is (before an import replaces it, or when the export has none) */
static void export_as(int index, const char *name) {
    char path[64];
    snprintf(path, sizeof(path), SAVEDATA "/save%d.kf4save", index + 1);
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return;
    }
    static uint8_t file[PORT_SAVE_DATA_MAX + 0x400];
    const size_t n = fread(file, 1, sizeof(file), f);
    fclose(f);
    if (n > 0) {
        port_vita_savedata_export(name, file, n);
    }
}

int port_vita_saves_open(void) {
    if (!port_vita_apputil_init() || !port_saves_open(SAVEDATA)) {
        return 0;
    }
    char old[512], path[512], name[64];
    // the saves of the builds before, once, into empty slots: the folder is left as it was, with a note in it
    folder_path(old, sizeof(old), "saves");
    snprintf(path, sizeof(path), "%s/MOVED.txt", old);
    if (exists(old) && !exists(path)) {
        int moved = 0;
        for (int i = 0; i < PORT_SAVE_COUNT; i++) {
            snprintf(name, sizeof(name), "%s/save%d.kf4save", old, i + 1);
            if (exists(name) && port_save_record(i, NULL) == PORT_SAVE_EMPTY) {
                moved += take_in(old, i);
            }
        }
        static const char note[] =
            "The game now keeps its saves in the PS Vita's own saved data, which the Content Manager copies.\n"
            "The saves that were here were copied there once, into the places that were empty, and are left here\n"
            "as they were. The game no longer reads this folder.\n\n"
            "A copy of each save is written to ux0:data/holyland/export/ as it is made, to play on a PC.\n"
            "A save put in ux0:data/holyland/import/ (save1.kf4save, save2 or save3) replaces that save at the next start;\n"
            "the save it replaces is kept in export/ first.\n";
        if (write_file(path, note, sizeof(note) - 1)) {
            fprintf(stderr, "[saves] %d saves of %s copied in; %s written\n", moved, old, path);
        }
    }
    // a save put in import/ replaces that save; the replaced one is exported first, the file renamed .imported
    folder_path(old, sizeof(old), "import");
    for (int i = 0; i < PORT_SAVE_SLOTS; i++) {
        snprintf(path, sizeof(path), "%s/save%d.kf4save", old, i + 1);
        if (!exists(path)) {
            continue;
        }
        if (port_save_record(i, NULL) == PORT_SAVE_OK) {
            snprintf(name, sizeof(name), "save%d-replaced.kf4save", i + 1);
            export_as(i, name);
        }
        if (take_in(old, i)) {
            char done[512];
            snprintf(done, sizeof(done), "%s.imported", path);
            sceIoRemove(done);
            sceIoRename(path, done);
        }
    }
    // the slots written by the builds before this one, whose words the system showed as their first letter (written as
    // 16-bit characters), described again from their saves' records, their dates kept
    for (int i = 0; i < PORT_SAVE_SLOTS; i++) {
        static SceAppUtilSaveDataSlotParam was, param;
        static uint8_t record[PORT_SAVE_RECORD_SIZE];
        if (sceAppUtilSaveDataSlotGetParam((unsigned)i, &was, NULL) < 0 || ((const char *)was.title)[1] != '\0' ||
            port_save_record(i, record) != PORT_SAVE_OK) {
            continue;
        }
        describe(&param, i, record, NULL);
        param.modifiedTime = was.modifiedTime;
        const int err = sceAppUtilSaveDataSlotSetParam((unsigned)i, &param, NULL);
        fprintf(stderr, "[saves] save %d described again for the system's screens%s\n", i + 1, err < 0 ? " (failed)" : "");
    }
    // the export folder has each save
    for (int i = 0; i < PORT_SAVE_SLOTS; i++) {
        folder_path(path, sizeof(path), "export");
        snprintf(path + strlen(path), sizeof(path) - strlen(path), "/save%d.kf4save", i + 1);
        if (!exists(path) && port_save_record(i, NULL) == PORT_SAVE_OK) {
            snprintf(name, sizeof(name), "save%d.kf4save", i + 1);
            export_as(i, name);
        }
    }
    return 1;
}
