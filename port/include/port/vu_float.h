/* VU float arithmetic, bit for bit as VU1 does it in port/platform/vu1.c, for the EE's VU0 macro-mode
   instructions (the Vu_F* operations below, the Vu_* helpers of the game's math/vu0.h, and libvu0).

   On the PS2, VU0 and VU1 are the same floating-point units. The game relies on that: it draws some
   models twice, once with vertices the EE projects on VU0 (a PATH2 packet) and once with the same
   vertices projected by a VU1 program, and the second pass depth-tests GEQUAL against the first's Z.
   Unless both passes give the same screen positions to the 1/16 pixel, the second pass misses lines
   of pixels (Wobble_DrawRippledModel's water). So VU0 must round as VU1.

   The rules are vu1.c's: an exponent of 255 is an ordinary number (no infinities or NaNs, the
   largest value is 0x7FFFFFFF), denormals read as zero, results round toward zero, a result too large
   is +-0x7FFFFFFF and one too small +-0. Each operation is IEEE's rounded toward zero, computed here
   exactly without touching the rounding mode, so it gives the same bits in any mode and on any thread.
   The values are float bit patterns (uint32_t). */
#ifndef PORT_VU_FLOAT_H
#define PORT_VU_FLOAT_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#define VU_FLOAT_MAX 0x7FFFFFFFu
#define VU_FLOAT_SIGN 0x80000000u

/* A VU float as a double, exactly */
static inline double vu_float_value(uint32_t bits) {
    uint32_t e = (bits >> 23) & 0xFF;
    uint64_t d;
    double v;

    if (e == 0) {
        d = (uint64_t)(bits & VU_FLOAT_SIGN) << 32;
    } else {
        d = ((uint64_t)(bits & VU_FLOAT_SIGN) << 32) | ((uint64_t)(e + 896) << 52) |
            ((uint64_t)(bits & 0x007FFFFFu) << 29);
    }
    memcpy(&v, &d, 8);
    return v;
}

/* A double whose value needs no rounding beyond truncation (it is exact, or already rounded toward
   zero, or never within a double's rounding of a VU float boundary) as a VU float, rounded toward
   zero: the 24 bits kept, too small +-0, too large +-0x7FFFFFFF */
static inline uint32_t vu_float_round(double v) {
    uint64_t d;
    uint32_t sign;
    int e;

    memcpy(&d, &v, 8);
    sign = (uint32_t)(d >> 32) & VU_FLOAT_SIGN;
    e = (int)((d >> 52) & 0x7FF) - 896;
    if (v == 0.0 || e <= 0) {
        return sign;
    }
    if (e > 255) {
        return sign | VU_FLOAT_MAX;
    }
    return sign | ((uint32_t)e << 23) | (uint32_t)((d >> 29) & 0x007FFFFFu);
}

/* a + b. Two VU floats whose exponents are at most 28 apart add exactly in a double. Further apart,
   the smaller is less than half a unit of the larger's last place: rounded toward zero, the sum is the
   larger, or one unit less in magnitude when they have opposite signs. */
static inline uint32_t vu_float_add_exact(uint32_t a, uint32_t b) {
    uint32_t ea = (a >> 23) & 0xFF, eb = (b >> 23) & 0xFF;

    if (ea == 0 || eb == 0 || (ea > eb ? ea - eb : eb - ea) <= 28) {
        return vu_float_round(vu_float_value(a) + vu_float_value(b));
    }
    if (ea < eb) {
        uint32_t t = a;

        a = b;
        b = t;
    }
    if (((a ^ b) & VU_FLOAT_SIGN) == 0) {
        return a;
    }
    return (a & 0x7FFFFFFFu) > 0x00800000u ? a - 1 : a & VU_FLOAT_SIGN; /* below the smallest: +-0 */
}

/* a * b: the product of two 24-bit significands is exact in a double */
static inline uint32_t vu_float_mul_exact(uint32_t a, uint32_t b) {
    return vu_float_round(vu_float_value(a) * vu_float_value(b));
}

/* a / b; by zero, the largest float with the quotient's sign (0/0 too). A quotient of two 24-bit
   significands that is not on a VU float boundary is more than 2^-49 of itself away from one, so a
   double's rounding (in any mode) never carries it across. */
static inline uint32_t vu_float_div_exact(uint32_t a, uint32_t b) {
    if ((b & 0x7F800000u) == 0) {
        return ((a ^ b) & VU_FLOAT_SIGN) | VU_FLOAT_MAX;
    }
    return vu_float_round(vu_float_value(a) / vu_float_value(b));
}

/* the square root of |a| (as the division, a double's rounding never crosses a boundary) */
static inline uint32_t vu_float_sqrt_exact(uint32_t a) {
    /* (the compiler's: game files map sqrt() to the PS2's, port/libm_ps2.h) */
    return vu_float_round(__builtin_sqrt(__builtin_fabs(vu_float_value(a))));
}

/* ABS: the sign cleared, nothing else changed */
static inline uint32_t vu_float_abs(uint32_t a) {
    return a & 0x7FFFFFFFu;
}

/* MAX: sign and magnitude compared, so -0 < +0; an operand unchanged */
static inline uint32_t vu_float_max(uint32_t a, uint32_t b) {
    if ((int32_t)a < 0 && (int32_t)b < 0) {
        return (int32_t)a < (int32_t)b ? a : b;
    }
    return (int32_t)a > (int32_t)b ? a : b;
}

/* MINI: the other operand of MAX's */
static inline uint32_t vu_float_mini(uint32_t a, uint32_t b) {
    return vu_float_max(a, b) == a ? b : a;
}

/* FTOIn: times 2^shift, truncated; at 2^31 and beyond the integer's limit with the float's sign */
static inline int32_t vu_float_ftoi_exact(uint32_t a, int shift) {
    uint32_t e = (a >> 23) & 0xFF;

    if (e >= (uint32_t)(158 - shift)) {
        return (int32_t)((a >> 31) + 0x7FFFFFFFu);
    }
    return (int32_t)(vu_float_value(a) * (double)(1 << shift));
}

/* ITOFn: the integer over 2^shift, rounded toward zero (the double is exact) */
static inline uint32_t vu_float_itof_exact(int32_t v, int shift) {
    return vu_float_round((double)v / (double)(1 << shift));
}

/* Float bits to and from the float slots the VU0 registers are kept in */
static inline uint32_t vu_float_bits(float f) {
    uint32_t bits;

    memcpy(&bits, &f, 4);
    return bits;
}

static inline float vu_float_from_bits(uint32_t bits) {
    float f;

    memcpy(&f, &bits, 4);
    return f;
}

/* ---- By the host's float unit -----------------------------------------------------------------
   32-bit ARM, in the code that only runs in the EE's float mode (KF4_EE_FLOAT_MODE: the game's files and libvu0): the
   mode, round toward zero and flush to zero (PORT_MXCSR_EE), makes the VFP unit's single-precision operations the
   rules above, but for an exponent of 255, which is an infinity or NaN to it, and for a result too large, which it
   makes the largest finite float. Either shows in the result (or, for a division, in the divisor), and the exact
   version then does the operation again. KF4_VU_FLOAT_CHECK: every result compared with the exact version's, and the
   mode looked at (a slow test build). The instructions are written out, as the compiler folds and moves float maths as
   if it rounded to nearest. */
#if defined(__arm__) && defined(KF4_EE_FLOAT_MODE) && !defined(KF4_HOST_FLOAT_MODE) /* (the second: a test's) */
#define VU_FLOAT_HOST 1
#ifdef KF4_VU_FLOAT_CHECK
void vu_float_check(const char *operation, uint32_t got, uint32_t want, uint32_t a, uint32_t b); /* port/math/libvu0.c */
#define VU_FLOAT_RESULT(operation, got, want, a, b) (vu_float_check(operation, got, want, a, b), (got))
#else
#define VU_FLOAT_RESULT(operation, got, want, a, b) (got)
#endif
/* an infinity, a NaN, or the largest finite float */
#define VU_FLOAT_SUSPECT(bits) __builtin_expect(((bits) << 1) >= 0xFEFFFFFEu, 0)

static inline uint32_t vu_float_add(uint32_t a, uint32_t b) {
    float r;
    uint32_t bits;

    __asm__("vadd.f32 %0, %1, %2" : "=t"(r) : "t"(vu_float_from_bits(a)), "t"(vu_float_from_bits(b)));
    bits = vu_float_bits(r);
    return VU_FLOAT_SUSPECT(bits) ? vu_float_add_exact(a, b)
                                  : VU_FLOAT_RESULT("add", bits, vu_float_add_exact(a, b), a, b);
}

static inline uint32_t vu_float_sub(uint32_t a, uint32_t b) {
    float r;
    uint32_t bits;

    __asm__("vsub.f32 %0, %1, %2" : "=t"(r) : "t"(vu_float_from_bits(a)), "t"(vu_float_from_bits(b)));
    bits = vu_float_bits(r);
    return VU_FLOAT_SUSPECT(bits) ? vu_float_add_exact(a, b ^ VU_FLOAT_SIGN)
                                  : VU_FLOAT_RESULT("sub", bits, vu_float_add_exact(a, b ^ VU_FLOAT_SIGN), a, b);
}

static inline uint32_t vu_float_mul(uint32_t a, uint32_t b) {
    float r;
    uint32_t bits;

    __asm__("vmul.f32 %0, %1, %2" : "=t"(r) : "t"(vu_float_from_bits(a)), "t"(vu_float_from_bits(b)));
    bits = vu_float_bits(r);
    return VU_FLOAT_SUSPECT(bits) ? vu_float_mul_exact(a, b)
                                  : VU_FLOAT_RESULT("mul", bits, vu_float_mul_exact(a, b), a, b);
}

static inline uint32_t vu_float_div(uint32_t a, uint32_t b) {
    float r;
    uint32_t bits, eb = (b >> 23) & 0xFF;

    if (eb - 1 >= 254) { /* by zero, or by an infinity to the host */
        return vu_float_div_exact(a, b);
    }
    __asm__("vdiv.f32 %0, %1, %2" : "=t"(r) : "t"(vu_float_from_bits(a)), "t"(vu_float_from_bits(b)));
    bits = vu_float_bits(r);
    return VU_FLOAT_SUSPECT(bits) ? vu_float_div_exact(a, b)
                                  : VU_FLOAT_RESULT("div", bits, vu_float_div_exact(a, b), a, b);
}

static inline uint32_t vu_float_sqrt(uint32_t a) {
    float r;
    uint32_t bits;

    __asm__("vsqrt.f32 %0, %1" : "=t"(r) : "t"(vu_float_from_bits(a & 0x7FFFFFFFu)));
    bits = vu_float_bits(r);
    return VU_FLOAT_SUSPECT(bits) ? vu_float_sqrt_exact(a)
                                  : VU_FLOAT_RESULT("sqrt", bits, vu_float_sqrt_exact(a), a, 0);
}

/* (the conversion to an integer truncates and stops at the integers' limits, as the VU's; a NaN is its 0) */
static inline int32_t vu_float_ftoi(uint32_t a, int shift) {
    float r;
    int32_t v;

    if (VU_FLOAT_SUSPECT(a)) {
        return vu_float_ftoi_exact(a, shift);
    }
    __asm__("vmul.f32 %0, %1, %2\n\tvcvt.s32.f32 %0, %0"
            : "=&t"(r)
            : "t"(vu_float_from_bits(a)), "t"(vu_float_from_bits((uint32_t)(127 + shift) << 23)));
    v = (int32_t)vu_float_bits(r);
    return (int32_t)VU_FLOAT_RESULT("ftoi", (uint32_t)v, (uint32_t)vu_float_ftoi_exact(a, shift), a, (uint32_t)shift);
}

static inline uint32_t vu_float_itof(int32_t v, int shift) {
    float r;

    __asm__("vcvt.f32.s32 %0, %1\n\tvmul.f32 %0, %0, %2"
            : "=&t"(r)
            : "t"(vu_float_from_bits((uint32_t)v)), "t"(vu_float_from_bits((uint32_t)(127 - shift) << 23)));
    return VU_FLOAT_RESULT("itof", vu_float_bits(r), vu_float_itof_exact(v, shift), (uint32_t)v, (uint32_t)shift);
}
#else
#define VU_FLOAT_HOST 0
static inline uint32_t vu_float_add(uint32_t a, uint32_t b) { return vu_float_add_exact(a, b); }
static inline uint32_t vu_float_sub(uint32_t a, uint32_t b) { return vu_float_add_exact(a, b ^ VU_FLOAT_SIGN); }
static inline uint32_t vu_float_mul(uint32_t a, uint32_t b) { return vu_float_mul_exact(a, b); }
static inline uint32_t vu_float_div(uint32_t a, uint32_t b) { return vu_float_div_exact(a, b); }
static inline uint32_t vu_float_sqrt(uint32_t a) { return vu_float_sqrt_exact(a); }
static inline int32_t vu_float_ftoi(uint32_t a, int shift) { return vu_float_ftoi_exact(a, shift); }
static inline uint32_t vu_float_itof(int32_t v, int shift) { return vu_float_itof_exact(v, shift); }
#endif

/* RSQRT: a / sqrt(|b|); b zero gives the largest float with a's sign (as vu1.c's) */
static inline uint32_t vu_float_rsqrt(uint32_t a, uint32_t b) {
    if ((b & 0x7F800000u) == 0) {
        return (a & VU_FLOAT_SIGN) | VU_FLOAT_MAX;
    }
    return vu_float_div(a, vu_float_sqrt(b));
}

/* The same operations on the floats the game's VU0 code keeps (math/vu0.h's register helpers, and the
   VU0 blocks of the game files written out in C): one VU instruction's lane each. A float holding a VU
   value with exponent 255 is an infinity or NaN to the host, so only these touch it, never host
   arithmetic. */
static inline float Vu_FAdd(float a, float b) { return vu_float_from_bits(vu_float_add(vu_float_bits(a), vu_float_bits(b))); }
static inline float Vu_FSub(float a, float b) { return vu_float_from_bits(vu_float_sub(vu_float_bits(a), vu_float_bits(b))); }
static inline float Vu_FMul(float a, float b) { return vu_float_from_bits(vu_float_mul(vu_float_bits(a), vu_float_bits(b))); }
/* DIV: a / b, by zero the largest float with the quotient's sign */
static inline float Vu_FDiv(float a, float b) { return vu_float_from_bits(vu_float_div(vu_float_bits(a), vu_float_bits(b))); }
/* SQRT: the square root of |a| */
static inline float Vu_FSqrt(float a) { return vu_float_from_bits(vu_float_sqrt(vu_float_bits(a))); }
/* RSQRT: a / sqrt(|b|), one operation */
static inline float Vu_FRsqrt(float a, float b) { return vu_float_from_bits(vu_float_rsqrt(vu_float_bits(a), vu_float_bits(b))); }
static inline float Vu_FMax(float a, float b) { return vu_float_from_bits(vu_float_max(vu_float_bits(a), vu_float_bits(b))); }
static inline float Vu_FMini(float a, float b) { return vu_float_from_bits(vu_float_mini(vu_float_bits(a), vu_float_bits(b))); }
static inline float Vu_FAbs(float a) { return vu_float_from_bits(vu_float_abs(vu_float_bits(a))); }

/* vmulax, vmadday, vmaddaz, vmaddw (xyzw), the game's most frequent chain: acc = m[0] * v.x + m[1] * v.y + m[2] * v.z,
   out = acc + m[3] * v.w, each product rounded before its sum. m is four rows of four; out and acc may be any of the
   operands. */
static inline void vu_float_transform_lanes(float *out, float *acc, const float *m, const float *v) {
    float x = v[0], y = v[1], z = v[2], w = v[3], a[4], r[4];
    int i;

    for (i = 0; i < 4; i++) {
        a[i] = Vu_FAdd(Vu_FAdd(Vu_FMul(m[i], x), Vu_FMul(m[4 + i], y)), Vu_FMul(m[8 + i], z));
        r[i] = Vu_FAdd(a[i], Vu_FMul(m[12 + i], w));
    }
    memcpy(acc, a, 16);
    memcpy(out, r, 16);
}

static inline void Vu_FTransform(float *out, float *acc, const float *m, const float *v) {
#if VU_FLOAT_HOST
    /* in one go, when every operand is below 2^62: then no sum comes near the largest float. (The check is NEON's on
       the integers; the sums and products are VFP's, as NEON's round to nearest whatever the mode.) */
    float a[4], r[4];
    uint32_t largest;

    __asm__("vldmia %[m], {d0-d7}\n\t"
            "vldmia %[v], {d8-d9}\n\t"
            "vshl.i32 q8, q0, #1\n\t"
            "vshl.i32 q9, q1, #1\n\t"
            "vshl.i32 q10, q2, #1\n\t"
            "vshl.i32 q11, q3, #1\n\t"
            "vshl.i32 q12, q4, #1\n\t"
            "vmax.u32 q8, q8, q9\n\t"
            "vmax.u32 q10, q10, q11\n\t"
            "vmax.u32 q8, q8, q12\n\t"
            "vmax.u32 q8, q8, q10\n\t"
            "vmax.u32 d16, d16, d17\n\t"
            "vpmax.u32 d16, d16, d16\n\t"
            "vmul.f32 s20, s0, s16\n\t"
            "vmul.f32 s21, s1, s16\n\t"
            "vmul.f32 s22, s2, s16\n\t"
            "vmul.f32 s23, s3, s16\n\t"
            "vmul.f32 s24, s4, s17\n\t"
            "vmul.f32 s25, s5, s17\n\t"
            "vmul.f32 s26, s6, s17\n\t"
            "vmul.f32 s27, s7, s17\n\t"
            "vadd.f32 s20, s20, s24\n\t"
            "vadd.f32 s21, s21, s25\n\t"
            "vadd.f32 s22, s22, s26\n\t"
            "vadd.f32 s23, s23, s27\n\t"
            "vmul.f32 s24, s8, s18\n\t"
            "vmul.f32 s25, s9, s18\n\t"
            "vmul.f32 s26, s10, s18\n\t"
            "vmul.f32 s27, s11, s18\n\t"
            "vmul.f32 s28, s12, s19\n\t"
            "vadd.f32 s20, s20, s24\n\t"
            "vadd.f32 s21, s21, s25\n\t"
            "vadd.f32 s22, s22, s26\n\t"
            "vadd.f32 s23, s23, s27\n\t"
            "vmul.f32 s29, s13, s19\n\t"
            "vmul.f32 s30, s14, s19\n\t"
            "vmul.f32 s31, s15, s19\n\t"
            "vadd.f32 s24, s20, s28\n\t"
            "vadd.f32 s25, s21, s29\n\t"
            "vadd.f32 s26, s22, s30\n\t"
            "vadd.f32 s27, s23, s31\n\t"
            "vmov.32 %[largest], d16[0]\n\t"
            "vstmia %[a], {d10-d11}\n\t"
            "vstmia %[r], {d12-d13}"
            : [largest] "=&r"(largest) /* (written before the stores read their addresses) */, "=m"(a), "=m"(r)
            : [m] "r"(m), [v] "r"(v), [a] "r"(a), [r] "r"(r), "m"(*(const float(*)[16])m), "m"(*(const float(*)[4])v)
            : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d8", "d9", "d10", "d11", "d12", "d13", "d14", "d15",
              "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23", "d24", "d25");
    if (__builtin_expect(largest < 0xBD000000u, 1)) {
#ifdef KF4_VU_FLOAT_CHECK
        float a2[4], r2[4];
        int i;

        vu_float_transform_lanes(r2, a2, m, v);
        for (i = 0; i < 4; i++) {
            vu_float_check("transform's acc", vu_float_bits(a[i]), vu_float_bits(a2[i]), (uint32_t)i, 0);
            vu_float_check("transform", vu_float_bits(r[i]), vu_float_bits(r2[i]), (uint32_t)i, 0);
        }
#endif
        memcpy(acc, a, 16);
        memcpy(out, r, 16);
        return;
    }
#endif
    vu_float_transform_lanes(out, acc, m, v);
}

/* Operations whose operands are known to stay far from the largest float: on 32-bit ARM the float unit's alone, with no
   look at the result. (That look moves each result to the integer side, which a Cortex-A9 waits some twenty cycles
   for, where the operation itself is one.) Elsewhere the ordinary ones. */
#if VU_FLOAT_HOST && !defined(KF4_VU_FLOAT_CHECK)
static inline float Vu_FAddIn(float a, float b) { float r; __asm__("vadd.f32 %0, %1, %2" : "=t"(r) : "t"(a), "t"(b)); return r; }
static inline float Vu_FSubIn(float a, float b) { float r; __asm__("vsub.f32 %0, %1, %2" : "=t"(r) : "t"(a), "t"(b)); return r; }
static inline float Vu_FMulIn(float a, float b) { float r; __asm__("vmul.f32 %0, %1, %2" : "=t"(r) : "t"(a), "t"(b)); return r; }
static inline float Vu_FSqrtIn(float a) { float r; __asm__("vabs.f32 %0, %1\n\tvsqrt.f32 %0, %0" : "=t"(r) : "t"(a)); return r; }
#else
#define Vu_FAddIn Vu_FAdd
#define Vu_FSubIn Vu_FSub
#define Vu_FMulIn Vu_FMul
#define Vu_FSqrtIn Vu_FSqrt
#endif

/* Vu_FTransform of `count` (1 or more) vectors one after the other, each by the same matrix; acc is left as the last
   one leaves it. out may be v, but not lie over it at another place, nor over m. On 32-bit ARM the operands are looked
   at once for all. */
static inline void Vu_FTransformRows(float *out, float *acc, const float *m, const float *v, int count) {
    int i;

#if VU_FLOAT_HOST && !defined(KF4_VU_FLOAT_CHECK)
    const float *from = v;
    float *to = out;
    uint32_t largest;
    int left = count;

    __asm__("vld1.32 {d16-d19}, [%[m]]!\n\t"
            "vld1.32 {d20-d23}, [%[m]]\n\t"
            "vshl.i32 q8, q8, #1\n\t"
            "vshl.i32 q9, q9, #1\n\t"
            "vshl.i32 q10, q10, #1\n\t"
            "vshl.i32 q11, q11, #1\n\t"
            "vmax.u32 q8, q8, q9\n\t"
            "vmax.u32 q10, q10, q11\n\t"
            "vmax.u32 q8, q8, q10\n"
            "1:\n\t"
            "vld1.32 {d18-d19}, [%[v]]!\n\t"
            "subs %[n], %[n], #1\n\t"
            "vshl.i32 q9, q9, #1\n\t"
            "vmax.u32 q8, q8, q9\n\t"
            "bne 1b\n\t"
            "vmax.u32 d16, d16, d17\n\t"
            "vpmax.u32 d16, d16, d16\n\t"
            "vmov.32 %[largest], d16[0]"
            : [largest] "=r"(largest), [v] "+r"(from), [n] "+r"(left), [m] "+r"(m)
            :
            : "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23", "cc", "memory");
    m -= 8;
    if (__builtin_expect(largest < 0xBD000000u, 1)) {
        from = v;
        left = count;
        __asm__ __volatile__("vldmia %[m], {d0-d7}\n" /* (volatile: what it writes is memory, which keeps no asm) */
                "1:\n\t"
                "vldmia %[v]!, {d8-d9}\n\t"
                "subs %[n], %[n], #1\n\t"
                "vmul.f32 s20, s0, s16\n\t"
                "vmul.f32 s21, s1, s16\n\t"
                "vmul.f32 s22, s2, s16\n\t"
                "vmul.f32 s23, s3, s16\n\t"
                "vmul.f32 s24, s4, s17\n\t"
                "vmul.f32 s25, s5, s17\n\t"
                "vmul.f32 s26, s6, s17\n\t"
                "vmul.f32 s27, s7, s17\n\t"
                "vmul.f32 s28, s8, s18\n\t"
                "vadd.f32 s20, s20, s24\n\t"
                "vadd.f32 s21, s21, s25\n\t"
                "vadd.f32 s22, s22, s26\n\t"
                "vadd.f32 s23, s23, s27\n\t"
                "vmul.f32 s29, s9, s18\n\t"
                "vmul.f32 s30, s10, s18\n\t"
                "vmul.f32 s31, s11, s18\n\t"
                "vmul.f32 s24, s12, s19\n\t"
                "vadd.f32 s20, s20, s28\n\t"
                "vadd.f32 s21, s21, s29\n\t"
                "vadd.f32 s22, s22, s30\n\t"
                "vadd.f32 s23, s23, s31\n\t"
                "vmul.f32 s25, s13, s19\n\t"
                "vmul.f32 s26, s14, s19\n\t"
                "vmul.f32 s27, s15, s19\n\t"
                "vadd.f32 s28, s20, s24\n\t"
                "vadd.f32 s29, s21, s25\n\t"
                "vadd.f32 s30, s22, s26\n\t"
                "vadd.f32 s31, s23, s27\n\t"
                "vstmia %[to]!, {d14-d15}\n\t"
                "bne 1b\n\t"
                "vstmia %[acc], {d10-d11}"
                : [v] "+r"(from), [to] "+r"(to), [n] "+r"(left)
                : [m] "r"(m), [acc] "r"(acc)
                : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d8", "d9", "d10", "d11", "d12", "d13", "d14", "d15",
                  "cc", "memory");
        return;
    }
#endif
    for (i = 0; i < count; i++) {
        Vu_FTransform(out + i * 4, acc, m, v + i * 4);
    }
}

/* ---- Several operations looked at together --------------------------------------------------------
   On 32-bit ARM each Vu_F* looks at its result, and the look moves it to the integer side (above, "Operations whose
   operands ..."). These work out a whole vector, or a whole small sum, by the float unit and then look at everything
   they worked out at once: NEON's integer maximum and one move. When any of it is suspect nothing of it is kept, and it
   is done again an operation at a time. So the bits are the single operations' whatever the operands are; elsewhere
   they are the single operations. Lanes3 leaves the fourth of out alone, and reads no fourth. */
#if VU_FLOAT_HOST && !defined(KF4_VU_FLOAT_CHECK)
#define VU_FLOAT_TOGETHER 1
#define VU_FLOAT_LOOKS_WELL(largest) __builtin_expect((largest) < 0xFEFFFFFEu, 1)
/* the largest of the lanes of q0 (all four, or the first three) without their signs, by way of q2 */
#define VU_FLOAT_LARGEST4 "vshl.i32 q2, q0, #1\n\tvpmax.u32 d4, d4, d5\n\tvpmax.u32 d4, d4, d4\n\tvmov.32 %[largest], d4[0]"
#define VU_FLOAT_LARGEST3 \
    "vshl.i32 q2, q0, #1\n\tvpmax.u32 d4, d4, d4\n\tvdup.32 d5, d5[0]\n\tvmax.u32 d4, d4, d5\n\tvmov.32 %[largest], d4[0]"
/* ... and of q0 to q3 (which it changes) */
#define VU_FLOAT_LARGEST16                                                                                             \
    "vshl.i32 q0, q0, #1\n\tvshl.i32 q1, q1, #1\n\tvshl.i32 q2, q2, #1\n\tvshl.i32 q3, q3, #1\n\t"                     \
    "vmax.u32 q0, q0, q1\n\tvmax.u32 q2, q2, q3\n\tvmax.u32 q0, q0, q2\n\tvpmax.u32 d0, d0, d1\n\t"                    \
    "vpmax.u32 d0, d0, d0\n\tvmov.32 %[largest], d0[0]"
typedef float VuFloatLanes __attribute__((vector_size(16)));
#else
#define VU_FLOAT_TOGETHER 0
#endif

/* out = a op b, lane by lane; out may be either */
#if VU_FLOAT_TOGETHER
#define VU_FLOAT_LANES(name, op, one)                                                                                  \
    static inline void name##Lanes4(float *out, const float *a, const float *b) {                                      \
        register VuFloatLanes r __asm__("q0");                                                                         \
        uint32_t largest;                                                                                              \
        int i;                                                                                                         \
        __asm__("vldmia %[a], {s0-s3}\n\tvldmia %[b], {s4-s7}\n\t" op " s0, s0, s4\n\t" op " s1, s1, s5\n\t" op        \
                " s2, s2, s6\n\t" op " s3, s3, s7\n\t" VU_FLOAT_LARGEST4                                               \
                : "=w"(r), [largest] "=r"(largest)                                                                     \
                : [a] "r"(a), [b] "r"(b), "m"(*(const float(*)[4])a), "m"(*(const float(*)[4])b)                       \
                : "d2", "d3", "d4", "d5");                                                                             \
        if (VU_FLOAT_LOOKS_WELL(largest)) {                                                                            \
            __asm__("vstmia %[out], {s0-s3}" : "=m"(*(float(*)[4])out) : [out] "r"(out), "w"(r));                      \
            return;                                                                                                    \
        }                                                                                                              \
        for (i = 0; i < 4; i++) {                                                                                      \
            out[i] = one(a[i], b[i]);                                                                                  \
        }                                                                                                              \
    }                                                                                                                  \
    static inline void name##Lanes3(float *out, const float *a, const float *b) {                                      \
        register VuFloatLanes r __asm__("q0");                                                                         \
        uint32_t largest;                                                                                              \
        int i;                                                                                                         \
        __asm__("vldmia %[a], {s0-s2}\n\tvldmia %[b], {s4-s6}\n\t" op " s0, s0, s4\n\t" op " s1, s1, s5\n\t" op        \
                " s2, s2, s6\n\t" VU_FLOAT_LARGEST3                                                                    \
                : "=w"(r), [largest] "=r"(largest)                                                                     \
                : [a] "r"(a), [b] "r"(b), "m"(*(const float(*)[3])a), "m"(*(const float(*)[3])b)                       \
                : "d2", "d3", "d4", "d5");                                                                             \
        if (VU_FLOAT_LOOKS_WELL(largest)) {                                                                            \
            __asm__("vstmia %[out], {s0-s2}" : "=m"(*(float(*)[3])out) : [out] "r"(out), "w"(r));                      \
            return;                                                                                                    \
        }                                                                                                              \
        for (i = 0; i < 3; i++) {                                                                                      \
            out[i] = one(a[i], b[i]);                                                                                  \
        }                                                                                                              \
    }
#else
#define VU_FLOAT_LANES(name, op, one)                                                                                  \
    static inline void name##Lanes4(float *out, const float *a, const float *b) {                                      \
        int i;                                                                                                         \
        for (i = 0; i < 4; i++) {                                                                                      \
            out[i] = one(a[i], b[i]);                                                                                  \
        }                                                                                                              \
    }                                                                                                                  \
    static inline void name##Lanes3(float *out, const float *a, const float *b) {                                      \
        int i;                                                                                                         \
        for (i = 0; i < 3; i++) {                                                                                      \
            out[i] = one(a[i], b[i]);                                                                                  \
        }                                                                                                              \
    }
#endif
VU_FLOAT_LANES(Vu_FAdd, "vadd.f32", Vu_FAdd)
VU_FLOAT_LANES(Vu_FSub, "vsub.f32", Vu_FSub)
VU_FLOAT_LANES(Vu_FMul, "vmul.f32", Vu_FMul)

/* out = a * t, lane by lane; out may be a */
static inline void Vu_FMulByLanes4(float *out, const float *a, float t) {
    int i;

#if VU_FLOAT_TOGETHER
    register VuFloatLanes r __asm__("q0");
    register float by __asm__("s4") = t;
    uint32_t largest;

    __asm__("vldmia %[a], {s0-s3}\n\tvmul.f32 s0, s0, s4\n\tvmul.f32 s1, s1, s4\n\tvmul.f32 s2, s2, s4\n\t"
            "vmul.f32 s3, s3, s4\n\t" VU_FLOAT_LARGEST4
            : "=w"(r), [largest] "=r"(largest), "+t"(by)
            : [a] "r"(a), "m"(*(const float(*)[4])a)
            : "d4", "d5");
    if (VU_FLOAT_LOOKS_WELL(largest)) {
        __asm__("vstmia %[out], {s0-s3}" : "=m"(*(float(*)[4])out) : [out] "r"(out), "w"(r));
        return;
    }
#endif
    for (i = 0; i < 4; i++) {
        out[i] = Vu_FMul(a[i], t);
    }
}

static inline void Vu_FMulByLanes3(float *out, const float *a, float t) {
    int i;

#if VU_FLOAT_TOGETHER
    register VuFloatLanes r __asm__("q0");
    register float by __asm__("s4") = t;
    uint32_t largest;

    __asm__("vldmia %[a], {s0-s2}\n\tvmul.f32 s0, s0, s4\n\tvmul.f32 s1, s1, s4\n\tvmul.f32 s2, s2, s4\n\t" VU_FLOAT_LARGEST3
            : "=w"(r), [largest] "=r"(largest), "+t"(by)
            : [a] "r"(a), "m"(*(const float(*)[3])a)
            : "d4", "d5");
    if (VU_FLOAT_LOOKS_WELL(largest)) {
        __asm__("vstmia %[out], {s0-s2}" : "=m"(*(float(*)[3])out) : [out] "r"(out), "w"(r));
        return;
    }
#endif
    for (i = 0; i < 3; i++) {
        out[i] = Vu_FMul(a[i], t);
    }
}

/* (a.x * b.x + a.y * b.y) + a.z * b.z */
static inline float Vu_FDot3(const float *a, const float *b) {
#if VU_FLOAT_TOGETHER
    register float r __asm__("s0");
    uint32_t largest;

    __asm__("vldmia %[a], {s0-s2}\n\tvldmia %[b], {s4-s6}\n\t"
            "vmul.f32 s8, s0, s4\n\tvmul.f32 s9, s1, s5\n\tvmul.f32 s10, s2, s6\n\t"
            "vadd.f32 s11, s8, s9\n\tvadd.f32 s0, s11, s10\n\tvmov.f32 s1, s0\n\t"
            "vshl.i32 q2, q2, #1\n\tvshl.i32 d2, d0, #1\n\tvmax.u32 d4, d4, d5\n\tvmax.u32 d4, d4, d2\n\t"
            "vpmax.u32 d4, d4, d4\n\tvmov.32 %[largest], d4[0]"
            : "=t"(r), [largest] "=r"(largest)
            : [a] "r"(a), [b] "r"(b), "m"(*(const float(*)[3])a), "m"(*(const float(*)[3])b)
            : "s1", "d1", "d2", "d3", "d4", "d5");
    if (VU_FLOAT_LOOKS_WELL(largest)) {
        return r;
    }
#endif
    return Vu_FAdd(Vu_FAdd(Vu_FMul(a[0], b[0]), Vu_FMul(a[1], b[1])), Vu_FMul(a[2], b[2]));
}

/* the distance between a and b, their y left out: 0 + sqrt((a.x - b.x)^2 + (a.z - b.z)^2) */
static inline float Vu_FDistanceXZ(const float *a, const float *b) {
    float x, z;
#if VU_FLOAT_TOGETHER
    register float r __asm__("s0");
    uint32_t largest;

    __asm__("vldr s0, [%[a]]\n\tvldr s1, [%[b]]\n\tvldr s2, [%[a], #8]\n\tvldr s3, [%[b], #8]\n\t"
            "vsub.f32 s4, s0, s1\n\tvsub.f32 s5, s2, s3\n\tvmul.f32 s6, s4, s4\n\tvmul.f32 s7, s5, s5\n\t"
            "vadd.f32 s8, s6, s7\n\tvsqrt.f32 s0, s8\n\tvmov.f32 s9, s8\n\t"
            "vshl.i32 q1, q1, #1\n\tvshl.i32 d4, d4, #1\n\tvmax.u32 d2, d2, d3\n\tvmax.u32 d2, d2, d4\n\t"
            "vpmax.u32 d2, d2, d2\n\tvmov.32 %[largest], d2[0]" /* (the root of what is not suspect is not) */
            : "=t"(r), [largest] "=r"(largest)
            : [a] "r"(a), [b] "r"(b), "m"(*(const float(*)[3])a), "m"(*(const float(*)[3])b)
            : "s1", "d1", "d2", "d3", "d4");
    if (VU_FLOAT_LOOKS_WELL(largest)) {
        return r;
    }
#endif
    x = Vu_FSub(a[0], b[0]);
    z = Vu_FSub(a[2], b[2]);
    return Vu_FAdd(0.0f, Vu_FSqrt(Vu_FAdd(Vu_FMul(x, x), Vu_FMul(z, z))));
}

/* a's x, y and z by 1 / (0 + sqrt((x * x + y * y) + z * z)); out may be a */
static inline void Vu_FNormalize3(float *out, const float *a) {
    float scale;
#if VU_FLOAT_TOGETHER
    uint32_t largest;
    register VuFloatLanes r __asm__("q3");

    /* (a length of zero: the division's infinity is suspect. The sum of squares has no sign to take off, and the root
       added to zero is itself) */
    __asm__("vldmia %[a], {s0-s2}\n\tvmov.f32 s3, #1.0\n\t"
            "vmul.f32 s4, s0, s0\n\tvmul.f32 s5, s1, s1\n\tvmul.f32 s6, s2, s2\n\t"
            "vadd.f32 s7, s4, s5\n\tvadd.f32 s8, s7, s6\n\tvsqrt.f32 s9, s8\n\tvdiv.f32 s10, s3, s9\n\t"
            "vmul.f32 s12, s0, s10\n\tvmul.f32 s13, s1, s10\n\tvmul.f32 s14, s2, s10\n\t"
            "vmov.f32 s11, s10\n\tvmov.f32 s15, s14\n\t"
            "vshl.i32 q0, q3, #1\n\tvshl.i32 q1, q1, #1\n\tvshl.i32 q2, q2, #1\n\t"
            "vmax.u32 q0, q0, q1\n\tvmax.u32 q0, q0, q2\n\tvpmax.u32 d0, d0, d1\n\tvpmax.u32 d0, d0, d0\n\t"
            "vmov.32 %[largest], d0[0]"
            : "=w"(r), [largest] "=r"(largest)
            : [a] "r"(a), "m"(*(const float(*)[3])a)
            : "d0", "d1", "d2", "d3", "d4", "d5");
    if (VU_FLOAT_LOOKS_WELL(largest)) {
        __asm__("vstmia %[out], {s12-s14}" : "=m"(*(float(*)[3])out) : [out] "r"(out), "w"(r));
        return;
    }
#endif
    scale = Vu_FDiv(1.0f, Vu_FAdd(0.0f, Vu_FSqrt(Vu_FDot3(a, a))));
    out[0] = Vu_FMul(a[0], scale);
    out[1] = Vu_FMul(a[1], scale);
    out[2] = Vu_FMul(a[2], scale);
}

/* Collision_CapsuleTriangle's scaling of a normal (vmul.xyz, vaddx.xyz, vaddy.xyz, vrsqrt, vmulq.xyz): n by
   1 / sqrt((z * z + x * x) + (y * y + x * x)) */
static inline void Vu_FCapsuleNormal3(float *n) {
    float xx, q;
#if VU_FLOAT_TOGETHER
    uint32_t largest;
    register VuFloatLanes r __asm__("q3");

    __asm__("vldmia %[n], {s0-s2}\n\tvmov.f32 s3, #1.0\n\t"
            "vmul.f32 s4, s0, s0\n\tvmul.f32 s5, s1, s1\n\tvmul.f32 s6, s2, s2\n\t"
            "vadd.f32 s7, s5, s4\n\tvadd.f32 s8, s6, s4\n\tvadd.f32 s9, s8, s7\n\t"
            "vsqrt.f32 s10, s9\n\tvdiv.f32 s11, s3, s10\n\t"
            "vmul.f32 s12, s0, s11\n\tvmul.f32 s13, s1, s11\n\tvmul.f32 s14, s2, s11\n\tvmov.f32 s15, s14\n\t"
            "vshl.i32 q0, q3, #1\n\tvshl.i32 q1, q1, #1\n\tvshl.i32 q2, q2, #1\n\t"
            "vmax.u32 q0, q0, q1\n\tvmax.u32 q0, q0, q2\n\tvpmax.u32 d0, d0, d1\n\tvpmax.u32 d0, d0, d0\n\t"
            "vmov.32 %[largest], d0[0]"
            : "=w"(r), [largest] "=r"(largest)
            : [n] "r"(n), "m"(*(const float(*)[3])n)
            : "d0", "d1", "d2", "d3", "d4", "d5");
    if (VU_FLOAT_LOOKS_WELL(largest)) {
        __asm__("vstmia %[n], {s12-s14}" : "=m"(*(float(*)[3])n) : [n] "r"(n), "w"(r));
        return;
    }
#endif
    xx = Vu_FMul(n[0], n[0]);
    q = Vu_FRsqrt(1.0f, Vu_FAdd(Vu_FAdd(Vu_FMul(n[2], n[2]), xx), Vu_FAdd(Vu_FMul(n[1], n[1]), xx)));
    n[0] = Vu_FMul(n[0], q);
    n[1] = Vu_FMul(n[1], q);
    n[2] = Vu_FMul(n[2], q);
}

/* a x b, each lane the difference of two products; out may be either */
static inline void Vu_FCross3(float *out, const float *a, const float *b) {
    float x, y, z;
#if VU_FLOAT_TOGETHER
    uint32_t largest;

    __asm__("vldmia %[a], {s0-s2}\n\tvldmia %[b], {s3-s5}\n\t"
            "vmul.f32 s6, s1, s5\n\tvmul.f32 s7, s2, s3\n\tvmul.f32 s8, s0, s4\n\t"
            "vmul.f32 s9, s4, s2\n\tvmul.f32 s10, s5, s0\n\tvmul.f32 s11, s3, s1\n\t"
            "vsub.f32 %[x], s6, s9\n\tvsub.f32 %[y], s7, s10\n\tvsub.f32 %[z], s8, s11\n\t"
            "vmov.f32 s0, %[x]\n\tvmov.f32 s1, %[y]\n\tvmov.f32 s4, %[z]\n\tvmov.f32 s5, s4\n\t"
            "vshl.i32 d0, d0, #1\n\tvshl.i32 d2, d2, #1\n\tvshl.i32 d3, d3, #1\n\tvshl.i32 q2, q2, #1\n\t"
            "vmax.u32 d0, d0, d2\n\tvmax.u32 d3, d3, d4\n\tvmax.u32 d0, d0, d5\n\tvmax.u32 d0, d0, d3\n\t"
            "vpmax.u32 d0, d0, d0\n\tvmov.32 %[largest], d0[0]"
            : [x] "=&t"(x), [y] "=&t"(y), [z] "=&t"(z), [largest] "=r"(largest)
            : [a] "r"(a), [b] "r"(b), "m"(*(const float(*)[3])a), "m"(*(const float(*)[3])b)
            : "d0", "d1", "d2", "d3", "d4", "d5");
    if (!VU_FLOAT_LOOKS_WELL(largest))
#endif
    {
        x = Vu_FSub(Vu_FMul(a[1], b[2]), Vu_FMul(b[1], a[2]));
        y = Vu_FSub(Vu_FMul(a[2], b[0]), Vu_FMul(b[2], a[0]));
        z = Vu_FSub(Vu_FMul(a[0], b[1]), Vu_FMul(b[0], a[1]));
    }
    out[0] = x;
    out[1] = y;
    out[2] = z;
}

/* A triangle's two edges from its corner b (a - b and c - b) and their cross product: three lanes each, and none of the
   three outputs over a corner */
static inline void Vu_FTriangleEdges(float *edge_a, float *edge_c, float *normal, const float *a, const float *b,
                                     const float *c) {
#if VU_FLOAT_TOGETHER
    uint32_t largest;

    __asm__("vldmia %[a], {s0-s2}\n\tvldmia %[b], {s3-s5}\n\tvldmia %[c], {s6-s8}\n\t"
            "vsub.f32 s0, s0, s3\n\tvsub.f32 s1, s1, s4\n\tvsub.f32 s2, s2, s5\n\t"
            "vsub.f32 s6, s6, s3\n\tvsub.f32 s7, s7, s4\n\tvsub.f32 s8, s8, s5\n\t"
            "vmul.f32 s9, s1, s8\n\tvmul.f32 s10, s2, s6\n\tvmul.f32 s11, s0, s7\n\t"
            "vmul.f32 s12, s7, s2\n\tvmul.f32 s13, s8, s0\n\tvmul.f32 s14, s6, s1\n\t"
            "vsub.f32 s3, s9, s12\n\tvsub.f32 s4, s10, s13\n\tvsub.f32 s5, s11, s14\n\tvmov.f32 s15, s14\n\t"
            "vstmia %[edge_a], {s0-s2}\n\tvstmia %[edge_c], {s6-s8}\n\tvstmia %[normal], {s3-s5}\n\t" VU_FLOAT_LARGEST16
            : [largest] "=&r"(largest)
            : [a] "r"(a), [b] "r"(b), [c] "r"(c), [edge_a] "r"(edge_a), [edge_c] "r"(edge_c), [normal] "r"(normal)
            : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "memory"); /* (six "m" operands: too many registers) */
    if (VU_FLOAT_LOOKS_WELL(largest)) {
        return;
    }
#endif
    Vu_FSubLanes3(edge_a, a, b);
    Vu_FSubLanes3(edge_c, c, b);
    Vu_FCross3(normal, edge_a, edge_c);
}

#endif
