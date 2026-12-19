/* A played session, kept and played again (port/platform/session.c; docs/port/VITA.md, "A recorded session").

   The System menu's Extras page has Record Session on a Vita. Turned on, the game is quick saved into a new folder and
   loaded from there at once, so that what is recorded starts from what the folder holds; from the first vblank of play
   on, what the pad sends and where the player is are kept, until it is turned off or the game is closed.
   --session FOLDER plays it again, on any build: the same start, the same input at the same vblanks, the player put
   where they were then (the enemies' ways may differ a little, and push them elsewhere). The program ends with it. */
#ifndef PORT_SESSION_H
#define PORT_SESSION_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* (the command line, before the settings) --session FOLDER */
void port_session_play(const char *folder);
/* 1: a session is being played again */
int port_session_playing(void);
/* (the Extras page) starts or ends a recording */
void port_session_record(int on);
/* (the kernel, each vblank; after the quick saves' own) */
void port_session_vblank(void);
/* (port/platform/quicksave.c) the first vblank of play after a quick load */
void port_session_placed(void);
/* (game/quicksave.c, once a game frame of play) where the player is, of which map: kept, or put back as it was kept */
void port_session_frame(int map, float position[3], float rotation[3]);
/* The vblank the session's own count starts from; 0 with no session. *begun: 1 once it runs. */
uint64_t port_session_base(int *begun);
/* 1: one is asked for and has not begun: its start is being saved or loaded (any thread) */
int port_session_waiting(void);
/* The folder being recorded into, NULL when none is (any thread) */
const char *port_session_folder(void);

#ifdef __cplusplus
}
#endif

#endif
