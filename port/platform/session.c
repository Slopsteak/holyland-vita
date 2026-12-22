/* A played session, kept and played again (port/include/port/session.h). Its folder:
     start.kf4quick   the quick save it starts from (with the hands' file beside it)
     hands/           its shortcuts (port/platform/hands.c)
     settings.json    the player's settings then (a replay reads them: KF4_DATA_DIR, KF4_READ_SETTINGS)
     input.pad        what the pad sent: a pad script (port/sdk/libpad.c) whose vblanks count from the start
     track.bin        a Where for each game frame of play
     perf.csv         each frame's times as it was played (the Vita's renderer) */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#define make_folder(path) _mkdir(path)
#else
#include <sys/stat.h>
#define make_folder(path) mkdir(path, 0755)
#endif

#include "port/controls.h"
#include "port/host.h"
#include "port/platform.h"
#include "port/quicksave.h"
#include "port/session.h"
#include "port/settings.h"

void srand(unsigned int seed); /* the game's (port/sdk/libc_ps2.c) */

typedef struct {
    uint32_t vblank; /* from the session's start */
    int32_t map;
    float position[3], rotation[3];
} Where;

enum { IDLE, SAVING, LOADING, RECORDING, PLAY_LOADING, PLAYING };

static int state;
static uint64_t base;
static int asked;
static char folder[1024];
static FILE *track_file;
/* a replay's */
static Where *track;
static uint32_t track_count, track_next;
static uint32_t frames_met, frames_moved, frames_elsewhere;
static float moved_most;

static void path_of(char *out, size_t size, const char *name) {
    snprintf(out, size, "%s/%s", folder, name);
}

uint64_t port_session_base(int *begun) {
    *begun = state == RECORDING || state == PLAYING;
    return *begun ? base : 0;
}

int port_session_playing(void) {
    return state == PLAY_LOADING || state == PLAYING;
}

int port_session_waiting(void) {
    return state == SAVING || state == LOADING || state == PLAY_LOADING;
}

const char *port_session_folder(void) {
    return state == RECORDING ? folder : NULL;
}

/* ---- Recording -------------------------------------------------------------------------------- */
static void copy_file(const char *from, const char *to) {
    FILE *in = fopen(from, "rb"), *out = in != NULL ? fopen(to, "wb") : NULL;
    char bytes[4096];
    size_t n;

    while (out != NULL && (n = fread(bytes, 1, sizeof(bytes), in)) > 0) {
        fwrite(bytes, 1, n, out);
    }
    if (out != NULL) {
        fclose(out);
    }
    if (in != NULL) {
        fclose(in);
    }
}

void port_session_record(int on) {
    char path[1100], stamp[32];
    time_t now = time(NULL);

    if (port_session_playing()) {
        return; /* (the recording's own end, played again) */
    }
    if (!on) {
        if (state == RECORDING) {
            port_pad_record_stop();
            fclose(track_file);
            track_file = NULL;
            fprintf(stderr, "[session] recorded: %s, %llu vblanks\n", folder, (unsigned long long)(port_vblank_count() - base));
        } else if (state != IDLE) {
            port_quick_request_session(0, NULL);
        }
        state = IDLE;
        return;
    }
    if (state != IDLE) {
        return;
    }
    strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", localtime(&now));
    snprintf(folder, sizeof(folder), "%s/sessions", port_data_dir());
    make_folder(folder);
    snprintf(folder, sizeof(folder), "%s/sessions/%s", port_data_dir(), stamp);
    make_folder(folder);
    path_of(path, sizeof(path), "settings.json");
    copy_file(port_settings_path(), path);
    state = SAVING;
    asked = 0;
}

static void end_at_exit(void) {
    port_session_record(0);
}

void port_session_vblank(void) {
    static int checked;
    static uint64_t record_at;
    char path[1100];
    PortQuickInfo info;

    if (!checked) { /* (KF4_SESSION_RECORD_AT=VBLANK, for tests: a recording with no menu, of a pad script's play too) */
        const char *at = getenv("KF4_SESSION_RECORD_AT");

        checked = 1;
        record_at = at != NULL ? strtoull(at, NULL, 0) : 0;
    }
    if (record_at != 0 && port_vblank_count() >= record_at) {
        record_at = 0;
        port_session_record(1);
    }

    if (state != SAVING || port_quick_wanted() != PORT_QUICK_NONE) {
        return;
    }
    path_of(path, sizeof(path), "start.kf4quick");
    if (!asked) {
        asked = 1; /* (it waits until the menu is closed) */
        port_quick_request_session(0, path);
    } else if (port_quick_file_info(path, &info)) {
        state = LOADING; /* (and loaded at once: both the recording and its replays start from the file) */
        port_quick_request_session(1, path);
    } else {
        fprintf(stderr, "[session] the start was not saved into %s\n", folder);
        state = IDLE;
    }
}

/* ---- Playing again ---------------------------------------------------------------------------- */
void port_session_play(const char *from) {
    static char save[1100], pad[1100];
    char path[1100];
    long size;
    FILE *file;

    snprintf(folder, sizeof(folder), "%s", from);
    path_of(save, sizeof(save), "start.kf4quick");
    path_of(pad, sizeof(pad), "input.pad");
    path_of(path, sizeof(path), "track.bin");
    port_options.quick_load = save;
    port_options.input = pad;
    file = fopen(path, "rb");
    if (file == NULL) {
        PORT_FATAL("no session in %s", folder);
    }
    fseek(file, 0, SEEK_END);
    size = ftell(file);
    fseek(file, 0, SEEK_SET);
    track = malloc((size_t)size + sizeof(*track));
    if (track == NULL) {
        PORT_FATAL("out of memory for the session");
    }
    track_count = (uint32_t)fread(track, sizeof(*track), (size_t)size / sizeof(*track), file);
    fclose(file);
    if (track_count == 0) {
        PORT_FATAL("the session in %s is empty", folder);
    }
    state = PLAY_LOADING;
}

static void play_ended(void) {
    fprintf(stderr, "[session] played: %u of %u game frames met, the player put back in %u (by %.1f at most), on another map in %u\n",
            frames_met, track_count, frames_moved, (double)moved_most, frames_elsewhere);
}

/* ---- Both ------------------------------------------------------------------------------------- */
static int placed; /* the game is in play again: the session begins with its next frame */
static uint32_t last_flush;

void port_session_placed(void) {
    placed = state == LOADING || state == PLAY_LOADING;
}

/* (with a game frame, not a vblank: a frame is two vblanks or one, and the replay's must be the recording's) */
static void begin(void) {
    char path[1100];

    placed = 0;
    base = port_vblank_count();
    if (state == LOADING) {
        path_of(path, sizeof(path), "track.bin");
        track_file = fopen(path, "wb");
        path_of(path, sizeof(path), "input.pad");
        if (track_file == NULL || !port_pad_record_start(path)) {
            fprintf(stderr, "[session] cannot write into %s\n", folder);
            if (track_file != NULL) {
                fclose(track_file);
                track_file = NULL;
            }
            state = IDLE;
            return;
        }
        setvbuf(track_file, NULL, _IOFBF, 0x4000);
        {   /* (the start's shortcuts, which a replay looks for in its own data folder, the session's) */
            char from[1100];

            snprintf(from, sizeof(from), "%s/hands/quick_start.kf4quick.txt", port_data_dir());
            path_of(path, sizeof(path), "hands");
            make_folder(path);
            path_of(path, sizeof(path), "hands/quick_start.kf4quick.txt");
            copy_file(from, path);
        }
        state = RECORDING;
        atexit(end_at_exit);
    } else {
        state = PLAYING;
        port_options.frames = (long long)(base + track[track_count - 1].vblank + 2);
        atexit(play_ended);
    }
    srand(1);
    fprintf(stderr, "[session] %s %s from vblank %llu\n", state == RECORDING ? "recording into" : "playing", folder,
            (unsigned long long)base);
}

void port_session_frame(int map, float position[3], float rotation[3]) {
    uint32_t now;

    if (placed) {
        begin();
    }
    now = (uint32_t)(port_vblank_count() - base);
    if (state == RECORDING) {
        Where w;

        w.vblank = now;
        w.map = map;
        memcpy(w.position, position, sizeof(w.position));
        memcpy(w.rotation, rotation, sizeof(w.rotation));
        fwrite(&w, sizeof(w), 1, track_file);
        if (now / 60 != last_flush) { /* (a second's worth at most lost to a crash: the replay ends where the track does) */
            last_flush = now / 60;
            fflush(track_file);
        }
        return;
    }
    if (state != PLAYING) {
        return;
    }
    while (track_next < track_count && track[track_next].vblank < now) {
        track_next++;
    }
    if (track_next < track_count && track[track_next].vblank == now) {
        const Where *w = &track[track_next++];

        frames_met++;
        if (w->map != map) {
            if (frames_elsewhere++ == 0) {
                fprintf(stderr, "[session] vblank %u: on map %d, was on %d\n", now, map, w->map);
            }
        } else if (memcmp(w->position, position, sizeof(w->position)) != 0 ||
                   memcmp(w->rotation, rotation, sizeof(w->rotation)) != 0) {
            float x = position[0] - w->position[0], y = position[1] - w->position[1], z = position[2] - w->position[2];
            float apart = sqrtf(x * x + y * y + z * z);

            if (frames_moved++ == 0) {
                fprintf(stderr, "[session] vblank %u: the player is %.2f from where they were\n", now, (double)apart);
            }
            moved_most = apart > moved_most ? apart : moved_most;
            memcpy(position, w->position, sizeof(w->position));
            memcpy(rotation, w->rotation, sizeof(w->rotation));
        }
    }
}
