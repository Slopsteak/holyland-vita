/* What is known to be out of reach without a square root (port/include/port/reach.h) against the game's comparison:
   never known when the comparison says otherwise, whatever the numbers, and known for nearly all that are far off. */
#include "port/reach.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "port/platform.h"
#include "port/vu_float.h"

static uint32_t next(void) {
    static uint64_t x = 88172645463325252ull;

    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return (uint32_t)(x >> 16);
}

/* a place on a map; now and then a tiny number, or anything at all */
static float place(void) {
    uint32_t kind = next() % 64;

    if (kind == 0) {
        return vu_float_from_bits(next());
    }
    if (kind == 1) {
        return vu_float_from_bits((next() & 0x807FFFFFu) | (next() % 64u) << 23);
    }
    return (float)((int32_t)next() / 65536) * (kind < 8 ? 0.001f : 1.0f);
}

int main(void) {
    static const float nudges[4] = {1.0f, 1.0000001f, 1.00001f, 1.0001f};
    int bad = 0, known = 0, far_off = 0;
    int n;

    port_host_float_end(PORT_MXCSR_EE); /* (the game's) */
    for (n = 0; n < 4000000; n++) {
        float a[4] = {place(), place(), place(), 1.0f};
        float b[4] = {place(), place(), place(), 1.0f};
        float reach = (float)(next() % 3000);
        float radius = (float)(next() % 1000) * 0.5f;
        float x, y, z, distance, flat;
        int beyond;

        if (n % 4 == 0) { /* as far off as the reach, or a hair more or less */
            b[2] = a[2] + (n % 8 == 0 ? 0.0f : (float)(next() % 100) * 0.01f);
            b[0] = a[0] + (reach * nudges[next() % 4]) * (next() & 1 ? 1.0f : -1.0f);
        } else if (n % 4 == 1) {
            b[0] = a[0];
            b[1] = a[1];
            b[2] = a[2] + (reach + radius) * nudges[next() % 4];
        } else if (n % 64 == 2) {
            reach = vu_float_from_bits(next());
            radius = vu_float_from_bits(next());
        }
        /* EntityMath_DistanceXZ, and the comparison of EntityCollision_WalkAgainstObjects */
        flat = Vu_FDistanceXZ(a, b);
        beyond = port_beyond_reach_xz(reach, a, b);
        if (beyond && !(reach < flat)) {
            if (bad++ < 10) {
                printf("reach %a, distance %a: said to be beyond it\n", reach, flat);
            }
        }
        if (flat > 2.0f * reach + 1.0f && flat < 1.0e6f && reach < 1.0e6f) {
            far_off++;
            known += beyond;
        }
        /* LinkedPoint_FindHitsForModel */
        x = Vu_FSub(a[0], b[0]);
        y = Vu_FSub(a[1], b[1]);
        z = Vu_FSub(a[2], b[2]);
        distance = sqrtf(x * x + y * y + z * z);
        if (port_beyond_reaches(radius, reach, a, b) && distance - radius <= reach) {
            if (bad++ < 10) {
                printf("radius %a, reach %a, distance %a: said to be beyond them\n", radius, reach, distance);
            }
        }
    }
    port_host_float_end(PORT_MXCSR_HOST);
    printf("%d of %d that are far off known without a root; %d wrong\n", known, far_off, bad);
    return bad != 0 || known < far_off - far_off / 8;
}
