/* reach.h: "is it further off than its reach?" without the root, for what is far off along one axis alone.

   The game compares distances, each with a square root, of every creature to every map object, and of every model to
   every point light: thousands a frame, nearly all of them many reaches off. A distance is never less than its part
   along an axis, but for rounding: each of its sums, products and the root is off by less than 2^-23 of itself, toward
   zero, so sqrt(x * x + z * z) as the PS2 has it is more than |x| * (1 - 4 / 2^23). So when |x| is past the reach by
   ten parts in a million (over eighty times 2^-23), and by 0.01 for what is too small to square, the comparison is
   known. The rest is compared as before, and so is whatever is not a plain number: a comparison with a NaN is false,
   and reaches of 1e9 and more are not looked at (the PS2's largest square stands for all larger ones, its root is
   1.8e19). tests/reach_test.c tries it. */
#ifndef PORT_REACH_H
#define PORT_REACH_H

/* how far off along one axis is too far for this reach (0 or more) */
static inline float port_reach_limit(float reach) {
    return reach * 1.00001f + 0.01f;
}

/* TRUE only if reach < EntityMath_DistanceXZ(a, b) */
static inline int port_beyond_reach_xz(float reach, const float *a, const float *b) {
    float limit = port_reach_limit(reach);

    return limit < 1.0e9f && reach >= 0.0f && (__builtin_fabsf(a[0] - b[0]) > limit || __builtin_fabsf(a[2] - b[2]) > limit);
}

/* TRUE only if !(sqrtf(x * x + y * y + z * z) - radius <= reach), x, y and z the way from a to b */
static inline int port_beyond_reaches(float radius, float reach, const float *a, const float *b) {
    float limit = port_reach_limit(__builtin_fabsf(radius) + __builtin_fabsf(reach));

    return limit < 1.0e9f && (__builtin_fabsf(a[0] - b[0]) > limit || __builtin_fabsf(a[2] - b[2]) > limit);
}

#endif
