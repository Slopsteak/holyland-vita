/* The Extras page of the game's own System menu (game/extras.c): switches for a machine with no player menu of the
   port's (the PS Vita; a PC has F1). Kept in settings.json's "extras".

   - Performance overlay: the Vita's counts on the screen (docs/port/VITA.md, "The counts on the screen"); on a PC, for
     trying the page there, the frame-rate counter.
   - Invincibility: hits, falls and poison hurt as they do, but never take the last HP. (Not --invincible, port_invincible
     in port/host.h, with which nothing is lost at all.)
   - One-hit kills: whatever the player's weapon hits dies, people apart.
   - Unseen: no enemy notices the player (port_enemies_ignore, port/cinematic.h).
   - Record Session (a Vita's, never kept): the play from here on and each frame's times, to play it again on another
     build (port/include/port/session.h). */
#ifndef PORT_EXTRAS_H
#define PORT_EXTRAS_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PORT_EXTRA_PERFORMANCE,
    PORT_EXTRA_INVINCIBILITY,
    PORT_EXTRA_ONE_HIT_KILLS,
    PORT_EXTRA_UNSEEN,
    PORT_EXTRA_COUNT, /* (those kept in settings.json) */
    PORT_EXTRA_RECORD = PORT_EXTRA_COUNT, /* a Vita's: each vblank's times into a file, for this run only */
    PORT_EXTRA_ALL
} PortExtra;

/* 1 where the System menu has the page: a Vita; KF4_SYSTEM_EXTRAS=1 anywhere, =0 nowhere */
int port_extras_shown(void);
/* (any thread) the switch as it is now */
int port_extra(PortExtra which);
/* for this run only */
void port_extra_set(PortExtra which, int on);
/* (the start, after the settings) for tests: KF4_EXTRAS=performance,invincibility,one_hit,unseen,record (any of them) and KF4_VITA_HUD=1,
   which is the first, on for this run */
void port_extras_start(void);
/* by the player, on the page: kept in settings.json */
void port_extra_choose(PortExtra which, int on);

#ifdef __cplusplus
}
#endif

#endif
