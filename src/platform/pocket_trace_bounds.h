/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_TRACE_BOUNDS_H
#define HLP_TRACE_BOUNDS_H
#include <math.h>
#include <float.h>
/* isfinite(x) as one comparison (false for NaN and infinities); the
 * library macro moves the float through memory to test its bits. */
#define HLP_FINITE(x) (fabsf(x)<=FLT_MAX)
/* Only used for the exact unrotated box hull selected by PM_PlayerTraceExt.
 * Subtract origin in the original order. A segment wholly beyond one face
 * cannot hit; uncertain/boundary/nonfinite cases keep the original trace.
 * Custom callbacks, BSP hulls and studio hitbox hulls never use this path. */
static inline int HLP_TraceBoxMiss(const float *start,const float *end,
    const float *origin,const float *mins,const float *maxs)
{
    int outside=0;
    for(unsigned i=0;i<3;i++){
        float a=start[i]-origin[i],b=end[i]-origin[i];
        if(!HLP_FINITE(a)||!HLP_FINITE(b)||!HLP_FINITE(mins[i])||!HLP_FINITE(maxs[i])||
           mins[i]>maxs[i])return 0;
        outside|=(a>maxs[i]+0.03125f&&b>maxs[i]+0.03125f)||
                 (a<mins[i]-0.03125f&&b<mins[i]-0.03125f);
    }
    return outside;
}
#ifdef HLP_TRACE_BSP /* needs model_t/hull_t (pm_trace.c) */
/* Sweep box of one trace for HLP_TraceBspMiss; 0 (no culling) when an
 * endpoint is not finite. */
static inline int HLP_TraceSweep(const float *start,const float *end,float *smin,float *smax)
{
    for(unsigned i=0;i<3;i++){
        if(!HLP_FINITE(start[i])||!HLP_FINITE(end[i]))return 0;
        smin[i]=start[i]<end[i]?start[i]:end[i];
        smax[i]=start[i]<end[i]?end[i]:start[i];
    }
    return 1;
}
/* Unrotated brush entity (the hull PM_HullForBsp selects). Hull-local solid
 * space lies inside the model bounds grown by that hull's clip box; mapped
 * to world space through PM_HullForBsp's offset it is
 * [origin+mins+clip_mins-clip_maxs-player_mins, origin+maxs-player_mins].
 * A one-unit margin absorbs rounding; NaN comparisons keep the trace.
 * Hull selection mirrors PM_HullForBsp. Independent operations, no stores:
 * this runs for every brush physent of every player trace. */
static inline int HLP_TraceBspMiss(const float *smin,const float *smax,
    const float *origin,const float *angles,const model_t *model,int usehull,const float *player_mins)
{
    if(angles[0]!=0.0f||angles[1]!=0.0f||angles[2]!=0.0f)return 0;
    const hull_t *hull=&model->hulls[usehull==1?3:usehull==2?0:usehull==3?2:1];
    int miss=0;
    for(unsigned i=0;i<3;i++){
        float lo=origin[i]+model->mins[i]+(hull->clip_mins[i]-hull->clip_maxs[i]-player_mins[i]-1.0f);
        float hi=origin[i]+model->maxs[i]+(1.0f-player_mins[i]);
        miss|=(smin[i]>hi)|(smax[i]<lo);
    }
    return miss;
}
#endif
#endif
