/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_THINK_TIME_H
#define HLP_THINK_TIME_H
#include <math.h>
#include <stdint.h>
#include <string.h>

/* nextthink is float, but the server clock is double. Reuse directed float
 * bounds for identical clock/step inputs instead of performing software
 * double addition/conversion/comparisons for every entity. This preserves
 * the original comparisons even between adjacent representable float times;
 * merely rounding the deadline to nearest would run some thinks too early. */
static inline int HLP_ThinkTime(float next,float step,double time,float *result)
{
    static struct {
        uint64_t time;
        uint32_t step;
        int valid;
        float deadline,before,now;
    } cache;
    if(next<=0.0f)return 0;
    uint64_t time_bits;uint32_t step_bits;
    memcpy(&time_bits,&time,sizeof time_bits);memcpy(&step_bits,&step,sizeof step_bits);
    if(!cache.valid||cache.time!=time_bits||cache.step!=step_bits){
        double deadline=time+(double)step;
        cache.deadline=(float)deadline;
        if((double)cache.deadline>deadline)cache.deadline=nextafterf(cache.deadline,-INFINITY);
        cache.now=cache.before=(float)time;
        if((double)cache.before<time)cache.before=nextafterf(cache.before,INFINITY);
        cache.time=time_bits;cache.step=step_bits;cache.valid=1;
    }
    if(next>cache.deadline)return 0;
    *result=next<cache.before?cache.now:next;
    return 1;
}
#endif
