/* What a machine with only the game's own menus adds to them (port/include/port/console.h) */
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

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

/* ---- The buttons ------------------------------------------------------------------------------------------- */

#define BIT_SELECT 0x0001
#define BIT_UP 0x0010
#define BIT_RIGHT 0x0020
#define BIT_DOWN 0x0040
#define BIT_LEFT 0x0080
#define BIT_L 0x0400
#define BIT_R 0x0800
#define BIT_TRIANGLE 0x1000
#define BIT_CIRCLE 0x2000
#define BIT_CROSS 0x4000
#define BIT_SQUARE 0x8000

const unsigned short port_buttons[PORT_BUTTON_COUNT] = {BIT_SQUARE, BIT_TRIANGLE, BIT_CROSS, BIT_CIRCLE, BIT_L,  BIT_R,
                                                        BIT_UP,     BIT_RIGHT,    BIT_DOWN,  BIT_LEFT,   BIT_SELECT};
static const char *const button_names[PORT_BUTTON_COUNT] = {"square", "triangle", "cross", "circle", "l",     "r",
                                                            "up",     "right",    "down",  "left",   "select"};
static const char *const button_shown[PORT_BUTTON_COUNT] = {"Square", "Triangle", "Cross", "Circle", "L",     "R",
                                                            "Up",     "Right",    "Down",  "Left",   "Select"};
static const unsigned short default_buttons[PORT_ACTION_COUNT] = {
    BIT_SQUARE, BIT_TRIANGLE, BIT_CROSS, BIT_L, BIT_R, BIT_CIRCLE, BIT_UP, BIT_RIGHT, BIT_DOWN, BIT_LEFT, BIT_SELECT};
static const char *const action_names[PORT_ACTION_COUNT] = {"attack",     "magic",      "event",      "run",
                                                            "quick_turn", "menu",       "shortcut_1", "shortcut_2",
                                                            "shortcut_3", "shortcut_4", "shortcut_5"};
static const char *const action_shown[PORT_ACTION_COUNT] = {"Attack",     "Magic",      "Event",      "Run",
                                                            "Quick Turn", "Menu",       "Shortcut 1", "Shortcut 2",
                                                            "Shortcut 3", "Shortcut 4", "Shortcut 5"};
static unsigned short buttons[PORT_ACTION_COUNT] = {
    BIT_SQUARE, BIT_TRIANGLE, BIT_CROSS, BIT_L, BIT_R, BIT_CIRCLE, BIT_UP, BIT_RIGHT, BIT_DOWN, BIT_LEFT, BIT_SELECT};

static int button_index(unsigned short bit) {
    int i;

    for (i = 0; i < PORT_BUTTON_COUNT; i++) {
        if (port_buttons[i] == bit) {
            return i;
        }
    }
    return -1;
}

const char *port_button_name(unsigned short bit) {
    int i = button_index(bit);

    return i >= 0 ? button_shown[i] : "";
}

unsigned short port_action_button(PortConsoleAction action) {
    return action >= 0 && action < PORT_ACTION_COUNT ? buttons[action] : 0;
}

const char *port_action_name(PortConsoleAction action) {
    return action >= 0 && action < PORT_ACTION_COUNT ? action_shown[action] : "";
}

void port_action_step(PortConsoleAction action, int step) {
    int now, next, other;

    if (action < 0 || action >= PORT_ACTION_COUNT) {
        return;
    }
    now = button_index(buttons[action]);
    next = (now + PORT_BUTTON_COUNT + (step < 0 ? -1 : 1)) % PORT_BUTTON_COUNT;
    for (other = 0; other < PORT_ACTION_COUNT; other++) {
        if (buttons[other] == port_buttons[next]) {
            buttons[other] = buttons[action];
        }
    }
    buttons[action] = port_buttons[next];
}

void port_actions_default(void) {
    memcpy(buttons, default_buttons, sizeof(buttons));
}

int port_actions_are_default(void) {
    return memcmp(buttons, default_buttons, sizeof(buttons)) == 0;
}

/* (any button once only, every action one: otherwise the defaults) */
void port_actions_read(const void *object) {
    const cJSON *json = (const cJSON *)object;
    unsigned short read[PORT_ACTION_COUNT];
    unsigned used = 0;
    int action, i;

    if (!cJSON_IsObject(json)) {
        return;
    }
    for (action = 0; action < PORT_ACTION_COUNT; action++) {
        const cJSON *item = cJSON_GetObjectItemCaseSensitive(json, action_names[action]);

        read[action] = 0;
        for (i = 0; cJSON_IsString(item) && i < PORT_BUTTON_COUNT; i++) {
            if (strcmp(item->valuestring, button_names[i]) == 0 && !(used & (1u << i))) {
                read[action] = port_buttons[i];
                used |= 1u << i;
            }
        }
        if (read[action] == 0) {
            return;
        }
    }
    memcpy(buttons, read, sizeof(buttons));
}

void port_actions_write(void *object) {
    cJSON *json = (cJSON *)object;
    int action;

    for (action = 0; action < PORT_ACTION_COUNT; action++) {
        cJSON_DeleteItemFromObjectCaseSensitive(json, action_names[action]);
        cJSON_AddItemToObject(json, action_names[action], cJSON_CreateString(button_names[button_index(buttons[action])]));
    }
}
