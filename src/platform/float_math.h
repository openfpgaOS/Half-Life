/* SPDX-License-Identifier: Apache-2.0 */
#ifndef HLP_FLOAT_MATH_H
#define HLP_FLOAT_MATH_H
#include <math.h>

/* RV32F has fused float operations. Keep the reduction remainder as two
 * floats so cancellation near multiples of pi/2 does not lose the angle.
 * The two larger products are exact throughout this bounded input range.
 * Unbounded/nonfinite inputs are handled by the caller's original libm.
 * No double constants, arithmetic or float-libm trig kernels in this path. */
static inline int hlp_float_sincos(float x, float *s, float *c)
{
    if (!(fabsf(x) <= 32768.0f)) return 0;
    if (fabsf(x) < 0x1p-12f) {
        *s = x; /* includes negative zero and subnormals */
        *c = 1.0f;
        return 1;
    }
    float q = x * 0.63661977236758134f;
    int n = (int)(q + (q < 0.0f ? -0.5f : 0.5f));
    float a = x - n * 1.5703125f;
    float b = -n * 0.00048351287841796875f;
    float r = a + b;
    float v = r - a;
    float tail = ((a - (r - v)) + (b - v)) - n * 3.139164786504813e-7f;
    float hi = r + tail;
    float lo = (r - hi) + tail;
    float z = hi * hi;
    float sp = fmaf(z, -1.0f/39916800.0f, 1.0f/362880.0f);
    sp = fmaf(z, sp, -1.0f/5040.0f);
    sp = fmaf(z, sp, 1.0f/120.0f);
    sp = fmaf(z, sp, -1.0f/6.0f);
    float cp = fmaf(z, -1.0f/3628800.0f, 1.0f/40320.0f);
    cp = fmaf(z, cp, -1.0f/720.0f);
    cp = fmaf(z, cp, 1.0f/24.0f);
    cp = fmaf(z, cp, -0.5f);
    float sn = hi + fmaf(hi * z, sp, lo);
    float cs = fmaf(z, cp, 1.0f) - hi * lo;
    switch ((unsigned)n & 3) {
    case 0: *s = sn; *c = cs; break;
    case 1: *s = cs; *c = -sn; break;
    case 2: *s = -sn; *c = -cs; break;
    default: *s = -cs; *c = sn; break;
    }
    return 1;
}
#endif
