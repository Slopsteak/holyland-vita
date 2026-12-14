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

#endif
