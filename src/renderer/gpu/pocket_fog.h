/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_POCKET_FOG_H
#define HLP_POCKET_FOG_H
#include <stdint.h>
#include <string.h>

/* Clamped exp(-x) for RGB565 fog. The RV32 FPU implements single precision;
 * musl expf's double polynomial otherwise invokes software arithmetic for
 * every fragment. Reduce to [0, ln(2)] and use a degree-nine Taylor polynomial.
 * The next term is below 8e-9; float rounding/range reduction are covered by
 * the dense host error check. Values below exp(-16) cannot affect RGB565 by
 * more than one rounding quantum. NaNs remain NaNs. */
static inline float hlp_fog_exp(float x)
{
    if(x!=x)return x;
    if(x<=0)return 1;
    if(x>=16)return 0;
    int n=(int)(x*1.4426950408889634f);
    float r=x-n*0.6931471805599453f;
    float p=-1.0f/362880;
    p=1.0f/40320+r*p;
    p=-1.0f/5040+r*p;
    p=1.0f/720+r*p;
    p=-1.0f/120+r*p;
    p=1.0f/24+r*p;
    p=-1.0f/6+r*p;
    p=0.5f+r*p;
    p=-1.0f+r*p;
    p=1.0f+r*p;
    uint32_t bits=(uint32_t)(127-n)<<23;
    float scale;memcpy(&scale,&bits,sizeof scale);
    return p*scale;
}
#endif
