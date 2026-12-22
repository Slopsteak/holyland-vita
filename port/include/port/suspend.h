/* Suspend and Resume (port/platform/suspend.c): the System menu's Suspend line keeps the whole game as it is (a quick
   save, suspend.kf4quick in the data folder, and its exact state beside it, suspend.kf4state) and leaves for the title;
   the title's RESUME, first while they are there, brings it back, paused, and removes them. A build that cannot load
   the state (an update since) loads the quick save instead: the progress, the world as a save point's load has it. */
#ifndef PORT_SUSPEND_H
#define PORT_SUSPEND_H

#ifdef __cplusplus
extern "C" {
#endif

/* The System menu shows Suspend (the PS Vita; KF4_SUSPEND=1 anywhere, for tests) */
int port_suspend_shown(void);
/* A suspended game is waiting (the title's RESUME) */
int port_suspend_waiting(void);
/* The quick save's path (the game writes it: game/quicksave.c's Quick_SaveSuspend asks for it here) */
const char *port_suspend_quick_path(void);
/* (after the game wrote the quick save) its exact state taken at the next vblank: 0 when the quick save is not there */
int port_suspend_begin(void);
/* What the Suspend line does this frame while it waits: 0 wait, 1 leave for the title (the state is written, or it
   could not be: the quick save holds the progress), 2 this is the game brought back (Resume): end the menu */
int port_suspend_step(void);
/* The title's RESUME: asks for the quick save's load (game/quicksave.c), which takes the exact state when this build can */
void port_suspend_resume(void);
/* (GameLoop_UpdatePause, in play) 1 once after a resume: the game pauses as its pause button pauses it, on the first
   frame back; the suspended game's files are removed then */
int port_suspend_take_pause(void);

#ifdef __cplusplus
}
#endif

#endif
