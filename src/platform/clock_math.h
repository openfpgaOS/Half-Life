/* SPDX-License-Identifier: Apache-2.0 */
#ifndef HLP_CLOCK_MATH_H
#define HLP_CLOCK_MATH_H
#include <math.h>
#include <stdint.h>
#include <string.h>

/* Directed bounds preserve comparisons between a float entity deadline and
 * a double clock, including when the clock lies between two floats. Do not
 * round the clock to nearest in every entity: that changes event ordering. */
typedef struct {
    float before,after,now,plus_one,plus_twelve,plus_fifth;
} hlp_clock_bounds;

static inline const hlp_clock_bounds *HLP_ClockBounds(double time)
{
    static struct { uint64_t bits; int valid; hlp_clock_bounds value; } cache;
    uint64_t bits;memcpy(&bits,&time,sizeof bits);
    if(!cache.valid||cache.bits!=bits){
        hlp_clock_bounds *v=&cache.value;
        v->now=v->before=v->after=(float)time;
        if((double)v->before>time)v->before=nextafterf(v->before,-INFINITY);
        if((double)v->after<time)v->after=nextafterf(v->after,INFINITY);
        v->plus_one=(float)(time+1.0);
        v->plus_twelve=(float)(time+12.0);
        v->plus_fifth=(float)(time+(double)0.2f);
        cache.bits=bits;cache.valid=1;
    }
    return &cache.value;
}

/* Visibility callbacks repeatedly ask about the same server/check clocks.
 * Include both raw clocks: the last-check time may change mid-frame. */
static inline float HLP_ClockDifference(double now,double then)
{
    static struct {uint64_t now,then;float result;int valid;} cache;
    uint64_t a,b;memcpy(&a,&now,8);memcpy(&b,&then,8);
    if(!cache.valid||cache.now!=a||cache.then!=b){
        cache.result=(float)(now-then);
        cache.now=a;cache.then=b;cache.valid=1;
    }
    return cache.result;
}
#endif
