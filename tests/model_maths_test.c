/* The matrices of the game's models in one go (port/math/model_maths.c) against the calls they stand for
   (ModelMatrix_BuildPartLocal, ModelMatrix_Build, Matrix_Multiply, Vector_Hermite), bit for bit, in the EE's float mode. */
#undef KF4_MATRIX_CHECK /* (the running game's: port/include/port/model_maths.h) */
#include <stdio.h>

#include "../port/math/libvu0.c"
#include "../port/math/model_maths.c"
#include "port/platform.h"

static int bad;

#ifdef KF4_VU_FLOAT_CHECK /* (vu_float_check's way out) */
#include <stdarg.h>
#include <stdlib.h>

void port_fatal(const char *file, int line, const char *fmt, ...) {
    va_list args;

    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fprintf(stderr, " (%s:%d)\n", file, line);
    exit(1);
}
#endif

static uint32_t next(void) {
    static uint64_t x = 88172645463325252ull;

    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return (uint32_t)(x >> 16);
}

/* a float of a game's size; now and then a zero of either sign, a denormal, a size about `edge`'s, or anything at all */
static float value(uint32_t edge) {
    uint32_t kind = next() % 64;

    if (kind < 12) {
        return vu_float_from_bits(next() & 0x80000000u);
    }
    if (kind == 12) {
        return vu_float_from_bits(next());
    }
    if (kind == 13) {
        return vu_float_from_bits(next() & 0x807FFFFFu);
    }
    if (kind == 14) {
        return vu_float_from_bits((edge >> 1) + next() % 5u - 2u + (next() & 0x80000000u));
    }
    if (kind == 15) {
        return next() & 1 ? 1.0f : -1.0f;
    }
    return vu_float_from_bits((next() & 0x807FFFFFu) | (100u + next() % 50u) << 23);
}

/* a value that the functions take, but for one in many */
static float sane(uint32_t edge) {
    float v = value(edge);

    return vu_float_bits(v) << 1 >= edge && next() % 16 != 0 ? 0.75f : v;
}

static float angle_of(void) {
    switch (next() % 16) {
    case 0:
    case 1:
        return 0.0f;
    case 2:
        return -0.0f;
    case 3: /* about pi */
        return vu_float_from_bits(0x40490FDBu ^ (next() & 0x80000003u));
    case 4: /* about a quarter turn */
        return vu_float_from_bits(0x3FC90FDBu ^ (next() & 0x80000003u));
    case 5:
        return next() % 8 ? 0.0f : value(PI_SIZE);
    case 6: /* very small */
        return vu_float_from_bits((next() & 0x807FFFFFu) | (next() % 110u) << 23);
    default:
        return ((int32_t)next() % 3141592) * 1e-6f;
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

static void the_long_way(float *matrix, const float *scale, const float *angles, float *position, int part) {
    sceVu0UnitMatrix(matrix);
    matrix[0] = scale[0];
    matrix[5] = scale[1];
    matrix[10] = scale[2];
    if (part) {
        sceVu0RotMatrixX(matrix, matrix, wrap_angle(angles[0]));
        sceVu0RotMatrixZ(matrix, matrix, wrap_angle(angles[2]));
    } else {
        sceVu0RotMatrixZ(matrix, matrix, wrap_angle(angles[2]));
        sceVu0RotMatrixX(matrix, matrix, wrap_angle(angles[0]));
    }
    sceVu0RotMatrixY(matrix, matrix, wrap_angle(angles[1]));
    sceVu0TransMatrix(matrix, matrix, position);
}

/* Motion_StepModel's part between two keys, with Vector_Hermite and Vector_WeightedSum4, before the angles are brought
   back into -pi..pi */
static void the_long_pose(float *rotation, float *position, float *scale, const float *const from[10], float ratio) {
    float squared = ratio * ratio;
    float cubed = squared * ratio;
    float basis[4], acc[4], vectors[16];
    int c, i, k;

    basis[0] = cubed + cubed - 3.0f * squared + 1.0f;
    basis[1] = cubed * -2.0f + 3.0f * squared;
    basis[2] = cubed - 2.0f * squared + ratio;
    basis[3] = cubed - squared;
    for (c = 0; c < 2; c++) {
        float *to = c == 0 ? rotation : position;

        for (k = 0; k < 4; k++) {
            memcpy(vectors + k * 4, from[k * 2 + c], 12);
            vectors[k * 4 + 3] = 1.0f;
        }
        Vu_FTransform(to, acc, vectors, basis);
        to[3] = basis[3];
    }
    for (i = 0; i < 3; i++) {
        scale[i] = from[8][i] * (1.0f - ratio) + from[9][i] * ratio;
    }
}

/* the angle as Motion_StepModel brings it back */
static float brought_back(float angle) {
    angle -= (float)(int32_t)(angle / 6.2831855f) * 6.2831855f;
    if (3.1415927f < angle) {
        angle -= 6.2831855f;
    } else if (angle < -3.1415927f) {
        angle += 6.2831855f;
    }
    return angle;
}

static int poses(void) {
    static float vectors[10][3];
    int n, i, k, taken = 0;

    for (n = 0; n < 1000000; n++) {
        const float *from[10];
        float got[13], old[13], ratio;
        uint32_t length = (1 + next() % (n & 1 ? 40 : 65535)) << 8;
        int done, may = 1, within_pi = 1;

        for (k = 0; k < 10; k++) {
            /* (two of them may be the same vector, as the keys of a pose held have) */
            from[k] = vectors[next() % 8 == 0 ? next() % 10 : (uint32_t)k];
            for (i = 0; i < 3; i++) {
                vectors[k][i] = n % 4 ? ((int32_t)next() >> (next() % 24)) * 2e-9f : sane(0xBD000000u);
                if (next() % 8 == 0) {
                    vectors[k][i] = next() & 1 ? -0.0f : 0.0f;
                }
            }
        }
        for (k = 0; k < 8; k++) {
            for (i = 0; i < 3; i++) {
                may &= vu_float_bits(from[k][i]) << 1 < 0xBD000000u;
            }
        }
        ratio = next() % 16 == 0 ? (float)(next() & 1) : (float)(next() % (length + 1)) / (float)length;
        memset(got, 0x55, sizeof(got));
        memset(old, 0x55, sizeof(old));
        done = port_pose(got, got + 4, got + 8, from, ratio);
        if ((done != 0) != may) {
            bad++;
            printf("a pose, case %d: %s\n", n, done ? "done with operands it is not for" : "not done");
        }
        if (!done) {
            continue;
        }
        taken++;
        the_long_pose(old, old + 4, old + 8, from, ratio);
        same("a pose", got, old, 13, n);
        for (i = 0; i < 3; i++) {
            float back = brought_back(old[i]);

            if (done == 1) {
                same("an angle within pi", &got[i], &back, 1, n);
            }
            within_pi &= !(old[i] > 3.1415927f) && !(old[i] < -3.1415927f);
        }
        if ((done == 1) != within_pi) {
            bad++;
            printf("a pose, case %d: %d for its angles\n", n, done);
        }
    }
    return taken;
}

int main(void) {
    static float in[9 * 32], out[9 * 20], want[9 * 20];
    uint32_t saved = port_host_float_begin();
    int n, i, k, taken = 0, products = 0, posed;

    port_host_float_end(PORT_MXCSR_EE);
    for (n = 0; n < 1000000; n++) {
        float scale[3], angles[4], position[4], got[17], old[16];
        int part = n & 1, done;

        for (i = 0; i < 3; i++) {
            scale[i] = sane(SCALE_SIZE);
            angles[i] = angle_of();
            position[i] = value(0xFF000000u);
        }
        if (n % 3 == 0) {
            angles[0] = angles[2] = next() & 1 ? 0.0f : -0.0f;
            if (n % 4 == 0) { /* (any angle about y then) */
                angles[1] = ((int32_t)next() % 1100000) * 1e-3f / (float)(1u << next() % 10u);
            }
        }
        angles[3] = position[3] = 5.0f;
        memset(got, 0x55, sizeof(got));
        done = part ? port_part_matrix(got, scale, angles, position) : port_model_matrix(got, scale, angles, position);
        if (done) {
            taken++;
            the_long_way(old, scale, angles, position, part);
            same(part ? "a part's matrix" : "a model's matrix", got, old, 16, n);
        }
        if (vu_float_bits(got[16]) != 0x55555555u) {
            bad++;
            printf("a matrix: written past its end\n");
        }
    }
    for (n = 0; n < 1000000; n++) {
        int count = 1 + (int)(next() % 8), done, may = 1;
        Mat m;
        Vec acc;

        /* (a matrix that turns, scales and moves, some values of it anything; in is 32 floats apart, out 20) */
        for (k = -1; k < count; k++) {
            float *p = k < 0 ? m[0] : in + k * 32;

            for (i = 0; i < 16; i++) {
                p[i] = i % 4 == 3 ? 0.0f : n % 4 ? ((int32_t)next() >> (next() % 24)) * 1e-7f : value(0xBD000000u);
                if (n % 4 != 0 && next() % 4 == 0) {
                    p[i] = next() & 1 && i % 4 != 3 ? -0.0f : 0.0f;
                }
            }
            p[15] = 1.0f;
            if (n % 64 == 0 && next() % 4 == 0) {
                p[3 + 4 * (next() % 4)] = value(0xBD000000u);
            }
            for (i = 0; i < 16; i++) {
                may &= i % 4 == 3 ? vu_float_bits(p[i]) == (i == 15 ? 0x3F800000u : 0u) : vu_float_bits(p[i]) << 1 < 0xBD000000u;
            }
        }
        memset(out, 0x55, sizeof(out));
        memset(want, 0x55, sizeof(want));
        done = port_affine_products(out, 20 * 4, m[0], in, 32 * 4, count);
        if (done != may) {
            bad++;
            printf("products, case %d: %s\n", n, done ? "done with operands it is not for" : "not done");
        }
        if (!done) {
            continue;
        }
        products += count;
        for (k = 0; k < count; k++) {
            Vu_FTransformRows(want + k * 20, acc, m[0], in + k * 32, 4);
        }
        same("products", out, want, 9 * 20, n);
        port_affine_products(in, 16 * 4, m[0], in, 16 * 4, 1);
        same("a product in place", in, want, 16, n);
    }
    posed = poses();
    port_host_float_end(saved);
    printf("%d matrices, %d products, %d poses: ", taken, products, posed);
    printf(bad ? "%d differ\n" : "the same\n", bad);
    return bad != 0 || taken < 500000 || products < 1000000 || posed < 500000;
}
