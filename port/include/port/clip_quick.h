/* A quick look at a block of a map model's vertices, before ModelScreen_CutClippedTriangles (model/model_screen.c)
   projects every one of them to find triangles that cross the edge of what the GS can draw: 1 when no triangle of the
   block can need cutting up. 32-bit ARM (a PS Vita), where that search took 7.6 ms of each vblank at map 9.

   It projects the vertices in NEON, which rounds otherwise than VU0 does, and knows how far off it can be (`error`
   below, several times the sum of both ways' roundings): it says 1 only when, whatever the exact values, all
   the vertices are in the GS's range, or all are out of it on one side, or all are beyond one side of the screen and one
   side of the window. Anything closer is left to the exact search. With KF4_VU_FLOAT_CHECK the exact search always runs, and
   a cut in a block this said 1 for ends the program. */
#ifndef PORT_CLIP_QUICK_H
#define PORT_CLIP_QUICK_H

#if defined(__arm__) && defined(__ARM_NEON)
#include <arm_neon.h>
#define CLIP_QUICK 1

typedef struct {
    float32x4_t row[4];       /* the matrix to the screen */
    float error[4];           /* how far off x, y, z and w can be, for any 16-bit vertex */
    float low[2][2], high[2][2]; /* the screen's, then the window's, x and y: beyond a side below low or above high */
} ClipQuick;

static inline void ClipQuick_Start(ClipQuick *quick, const float matrix[16], const int window[4]) {
    int i;

    for (i = 0; i < 4; i++) {
        quick->row[i] = vld1q_f32(matrix + 4 * i);
        quick->error[i] = 2.2e-6f * ((__builtin_fabsf(matrix[i]) + __builtin_fabsf(matrix[4 + i]) +
                                      __builtin_fabsf(matrix[8 + i])) * 32768.0f + __builtin_fabsf(matrix[12 + i]));
    }
    quick->low[0][0] = 0x6C00 / 16.0f; /* (12.4 fixed point, as CLIP_SIDES compares it) */
    quick->low[0][1] = 0x7200 / 16.0f;
    quick->high[0][0] = 0x9401 / 16.0f;
    quick->high[0][1] = 0x8E01 / 16.0f;
    quick->low[1][0] = (float)window[0] / 16.0f;
    quick->low[1][1] = (float)window[2] / 16.0f;
    quick->high[1][0] = ((float)window[1] + 1.0f) / 16.0f;
    quick->high[1][1] = ((float)window[3] + 1.0f) / 16.0f;
}

/* `vertices`: `stride` bytes apart, each starting with x, y and z in 16 bits. The loop only finds the block's least and
   greatest values: GCC makes scalar code of NEON's float comparisons. */
static inline int ClipQuick_NothingToCut(const ClipQuick *quick, const void *vertices, int stride, int count) {
    static const float in_high[3] = {4095.9f, 4095.9f, 65534.9f}, out_high[3] = {4096.1f, 4096.1f, 65535.2f};
    const float32x4_t row0 = quick->row[0], row1 = quick->row[1], row2 = quick->row[2], row3 = quick->row[3];
    const unsigned char *vertex = vertices;
    float32x4_t least = vdupq_n_f32(1.0e38f), greatest = vdupq_n_f32(-1.0e38f);
    float32x2_t nearest = vdup_n_f32(1.0e38f); /* |w| */
    float lo[4], hi[4], w, inverse;
    int i, in = 1, out = 0, beyond[2] = {0, 0};

    if (count <= 0) {
        return 0;
    }
    for (i = 0; i < count; i++, vertex += stride) {
        float32x4_t v = vcvtq_f32_s32(vmovl_s16(vld1_s16((const int16_t *)(const void *)vertex)));
        float32x4_t p;
        float32x2_t r, vw;

        p = vmlaq_lane_f32(row3, row0, vget_low_f32(v), 0);
        p = vmlaq_lane_f32(p, row1, vget_low_f32(v), 1);
        p = vmlaq_lane_f32(p, row2, vget_high_f32(v), 0);
        vw = vdup_lane_f32(vget_high_f32(p), 1);
        nearest = vmin_f32(nearest, vabs_f32(vw));
        r = vrecpe_f32(vw);
        r = vmul_f32(r, vrecps_f32(vw, r));
        r = vmul_f32(r, vrecps_f32(vw, r));
        p = vmulq_lane_f32(p, r, 0);
        least = vminq_f32(least, p);
        greatest = vmaxq_f32(greatest, p);
    }
    w = vget_lane_f32(nearest, 0);
    if (!(w > 64.0f * quick->error[3])) { /* too near the eye's plane for the bound below (or not a number) */
        return 0;
    }
    inverse = 1.1f / w;
    vst1q_f32(lo, least);
    vst1q_f32(hi, greatest);
    for (i = 0; i < 3; i++) {
        /* (the value's error + the result * w's error) / |w|, at their most, and the roundings after */
        float size = -lo[i] > hi[i] ? -lo[i] : hi[i];
        float error = (quick->error[i] + size * quick->error[3]) * inverse + size * 4.0e-6f;
        float low = lo[i] - error, high = hi[i] + error;

        if (!(low < 1.0e30f && high > -1.0e30f)) {
            return 0;
        }
        /* in range: below 0 is out of it too, x and y by their high bits, z because it is read unsigned */
        in &= low >= 0.0f && high < in_high[i];
        out |= high < -0.1f || low > out_high[i];
        if (i < 2) {
            beyond[0] |= high < quick->low[0][i] || low > quick->high[0][i];
            beyond[1] |= high < quick->low[1][i] || low > quick->high[1][i];
        }
    }
    return in || out || (beyond[0] && beyond[1]);
}
#endif

#endif
