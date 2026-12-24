/* The matrices of the game's models in one go, with the bits the game's own calls give (port/include/port/model_maths.h).
   In the EE's float mode (KF4_EE_FLOAT_MODE), as port/math/libvu0.c. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "libvu0.h"
#include "port/model_maths.h"
#include "port/vu_float.h"

#ifdef KF4_MATRIX_CHECK
#include <stdio.h>

#include "port/host.h"

static struct {
    const char *what;
    unsigned long long times;
} checks[32];

static void counted(const char *what) {
    int i;

    for (i = 0; i < 32; i++) {
        if (checks[i].what == NULL || strcmp(checks[i].what, what) == 0) {
            checks[i].what = what;
            checks[i].times++;
            return;
        }
    }
}

void port_matrix_check_note(const char *what) {
    counted(what);
}

void port_matrix_check(const char *what, const void *got, const void *want, size_t bytes) {
    size_t i;

    counted(what);
    for (i = 0; i + 4 <= bytes; i += 4) {
        uint32_t a, b;

        memcpy(&a, (const char *)got + i, 4);
        memcpy(&b, (const char *)want + i, 4);
        if (a != b) {
            PORT_FATAL("%s: word %d is %08X, not %08X", what, (int)(i / 4), a, b);
        }
    }
}

void port_matrix_check_print(void) {
    int i;

    for (i = 0; i < 32 && checks[i].what != NULL; i++) {
        fprintf(stderr, "[stats] matrix check: %s, %llu\n", checks[i].what, checks[i].times);
    }
}
#endif

#define PI 3.1415927f

/* The game's ModelMatrix_WrapAngle (patches/game/model.patch), in the game's own floats. An angle within pi loses the
   bits that pi's addition takes. */
static float wrap_angle(float angle) {
    if (angle == 0.0f) {
        return 0.0f;
    }
    angle += PI;
    if (angle < 6.2831855f && angle > -6.2831855f) {
        return angle - PI;
    }
    return angle - (float)(int32_t)(angle / 6.2831855f) * 6.2831855f - PI;
}

#ifdef KF4_MATRIX_CHECK
/* the game's own calls (ModelMatrix_BuildPartLocal, ModelMatrix_Build, Matrix_Multiply) */
static void check_turned(const float *got, const float *scale, const float *angles, const float *position, int part) {
    float want[16];

    sceVu0UnitMatrix(want);
    want[0] = scale[0];
    want[5] = scale[1];
    want[10] = scale[2];
    if (part) {
        sceVu0RotMatrixX(want, want, wrap_angle(angles[0]));
        sceVu0RotMatrixZ(want, want, wrap_angle(angles[2]));
    } else {
        sceVu0RotMatrixZ(want, want, wrap_angle(angles[2]));
        sceVu0RotMatrixX(want, want, wrap_angle(angles[0]));
    }
    sceVu0RotMatrixY(want, want, wrap_angle(angles[1]));
    sceVu0TransMatrix(want, want, (void *)position);
    if (angles[0] != 0.0f || angles[2] != 0.0f) {
        port_matrix_check(part ? "a part's matrix" : "a model's matrix", got, want, sizeof(want));
    } else if (angles[1] != 0.0f) {
        port_matrix_check(part ? "a part's matrix, turned about y alone" : "a model's matrix, turned about y alone", got,
                          want, sizeof(want));
    } else {
        port_matrix_check(part ? "a part's matrix, not turned" : "a model's matrix, not turned", got, want, sizeof(want));
    }
}

static void check_products(const float *out, ptrdiff_t out_step, const float *m, const float *in, ptrdiff_t in_step,
                           int times) {
    float want[16], acc[4];
    int k;

    for (k = 0; k < times; k++) {
        Vu_FTransformRows(want, acc, m, (const float *)((const char *)in + in_step * k), 4);
        port_matrix_check("a product", (const char *)out + out_step * k, want, sizeof(want));
    }
}

/* Vector_Hermite and Vector_WeightedSum4 of the two curves, and the scale's line */
static void check_pose(const float *rotation, const float *position, const float *scale, const float *const from[10],
                       float ratio) {
    float squared = ratio * ratio;
    float cubed = squared * ratio;
    float basis[4], curve[2][4], line[3];
    int c, i, k;

    basis[0] = cubed + cubed - 3.0f * squared + 1.0f;
    basis[1] = cubed * -2.0f + 3.0f * squared;
    basis[2] = cubed - 2.0f * squared + ratio;
    basis[3] = cubed - squared;
    for (c = 0; c < 2; c++) {
        float vectors[16], acc[4];

        for (k = 0; k < 4; k++) {
            memcpy(vectors + k * 4, from[k * 2 + c], 12);
            vectors[k * 4 + 3] = 1.0f;
        }
        Vu_FTransform(curve[c], acc, vectors, basis);
        curve[c][3] = basis[3];
    }
    for (i = 0; i < 3; i++) {
        line[i] = from[8][i] * (1.0f - ratio) + from[9][i] * ratio;
    }
    port_matrix_check("a pose's rotation", rotation, curve[0], 16);
    port_matrix_check("a pose's position", position, curve[1], 16);
    port_matrix_check("a pose's scale", scale, line, 12);
}

/* What the calls left out would have written into VU0's registers and the scratchpad, made nonsense of: a run whose log
   and draws are still the same has nothing that reads them. */
static void spoil(float *values, int count) {
    while (count-- > 0) {
        *values++ = -47290.0f;
    }
}

static void spoil_vu0(int last_row, int rows) {
    spoil(ee_vu0.vf[1], 4 * 4);
    spoil(ee_vu0.vf[last_row], rows * 4);
    spoil(ee_vu0.acc, 4);
}
#define LONG_WAY(what) port_matrix_check_note(what)
#define SPOIL_PRODUCTS() spoil_vu0(22, 4)
#define SPOIL_POSE() (spoil_vu0(16, 1), spoil(SPR(float *, 0), 4 * 4))
#define CHECK_POSE(rotation, position, scale, from, ratio) check_pose(rotation, position, scale, from, ratio)
#define CHECK_TURNED(got, scale, angles, position, part) check_turned(got, scale, angles, position, part)
#define CHECK_PRODUCTS(out, out_step, m, in, in_step, times) check_products(out, out_step, m, in, in_step, times)
#else
#define LONG_WAY(what) ((void)0)
#define SPOIL_PRODUCTS() ((void)0)
#define SPOIL_POSE() ((void)0)
#define CHECK_POSE(rotation, position, scale, from, ratio) ((void)0)
#define CHECK_TURNED(got, scale, angles, position, part) ((void)0)
#define CHECK_PRODUCTS(out, out_step, m, in, in_step, times) ((void)0)
#endif

static int turned_off(void) {
    static int off = -1;

    if (__builtin_expect(off < 0, 0)) {
        const char *set = getenv("KF4_MODEL_MATHS");

        off = set != NULL && atoi(set) == 0;
    }
    return off;
}

#define PI_SIZE 0x80921FB6u     /* pi's bits without the sign, as the sizes below (bits << 1) */
#define SCALE_SIZE 0xBB000000u  /* 2^60's: a scale below it times cosines and sines stays below libvu0's 2^62 */
#define ANGLE_SIZE 0x89000000u  /* 2^10's: an angle a model that only turns about y may have, any the game gives one */
#define TURN_SIZE 0x80000000u   /* 2's: the cosine or sine of an angle that is not wrapped within pi can be more */
#define EXPONENT 0x7F800000u

/* x + 0, which every value here ends with: a denormal and either zero are +0 */
static inline uint32_t plain(uint32_t bits) {
    return (bits & EXPONENT) != 0 ? bits : 0;
}

#if VU_FLOAT_HOST && !defined(KF4_VU_FLOAT_CHECK)
#define MODEL_MATHS_ASM 1

static const struct {
    float polynomial[4], pi, half_pi;
    uint32_t unused[2];
    uint32_t exponents[4];
} numbers __attribute__((aligned(16))) = {
    {-0.16666657f, 0.0083330255f, -0.00019807414f, 2.601887e-06f}, PI, 1.57079637f, {0, 0}, {EXPONENT, EXPONENT, EXPONENT, 0}};

/* Three angles wrapped (+ pi, - pi) and the cosines (s0 to s2) and sines (s4 to s6) of them, the steps of libvu0.c's
   ecossin for three at a time: a result is three or more instructions from its use, where one angle alone waits for each.
   The products of a term are in ecossin's order. A sine is the root with the angle's sign: where ecossin has +0 for a root
   of zero this may have -0, which the matrices' last step (+ 0) takes away. */
#define THREE(op, a, b, c, d, e, f, g, h, i) op " " a ", " b ", " c "\n\t" op " " d ", " e ", " f "\n\t" op " " g ", " h ", " i "\n\t"
#define COSINES_AND_SINES                                                                                              \
    "vldmia %[angles], {s0-s2}\n\t"                                                                                    \
    "vldmia %[numbers], {s24-s29}\n\t"                                                                                 \
    THREE("vadd.f32", "s0", "s0", "s28", "s1", "s1", "s28", "s2", "s2", "s28")                                         \
    "vmov.f32 s30, #1.0\n\t"                                                                                           \
    THREE("vsub.f32", "s0", "s0", "s28", "s1", "s1", "s28", "s2", "s2", "s28")                                         \
    "vmov.i32 q10, #0x80000000\n\t"                                                                                    \
    "vmov q8, q0\n\t"                                                                                                  \
    "vbic q0, q0, q10\n\t"                                                                                             \
    THREE("vsub.f32", "s0", "s29", "s0", "s1", "s29", "s1", "s2", "s29", "s2")          /* t = pi / 2 - |angle| */     \
    THREE("vmul.f32", "s4", "s0", "s0", "s5", "s1", "s1", "s6", "s2", "s2")             /* t * t */                    \
    THREE("vmul.f32", "s8", "s24", "s0", "s9", "s24", "s1", "s10", "s24", "s2")                                        \
    THREE("vmul.f32", "s12", "s25", "s0", "s13", "s25", "s1", "s14", "s25", "s2")                                      \
    THREE("vmul.f32", "s16", "s26", "s0", "s17", "s26", "s1", "s18", "s26", "s2")                                      \
    THREE("vmul.f32", "s20", "s27", "s0", "s21", "s27", "s1", "s22", "s27", "s2")                                      \
    THREE("vmul.f32", "s8", "s8", "s4", "s9", "s9", "s5", "s10", "s10", "s6")                                          \
    THREE("vmul.f32", "s12", "s12", "s4", "s13", "s13", "s5", "s14", "s14", "s6")                                      \
    THREE("vmul.f32", "s16", "s16", "s4", "s17", "s17", "s5", "s18", "s18", "s6")                                      \
    THREE("vmul.f32", "s20", "s20", "s4", "s21", "s21", "s5", "s22", "s22", "s6")                                      \
    THREE("vadd.f32", "s0", "s0", "s8", "s1", "s1", "s9", "s2", "s2", "s10")                                           \
    THREE("vmul.f32", "s12", "s12", "s4", "s13", "s13", "s5", "s14", "s14", "s6")                                      \
    THREE("vmul.f32", "s16", "s16", "s4", "s17", "s17", "s5", "s18", "s18", "s6")                                      \
    THREE("vmul.f32", "s20", "s20", "s4", "s21", "s21", "s5", "s22", "s22", "s6")                                      \
    THREE("vadd.f32", "s0", "s0", "s12", "s1", "s1", "s13", "s2", "s2", "s14")                                         \
    THREE("vmul.f32", "s16", "s16", "s4", "s17", "s17", "s5", "s18", "s18", "s6")                                      \
    THREE("vmul.f32", "s20", "s20", "s4", "s21", "s21", "s5", "s22", "s22", "s6")                                      \
    THREE("vadd.f32", "s0", "s0", "s16", "s1", "s1", "s17", "s2", "s2", "s18")                                         \
    THREE("vmul.f32", "s20", "s20", "s4", "s21", "s21", "s5", "s22", "s22", "s6")                                      \
    "vldmia %[scale], {s8-s10}\n\t"                                                                                    \
    THREE("vadd.f32", "s0", "s0", "s20", "s1", "s1", "s21", "s2", "s2", "s22")          /* the cosines */              \
    THREE("vmul.f32", "s4", "s0", "s0", "s5", "s1", "s1", "s6", "s2", "s2")                                            \
    THREE("vsub.f32", "s4", "s30", "s4", "s5", "s30", "s5", "s6", "s30", "s6")          /* 1 - cosine^2 */             \
    "vbic q1, q1, q10\n\t"                                                                                             \
    "vsqrt.f32 s4, s4\n\tvsqrt.f32 s5, s5\n\tvsqrt.f32 s6, s6\n\t"

/* The three rows in s16 to s26 with every zero +0 and the last column 0, the position's row, and the store */
#define ROWS_OUT                                                                                                       \
    "add %[numbers], %[numbers], #32\n\t"                                                                              \
    "vld1.32 {d20-d21}, [%[numbers]]\n\t"                                                                              \
    "vldmia %[position], {s12-s14}\n\t"                                                                                \
    "vtst.32 q8, q4, q10\n\tvtst.32 q9, q5, q10\n\tvtst.32 q11, q6, q10\n\tvtst.32 q12, q3, q10\n\t"                   \
    "vand q4, q4, q8\n\tvand q5, q5, q9\n\tvand q6, q6, q11\n\tvand q3, q3, q12\n\t"                                   \
    "vmov.f32 s15, #1.0\n\t"                                                                                           \
    "vst1.32 {d8-d11}, [%[out]]!\n\tvst1.32 {d12-d13}, [%[out]]!\n\tvst1.32 {d6-d7}, [%[out]]"

#define TURNED_ASM(products)                                                                                           \
    const void *k = &numbers;                                                                                          \
    __asm__ __volatile__(COSINES_AND_SINES products ROWS_OUT                                                           \
                         : [out] "+&r"(out), [numbers] "+&r"(k)                                                        \
                         : [scale] "r"(scale), [angles] "r"(angles), [position] "r"(position)                          \
                         : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d8", "d9", "d10", "d11", "d12", "d13",     \
                           "d14", "d15", "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23", "d24", "d25", "memory")

/* scale s8 s9 s10, cosines s0 s1 s2, sines s4 s5 s6 of x, y, z */
static void turned_xzy(float *out, const float *scale, const float *angles, const float *position) {
    TURNED_ASM("vmul.f32 s11, s8, s2\n\t"   /* the first row by z: its x */
               "vmul.f32 s12, s9, s0\n\t"   /* the second by x: its y */
               "vmul.f32 s15, s10, s0\n\t"  /* the third by x: its z */
               "vbit q1, q8, q10\n\t"       /* (the sines' signs) */
               "vmul.f32 s16, s11, s1\n\t"
               "vmul.f32 s21, s12, s2\n\t"
               "vmul.f32 s13, s9, s4\n\t"   /* the second by x: its z */
               "vmul.f32 s14, s10, s4\n\t"  /* the third by x: its y, less than nothing */
               "vmul.f32 s17, s8, s6\n\t"
               "vnmul.f32 s18, s11, s5\n\t"
               "vmul.f32 s28, s12, s6\n\t"  /* the second by z: its x, less than nothing */
               "vmul.f32 s26, s15, s1\n\t"
               "vmul.f32 s29, s14, s6\n\t"  /* the third by z: its x */
               "vnmul.f32 s25, s14, s2\n\t"
               "vmul.f32 s20, s13, s5\n\t"
               "vmul.f32 s22, s13, s1\n\t"
               "vmul.f32 s24, s15, s5\n\t"
               "vmls.f32 s26, s29, s5\n\t"
               "vmls.f32 s20, s28, s1\n\t"
               "vmla.f32 s22, s28, s5\n\t"
               "vmla.f32 s24, s29, s1\n\t");
}

static void turned_zxy(float *out, const float *scale, const float *angles, const float *position) {
    TURNED_ASM("vmul.f32 s11, s8, s2\n\t"   /* the first row by z: its x */
               "vmul.f32 s14, s9, s2\n\t"   /* the second by z: its y */
               "vmul.f32 s15, s10, s0\n\t"  /* the third by x: its z */
               "vbit q1, q8, q10\n\t"       /* (the sines' signs) */
               "vmul.f32 s12, s8, s6\n\t"   /* the first by z: its y */
               "vmul.f32 s13, s9, s6\n\t"   /* the second by z: its x, less than nothing */
               "vnmul.f32 s25, s10, s4\n\t"
               "vmul.f32 s21, s14, s0\n\t"
               "vmul.f32 s29, s14, s4\n\t"  /* the second by x: its z */
               "vmul.f32 s17, s12, s0\n\t"
               "vmul.f32 s28, s12, s4\n\t"  /* the first by x: its z */
               "vmul.f32 s24, s15, s5\n\t"
               "vmul.f32 s26, s15, s1\n\t"
               "vmul.f32 s20, s29, s5\n\t"
               "vmul.f32 s22, s29, s1\n\t"
               "vmul.f32 s16, s28, s5\n\t"
               "vmul.f32 s18, s28, s1\n\t"
               "vmls.f32 s20, s13, s1\n\t"
               "vmla.f32 s22, s13, s5\n\t"
               "vmla.f32 s16, s11, s1\n\t"
               "vmls.f32 s18, s11, s5\n\t");
}
#else
#define MODEL_MATHS_ASM 0

/* The same a step at a time. Only what is not times a zero of the matrix so far is worked out: such a product is a zero,
   which changes a sum in no more than the sign of a zero, and the last step's + 0 makes those +0. */
static void cosines_and_sines(const float *angles, float *c, float *s) {
    int i;

    for (i = 0; i < 3; i++) {
        port_cos_sin(wrap_angle(angles[i]), &c[i], &s[i]);
    }
}

/* the last turn, about y, of a row (x, y, z), and the + 0 */
static void by_y(float *row, float x, float y, float z, float c, float s) {
    row[0] = Vu_FAddIn(Vu_FAddIn(Vu_FMulIn(z, s), Vu_FMulIn(x, c)), 0.0f);
    row[1] = Vu_FAddIn(y, 0.0f);
    row[2] = Vu_FAddIn(Vu_FAddIn(Vu_FMulIn(z, c), Vu_FMulIn(x, Vu_FSubIn(0.0f, s))), 0.0f);
    row[3] = 0.0f;
}

static void put_position(float *row, const float *position) {
    uint32_t bits[4];
    int i;

    memcpy(bits, position, 12);
    for (i = 0; i < 3; i++) {
        bits[i] = plain(bits[i]);
    }
    bits[3] = 0x3F800000u;
    memcpy(row, bits, 16);
}

static void turned_xzy(float *out, const float *scale, const float *angles, const float *position) {
    float c[3], s[3], y, z;

    cosines_and_sines(angles, c, s);
    by_y(out, Vu_FMulIn(scale[0], c[2]), Vu_FMulIn(scale[0], s[2]), 0.0f, c[1], s[1]);
    y = Vu_FMulIn(scale[1], c[0]);
    z = Vu_FMulIn(scale[1], s[0]);
    by_y(out + 4, Vu_FMulIn(y, Vu_FSubIn(0.0f, s[2])), Vu_FMulIn(y, c[2]), z, c[1], s[1]);
    y = Vu_FMulIn(scale[2], Vu_FSubIn(0.0f, s[0]));
    z = Vu_FMulIn(scale[2], c[0]);
    by_y(out + 8, Vu_FMulIn(y, Vu_FSubIn(0.0f, s[2])), Vu_FMulIn(y, c[2]), z, c[1], s[1]);
    put_position(out + 12, position);
}

static void turned_zxy(float *out, const float *scale, const float *angles, const float *position) {
    float c[3], s[3], y;

    cosines_and_sines(angles, c, s);
    y = Vu_FMulIn(scale[0], s[2]);
    by_y(out, Vu_FMulIn(scale[0], c[2]), Vu_FMulIn(y, c[0]), Vu_FMulIn(y, s[0]), c[1], s[1]);
    y = Vu_FMulIn(scale[1], c[2]);
    by_y(out + 4, Vu_FMulIn(scale[1], Vu_FSubIn(0.0f, s[2])), Vu_FMulIn(y, c[0]), Vu_FMulIn(y, s[0]), c[1], s[1]);
    by_y(out + 8, 0.0f, Vu_FMulIn(scale[2], Vu_FSubIn(0.0f, s[0])), Vu_FMulIn(scale[2], c[0]), c[1], s[1]);
    put_position(out + 12, position);
}
#endif

/* What both orders are when the model does not turn about x and z (a cosine of 1 and a sine of +0: as libvu0.c's
   turn_by_zero, the value itself or +0): the scale turned about y, or alone. The things of a map stand at the same angle
   frame after frame, so the last angles' cosines and sines are kept. 0 when one of them is too large to say that no
   product is. */
static int turned_y(float *out, const uint32_t *scale, uint32_t angle, const uint32_t *position) {
    static struct {
        uint32_t angle; /* (0: none) */
        float c, s;
    } kept[256];
    uint32_t bits[16];

    memset(bits, 0, sizeof(bits));
    bits[5] = plain(scale[1]);
    bits[12] = plain(position[0]);
    bits[13] = plain(position[1]);
    bits[14] = plain(position[2]);
    bits[15] = 0x3F800000u;
    if (angle << 1 == 0) {
        bits[0] = plain(scale[0]);
        bits[10] = plain(scale[2]);
        memcpy(out, bits, sizeof(bits));
        return 1;
    }
    {
        uint32_t place = angle * 2654435761u >> 24;
        float c, s, x = vu_float_from_bits(scale[0]), z = vu_float_from_bits(scale[2]);

        if (kept[place].angle != angle) {
            port_cos_sin(wrap_angle(vu_float_from_bits(angle)), &c, &s);
            if (vu_float_bits(c) << 1 > TURN_SIZE || vu_float_bits(s) << 1 > TURN_SIZE) {
                return 0;
            }
            kept[place].c = c;
            kept[place].s = s;
            kept[place].angle = angle;
        } else {
            c = kept[place].c;
            s = kept[place].s;
        }
        memcpy(out, bits, sizeof(bits));
        out[0] = Vu_FAddIn(Vu_FMulIn(x, c), 0.0f);
        out[2] = Vu_FAddIn(Vu_FMulIn(x, Vu_FSubIn(0.0f, s)), 0.0f);
        out[8] = Vu_FAddIn(Vu_FMulIn(z, s), 0.0f);
        out[10] = Vu_FAddIn(Vu_FMulIn(z, c), 0.0f);
        return 1;
    }
}

/* (each operand looked at where it is in memory, by the integer side) */
static inline int within(const uint32_t *bits, uint32_t size) {
    return bits[0] << 1 < size && bits[1] << 1 < size && bits[2] << 1 < size;
}

static inline int turned(float *out, const float *scale, const float *angles, const float *position, int part) {
    uint32_t s[3], a[3], p[3];
    int made;

    memcpy(s, scale, sizeof(s));
    memcpy(a, angles, sizeof(a));
    memcpy(p, position, sizeof(p));
    if (!within(s, SCALE_SIZE) || turned_off()) {
        made = 0;
    } else if ((a[0] | a[2]) << 1 == 0) {
        made = a[1] << 1 < ANGLE_SIZE && turned_y(out, s, a[1], p);
    } else if ((made = within(a, PI_SIZE)) == 0) {
        /* (the long way) */
    } else if (part) {
        turned_xzy(out, scale, angles, position);
    } else {
        turned_zxy(out, scale, angles, position);
    }
    if (!made) {
        LONG_WAY(part ? "a part's matrix, left to the long way" : "a model's matrix, left to the long way");
        return 0;
    }
    CHECK_TURNED(out, scale, angles, position, part);
    return 1;
}

int port_part_matrix(float *out, const float *scale, const float *angles, const float *position) {
    return turned(out, scale, angles, position, 1);
}

int port_model_matrix(float *out, const float *scale, const float *angles, const float *position) {
    return turned(out, scale, angles, position, 0);
}

/* A product of two such matrices is a row at a time ((m0 * x + m1 * y) + m2 * z) + m3 * w with a w of 0 for the first
   three rows and 1 for the last, so of the 64 products and 48 sums 36 and 27 are left: m3 * 0 is a zero with m3's sign,
   which still has a say in the sign of a sum that is zero. (Each row's own last value is 0 or 1 whatever the rest.) */
static int affine_products(float *out, ptrdiff_t out_step, const float *m, const float *in, ptrdiff_t in_step, int count) {
#if MODEL_MATHS_ASM
    static const uint32_t unit[4] = {0, 0, 0, 0x3F800000u};
    uint32_t bad;

    /* m's values in s16 to s27 (x, y, z of the four rows), its last column and sizes looked at; q8 the zeros m3 * 0 is;
       q9 the largest size of all, q10 what is wrong with a last column. A row's results are twelve instructions apart in
       the chain of their sums, as long as this chip takes for one. The sums with q8 are NEON's: nothing is rounded in
       them. */
    __asm__ __volatile__(
        "vld4.32 {d24, d26, d28, d30}, [%[m]]!\n\t"
        "vld4.32 {d25, d27, d29, d31}, [%[m]]\n\t"
        "vld1.32 {d22-d23}, [%[unit]]\n\t"
        "vmov q4, q12\n\tvmov q5, q13\n\tvmov q6, q14\n\t"
        "vmov.i32 q7, #0\n\t"
        "vmov.i32 q8, #0x80000000\n\t"
        "vshl.i32 q12, q12, #1\n\tvshl.i32 q13, q13, #1\n\tvshl.i32 q14, q14, #1\n\t"
        "vmov.f32 s28, s19\n\tvmov.f32 s29, s23\n\tvmov.f32 s30, s27\n\t"
        "vmax.u32 q9, q12, q13\n\t"
        "veor q10, q15, q11\n\t"
        "vand q8, q8, q7\n\t"
        "vmax.u32 q9, q9, q14\n\t"
        "vmov.i32 q0, #0\n\tvmov.i32 q1, #0\n\tvmov.i32 q2, #0\n\t"
        "vmov.f32 s15, #1.0\n"
        "1:\n\t"
        "vld4.32 {d24, d26, d28, d30}, [%[in]]!\n\t"
        "vld4.32 {d25, d27, d29, d31}, [%[in]], %[in_step]\n\t"
        "subs %[n], %[n], #1\n\t"
        "vmov q7, q12\n\t"
        "vshl.i32 q12, q12, #1\n\t"
        "veor q15, q15, q11\n\t"
        "vmul.f32 s0, s16, s28\n\tvmul.f32 s1, s20, s28\n\tvmul.f32 s2, s24, s28\n\t"
        "vmul.f32 s4, s16, s29\n\tvmul.f32 s5, s20, s29\n\tvmul.f32 s6, s24, s29\n\t"
        "vmul.f32 s8, s16, s30\n\tvmul.f32 s9, s20, s30\n\tvmul.f32 s10, s24, s30\n\t"
        "vmul.f32 s12, s16, s31\n\tvmul.f32 s13, s20, s31\n\tvmul.f32 s14, s24, s31\n\t"
        "vmov q7, q13\n\t"
        "vmax.u32 q9, q9, q12\n\t"
        "vshl.i32 q13, q13, #1\n\t"
        "vorr q10, q10, q15\n\t"
        "vmla.f32 s0, s17, s28\n\tvmla.f32 s1, s21, s28\n\tvmla.f32 s2, s25, s28\n\t"
        "vmla.f32 s4, s17, s29\n\tvmla.f32 s5, s21, s29\n\tvmla.f32 s6, s25, s29\n\t"
        "vmla.f32 s8, s17, s30\n\tvmla.f32 s9, s21, s30\n\tvmla.f32 s10, s25, s30\n\t"
        "vmla.f32 s12, s17, s31\n\tvmla.f32 s13, s21, s31\n\tvmla.f32 s14, s25, s31\n\t"
        "vmov q7, q14\n\t"
        "vmax.u32 q9, q9, q13\n\t"
        "vshl.i32 q14, q14, #1\n\t"
        "vmla.f32 s0, s18, s28\n\tvmla.f32 s1, s22, s28\n\tvmla.f32 s2, s26, s28\n\t"
        "vmla.f32 s12, s18, s31\n\tvmla.f32 s13, s22, s31\n\tvmla.f32 s14, s26, s31\n\t"
        "vmla.f32 s4, s18, s29\n\tvmla.f32 s5, s22, s29\n\tvmla.f32 s6, s26, s29\n\t"
        "vmla.f32 s8, s18, s30\n\tvmla.f32 s9, s22, s30\n\tvmla.f32 s10, s26, s30\n\t"
        "vmax.u32 q9, q9, q14\n\t"
        "vadd.f32 s12, s12, s19\n\tvadd.f32 s13, s13, s23\n\tvadd.f32 s14, s14, s27\n\t"
        "vadd.f32 q0, q0, q8\n\tvadd.f32 q1, q1, q8\n\tvadd.f32 q2, q2, q8\n\t"
        "vst1.32 {d0-d3}, [%[out]]!\n\t"
        "vst1.32 {d4-d7}, [%[out]], %[out_step]\n\t"
        "bne 1b\n\t"
        "vmov.i32 q7, #0xBD000000\n\t"
        "vcge.u32 q9, q9, q7\n\t"
        "vorr q9, q9, q10\n\t"
        "vorr d18, d18, d19\n\t"
        "vpmax.u32 d18, d18, d18\n\t"
        "vmov.32 %[bad], d18[0]"
        : [out] "+&r"(out), [m] "+&r"(m), [in] "+&r"(in), [n] "+&r"(count), [bad] "=r"(bad)
        : [unit] "r"(unit), [in_step] "r"(in_step - 32), [out_step] "r"(out_step - 32)
        : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d8", "d9", "d10", "d11", "d12", "d13", "d14", "d15", "d16",
          "d17", "d18", "d19", "d20", "d21", "d22", "d23", "d24", "d25", "d26", "d27", "d28", "d29", "d30", "d31", "cc",
          "memory");
    return bad == 0;
#else
    int k, i, j;

    for (k = -1; k < count; k++) { /* (-1: m) */
        uint32_t bits[16];

        memcpy(bits, k < 0 ? (const char *)m : (const char *)in + in_step * k, sizeof(bits));
        if ((bits[3] | bits[7] | bits[11]) != 0 || bits[15] != 0x3F800000u) {
            return 0;
        }
        for (i = 0; i < 15; i++) {
            if (bits[i] << 1 >= 0xBD000000u) {
                return 0;
            }
        }
    }
    for (k = 0; k < count; k++) {
        const float *p = (const float *)((const char *)in + in_step * k);
        float *to = (float *)((char *)out + out_step * k);
        float r[16];

        for (i = 0; i < 4; i++) {
            for (j = 0; j < 3; j++) {
                float sum = Vu_FMulIn(m[j], p[i * 4]);

                sum = Vu_FAddIn(sum, Vu_FMulIn(m[4 + j], p[i * 4 + 1]));
                sum = Vu_FAddIn(sum, Vu_FMulIn(m[8 + j], p[i * 4 + 2]));
                r[i * 4 + j] = Vu_FAddIn(sum, i == 3 ? m[12 + j]
                                                     : vu_float_from_bits(vu_float_bits(m[12 + j]) & VU_FLOAT_SIGN));
            }
            r[i * 4 + 3] = i == 3 ? 1.0f : 0.0f;
        }
        memcpy(to, r, sizeof(r));
    }
    return 1;
#endif
}

int port_affine_products(float *out, ptrdiff_t out_step, const float *m, const float *in, ptrdiff_t in_step, int count) {
    if (count < 1) {
        return 1;
    }
    if (turned_off() || !affine_products(out, out_step, m, in, in_step, count)) {
        LONG_WAY("products left to the long way");
        return 0;
    }
    if (out != in) {
        CHECK_PRODUCTS(out, out_step, m, in, in_step, count);
    }
    SPOIL_PRODUCTS();
    return 1;
}

/* Vector_Hermite's four weights, once for both curves, then its two sums and Motion_StepModel's scale */
static int pose(float *rotation, float *position, float *scale, const float *const from[10], float ratio) {
#if MODEL_MATHS_ASM
    register float r __asm__("s0") = ratio;
    uint32_t t, flags;

    /* The rotation's sum in s12 to s14 and the position's in s4 to s6, six instructions apart; the weights in s28 to s31.
       q8 is the largest size of the vectors. flags: 2 for a size of 2^62 or more, 1 for an angle beyond pi. */
    __asm__ __volatile__(
        "vmul.f32 s1, s0, s0\n\t"
        "vmov.f32 s2, #3.0\n\tvmov.f32 s3, #1.0\n\tvmov.f32 s4, #2.0\n\tvmov.f32 s5, #-2.0\n\t"
        "ldr %[t], [%[from]], #4\n\tvldmia %[t], {s16-s18}\n\t"
        "vmul.f32 s6, s1, s0\n\t"
        "vmul.f32 s7, s1, s2\n\t"
        "vmul.f32 s8, s1, s4\n\t"
        "vsub.f32 s9, s3, s0\n\t"
        "ldr %[t], [%[from]], #4\n\tvldmia %[t], {s19-s21}\n\t"
        "vadd.f32 s10, s6, s6\n\t"
        "vmul.f32 s11, s6, s5\n\t"
        "vsub.f32 s8, s6, s8\n\t"
        "vsub.f32 s31, s6, s1\n\t"  /* cube - square */
        "ldr %[t], [%[from]], #4\n\tvldmia %[t], {s22-s24}\n\t"
        "vsub.f32 s10, s10, s7\n\t"
        "vadd.f32 s29, s11, s7\n\t"  /* cube * -2 + 3 * square */
        "vadd.f32 s30, s8, s0\n\t"   /* cube - 2 * square + ratio */
        "ldr %[t], [%[from]], #4\n\tvldmia %[t], {s25-s27}\n\t"
        "vadd.f32 s28, s10, s3\n\t"  /* cube + cube - 3 * square + 1 */
        "vshl.i32 q8, q4, #1\n\tvshl.i32 q9, q5, #1\n\tvshl.i32 q10, q6, #1\n\t"
        "vmax.u32 q8, q8, q9\n\t"
        "vmul.f32 s12, s16, s28\n\tvmul.f32 s13, s17, s28\n\tvmul.f32 s14, s18, s28\n\t"
        "vmul.f32 s4, s19, s28\n\tvmul.f32 s5, s20, s28\n\tvmul.f32 s6, s21, s28\n\t"
        "ldr %[t], [%[from]], #4\n\tvldmia %[t], {s16-s18}\n\t"
        "ldr %[t], [%[from]], #4\n\tvldmia %[t], {s19-s21}\n\t"
        "vmax.u32 q8, q8, q10\n\t"
        "vmla.f32 s12, s22, s29\n\tvmla.f32 s13, s23, s29\n\tvmla.f32 s14, s24, s29\n\t"
        "vmla.f32 s4, s25, s29\n\tvmla.f32 s5, s26, s29\n\tvmla.f32 s6, s27, s29\n\t"
        "ldr %[t], [%[from]], #4\n\tvldmia %[t], {s22-s24}\n\t"
        "ldr %[t], [%[from]], #4\n\tvldmia %[t], {s25-s27}\n\t"
        "vmla.f32 s12, s16, s30\n\tvmla.f32 s13, s17, s30\n\tvmla.f32 s14, s18, s30\n\t"
        "vmla.f32 s4, s19, s30\n\tvmla.f32 s5, s20, s30\n\tvmla.f32 s6, s21, s30\n\t"
        "vshl.i32 q9, q4, #1\n\tvshl.i32 q10, q5, #1\n\tvshl.i32 q11, q6, #1\n\t"
        "vmla.f32 s12, s22, s31\n\tvmla.f32 s13, s23, s31\n\tvmla.f32 s14, s24, s31\n\t"
        "vmla.f32 s4, s25, s31\n\tvmla.f32 s5, s26, s31\n\tvmla.f32 s6, s27, s31\n\t"
        "ldr %[t], [%[from]], #4\n\tvldmia %[t], {s16-s18}\n\t"
        "ldr %[t], [%[from]], #4\n\tvldmia %[t], {s19-s21}\n\t"
        "vmax.u32 q8, q8, q9\n\tvmax.u32 q10, q10, q11\n\t"
        "vmul.f32 s22, s16, s9\n\tvmul.f32 s23, s17, s9\n\tvmul.f32 s24, s18, s9\n\t"
        "vmax.u32 q8, q8, q10\n\t"
        "vdup.32 q11, %[pi]\n\t"
        "vmov.i32 q10, #0xBD000000\n\t"
        "vmov.f32 s15, s14\n\t"
        "vmla.f32 s22, s19, s0\n\tvmla.f32 s23, s20, s0\n\tvmla.f32 s24, s21, s0\n\t"
        "vshl.i32 q9, q3, #1\n\t"
        "vcge.u32 q8, q8, q10\n\t"
        "vcgt.u32 q9, q9, q11\n\t"
        "vmov.f32 s15, s31\n\tvmov.f32 s7, s31\n\t"
        "vshr.u32 q8, q8, #31\n\t"
        "vshr.u32 q9, q9, #31\n\t"
        "vshl.i32 q8, q8, #1\n\t"
        "vst1.32 {d6-d7}, [%[rotation]]\n\t"
        "vst1.32 {d2-d3}, [%[position]]\n\t"
        "vorr q8, q8, q9\n\t"
        "vstmia %[scale], {s22-s24}\n\t"
        "vorr d16, d16, d17\n\t"
        "vrev64.32 d17, d16\n\t"
        "vorr d16, d16, d17\n\t"
        "vmov.32 %[flags], d16[0]"
        : [from] "+&r"(from), [t] "=&r"(t), [flags] "=r"(flags), "+t"(r)
        : [rotation] "r"(rotation), [position] "r"(position), [scale] "r"(scale), [pi] "r"(PI_SIZE)
        : "s1", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d8", "d9", "d10", "d11", "d12", "d13", "d14", "d15", "d16",
          "d17", "d18", "d19", "d20", "d21", "d22", "d23", "memory");
    return (flags & 2) != 0 ? 0 : flags + 1;
#else
    float square = ratio * ratio;
    float cube = square * ratio;
    float weights[4];
    uint32_t bits;
    int i, k, beyond = 0;

    for (k = 0; k < 8; k++) {
        for (i = 0; i < 3; i++) {
            if (vu_float_bits(from[k][i]) << 1 >= 0xBD000000u) {
                return 0;
            }
        }
    }
    weights[0] = cube + cube - 3.0f * square + 1.0f;
    weights[1] = cube * -2.0f + 3.0f * square;
    weights[2] = cube - 2.0f * square + ratio;
    weights[3] = cube - square;
    for (i = 0; i < 3; i++) {
        float turned = Vu_FMulIn(from[0][i], weights[0]);
        float moved = Vu_FMulIn(from[1][i], weights[0]);

        for (k = 1; k < 4; k++) {
            turned = Vu_FAddIn(turned, Vu_FMulIn(from[k * 2][i], weights[k]));
            moved = Vu_FAddIn(moved, Vu_FMulIn(from[k * 2 + 1][i], weights[k]));
        }
        bits = vu_float_bits(turned);
        beyond |= bits << 1 > PI_SIZE;
        rotation[i] = turned;
        position[i] = moved;
        scale[i] = from[8][i] * (1.0f - ratio) + from[9][i] * ratio;
    }
    rotation[3] = position[3] = weights[3];
    return 1 + beyond;
#endif
}

int port_pose(float *rotation, float *position, float *scale, const float *const from[10], float ratio) {
    int done = turned_off() ? 0 : pose(rotation, position, scale, from, ratio);

    if (done == 0) {
        LONG_WAY("a pose left to the long way");
        return 0;
    }
    CHECK_POSE(rotation, position, scale, from, ratio);
    SPOIL_POSE();
    return done;
}
