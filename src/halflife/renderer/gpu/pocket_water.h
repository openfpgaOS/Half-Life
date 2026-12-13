/* SPDX-License-Identifier: GPL-3.0-or-later
 * Keep the original double-precision sine-table indexes without doing double
 * arithmetic at every water vertex. Reduce the common time phase once, then
 * use single precision only when its rounding error cannot cross an integer.
 * Negative indexes use C truncation, not floor. Boundary/large-input cases
 * retain the original expression, including its order of evaluation.
 */
#ifndef HLP_POCKET_WATER_H
#define HLP_POCKET_WATER_H
#include <math.h>
#define HLP_WATER_SCALE (256.0 / (3.14159265358979323846 * 2.0))
typedef struct {
    double time, wave_a, wave_b;
    float phase[3], full[3];
    int fast;
} hlp_water_phase_t;

static inline hlp_water_phase_t HLP_WaterPhase(double time)
{
    hlp_water_phase_t p;
    p.time=time;p.wave_a=time*160.0f;p.wave_b=time*171.0f;
    p.fast=time>=0.0&&time<=1048576.0;
    if(p.fast){
        double full[3]={time*HLP_WATER_SCALE,p.wave_a,p.wave_b};
        for(unsigned i=0;i<3;i++){
            /* Values are positive and below 2^31 in this bounded path. The
             * multiple of 256 is exact in both double and single precision. */
            p.phase[i]=(float)(full[i]-(double)((unsigned)full[i]&~255u));
            p.full[i]=(float)full[i];
        }
        p.full[0]=(float)time;
    }
    return p;
}

/* Four float epsilons cover multiply/add rounding (including an FMA), the
 * reduced phase conversion, and sign detection on a cancelling sum. The
 * absolute margin also covers the original double expression's rounding over
 * the supported time range. The fallback owns every integer boundary. */
static inline int HLP_WaterIndex(float value,float magnitude,int negative)
{
    if(!(magnitude<1048576.0f))return -1;
    int n=(int)value;
    float fraction=fabsf(value-(float)n);
    float error=0.0002f+magnitude*0x1p-21f;
    if(fraction<=error||fraction>=1.0f-error)return -1;
    return (unsigned)(n-(value<0.0f)+negative)&255u;
}

static inline unsigned HLP_WaterWarp(const hlp_water_phase_t *p,float uv)
{
    float offset=uv*0.125f;
    if(p->fast){
        float spatial=offset*(float)HLP_WATER_SCALE;
        int i=HLP_WaterIndex(spatial+p->phase[0],fabsf(spatial),p->full[0]+offset<0.0f);
        if(i>=0)return (unsigned)i;
    }
    return (unsigned)(int)((offset+p->time)*HLP_WATER_SCALE)&255u;
}
static inline unsigned HLP_WaterWaveA(const hlp_water_phase_t *p,float x,float y)
{
    if(p->fast){
        int i=HLP_WaterIndex(p->phase[1]+y+x,fabsf(x)+fabsf(y),p->full[1]+y+x<0.0f);
        if(i>=0)return (unsigned)i;
    }
    return (unsigned)(int)(p->wave_a+y+x)&255u;
}
static inline unsigned HLP_WaterWaveB(const hlp_water_phase_t *p,float x,float y)
{
    float spatial=x*5.0f;
    if(p->fast){
        int i=HLP_WaterIndex(spatial+p->phase[2]-y,fabsf(spatial)+fabsf(y),spatial+p->full[2]-y<0.0f);
        if(i>=0)return (unsigned)i;
    }
    return (unsigned)(int)(spatial+p->wave_b-y)&255u;
}
#endif
