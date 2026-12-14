/* What a machine with only the game's own menus adds to them (port/include/port/console.h) */
#include <stdlib.h>

#include "port/console.h"
#include "port/host.h"
#include "port/live_settings.h"
#include "port/platform.h"
#include "port/settings.h"
#include "port/twin_stick.h"

int port_console(void) {
    static int console = -1;

    if (console < 0) {
        const char *asked = getenv("KF4_CONSOLE");

#ifdef __vita__
        console = asked == NULL || atoi(asked) != 0;
#else
        console = asked != NULL && atoi(asked) != 0;
#endif
    }
    return console;
}

/* ---- The HUD's size --------------------------------------------------------------------------------------- */

static int hud_size; /* 0: not chosen */

int port_hud_size_default(void) {
    return port_console() ? 150 : 100;
}

int port_hud_size(void) {
    int size = __atomic_load_n(&hud_size, __ATOMIC_RELAXED);

    return size != 0 ? size : port_hud_size_default();
}

void port_hud_size_set(int percent) {
    percent = percent < 50 ? 50 : percent > 200 ? 200 : percent;
    __atomic_store_n(&hud_size, percent, __ATOMIC_RELAXED);
}

/* ---- The title screen's rows ------------------------------------------------------------------------------- */

typedef struct {
    const char *label;
    int value;
} Choice;

static const Choice hud_sizes[] = {{"1x", 100}, {"1.5x", 150}, {"2x", 200}, {NULL, 0}};
static const Choice screen_modes[] = {{"4:3", PORT_SHAPE_4_3}, {"16:9", PORT_SHAPE_16_9}, {NULL, 0}};
static const Choice turn_speeds[] = {{"1x", 100}, {"1.5x", 150}, {"2x", 200}, {"2.5x", 250}, {"3x", 300}, {NULL, 0}};

/* (chosen, and for a vblank not yet in force: 0 none, or the shape + 1) */
static int shape_to_come;

static int screen_mode(void) {
    int to_come = __atomic_load_n(&shape_to_come, __ATOMIC_ACQUIRE);

    return to_come != 0 ? to_come - 1 : port_options.widescreen;
}

static void set_screen_mode(int shape) {
#ifdef KF4_HAVE_VITA_GS
    /* (between two frames: the frame being drawn now would be half of each) */
    port_settings.widescreen = shape;
    __atomic_store_n(&shape_to_come, shape + 1, __ATOMIC_RELEASE);
#else
    port_live_set(PORT_LIVE_WIDESCREEN, shape);
#endif
}

static int edges_brightness, edges_vblanks;

void port_picture_edges_show(int brightness) {
    __atomic_store_n(&edges_brightness, brightness, __ATOMIC_RELAXED);
    __atomic_store_n(&edges_vblanks, 3, __ATOMIC_RELEASE);
}

int port_picture_edges(void) {
    int left = __atomic_load_n(&edges_vblanks, __ATOMIC_ACQUIRE);

    if (left <= 0) {
        return 0;
    }
    __atomic_store_n(&edges_vblanks, left - 1, __ATOMIC_RELAXED);
    return __atomic_load_n(&edges_brightness, __ATOMIC_RELAXED);
}

void port_console_vblank(void) {
    int to_come = __atomic_exchange_n(&shape_to_come, 0, __ATOMIC_ACQ_REL);

    if (to_come != 0) {
        port_options.widescreen = to_come - 1;
    }
}

static void set_turn_speed(int percent) {
    port_twin_stick_set_view_speed(percent);
    /* (the enemies keep up: port_attack_tracking_scale) */
    port_settings.attack_tracking = port_options.attack_tracking = PORT_ATTACK_TRACKING_AUTO;
}

static const struct {
    const char *name;
    const Choice *choices;
    int (*get)(void);
    void (*set)(int value);
} rows[PORT_TITLE_ROW_COUNT] = {
    [PORT_TITLE_HUD_SIZE] = {"HUD Size", hud_sizes, port_hud_size, port_hud_size_set},
    [PORT_TITLE_SCREEN_MODE] = {"Screen Mode", screen_modes, screen_mode, set_screen_mode},
    [PORT_TITLE_TURN_SPEED] = {"Turn Speed", turn_speeds, port_twin_stick_view_speed, set_turn_speed},
};

/* the place of the value in force among the row's choices: the last not above it, for one set elsewhere */
static int place_of(PortTitleRow row) {
    const Choice *choices = rows[row].choices;
    int value = rows[row].get(), place = 0, i;

    for (i = 0; choices[i].label != NULL; i++) {
        if (choices[i].value <= value) {
            place = i;
        }
    }
    return place;
}

const char *port_title_row_name(PortTitleRow row) {
    return rows[row].name;
}

const char *port_title_row_value(PortTitleRow row) {
    return rows[row].choices[place_of(row)].label;
}

void port_title_row_step(PortTitleRow row, int by) {
    const Choice *choices = rows[row].choices;
    int count = 0, place;

    while (choices[count].label != NULL) {
        count++;
    }
    place = (place_of(row) + by + count) % count;
    rows[row].set(choices[place].value);
    port_event("title: %s %s", rows[row].name, choices[place].label);
    port_settings_changed();
    port_settings_save(); /* (now: the player leaves a Vita's program by the home button) */
}
