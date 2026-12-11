/* SPDX-License-Identifier: Apache-2.0 */
#ifndef HLP_RENDER_MATH_H
#define HLP_RENDER_MATH_H
#include <math.h>

/* Visual transforms only. RV32 has hardware float but no hardware double;
 * musl's float trig kernels otherwise execute software double arithmetic.
 * Reduce bounded animation angles to [-pi/4, pi/4], using a split pi/2,
 * then evaluate Taylor polynomials. Large/nonfinite arguments retain libm's
 * full range reduction. Simulation, clocks and save data do not use this. */
static inline void hlp_render_sincos(float x, float *s, float *c)
{
    if (!(fabsf(x) <= 32768.0f)) {
        *s = sinf(x);
        *c = cosf(x);
        return;
    }
    float q = x * 0.63661977236758134f;
    int n = (int)(q + (q < 0.0f ? -0.5f : 0.5f));
    /* This coarse high part times every n in our range is exactly float. */
    /* n*201/128 and n*507/2^20 are both exactly representable throughout
     * this range. The third term leaves <1e-9 absolute reduction error. */
    float r = ((x - n * 1.5703125f) - n * 0.00048351287841796875f)
        - n * 3.139164786504813e-7f;
    float z = r * r;
    float sn = r + (r * z) * (-1.0f/6.0f + z * (1.0f/120.0f + z *
        (-1.0f/5040.0f + z * (1.0f/362880.0f + z*(-1.0f/39916800.0f)))));
    float cs = 1.0f + z * (-1.0f/2.0f + z * (1.0f/24.0f + z *
        (-1.0f/720.0f + z * (1.0f/40320.0f + z*(-1.0f/3628800.0f)))));
    switch ((unsigned)n & 3) {
    case 0: *s = sn; *c = cs; break;
    case 1: *s = cs; *c = -sn; break;
    case 2: *s = -sn; *c = -cs; break;
    default: *s = -cs; *c = sn; break;
    }
}
static inline float hlp_render_sin(float x)
{
    float s, c;
    hlp_render_sincos(x, &s, &c);
    return s;
}
static inline float hlp_render_cos(float x)
{
    float s, c;
    hlp_render_sincos(x, &s, &c);
    return c;
}
#endif
