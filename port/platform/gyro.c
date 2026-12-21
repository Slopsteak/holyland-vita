/* Gyro aiming (port/include/port/gyro.h) */
#include "port/gyro.h"
#include "port/platform.h"

#ifdef __vita__
#include <psp2/motion.h>
#include <stdint.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#endif

static int aim_setting = 1;

int port_gyro_aim_setting(void) {
    return aim_setting;
}

void port_gyro_aim_set(int on) {
    aim_setting = on != 0;
}

#ifdef __vita__
/* The sensor's angular velocity (rad/s, about the console's own axes: x to the right, y up the screen, z out of it
   toward the player; turning the console left is +y, tilting its top back +x; that tilt looks down), taken once a game frame over the time
   since the frame before. Sampling starts at the first frame in play: the sensor runs all the while. */
static int started;     /* 1 sampling, -1 it could not start */
static uint64_t last_us; /* the reading of the frame before, while aiming (0: none) */
static int have_up;      /* up_y, up_z: which way is up, in the console's y and z, while aiming */
static double up_y, up_z;

int port_gyro_turn(int on, float *yaw, float *pitch) {
    SceMotionState state;
    double seconds;

    static int test = -1; /* KF4_GYRO_TEST=1: on under a pad script too, each turn written to the log */

    if (test < 0) {
        test = getenv("KF4_GYRO_TEST") != NULL && atoi(getenv("KF4_GYRO_TEST")) != 0;
    }
    *yaw = *pitch = 0.0f;
    if (!aim_setting || (port_options.input != NULL && !test)) {
        last_us = 0;
        return 0;
    }
    if (started == 0) {
        int result = sceMotionStartSampling();

        started = result >= 0 ? 1 : -1;
        if (started < 0) {
            fprintf(stderr, "[gyro] no sampling: 0x%08X\n", (unsigned)result);
        }
    }
    if (started < 0 || !on || sceMotionGetState(&state) < 0) {
        last_us = 0;
        return 0;
    }
    if (last_us == 0) {
        have_up = 0;
    }
    if (last_us == 0 || state.hostTimestamp <= last_us) {
        last_us = state.hostTimestamp;
        return 0;
    }
    seconds = (double)(state.hostTimestamp - last_us) / 1e6;
    last_us = state.hostTimestamp;
    if (seconds > 0.1) {
        seconds = 0.1; /* (a frame held up: no lurch) */
    }
    {
        /* Turning left and right is about the world's up, not the console's own y: a Vita is held tipped back, and
           turning the body then turns it about y and z both. Up is against gravity (the accelerometer's reading,
           smoothed over a few frames), taken in the plane of y and z, as the tilt up and down is about x. */
        const SceFVector3 w = state.angularVelocity, a = state.acceleration;
        double length, turn;

        if (!have_up) {
            up_y = -a.y;
            up_z = -a.z;
            have_up = 1;
        } else {
            up_y += (-a.y - up_y) * 0.2;
            up_z += (-a.z - up_z) * 0.2;
        }
        length = sqrt(up_y * up_y + up_z * up_z);
        turn = length > 0.3 ? (w.y * up_y + w.z * up_z) / length : w.y;
        *yaw = (float)(-turn * seconds);
        *pitch = (float)(w.x * seconds); /* (tilting the top back looks down: the player's choice, 2026-12-20) */
    }
    if (test) {
        fprintf(stderr, "[gyro] %.1f ms: yaw %+.5f pitch %+.5f (rad/s %+.4f %+.4f %+.4f; g %+.3f %+.3f %+.3f)\n", seconds * 1000.0, *yaw, *pitch,
                state.angularVelocity.x, state.angularVelocity.y, state.angularVelocity.z, state.acceleration.x,
                state.acceleration.y, state.acceleration.z);
    }
    return *yaw != 0.0f || *pitch != 0.0f;
}
#else
int port_gyro_turn(int on, float *yaw, float *pitch) {
    (void)on;
    *yaw = *pitch = 0.0f;
    return 0;
}
#endif
