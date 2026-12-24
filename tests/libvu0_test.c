/* libvu0's rotations and the batched transform (port/math/libvu0.c, port/include/port/vu_float.h) against the long way,
   bit for bit: the rotation with its zeros and ones multiplied out, and one vector at a time. */
#include <stdio.h>

#include "../port/math/libvu0.c"
#include "port/platform.h"

static int bad;

static uint32_t next(void) {
    static uint64_t x = 88172645463325252ull;

    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return (uint32_t)(x >> 16);
}

/* a float of a game's size, a zero of either sign, or now and then anything at all */
static float value(void) {
    uint32_t kind = next() % 64;

    if (kind < 16) {
        return vu_float_from_bits(next() & 0x80000000u);
    }
    if (kind == 16) {
        return vu_float_from_bits(next());
    }
    if (kind == 17) { /* a denormal, or about the size a matrix may have in turn_by_zero and rotate (2^62) */
        return vu_float_from_bits((next() & 0x807FFFFFu) | (next() & 1 ? 0u : (188u + next() % 2u) << 23));
    }
    return vu_float_from_bits((next() & 0x807FFFFFu) | (100u + next() % 50u) << 23);
}

static float angle_of(int i) {
    switch (i % 8) {
    case 0:
        return 0.0f;
    case 1:
        return vu_float_from_bits(0x80000000u);
    case 2:
        return vu_float_from_bits(0x40490FDBu ^ (next() & 0x80000003u)); /* about pi */
    case 3:
        return vu_float_from_bits(0x3FC90FDBu ^ (next() & 0x80000003u)); /* about a quarter turn */
    case 4:
        return vu_float_from_bits(next()); /* anything */
    default:
        return ((int32_t)next() % 4000000) * 1e-6f * (next() & 1 ? 1.0f : 0.001f);
    }
}

static void same(const char *what, const void *got, const void *want, int words, int n) {
    if (memcmp(got, want, (size_t)words * 4) != 0 && bad++ < 20) {
        int i;

        printf("%s, case %d:\n", what, n);
        for (i = 0; i < words; i++) {
            printf("  %08X %08X%s\n", ((const uint32_t *)got)[i], ((const uint32_t *)want)[i],
                   ((const uint32_t *)got)[i] != ((const uint32_t *)want)[i] ? " *" : "");
        }
    }
}

/* The vector functions against single operations (port/include/port/vu_float.h's own test has those) */
static void vectors(int n) {
    Mat m, got, want;
    Vec a, b, r;
    float q, t;
    int i;

    for (i = 0; i < 16; i++) {
        m[0][i] = value();
    }
    memcpy(a, m[0], sizeof(a));
    memcpy(b, m[1], sizeof(b));
    q = n % 2 ? 1.0f : value();
    t = Vu_FDiv(1.0f, q);
    for (i = 0; i < 3; i++) {
        r[i] = Vu_FMul(a[i], t);
    }
    r[3] = a[3];
    sceVu0DivVectorXYZ(got[0], a, q);
    same("sceVu0DivVectorXYZ", got[0], r, 4, n);
    memcpy(got[1], a, 16);
    sceVu0DivVectorXYZ(got[1], got[1], q);
    same("sceVu0DivVectorXYZ in place", got[1], r, 4, n);
    r[3] = Vu_FMul(a[3], t);
    sceVu0DivVector(got[0], a, q);
    same("sceVu0DivVector", got[0], r, 4, n);
    for (i = 0; i < 4; i++) {
        want[0][i] = Vu_FAdd(a[i], b[i]);
        want[1][i] = Vu_FSub(a[i], b[i]);
        want[2][i] = Vu_FMul(a[i], b[i]);
        want[3][i] = Vu_FMul(a[i], q);
    }
    sceVu0AddVector(got[0], a, b);
    sceVu0SubVector(got[1], a, b);
    sceVu0MulVector(got[2], a, b);
    sceVu0ScaleVector(got[3], a, q);
    same("the four vector operations", got, want, 16, n);
    want[3][3] = a[3];
    sceVu0ScaleVectorXYZ(got[3], a, q);
    same("sceVu0ScaleVectorXYZ", got[3], want[3], 4, n);
    t = Vu_FAdd(Vu_FAdd(Vu_FMul(a[0], b[0]), Vu_FMul(a[1], b[1])), Vu_FMul(a[2], b[2]));
    q = sceVu0InnerProduct(a, b);
    same("sceVu0InnerProduct", &q, &t, 1, n);
    r[0] = Vu_FSub(Vu_FMul(a[1], b[2]), Vu_FMul(b[1], a[2]));
    r[1] = Vu_FSub(Vu_FMul(a[2], b[0]), Vu_FMul(b[2], a[0]));
    r[2] = Vu_FSub(Vu_FMul(a[0], b[1]), Vu_FMul(b[0], a[1]));
    r[3] = 0.0f;
    sceVu0OuterProduct(got[0], a, b);
    same("sceVu0OuterProduct", got[0], r, 4, n);
    t = Vu_FAdd(Vu_FAdd(Vu_FMul(a[0], a[0]), Vu_FMul(a[1], a[1])), Vu_FMul(a[2], a[2]));
    t = Vu_FDiv(1.0f, Vu_FAdd(0.0f, Vu_FSqrt(t)));
    for (i = 0; i < 3; i++) {
        r[i] = Vu_FMul(a[i], t);
    }
    sceVu0Normalize(got[0], a);
    same("sceVu0Normalize", got[0], r, 4, n);
    memcpy(want, m, sizeof(want));
    for (i = 0; i < 3; i++) {
        want[3][i] = Vu_FAdd(m[3][i], a[i]);
    }
    sceVu0TransMatrix(got, m, a);
    same("sceVu0TransMatrix", got, want, 16, n);
    sceVu0TransMatrix(m, m, a);
    same("sceVu0TransMatrix in place", m, want, 16, n);
}

int main(void) {
    static float in[40 * 4], out[40 * 4], want[40 * 4];
    uint32_t saved = port_host_float_begin();
    int n, i;

#ifdef KF4_EE_FLOAT_MODE
    __asm__ volatile("vmsr fpscr, %0" : : "r"(PORT_MXCSR_EE));
#endif
    for (n = 0; n < 400000; n++) {
        float angle = angle_of(n), c, s, c2, s2;
        int axis = n / 8 % 3;
        Mat src, got, exact;

        for (i = 0; i < 16; i++) {
            src[0][i] = value();
        }
        if (n % 16 != 15) {
            src[0][3] = src[1][3] = src[2][3] = src[3][0] = src[3][1] = src[3][2] = 0.0f;
            src[3][3] = 1.0f;
        }
        if (n % 5 == 0) { /* a part's first: a scale only */
            src[0][1] = src[0][2] = src[1][0] = src[1][2] = src[2][0] = src[2][1] = 0.0f;
        }
        ecossin(angle, &c, &s);
        ecossin_any(angle, &c2, &s2);
        same("the cosine", &c, &c2, 1, n);
        same("the sine", &s, &s2, 1, n);
        rotate_any(exact, src, axis, c2, s2);
        rotate(got, src, axis, angle);
        same("a rotation", got, exact, 16, n);
        rotate(src, src, axis, angle);
        same("a rotation in place", src, exact, 16, n);
    }
    for (n = 0; n < 1000000; n++) {
        vectors(n);
    }
    for (n = 0; n < 200000; n++) {
        int count = 1 + (int)(next() % 9);
        Mat m;
        Vec acc, acc2;

        for (i = 0; i < 16; i++) {
            m[0][i] = n % 3 ? ((int32_t)next()) * 1e-7f : value();
        }
        for (i = 0; i < count * 4; i++) {
            in[i] = n % 3 ? ((int32_t)next()) * 1e-5f : value();
        }
        for (i = 0; i < count; i++) {
            vu_float_transform_lanes(want + i * 4, acc2, m[0], in + i * 4);
        }
        memset(out, 0x55, sizeof(out));
        Vu_FTransformRows(out, acc, m[0], in, count);
        same("rows", out, want, count * 4, n);
        same("the rows' acc", acc, acc2, 4, n);
        if (((uint32_t *)out)[count * 4] != 0x55555555u) {
            bad++;
            printf("rows: written past the last\n");
        }
        Vu_FTransformRows(in, acc, m[0], in, count);
        same("rows in place", in, want, count * 4, n);
    }
    port_host_float_end(saved);
    printf(bad ? "%d differ\n" : "the same\n", bad);
    return bad != 0;
}
