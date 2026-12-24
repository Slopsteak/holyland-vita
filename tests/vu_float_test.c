/* The VU's float maths by 32-bit ARM's float unit (port/include/port/vu_float.h, VU_FLOAT_HOST) against the exact
   way: random operands, and every pair of the values at the edges (zeros, denormals, the smallest and largest floats,
   exponent 255, which the VU has as an ordinary number). */
#include <stdio.h>

#include "port/platform.h"
#include "port/vu_float.h"

#if !VU_FLOAT_HOST
#error "this test is for the float unit's version"
#endif

static int bad;

static uint32_t next(void) {
    static uint64_t x = 88172645463325252ull;

    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return (uint32_t)(x >> 16);
}

static void same(const char *what, uint32_t got, uint32_t want, uint32_t a, uint32_t b) {
    if (got != want && bad++ < 20) {
        printf("%s: %08X, not %08X, from %08X and %08X\n", what, got, want, a, b);
    }
}

static void pair(uint32_t a, uint32_t b) {
    int shift;

    same("add", vu_float_add(a, b), vu_float_add_exact(a, b), a, b);
    same("sub", vu_float_sub(a, b), vu_float_add_exact(a, b ^ VU_FLOAT_SIGN), a, b);
    same("mul", vu_float_mul(a, b), vu_float_mul_exact(a, b), a, b);
    same("div", vu_float_div(a, b), vu_float_div_exact(a, b), a, b);
    same("sqrt", vu_float_sqrt(a), vu_float_sqrt_exact(a), a, 0);
    for (shift = 0; shift <= 12; shift += 4) {
        same("ftoi", (uint32_t)vu_float_ftoi(a, shift), (uint32_t)vu_float_ftoi_exact(a, shift), a, (uint32_t)shift);
        same("itof", vu_float_itof((int32_t)a, shift), vu_float_itof_exact((int32_t)a, shift), a, (uint32_t)shift);
    }
}

static void transform(const uint32_t bits[20]) {
    float in[20], out[4], acc[4], out2[4], acc2[4];
    int i;

    memcpy(in, bits, sizeof(in));
    Vu_FTransform(out, acc, in, in + 16);
    vu_float_transform_lanes(out2, acc2, in, in + 16);
    for (i = 0; i < 4; i++) {
        same("transform", vu_float_bits(out[i]), vu_float_bits(out2[i]), bits[i], bits[16]);
        same("transform's acc", vu_float_bits(acc[i]), vu_float_bits(acc2[i]), bits[i], bits[16]);
    }
}

/* ---- the operations looked at together (Vu_F*Lanes*, Vu_FDot3 ...), against the exact ones one at a time */
static uint32_t add(uint32_t a, uint32_t b) { return vu_float_add_exact(a, b); }
static uint32_t sub(uint32_t a, uint32_t b) { return vu_float_add_exact(a, b ^ VU_FLOAT_SIGN); }
static uint32_t mul(uint32_t a, uint32_t b) { return vu_float_mul_exact(a, b); }
static uint32_t dot(const uint32_t *a, const uint32_t *b) {
    return add(add(mul(a[0], b[0]), mul(a[1], b[1])), mul(a[2], b[2]));
}
static void cross(uint32_t *out, const uint32_t *a, const uint32_t *b) {
    out[0] = sub(mul(a[1], b[2]), mul(b[1], a[2]));
    out[1] = sub(mul(a[2], b[0]), mul(b[2], a[0]));
    out[2] = sub(mul(a[0], b[1]), mul(b[0], a[1]));
}

/* the lanes of got against want; the fourth, when only three are to be written, against what was there */
static void lanes(const char *what, const float *got, const uint32_t *want, const uint32_t *a, const uint32_t *b) {
    int i;

    for (i = 0; i < 4; i++) {
        same(what, vu_float_bits(got[i]), want[i], a[i], b[i]);
    }
}

#define UNWRITTEN 0x7FBADBADu
static void together(const uint32_t bits[12]) {
    const uint32_t *a = bits, *b = bits + 4, *c = bits + 8;
    float in[12], out[4], out2[4], out3[4];
    uint32_t want[4], want2[4], want3[4], scale;
    int i, k;

    memcpy(in, bits, sizeof(in));
#define THREE(what, call)                                                                                              \
    for (k = 0; k < 4; k++) {                                                                                          \
        out[k] = vu_float_from_bits(UNWRITTEN);                                                                        \
    }                                                                                                                  \
    want[3] = UNWRITTEN;                                                                                               \
    call;                                                                                                              \
    lanes(what, out, want, a, b);
#define IN_PLACE(what, call)                                                                                           \
    memcpy(out, in, 16);                                                                                               \
    want[3] = a[3];                                                                                                    \
    call;                                                                                                              \
    lanes(what " in place", out, want, a, b);
#define EACH(name, one)                                                                                                \
    for (i = 0; i < 4; i++) {                                                                                          \
        want[i] = one(a[i], b[i]);                                                                                     \
    }                                                                                                                  \
    name##Lanes4(out, in, in + 4);                                                                                     \
    lanes(#name "Lanes4", out, want, a, b);                                                                            \
    memcpy(out, in + 4, 16);                                                                                           \
    name##Lanes4(out, in, out);                                                                                        \
    lanes(#name "Lanes4 in place", out, want, a, b);                                                                   \
    THREE(#name "Lanes3", name##Lanes3(out, in, in + 4))                                                               \
    IN_PLACE(#name "Lanes3", name##Lanes3(out, out, in + 4))
    EACH(Vu_FAdd, add)
    EACH(Vu_FSub, sub)
    EACH(Vu_FMul, mul)
    for (i = 0; i < 4; i++) {
        want[i] = mul(a[i], b[0]);
    }
    Vu_FMulByLanes4(out, in, in[4]);
    lanes("Vu_FMulByLanes4", out, want, a, b);
    THREE("Vu_FMulByLanes3", Vu_FMulByLanes3(out, in, in[4]))
    IN_PLACE("Vu_FMulByLanes3", Vu_FMulByLanes3(out, out, in[4]))
    same("Vu_FDot3", vu_float_bits(Vu_FDot3(in, in + 4)), dot(a, b), a[0], b[0]);
    want[0] = sub(a[0], b[0]);
    want[2] = sub(a[2], b[2]);
    same("Vu_FDistanceXZ", vu_float_bits(Vu_FDistanceXZ(in, in + 4)),
         add(0, vu_float_sqrt_exact(add(mul(want[0], want[0]), mul(want[2], want[2])))), a[0], b[0]);
    scale = vu_float_div_exact(0x3F800000u, add(0, vu_float_sqrt_exact(dot(a, a))));
    for (i = 0; i < 3; i++) {
        want[i] = mul(a[i], scale);
    }
    THREE("Vu_FNormalize3", Vu_FNormalize3(out, in))
    IN_PLACE("Vu_FNormalize3", Vu_FNormalize3(out, out))
    scale = add(add(mul(a[2], a[2]), mul(a[0], a[0])), add(mul(a[1], a[1]), mul(a[0], a[0])));
    scale = (scale & 0x7F800000u) == 0 ? VU_FLOAT_MAX : vu_float_div_exact(0x3F800000u, vu_float_sqrt_exact(scale));
    for (i = 0; i < 3; i++) {
        want[i] = mul(a[i], scale);
    }
    IN_PLACE("Vu_FCapsuleNormal3", Vu_FCapsuleNormal3(out))
    cross(want, a, b);
    THREE("Vu_FCross3", Vu_FCross3(out, in, in + 4))
    IN_PLACE("Vu_FCross3", Vu_FCross3(out, out, in + 4))
    for (i = 0; i < 3; i++) {
        want[i] = sub(a[i], b[i]);
        want2[i] = sub(c[i], b[i]);
        out[i] = out2[i] = out3[i] = 0.0f;
    }
    cross(want3, want, want2);
    out[3] = out2[3] = out3[3] = vu_float_from_bits(UNWRITTEN);
    want[3] = want2[3] = want3[3] = UNWRITTEN;
    Vu_FTriangleEdges(out, out2, out3, in, in + 4, in + 8);
    lanes("a triangle's edge a - b", out, want, a, b);
    lanes("a triangle's edge c - b", out2, want2, c, b);
    lanes("a triangle's normal", out3, want3, a, c);
    lanes("a triangle's corners", in, a, a, a);
}

/* near another value's size, so that sums cancel and round */
static uint32_t near(uint32_t a) {
    return a + (((next() % 60) - 30) << 23) + (next() & 0x807FFFFFu);
}

int main(void) {
    static const uint32_t edges[] = {
        0x00000000, 0x00000001, 0x007FFFFF, 0x00800000, 0x00800001, 0x00FFFFFF, 0x01000000, 0x1F800000, 0x20000000,
        0x33800000, 0x3EFFFFFF, 0x3F000000, 0x3F7FFFFF, 0x3F800000, 0x3F800001, 0x40000000, 0x4AFFFFFF, 0x4B000000,
        0x4EFFFFFF, 0x4F000000, 0x5E7FFFFF, 0x5E800000, 0x7E7FFFFF, 0x7E800000, 0x7EFFFFFF, 0x7F000000, 0x7F7FFFFE,
        0x7F7FFFFF, 0x7F800000, 0x7F800001, 0x7FC00000, 0x7FFFFFFF};
    const uint32_t count = sizeof(edges) / sizeof(edges[0]);
    uint32_t i, j, set[20];
    uint32_t saved = port_host_float_begin();

    __asm__ volatile("vmsr fpscr, %0" : : "r"(PORT_MXCSR_EE));
    for (i = 0; i < count * 2; i++) {
        for (j = 0; j < count * 2; j++) {
            pair(edges[i / 2] | i << 31, edges[j / 2] | j << 31);
        }
    }
    for (i = 0; i < 2000000; i++) {
        uint32_t a = next();

        pair(a, next());
        pair(a, near(a));
    }
    for (i = 0; i < 400000; i++) {
        uint32_t like = 0x3F800000u + ((next() % 80) << 23) - (40u << 23);

        for (j = 0; j < 20; j++) {
            set[j] = i % 4 == 0 ? next() : i % 4 == 1 && next() % 12 == 0 ? edges[next() % count] : near(like);
        }
        transform(set);
    }
    for (i = 0; i < 3000000; i++) {
        /* the game's sizes; anything; the edges now and then; near 2^63, where products pass the largest float; near
           2^-63, where they are lost */
        uint32_t like = i % 8 == 4 ? 0x5E800000u : i % 8 == 5 ? 0x20000000u : 0x3F800000u + ((next() % 40) << 23) - (20u << 23);

        for (j = 0; j < 12; j++) {
            set[j] = i % 8 == 0 ? next() : i % 8 <= 2 && next() % 12 == 0 ? edges[next() % count] | next() << 31
                     : i % 8 == 3 && next() % 3 == 0 ? next() << 31 : near(like);
        }
        together(set);
    }
    port_host_float_end(saved);
    printf(bad ? "%d differ\n" : "the same\n", bad);
    return bad != 0;
}
