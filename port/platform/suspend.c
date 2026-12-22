/* Suspend and Resume (port/include/port/suspend.h).

   The exact state is the whole game, this file's variables not among them (they are the host's: outside the markers of
   port/platform/state_begin.c and state_end.c). It is taken at the vblank after the Suspend line was chosen, so the
   game it brings back is the one in the System menu waiting for it to be written; `phase` then says it is the game
   brought back, and the menu ends instead of leaving for the title. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "port/platform.h"
#include "port/quicksave.h"
#include "port/savestate.h"
#include "port/settings.h"
#include "port/suspend.h"

enum { NONE, SAVING, RESUMING };
static int phase;
static int pause_wanted;
static char quick[1100], state[1100];

static void make_paths(void) {
    snprintf(quick, sizeof(quick), "%s/suspend.kf4quick", port_data_dir());
    snprintf(state, sizeof(state), "%s/suspend.kf4state", port_data_dir());
}

int port_suspend_shown(void) {
#ifdef __vita__
    return 1;
#else
    const char *v = getenv("KF4_SUSPEND");
    return v != NULL && strcmp(v, "1") == 0;
#endif
}

int port_suspend_waiting(void) {
    PortQuickInfo info;

    make_paths();
    return port_quick_file_info(quick, &info);
}

const char *port_suspend_quick_path(void) {
    make_paths();
    return quick;
}

int port_suspend_begin(void) {
    PortQuickInfo info;

    make_paths();
    if (!port_quick_file_info(quick, &info)) {
        port_event("suspend: the quick save was not written");
        phase = NONE;
        return 0;
    }
    port_state_request_save_file(state);
    phase = SAVING;
    port_event("suspend: quick save written, the state asked for");
    return 1;
}

int port_suspend_step(void) {
    int saving;

    if (phase == RESUMING) {
        phase = NONE;
        port_event("suspend: the suspended game is back");
        return 2;
    }
    if (phase != SAVING) {
        return 1; /* (nothing waited for: as written) */
    }
    saving = port_state_saving();
    if (saving > 0) {
        return 0;
    }
    phase = NONE;
    port_event(saving == 0 ? "suspend: the state written" : "suspend: the state could not be written; the quick save holds the game");
    return 1;
}

void port_suspend_resume(void) {
    make_paths();
    phase = RESUMING;
    pause_wanted = 1;
    port_quick_request_load_file(quick);
    port_event("resume: %s asked for", quick);
}

int port_suspend_take_pause(void) {
    if (!pause_wanted) {
        return 0;
    }
    pause_wanted = 0;
    phase = NONE;
    make_paths();
    remove(state);
    remove(quick);
    port_event("resume: paused; the suspended game's files removed");
    return 1;
}
