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
    port_host_float_end(saved);
    printf(bad ? "%d differ\n" : "the same\n", bad);
    return bad != 0;
}
