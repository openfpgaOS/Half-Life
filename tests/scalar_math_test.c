/* SPDX-License-Identifier: Apache-2.0 */
#include "clock_math.h"
#include "network_math.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#ifndef HLP_SCALAR_SAMPLES
#define HLP_SCALAR_SAMPLES 1000000
#endif

static uint32_t rng=197;
static uint32_t random_word(void){rng=rng*1664525u+1013904223u;return rng;}
static void unit(float x)
{
    int original=(double)x>=1.0-(double)0.001f&&(double)x<=1.0+(double)0.001f;
    assert(original==HLP_UnitMultiplier(x));
}
static void product(float a,float b)
{
    double reference=(double)a*(double)b;
    if(isfinite(reference)&&reference>=INT_MIN&&reference<=INT_MAX)
        assert(HLP_TruncFloatProduct(a,b)==(int)reference);
    double rounded=reference+(reference<0?-0.5:0.5);
    if(isfinite(rounded)&&rounded>=INT_MIN&&rounded<=INT_MAX)
        assert(HLP_RoundFloatProduct(a,b)==(int)rounded);
}
static void clock_check(double t)
{
    const hlp_clock_bounds *c=HLP_ClockBounds(t);
    float f=(float)t,one=(float)(t+1.0),twelve=(float)(t+12.0),fifth=(float)(t+(double)0.2f);
    for(unsigned i=0;i<3;i++){
        double then=(double)(float)t-i*0.1;
        float expected=(float)(t-then),actual=HLP_ClockDifference(t,then);
        assert((isnan(expected)&&isnan(actual))||!memcmp(&expected,&actual,4));
        actual=HLP_ClockDifference(t,then);
        assert((isnan(expected)&&isnan(actual))||!memcmp(&expected,&actual,4));
    }
    if(!isnan(t)){
        assert(!memcmp(&f,&c->now,4));
        assert(!memcmp(&one,&c->plus_one,4));
        assert(!memcmp(&twelve,&c->plus_twelve,4));
        assert(!memcmp(&fifth,&c->plus_fifth,4));
    }
    float candidates[]={f,nextafterf(f,-INFINITY),nextafterf(f,INFINITY),0.0f,-0.0f,
        INFINITY,-INFINITY,NAN};
    for(unsigned i=0;i<sizeof(candidates)/sizeof(*candidates);i++){
        float x=candidates[i];
        assert(((double)x>t)==(x>c->before));
        assert(((double)x<t)==(x<c->after));
    }
}
int main(void)
{
    const unsigned bits[]={0,1,8,10,16,22,23,30,31};
    for(unsigned i=0;i<HLP_SCALAR_SAMPLES;i++){
        uint32_t u=random_word();float x;memcpy(&x,&u,4);unit(x);
        if(isfinite(x)){
            for(unsigned j=0;j<sizeof(bits)/sizeof(*bits);j++){
                unsigned n=bits[j];uint32_t scale=UINT32_C(1)<<n;
                int64_t d=(int64_t)(scale*fmod((double)x,360.0))/360;
                assert(HLP_EncodeBitAngle(x,n)==((uint32_t)d&(scale-1u)));
            }
            if(x>=0.0f){
                float old=(float)sqrt((double)x),now=sqrtf(x);
                assert(!memcmp(&old,&now,4));
            }
        }
        uint32_t v=random_word();float y;memcpy(&y,&v,4);product(x,y);
        product((int32_t)random_word()*(1.0f/65536.0f),
            (int16_t)random_word()*(1.0f/1024.0f));
        double t=(int32_t)random_word()*0.03125+random_word()*0x1p-32;
        clock_check(t);
        clock_check(nextafter((double)(float)t,INFINITY));
        clock_check(nextafter((double)(float)t,-INFINITY));
    }
    /* Every representable float near the multiplier thresholds. */
    for(uint32_t u=0x3f7f0000;u<0x3f810000;u++){float x;memcpy(&x,&u,4);unit(x);}
    for(int k=-10000;k<=10000;k++){
        float x=k*0.125f;
        for(unsigned i=0;i<4;i++){
            float y=1.0f+i*0.25f;
            product(x,y);product(nextafterf(x,INFINITY),y);product(nextafterf(x,-INFINITY),y);
        }
    }
    clock_check(0);clock_check(-0.0);clock_check(INFINITY);clock_check(-INFINITY);clock_check(NAN);
    printf("Scalar math: %u angle trials; exact product rounding, multiplier boundaries, square roots and %u precise-clock trials passed\n",
        9*HLP_SCALAR_SAMPLES,3*HLP_SCALAR_SAMPLES);
    return 0;
}
