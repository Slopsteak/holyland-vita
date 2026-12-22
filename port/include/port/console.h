/* A machine with no player menu of the port's and only a pad (the PS Vita): what the player chooses there is in the
   game's own menus. This is the part of it the platform keeps: the rows the title screen's Settings gain
   (game/title_options.c) and what they set. The buttons are port/pad_map.h's, the Extras page port/extras.h's.

   KF4_CONSOLE=1 makes any machine one, to try it there; =0 a Vita not. */
#ifndef PORT_CONSOLE_H
#define PORT_CONSOLE_H

#ifdef __cplusplus
extern "C" {
#endif

int port_console(void);

typedef enum {
    PORT_TITLE_HUD_SIZE,    /* 1x, 1.5x, 2x: port_hud_size */
    PORT_TITLE_SCREEN_MODE, /* 4:3 or 16:9: the PC's Widescreen */
    PORT_TITLE_CONTROLS,    /* Modern Controls, on or off: twin-stick and the shortcuts (port_twin_stick_setting), or the
                               PS2's controls */
    PORT_TITLE_TURN_SPEED,  /* 1x to 3x: the PC's Stick Turn Speed, its enemies' attacks turning as much faster (Attack
                               Tracking's Auto) */
    PORT_TITLE_GYRO,        /* Gyro Aiming, on or off: the console's turning aims a drawn bow (port_gyro_aim_setting) */
    PORT_TITLE_FRAME_RATE,  /* 30 or 60: the game's frames, or with pictures between them (--frame-rate) */
    PORT_TITLE_ROW_COUNT
} PortTitleRow;

/* The battery (scePowerGetBatteryLifePercent, scePowerIsLowBattery, read at most once a second): its charge, 0 to 100 (-1:
   none known, as a machine with none); 1 while it is plugged in (scePowerIsPowerOnline) or charging; and 1 while the
   system says it is low and it is not plugged in. KF4_BATTERY_TEST=N says N percent (low under 10), and with
   KF4_BATTERY_PLUGGED plugged in, for tests. */
int port_battery_percent(void);
int port_battery_plugged(void);
int port_battery_low(void);

const char *port_title_row_name(PortTitleRow row);
const char *port_title_row_value(PortTitleRow row);
/* by the player: the value `by` places on (1 or -1), in force at once and kept in settings.json */
void port_title_row_step(PortTitleRow row, int by);

/* A thin line down each side of the picture, while Screen Mode is the line chosen, to show how wide the picture is: the
   page says so each time it is drawn (brightness 0 to 128, its fade's), and the renderer draws it. Not asked for three
   vblanks, the lines are gone. */
void port_picture_edges_show(int brightness);
int port_picture_edges(void); /* (the renderer, once a vblank) */

/* ---- The buttons (a console's own Key Config page, game/key_page.c) ------------------------------------------
   In play the sticks walk, turn and look; every button but START (the pause) does one of these, and each does one.
   A button's value is the PS2 pad's bit the Vita reads it as (L and R as L1 and R1). */
typedef enum {
    PORT_ACTION_ATTACK,
    PORT_ACTION_MAGIC,
    PORT_ACTION_EVENT,
    PORT_ACTION_RUN,
    PORT_ACTION_QUICK_TURN,
    PORT_ACTION_MENU,
    PORT_ACTION_SHORTCUT_1, /* to _5: the shortcuts' slots, the fifth the game's own (Select) */
    PORT_ACTION_SHORTCUT_2,
    PORT_ACTION_SHORTCUT_3,
    PORT_ACTION_SHORTCUT_4,
    PORT_ACTION_SHORTCUT_5,
    PORT_ACTION_COUNT
} PortConsoleAction;

#define PORT_BUTTON_COUNT 11 /* the buttons there are to choose from: as many as the actions */
extern const unsigned short port_buttons[PORT_BUTTON_COUNT];
const char *port_button_name(unsigned short bit); /* "L", "Up", ... */

unsigned short port_action_button(PortConsoleAction action);
const char *port_action_name(PortConsoleAction action);
/* `action` to the next (step 1) or the one before (step -1) button; the action that had that button takes this
   one's */
void port_action_step(PortConsoleAction action, int step);
void port_actions_default(void);
int port_actions_are_default(void);
void port_actions_read(const void *object); /* settings.json's "vita_buttons" (a cJSON *) */
void port_actions_write(void *object);

/* ---- The loading screen (port/platform/console.c): while the game loads with nothing on the screen (the start, a save
   loaded or a new game begun, the way back to the title), the Idol of Sorrow's picture at the bottom right, its
   brightness rising and falling. The game says when (patched into main.c, title.c, game_loop.c, menu_screens.c);
   the renderer draws it each vblank, over the black, until the game draws again. */
void port_loading_begin(void);
void port_loading_end(void);
/* (the renderer, once a vblank) its brightness now, 0 to 128; -1: none */
int port_loading_brightness(void);
/* its picture, 256 x 128 RGBA bytes (a square, as the menus' models keep it), already over black; NULL: none */
const unsigned char *port_loading_picture(void);

/* (the Vita's renderer's thread, as the GS's vblank comes, before the renderer has it) what waits for the end of a frame */
void port_console_vblank(void);

/* The size of the HUD of the top left, in percent of the game's (settings.json's display "hud_size"; 100, on a console
   150 by default). Any thread. */
int port_hud_size(void);
void port_hud_size_set(int percent);
int port_hud_size_default(void);

#ifdef __cplusplus
}
#endif

#endif
