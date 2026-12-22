/* console_controls.c: PC-only. A console's buttons in play (game/console_controls.h).

   The game's own actions (Attack, Magic, Event, Menu, Shortcut 5 as the game's shortcut, and START's pause) keep
   being read as the game reads them, from its button settings, which are set to the console's buttons: its other
   screens (talking, the pause) read them too. The walking, turning and looking buttons are given to the sticks
   (twin_stick_held); where an action has one of their usual buttons, they take one no button has, so a button
   never both walks and acts. Run, Quick Turn and Shortcuts 1 to 4 the port does itself. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "core/game.h"
#include "input/pad.h"
#include "effect/effect.h"
#include "item/item.h"
#include "player/player.h"
#include "port/console.h"
#include "port/hands.h"
#include "port/platform.h"
#include "port/twin_stick.h"
#include "console_controls.h"
#include "shortcuts_hud.h"

extern GameStatus game_status;
extern PlayerState player_state;
extern u8 item_counts[ITEM_COUNT];
extern FxTableEntry fx_table[];
extern u16 forward_button, back_button, turn_right_button, turn_left_button, step_right_button, step_left_button;
extern u16 look_down_button, look_up_button, attack_button, magic_button, action_button, menu_button;
extern u16 shortcut_button, pause_button;
void Player_CastMagic(s32);

#define PAD_START_BIT 0x0008
#define TURN_FRAMES 9 /* the quick turn: half a turn in this many game frames */

static u16 own_buttons; /* the buttons of the actions the port does */
static u16 own_pressed;
static int run_held;
static int turn_frame = -1; /* the quick turn's frame, -1: none */
static int turn_frames;     /* its length: TURN_FRAMES, twice that if it began slowed */

/* Slowed (the ailment PlayerState.timed_flags[4]): Player_Move halves every turn, the quick turn's step with it */
static int slowed(void) {
    return (u16)player_state.timed_flags[4] != 0;
}

/* On a ladder (Ladder_Start's status bit 36): the game turns the player to face it and holds the turn there, so
   no quick turn starts or goes on */
static int on_ladder(void) {
    return (int)(player_state.status_bits >> 36) & 1;
}

int ConsoleControls_On(void) {
    return port_console() && port_twin_stick_on();
}

void ConsoleControls_Apply(void) {
    /* the moving buttons' own, in the order the game's defaults give them, then the ones no Vita button has */
    static const u16 usual[8] = {0x0010, 0x0040, 0x0020, 0x0080, 0x0800, 0x0400, 0x0100, 0x0200};
    static const u16 spare[] = {0x0002, 0x0004, 0x0100, 0x0200, 0x0010, 0x0040, 0x0020, 0x0080, 0x0800, 0x0400};
    u16 *const moving[8] = {&forward_button,    &back_button,      &turn_right_button, &turn_left_button,
                            &step_right_button, &step_left_button, &look_down_button,  &look_up_button};
    u16 taken;
    int i, j;

    attack_button = port_action_button(PORT_ACTION_ATTACK);
    magic_button = port_action_button(PORT_ACTION_MAGIC);
    action_button = port_action_button(PORT_ACTION_EVENT);
    menu_button = port_action_button(PORT_ACTION_MENU);
    shortcut_button = port_action_button(PORT_ACTION_SHORTCUT_5);
    pause_button = PAD_START_BIT;
    taken = attack_button | magic_button | action_button | menu_button | shortcut_button | pause_button;
    for (i = 0; i < 8; i++) {
        u16 bit = usual[i];

        for (j = 0; (bit & taken) && j < (int)(sizeof(spare) / sizeof(spare[0])); j++) {
            bit = spare[j];
        }
        *moving[i] = bit;
        taken |= bit;
    }
    own_buttons = port_action_button(PORT_ACTION_RUN) | port_action_button(PORT_ACTION_QUICK_TURN) |
                  port_action_button(PORT_ACTION_SHORTCUT_1) | port_action_button(PORT_ACTION_SHORTCUT_2) |
                  port_action_button(PORT_ACTION_SHORTCUT_3) | port_action_button(PORT_ACTION_SHORTCUT_4);
}

void ConsoleControls_Read(u16 *held, u16 *pressed) {
    PadReport *report = Pad_GetReport(0, 0);

    ConsoleControls_Apply();
    own_pressed = report->pressed & own_buttons;
    run_held = (report->held & port_action_button(PORT_ACTION_RUN)) != 0;
    *held &= ~own_buttons;
    *pressed &= ~own_buttons;
    /* (Event is a press: held, it is the run) */
    *held = run_held ? (*held | action_button) : (*held & ~action_button);
}

u16 ConsoleControls_PadHeld(void) {
    return Pad_GetReport(0, 0)->held & ~own_buttons;
}

/* As the game's own shortcut is used (Player_Update) */
static void use(int value) {
    int number = HOTKEY_NUMBER(value);

    switch (HOTKEY_TYPE(value)) {
    case HOTKEY_ITEM:
        if (number != 0 && item_counts[number] != 0) {
            game_status.item_to_use = number;
            game_status.bit6 = TRUE;
        }
        break;
    case HOTKEY_SPELL:
        if (player_state.magic_gauge >= 5000 && player_state.mp_now >= fx_table[number].mp_cost) {
            Player_CastMagic(number);
        }
        break;
    }
}

void ConsoleControls_Act(u16 pressed) {
    static const PortConsoleAction shortcuts[4] = {PORT_ACTION_SHORTCUT_1, PORT_ACTION_SHORTCUT_2, PORT_ACTION_SHORTCUT_3,
                                            PORT_ACTION_SHORTCUT_4};
    u16 own = own_pressed;
    int i;

    own_pressed = 0;
    /* (Player_Update's own conditions for any press) */
    if (game_status.player_control == 0 || (game_status.update_hold_flags & 1) || player_state.death_timer != 0) {
        turn_frame = -1;
        return;
    }
    if ((own & port_action_button(PORT_ACTION_QUICK_TURN)) && turn_frame < 0 && (u16)player_state.timed_flags[1] == 0 &&
        !on_ladder()) {
        turn_frame = 0;
        turn_frames = slowed() ? TURN_FRAMES * 2 : TURN_FRAMES; /* (slowed: as far, half as fast) */
    }
    /* (and the game's shortcut's) */
    if (game_status.bit6 || game_status.item_use_cooldown > 0 || game_status.bit2 || game_status.bit3 || game_status.bit4 ||
        ((attack_button | magic_button | action_button | menu_button) & pressed)) {
        return;
    }
    if (pressed & shortcut_button) {
        ShortcutsHud_Used(4); /* (the game's own: Player_Update uses it) */
    }
    for (i = 0; i < 4; i++) {
        if (own & port_action_button(shortcuts[i])) {
            ShortcutsHud_Used(i);
            use(port_hands_state.hands[HAND_HOTKEY].slots[i]);
            break;
        }
    }
}

/* smoothstep: slow at either end */
static f32 eased(f32 t) {
    return t * t * (3.0f - 2.0f * t);
}

/* (KF4_TURN_LOG=1: each quick turn's length and how far it turned, in the log) */
static void log_turn(int start) {
    static int pending, frames;
    static f32 from;
    static int on = -1;

    if (on < 0) {
        on = getenv("KF4_TURN_LOG") != NULL;
    }
    if (!on) {
        return;
    }
    if (start) {
        pending = 1;
        frames = turn_frames;
        from = player_state.rotation.y;
    } else if (pending && turn_frame < 0) {
        f32 turned = fmodf(fabsf(player_state.rotation.y - from), 2.0f * 3.14159265f);

        pending = 0;
        port_event("quick turn: %d frames%s, turned %.1f degrees", frames, slowed() ? " (slowed)" : "",
                   turned * 180.0f / 3.14159265f);
    }
}

f32 ConsoleControls_TurnStep(void) {
    f32 step;

    if (turn_frame >= 0 && on_ladder()) {
        turn_frame = -1;
    }
    log_turn(turn_frame == 0);
    if (turn_frame < 0) {
        return 0.0f;
    }
    step = 3.14159265f * (eased((f32)(turn_frame + 1) / turn_frames) - eased((f32)turn_frame / turn_frames));
    if (slowed()) {
        step *= 2.0f; /* (Player_Move halves it again) */
    }
    if (++turn_frame >= turn_frames) {
        turn_frame = -1;
    }
    return step;
}
