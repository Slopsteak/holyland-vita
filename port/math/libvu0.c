/* libvu0's vector and matrix calls in C (port/include/libvu0.h). A matrix is four rows m[0..3] that
   act as the columns of the transform: ApplyMatrix gives m[0]*x + m[1]*y + m[2]*z + m[3]*w.

   Each call computes what the SDK's (decomp/src/sce/libvu0/libvu0.c) does: its VU0 instructions as VU
   float arithmetic (port/vu_float.h: rounded toward zero as VU1 rounds, no denormals, the square root
   of |x|, division by zero the largest float), one operation per lane in the order and with the fields
   of the asm; its EE C and COP1 code (ViewScreenMatrix's terms, the angle the rotations start from) as
   host floats. The SDK's calls also leave values in VU0 registers (vf4-vf10, ACC, Q); these don't, so
   a game that read those after a call would differ. */
#include <string.h>

#include "libvu0.h"
#include "port/vu_float.h"

#ifdef KF4_VU_FLOAT_CHECK /* (port/vu_float.h) */
#include "port/host.h"
#include "port/platform.h"
void vu_float_check(const char *operation, uint32_t got, uint32_t want, uint32_t a, uint32_t b) {
    uint32_t mode;

    __asm__ volatile("vmrs %0, fpscr" : "=r"(mode));
    if (got != want || (mode & PORT_MXCSR_EE) != PORT_MXCSR_EE) {
        PORT_FATAL("VU float %s: %08X, not %08X, from %08X and %08X (FPSCR %08X)", operation, got, want, a, b, mode);
    }
}
#endif

typedef float Vec[4];
typedef float Mat[4][4];

void sceVu0AddVector(void *dst, void *a, void *b) {
    float *d = dst, *x = a, *y = b;
    int i;

    for (i = 0; i < 4; i++) { /* vadd.xyzw */
        d[i] = Vu_FAdd(x[i], y[i]);
    }
}

void sceVu0SubVector(void *dst, void *a, void *b) {
    float *d = dst, *x = a, *y = b;
    int i;

    for (i = 0; i < 4; i++) { /* vsub.xyzw */
        d[i] = Vu_FSub(x[i], y[i]);
    }
}

void sceVu0MulVector(void *dst, void *a, void *b) {
    float *d = dst, *x = a, *y = b;
    int i;

    for (i = 0; i < 4; i++) { /* vmul.xyzw */
        d[i] = Vu_FMul(x[i], y[i]);
    }
}

void sceVu0ScaleVector(void *dst, void *src, float scale) {
    float *d = dst, *s = src;
    int i;

    for (i = 0; i < 4; i++) { /* vmulx.xyzw */
        d[i] = Vu_FMul(s[i], scale);
    }
}

void sceVu0ScaleVectorXYZ(void *dst, void *src, float scale) {
    float *d = dst, *s = src;
    float w = s[3];

    d[0] = Vu_FMul(s[0], scale); /* vmulx.xyz */
    d[1] = Vu_FMul(s[1], scale);
    d[2] = Vu_FMul(s[2], scale);
    d[3] = w;
}

/* vdiv Q, vf0w, q, then vmulq: one division, then the products */
void sceVu0DivVector(void *dst, void *src, float q) {
    float *d = dst, *s = src;
    float inverse = Vu_FDiv(1.0f, q);
    int i;

    for (i = 0; i < 4; i++) {
        d[i] = Vu_FMul(s[i], inverse);
    }
}

void sceVu0DivVectorXYZ(void *dst, void *src, float q) {
    float *d = dst, *s = src;
    float inverse = Vu_FDiv(1.0f, q);
    float w = s[3];

    d[0] = Vu_FMul(s[0], inverse);
    d[1] = Vu_FMul(s[1], inverse);
    d[2] = Vu_FMul(s[2], inverse);
    d[3] = w;
}

void sceVu0CopyVector(void *dst, void *src) {
    memmove(dst, src, sizeof(Vec));
}

/* vmul.xyz, vaddy.x, vaddz.x: (x*x' + y*y') + z*z' */
float sceVu0InnerProduct(void *a, void *b) {
    float *x = a, *y = b;
    float sum = Vu_FAdd(Vu_FMul(x[0], y[0]), Vu_FMul(x[1], y[1]));

    return Vu_FAdd(sum, Vu_FMul(x[2], y[2]));
}

/* vopmula.xyz ACC, a, b; vopmsub.xyz r, b, a: ACC.x = a.y*b.z, r.x = ACC.x - b.y*a.z, and so round;
   vsub.w r, r, r: w is +0 */
void sceVu0OuterProduct(void *dst, void *a, void *b) {
    float *x = a, *y = b;
    Vec acc, r;

    acc[0] = Vu_FMul(x[1], y[2]);
    acc[1] = Vu_FMul(x[2], y[0]);
    acc[2] = Vu_FMul(x[0], y[1]);
    r[0] = Vu_FSub(acc[0], Vu_FMul(y[1], x[2]));
    r[1] = Vu_FSub(acc[1], Vu_FMul(y[2], x[0]));
    r[2] = Vu_FSub(acc[2], Vu_FMul(y[0], x[1]));
    r[3] = 0.0f;
    memcpy(dst, r, sizeof(r));
}

/* vmul.xyz, vaddy.x, vaddz.x: the squared length; vsqrt Q (of its |x|); vaddq.x from vf0.x; vdiv Q,
   vf0w by that; vsub.xyzw r = vf0 - vf0 (all +0); vmulq.xyz r = src * Q: w is +0 */
void sceVu0Normalize(void *dst, void *src) {
    float *s = src;
    float sum = Vu_FAdd(Vu_FMul(s[0], s[0]), Vu_FMul(s[1], s[1]));
    float length = Vu_FAdd(0.0f, Vu_FSqrt(Vu_FAdd(sum, Vu_FMul(s[2], s[2]))));
    float scale = Vu_FDiv(1.0f, length);
    Vec r;

    r[0] = Vu_FMul(s[0], scale);
    r[1] = Vu_FMul(s[1], scale);
    r[2] = Vu_FMul(s[2], scale);
    r[3] = 0.0f;
    memcpy(dst, r, sizeof(r));
}

/* vmulax, vmadday, vmaddaz, vmaddw (xyzw): ACC = m0*x, ACC += m1*y, ACC += m2*z, r = ACC + m3*w, each
   product rounded before its sum */
void sceVu0ApplyMatrix(void *dst, void *m, void *v) {
    Vec acc;

    Vu_FTransform(dst, acc, m, v);
}

/* m0 applied to each row of m1 (the SDK loads m0 first, and reads each row of m1 before it stores that
   row of dst, so a dst that is either operand gives what a copy does) */
void sceVu0MulMatrix(void *dst, void *m0, void *m1) {
    Vec acc;
    Mat r;

    Vu_FTransformRows(r[0], acc, m0, m1, 4);
    memcpy(dst, r, sizeof(r));
}

void sceVu0UnitMatrix(void *m) {
    static const Mat unit = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};

    memcpy(m, unit, sizeof(unit));
}

void sceVu0CopyMatrix(void *dst, void *src) {
    memmove(dst, src, sizeof(Mat));
}

void sceVu0TransposeMatrix(void *dst, void *src) {
    float (*s)[4] = src;
    Mat r;
    int i, j;

    for (i = 0; i < 4; i++) {
        for (j = 0; j < 4; j++) {
            r[i][j] = s[j][i];
        }
    }
    memcpy(dst, r, sizeof(r));
}

/* The inverse of a rotation and translation: the 3x3 rotation transposed (the EE's pextlw/pcpyld, with
   the w of rows 0-2 from vsub.xyz t - t: +0), and row 3 = (vf0 - (r0*t.x + r1*t.y + r2*t.z), t.w), the
   sum vmulax/vmadday/vmaddz.xyz, then vsub.xyz from the zeros. */
void sceVu0InversMatrix(void *dst, void *src) {
    float (*s)[4] = src;
    Mat r;
    float acc;
    int i, j;

    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) {
            r[i][j] = s[j][i];
        }
        r[i][3] = 0.0f;
    }
    for (i = 0; i < 3; i++) {
        acc = Vu_FMul(r[0][i], s[3][0]);
        acc = Vu_FAdd(acc, Vu_FMul(r[1][i], s[3][1]));
        r[3][i] = Vu_FSub(0.0f, Vu_FAdd(acc, Vu_FMul(r[2][i], s[3][2])));
    }
    r[3][3] = s[3][3];
    memcpy(dst, r, sizeof(r));
}

/* libvu0's _sceVu0ecossin, after the RotMatrix calls' EE code has turned the angle into
   t = pi/2 - |angle| (add.s/sub.s, host floats): cos(angle) as sin(t) by an odd polynomial to t^9, and
   sin(angle) as the square root of |1 - cos^2| with the sign of the angle, instruction by instruction
   (vmr32.w, vaddx.x, vmul.x ...). Exact within [-pi, pi]; outside it the polynomial drifts as retail's
   does, and the game relies on retail. */
static void ecossin_any(float angle, float *cos_out, float *sin_out) {
    static const float coeff[4] = {2.601887e-06f, -0.00019807414f, 0.0083330255f, -0.16666657f};
    const float half_pi = 1.57079637f; /* 0x3FC90FDB */
    int negative = angle < 0.0f;
    float t = negative ? half_pi + angle : half_pi - angle;
    float t2, sum, root;
    float term[4];
    int i;

    sum = Vu_FAdd(0.0f, t);                 /* vaddx.x vf4, vf0, vf6x (vf6.w = t from vmr32.w) */
    t2 = Vu_FMul(t, t);                     /* vmul.x vf6 */
    for (i = 0; i < 4; i++) {
        term[i] = Vu_FMul(coeff[i], t);     /* vmulw.xyzw vf8, vf5, vf6w */
    }
    for (i = 0; i < 4; i++) {
        term[i] = Vu_FMul(term[i], t2);     /* vmulx.xyzw */
    }
    for (i = 0; i < 3; i++) {
        term[i] = Vu_FMul(term[i], t2);     /* vmulx.xyz */
    }
    sum = Vu_FAdd(sum, term[3]);            /* vaddw.x */
    term[0] = Vu_FMul(term[0], t2);         /* vmulx.xy */
    term[1] = Vu_FMul(term[1], t2);
    sum = Vu_FAdd(sum, term[2]);            /* vaddz.x */
    term[0] = Vu_FMul(term[0], t2);         /* vmulx.x */
    sum = Vu_FAdd(sum, term[1]);            /* vaddy.x */
    sum = Vu_FAdd(sum, term[0]);            /* vaddx.x */
    sum = Vu_FAdd(0.0f, sum);               /* vaddx.xy vf4, vf5 (zeros), vf4x */
    root = Vu_FSub(1.0f, Vu_FMul(sum, sum)); /* vmul.x vf7; vsubx.w vf7, vf0, vf7x */
    root = Vu_FAdd(0.0f, Vu_FSqrt(root));   /* vsqrt Q, vf7w; vaddq.x vf7, vf0, Q */
    *cos_out = sum;
    *sin_out = negative ? Vu_FSub(0.0f, root) : Vu_FAdd(0.0f, root); /* vsubx.x / vaddx.x from vf5 */
}

/* The same for an angle of at most 4 (the game wraps its angles to pi): no step comes near the largest float. An angle of
   zero, most of the game's, is kept. */
static void ecossin(float angle, float *cos_out, float *sin_out) {
    static float zero_cos, zero_sin;
    static int zero_known;
    uint32_t size = vu_float_bits(angle) << 1;
    const float half_pi = 1.57079637f;
    float t, t2, t3, t5, sum, root, a, b, c, d;

    if (size == 0) {
        if (!zero_known) {
            ecossin_any(angle, &zero_cos, &zero_sin);
            zero_known = 1;
        }
        *cos_out = zero_cos;
        *sin_out = zero_sin;
        return;
    }
    if (size > 0x81000000u) { /* (4.0's bits without the sign) */
        ecossin_any(angle, cos_out, sin_out);
        return;
    }
    t = angle < 0.0f ? half_pi + angle : half_pi - angle;
    t2 = Vu_FMulIn(t, t);
    /* each term's products in ecossin_any's order: (coefficient * t) * t2 and on */
    a = Vu_FMulIn(Vu_FMulIn(-0.16666657f, t), t2);
    b = Vu_FMulIn(Vu_FMulIn(Vu_FMulIn(0.0083330255f, t), t2), t2);
    c = Vu_FMulIn(Vu_FMulIn(Vu_FMulIn(Vu_FMulIn(-0.00019807414f, t), t2), t2), t2);
    d = Vu_FMulIn(Vu_FMulIn(Vu_FMulIn(Vu_FMulIn(Vu_FMulIn(2.601887e-06f, t), t2), t2), t2), t2);
    sum = Vu_FAddIn(0.0f, t);
    sum = Vu_FAddIn(Vu_FAddIn(Vu_FAddIn(Vu_FAddIn(sum, a), b), c), d);
    sum = Vu_FAddIn(0.0f, sum);
    root = Vu_FSubIn(1.0f, Vu_FMulIn(sum, sum));
    root = Vu_FAddIn(0.0f, Vu_FSqrtIn(root));
    *cos_out = sum;
    *sin_out = angle < 0.0f ? Vu_FSubIn(0.0f, root) : Vu_FAddIn(0.0f, root);
}

/* The rotation matrix the SDK builds in vf6-vf9 from the unit rows (the ones vaddw from vf0w, the
   zeros vsub, vmove or vmr32 of zeros), the cosine and sine put in with vaddx/vaddy/vsubx from the zeros
   of vf5, then applied to each row of src (sceVu0MulMatrix's loop) */
static void rotate_any(void *dst, void *src, int axis, float c, float s) {
    Mat rot;
    int a = (axis + 1) % 3, b = (axis + 2) % 3;

    sceVu0UnitMatrix(rot);
    rot[a][a] = Vu_FAdd(0.0f, c);
    rot[a][b] = Vu_FAdd(0.0f, s);
    rot[b][a] = Vu_FSub(0.0f, s);
    rot[b][b] = Vu_FAdd(0.0f, c);
    sceVu0MulMatrix(dst, rot, src);
}

/* rotate_any, without the products by the rotation matrix's zeros and ones when src has the last column and row of a
   matrix that only turns and scales (0, 0, 0, 1), as a model part's has until its offset is put in. Exact: those
   products are zeros, which change a sum only in the sign of a zero, and the last of them is +0 (the last column's),
   after which every zero is +0: the sum with 0.0f here. The operands are below 2^62, so nothing comes near the largest
   float. (The game turns some 2700 matrices a frame at map 0, three for each part of each creature and object.) */
static void rotate(void *dst, void *src, int axis, float angle) {
    const float *m = src;
    float *out = dst;
    uint32_t bits[16], largest = 0;
    float c, s, minus_s;
    int a = axis == 2 ? 0 : axis + 1, b = axis == 0 ? 2 : axis - 1, i;

    ecossin(angle, &c, &s);
    memcpy(bits, src, sizeof(bits));
    for (i = 0; i < 11; i++) {
        uint32_t size = (i & 3) == 3 ? 0 : bits[i] << 1;

        largest = size > largest ? size : largest;
    }
    if ((bits[3] | bits[7] | bits[11] | bits[12] | bits[13] | bits[14]) != 0 || bits[15] != 0x3F800000u ||
        largest >= 0xBD000000u || (vu_float_bits(c) << 1) > 0x81000000u || (vu_float_bits(s) << 1) > 0x81000000u) {
        rotate_any(dst, src, axis, c, s);
        return;
    }
    c = Vu_FAddIn(0.0f, c);
    minus_s = Vu_FSubIn(0.0f, s);
    s = Vu_FAddIn(0.0f, s);
    for (i = 0; i < 12; i += 4) {
        float x = m[i + a], y = m[i + b], z = m[i + axis];

        out[i + a] = Vu_FAddIn(Vu_FAddIn(Vu_FMulIn(x, c), Vu_FMulIn(y, minus_s)), 0.0f);
        out[i + b] = Vu_FAddIn(Vu_FAddIn(Vu_FMulIn(x, s), Vu_FMulIn(y, c)), 0.0f);
        out[i + axis] = Vu_FAddIn(z, 0.0f);
        out[i + 3] = 0.0f;
    }
    out[12] = out[13] = out[14] = 0.0f;
    out[15] = 1.0f;
}

void sceVu0RotMatrixX(void *dst, void *src, float angle) {
    rotate(dst, src, 0, angle);
}

void sceVu0RotMatrixY(void *dst, void *src, float angle) {
    rotate(dst, src, 1, angle);
}

void sceVu0RotMatrixZ(void *dst, void *src, float angle) {
    rotate(dst, src, 2, angle);
}

/* rows 0-2 copied (lq/sq); row 3: vadd.xyz with the translation, its w kept */
void sceVu0TransMatrix(void *dst, void *src, void *translation) {
    float (*s)[4] = src;
    float (*d)[4] = dst;
    float *t = translation;
    Vec row;

    row[0] = Vu_FAdd(s[3][0], t[0]);
    row[1] = Vu_FAdd(s[3][1], t[1]);
    row[2] = Vu_FAdd(s[3][2], t[2]);
    row[3] = s[3][3];
    if (dst != src) {
        memmove(d, s, 3 * sizeof(Vec));
    }
    memcpy(d[3], row, sizeof(row));
}

/* The SDK's EE C: q and p in host floats, in its order; then two matrices multiplied on VU0 */
void sceVu0ViewScreenMatrix(void *dst, float scrz, float ax, float ay, float cx, float cy, float zmin,
                            float zmax, float nearz, float farz) {
    float *m = dst;
    float t[16];
    float p;
    float q;

    q = ((-zmax) * nearz + zmin * farz) / (-nearz + farz);
    p = ((farz * nearz) * (-zmin + zmax)) / (-nearz + farz);

    sceVu0UnitMatrix(m);
    m[0] = scrz;
    m[5] = scrz;
    m[10] = 0.0f;
    m[15] = 0.0f;
    m[14] = 1.0f;
    m[11] = 1.0f;

    sceVu0UnitMatrix(t);
    t[0] = ax;
    t[5] = ay;
    t[10] = p;
    t[12] = cx;
    t[13] = cy;
    t[14] = q;
    sceVu0MulMatrix(m, t, m);
}
