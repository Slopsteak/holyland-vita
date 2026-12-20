/* PS2 memory cards in <data folder>/import/ (port/include/port/import_saves.h); the card itself is read by card_import.c */
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "port/card_import.h"
#include "port/import_saves.h"
#include "port/own_text.h"
#include "port/platform.h"
#include "port/settings.h"
#include "port/save_files.h"
#ifdef __vita__
#include "vita_savedata.h"
void port_vita_box_screen(int (*work)(char *message, size_t room)); /* port/platform/vita_save_dialog.c */
#endif

#define CARDS_MAX 8
#define NAME_MAX_LENGTH 128
#define DONE ".imported"
/* where a save's data has the map it was made in (Game_WriteSaveImage's map_tag) */
#define DATA_MAP 0x14018

typedef struct {
    int count;
    char names[CARDS_MAX][NAME_MAX_LENGTH];
} Cards;

static void folder_of(char *out, size_t room) {
    snprintf(out, room, "%s/import", port_data_dir());
}

static int is_card(const char *path) {
    static const char magic[] = "Sony PS2 Memory Card Format ";
    char head[sizeof(magic) - 1], list[600];
    struct stat st;
    FILE *file;
    int is;

    if (stat(path, &st) != 0) {
        return 0;
    }
    if (S_ISDIR(st.st_mode)) { /* (PCSX2's folder card) */
        snprintf(list, sizeof(list), "%s/BASLUS-20318S/BASLUS-20318S", path);
        return stat(list, &st) == 0;
    }
    if ((file = fopen(path, "rb")) == NULL) {
        return 0;
    }
    is = fread(head, sizeof(head), 1, file) == 1 && memcmp(head, magic, sizeof(head)) == 0;
    fclose(file);
    return is;
}

static void find_cards(Cards *cards) {
    char folder[400], path[560];
    struct dirent *entry;
    DIR *dir;

    cards->count = 0;
    folder_of(folder, sizeof(folder));
    if ((dir = opendir(folder)) == NULL) {
        mkdir(folder, 0777); /* (there to be found, for the player's cards) */
        return;
    }
    while (cards->count < CARDS_MAX && (entry = readdir(dir)) != NULL) {
        const size_t length = strlen(entry->d_name);

        if (entry->d_name[0] == '.' || length >= NAME_MAX_LENGTH ||
            (length > strlen(DONE) && strcmp(entry->d_name + length - strlen(DONE), DONE) == 0)) {
            continue;
        }
        snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
        if (is_card(path)) {
            strcpy(cards->names[cards->count++], entry->d_name);
        }
    }
    closedir(dir);
}

int port_import_waiting(void) {
    Cards cards;

    if (!port_saves_available()) {
        return 0;
    }
    find_cards(&cards);
    return cards.count > 0;
}

static void say(char *message, size_t room, const char *format, ...) __attribute__((format(printf, 3, 4)));
static void say(char *message, size_t room, const char *format, ...) {
    const size_t at = strlen(message);
    va_list args;

    va_start(args, format);
    vsnprintf(message + at, room - at, format, args);
    va_end(args);
}

/* The hands' file of an earlier save in this place is not this save's. Only with the Vita's saved data: with --saves the
   file of the same number belongs to a save that is elsewhere. */
static void forget_beside(int slot) {
#ifdef __vita__
    char path[560];

    if (port_vita_savedata_is(port_saves_folder())) {
        snprintf(path, sizeof(path), "%s/hands/save%d.txt", port_data_dir(), slot + 1);
        remove(path);
    }
#else
    (void)slot;
#endif
}

static int import_save(const PortCardSave *save) {
    int slot;

#ifdef __vita__
    const uint8_t *at = save->data + DATA_MAP;

    port_vita_savedata_importing(1, save->size > DATA_MAP + 4 ? (int)(at[0] | at[1] << 8) : -1);
#endif
    slot = port_card_save_import(save);
#ifdef __vita__
    port_vita_savedata_importing(0, -1);
#endif
    if (slot >= 0) {
        forget_beside(slot);
        fprintf(stderr, "[import] card save %d is now save %d\n", save->number + 1, slot + 1);
    } else {
        fprintf(stderr, "[import] card save %d not imported: %s\n", save->number + 1, port_saves_message());
    }
    return slot >= 0;
}

static int import_card(const char *folder, const char *name, PortCardSaves *saves, char *message, size_t room) {
    char path[560], done[600];
    int i, imported = 0, held = 0;
    PortCardResult result;

    snprintf(path, sizeof(path), "%s/%s", folder, name);
    result = port_card_read(path, saves);
    fprintf(stderr, "[import] %s: result %d, %d saves, %d damaged\n", name, (int)result, saves->count, saves->damaged);
    say(message, room, "%s%s\n", message[0] != '\0' ? "\n" : "", name);
    if (result == PORT_CARD_NO_GAME || (result == PORT_CARD_OK && saves->count == 0 && saves->damaged == 0)) {
        say(message, room, "%s\n", port_own_text("No saves of the North American King's Field: The Ancient City are on it."));
        return 0;
    }
    if (result != PORT_CARD_OK) {
        say(message, room, "%s\n", port_own_text("This memory card could not be read."));
        return 0;
    }
    for (i = 0; i < saves->count; i++) {
        if (port_card_save_held_in(&saves->saves[i]) >= 0) {
            held++;
        } else {
            imported += import_save(&saves->saves[i]);
        }
    }
    if (imported > 0 || held < saves->count) {
        say(message, room, port_own_text("Saves imported: %d"), imported);
        say(message, room, "\n");
    }
    if (held > 0) {
        say(message, room, port_own_text("Already imported: %d"), held);
        say(message, room, "\n");
    }
    if (saves->damaged > 0) {
        say(message, room, port_own_text("Damaged, left out: %d"), saves->damaged);
        say(message, room, "\n");
    }
    if (imported + held < saves->count) {
        say(message, room, port_own_text("Not written (no room?): %d"), saves->count - imported - held);
        say(message, room, "\n");
    } else if (saves->count > 0) {
        snprintf(done, sizeof(done), "%s" DONE, path);
        if (rename(path, done) != 0) {
            fprintf(stderr, "[import] %s could not be renamed\n", path);
        }
    }
    return imported;
}

int port_import_run(char *message, size_t room) {
    PortCardSaves *saves = malloc(sizeof(*saves));
    char folder[400];
    Cards cards;
    int i, imported = 0;

    message[0] = '\0';
    folder_of(folder, sizeof(folder));
    find_cards(&cards);
    for (i = 0; saves != NULL && i < cards.count; i++) {
        imported += import_card(folder, cards.names[i], saves, message, room);
    }
    free(saves);
    if (message[0] == '\0') {
        say(message, room, "%s", port_own_text("This memory card could not be read."));
    }
    return imported;
}

void port_import_screen(void) {
#ifdef __vita__
    port_vita_box_screen(port_import_run);
#else
    char message[1024];

    port_import_run(message, sizeof(message));
    fprintf(stderr, "[import] %s\n", message);
#endif
}
