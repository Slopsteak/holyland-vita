/* console_controls.h: PC-only. A console's buttons in play (port/include/port/console.h's actions): the sticks walk,
   turn and look, and every button does one thing. Patched into player/player_update.c. */
#ifndef GAME_CONSOLE_CONTROLS_H
#define GAME_CONSOLE_CONTROLS_H

#include "common.h"

/* 1 while play takes its buttons this way: a console with twin-stick controls (a pad script has neither) */
int ConsoleControls_On(void);
/* The game's button settings from the console's (a save's own are read over them when it is loaded) */
void ConsoleControls_Apply(void);
/* Player_Update's buttons, as it reads them: the buttons of the actions the port does itself (Run, Quick Turn,
   the shortcuts) taken out, kept for ConsoleControls_Act; Run held is the action button held, as the game runs */
void ConsoleControls_Read(u16 *held, u16 *pressed);
/* the pad's own buttons less those (twin_stick_held's) */
u16 ConsoleControls_PadHeld(void);
/* After Player_Update has said what the pad may do this frame: the quick turn and the shortcuts. `pressed`: the
   game's presses it lets through */
void ConsoleControls_Act(u16 pressed);
/* the quick turn's part of this frame's turn (radians) */
f32 ConsoleControls_TurnStep(void);

#endif
