/* The matrices of the game's models in one go (port/math/model_maths.c): what several calls of libvu0 and
   Matrix_Multiply work out for each part of each creature and object, every game frame. The results are those calls' bit
   for bit. Each function returns 0, for the caller to do it the long way, when an operand is outside what it knows to be
   the same (its comment says which), or when KF4_MODEL_MATHS=0 turns them off. For code in the EE's float mode only
   (port/vu_float.h: the game's files and game/). */
#ifndef PORT_MODEL_MATHS_H
#define PORT_MODEL_MATHS_H

#include <stddef.h>

/* A part's own matrix (ModelMatrix_BuildPartLocal): scale[3], turned by angles[0] about x, angles[2] about z, then
   angles[1] about y, each wrapped as ModelMatrix_WrapAngle does it, and position[3] put in. Every scale below 2^60, and
   every angle within pi, or none about x and z; out may be none of the others. */
int port_part_matrix(float *out, const float *scale, const float *angles, const float *position);

/* A model's (ModelMatrix_Build's last case): the same turned about z, then x, then y */
int port_model_matrix(float *out, const float *scale, const float *angles, const float *position);

/* out[i] = m times in[i], as Matrix_Multiply(out[i], m, in[i]), for count matrices out_step and in_step bytes
   apart; m and every in[i] with a last column of 0, 0, 0, 1 and no value of 2^62 or more. When it returns 0 the
   outs hold nothing of use, so an out may be over an in only if the caller has that in elsewhere too, and m is no out.
   VU0's registers are left alone, where Matrix_Multiply leaves m in vf1 to vf4 and the last product in vf22 to vf25 and
   ACC: nothing reads them (docs/port/VITA.md, "Fewer matrix products"). */
int port_affine_products(float *out, ptrdiff_t out_step, const float *m, const float *in, ptrdiff_t in_step, int count);

/* A part's pose between two keys of a motion, as Motion_StepModel makes it: rotation[0..2] and position[0..2] by
   Vector_Hermite (whose last weight each has as its fourth, too) and scale[0..2] in between, at ratio, from 0 to 1. from:
   the vectors (three floats each) in the order they are read: of the rotation and of the position in turn the first key's
   point, the second's, the first's tangent, the second's; then the two scales. No value of 2^62 or more. 1: done; 2: done,
   and an angle is beyond pi, which the caller is to bring back. It leaves VU0's registers and the scratchpad alone. */
int port_pose(float *rotation, float *position, float *scale, const float *const from[10], float ratio);

/* The cosine and sine the rotations of port/math/libvu0.c take of an angle (libvu0's _sceVu0ecossin) */
void port_cos_sin(float angle, float *cos_out, float *sin_out);

/* A build with -DKF4_MATRIX_CHECK=ON does the long way too, each time, and compares: `what` counted, and the program
   ended at the first difference; what the long way leaves in VU0's registers and the scratchpad is made nonsense of, for a
   run to show that nothing reads it. --stats prints the counts. Nothing of it is in other builds. */
#ifdef KF4_MATRIX_CHECK
void port_matrix_check(const char *what, const void *got, const void *want, size_t bytes);
void port_matrix_check_note(const char *what); /* (counted alone: how often the long way was taken) */
void port_matrix_check_print(void);
#endif

#endif
