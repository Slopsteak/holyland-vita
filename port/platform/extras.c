/* The Extras page's switches (port/include/port/extras.h) */
#include <stdlib.h>
#include <string.h>

#include "port/cinematic.h"
#include "port/console.h"
#include "port/extras.h"
#include "port/platform.h"
#include "port/session.h"
#include "port/settings.h"

static int switches[PORT_EXTRA_ALL]; /* (written by the game's thread, read by the renderer's) */

int port_extras_shown(void) {
    static int shown = -1;

    if (shown < 0) {
        const char *asked = getenv("KF4_SYSTEM_EXTRAS");

        shown = asked != NULL ? atoi(asked) != 0 : port_console();
    }
    return shown;
}

int port_extra(PortExtra which) {
    return __atomic_load_n(&switches[which], __ATOMIC_RELAXED);
}

void port_extra_set(PortExtra which, int on) {
    __atomic_store_n(&switches[which], on != 0, __ATOMIC_RELAXED);
    if (which == PORT_EXTRA_UNSEEN) {
        port_enemies_ignore_set(on);
    }
#ifndef __vita__
    if (which == PORT_EXTRA_PERFORMANCE && port_extras_shown()) {
        __atomic_store_n(&port_options.show_fps, on != 0, __ATOMIC_RELAXED);
    }
#endif
}

void port_extras_start(void) {
    const char *on = getenv("KF4_EXTRAS");
    const char *counts = getenv("KF4_VITA_HUD");

    if (counts != NULL && atoi(counts) != 0) {
        port_extra_set(PORT_EXTRA_PERFORMANCE, 1);
    }
    if (on != NULL) {
        static const char *const names[PORT_EXTRA_ALL] = {"performance", "invincibility", "one_hit", "unseen", "record"};
        int i;

        for (i = 0; i < PORT_EXTRA_ALL; i++) {
            if (strstr(on, names[i]) != NULL) {
                port_extra_set((PortExtra)i, 1);
            }
        }
    }
}

void port_extra_choose(PortExtra which, int on) {
    port_extra_set(which, on);
    if (which == PORT_EXTRA_RECORD) {
        port_session_record(on);
    }
    if (which >= PORT_EXTRA_COUNT) {
        return; /* (for this run only: a recording is never started by itself) */
    }
    port_settings.extras[which] = on != 0;
    port_settings_changed();
    port_settings_save(); /* (now: nothing polls for it on a Vita, where the player leaves by the home button) */
}
