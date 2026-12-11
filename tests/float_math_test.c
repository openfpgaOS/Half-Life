/* SPDX-License-Identifier: Apache-2.0 */
#include "float_math.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifndef HLP_FLOAT_SAMPLES
#define HLP_FLOAT_SAMPLES 1000000
#endif
#ifndef HLP_QUADRANT_STEP
#define HLP_QUADRANT_STEP 1
#endif

static float maximum;
static void check(float x)
{
    float s,c;
    int handled=hlp_float_sincos(x,&s,&c);
    assert(handled==(isfinite(x)&&fabsf(x)<=32768.0f));
    if(!handled)return;
    /* Double oracle is independent of the float polynomial and reduction. */
    float rs=(float)sin((double)x),rc=(float)cos((double)x);
    float error=fmaxf(fabsf(s-rs),fabsf(c-rc));
    if(error>maximum)maximum=error;
    assert(error<=2.5e-7f);
    assert(fabsf(s*s+c*c-1.0f)<=4.0e-7f);
    if(x==0.0f)assert(!memcmp(&x,&s,4)&&c==1.0f);
}
int main(void)
{
    uint32_t rng=197;
    for(unsigned i=0;i<2*HLP_FLOAT_SAMPLES+1;i++){
        check(((float)i-HLP_FLOAT_SAMPLES)*(32768.0f/HLP_FLOAT_SAMPLES));
        rng=rng*1664525u+1013904223u;
        float x;memcpy(&x,&rng,4);check(x);
    }
    for(int k=-20860;k<=20860;k+=HLP_QUADRANT_STEP){
        float x=(float)(k*1.57079632679489661923);
        check(x);check(nextafterf(x,-INFINITY));check(nextafterf(x,INFINITY));
    }
    const float special[]={0.0f,-0.0f,0x1p-149f,-0x1p-149f,
        0x1p-12f,nextafterf(0x1p-12f,0),32768.0f,nextafterf(32768.0f,INFINITY),
        INFINITY,-INFINITY,NAN};
    for(unsigned i=0;i<sizeof(special)/sizeof(*special);i++)check(special[i]);
    printf("Float math: %u sweep/random inputs, quadrant neighbours, signs/range; max error %.9g\n",
        2*(2*HLP_FLOAT_SAMPLES+1),maximum);
    return 0;
}
