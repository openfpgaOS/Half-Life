/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_HITBOX_MISS_H
#define HLP_HITBOX_MISS_H
#include <math.h>
#include <stdint.h>
/* A hitbox hull of Mod_HullForStudio is the six-plane box_clipnodes chain:
 * plane 2a bounds it from above (PlaneDiff >= 0 is empty), plane 2a+1 from
 * below (PlaneDiff < 0 is empty), both with the same normal. Returns 1 only
 * if every point of the segment start->end lies more than one plane unit
 * (less rounding, a few hundredths) outside some plane.
 *
 * Then the original walk cannot report anything but the untouched trace:
 * every point it evaluates is a lerp of start and end (a few ulp off the
 * segment); a piece reaching node k lies inside planes 0..k-1 up to
 * DIST_EPSILON (0.03125, the far piece of a split starts that far on the
 * near side), so neither the solid leaf behind plane 5 nor the solid
 * contents test of a split point can be reached. No impact, no startsolid,
 * fraction 1; allsolid is cleared on the empty leaves. The callers only skip
 * hitboxes after the first, whose untouched trace never replaces the best one.
 *
 * The test is the separating-axis test of the segment against the box grown
 * by one unit, in the box's plane coordinates X_a = normal_a . x (a linear
 * map, so it is exact there whether or not the normals are orthonormal):
 * three face axes and the three segment x axis edges. Coordinates are
 * limited to 32768, normal components to 2 and the box's plane values to
 * finite, ordered slabs within 2^18 of the segment, so the rounding of this
 * test and of the walk (hundredths) stays far below the unit margin;
 * non-axial planes only (as Mod_SetStudioHullPlane builds them). Anything
 * else keeps the walk. */
/* The segment as midpoint and half extent, once per trace; 0 when a
 * coordinate is beyond 32768 (or not finite). */
typedef struct { float m[3],h[3]; } hlp_hitbox_segment_t;
static inline int HLP_HitboxSegment(hlp_hitbox_segment_t *g,const float *s,const float *e)
{
    int ok=1;
    for(unsigned i=0;i<3;i++){
        ok&=(fabsf(s[i])<=32768.0f)&(fabsf(e[i])<=32768.0f);
        g->m[i]=(s[i]+e[i])*0.5f;
        g->h[i]=(e[i]-s[i])*0.5f;
    }
    return ok;
}
/* For a segment that HLP_HitboxSegment accepted. */
static inline int HLP_HitboxMiss(const mplane_t *pl,const hlp_hitbox_segment_t *g)
{
    typedef uint32_t hlp_word __attribute__((may_alias));
    float M[3],H[3],R[3];
    unsigned differ=0;
    int ok=1;
    for(unsigned a=0;a<3;a++){
        const mplane_t *hi=pl+2*a,*lo=hi+1;
        const hlp_word *x=(const hlp_word *)hi->normal,*y=(const hlp_word *)lo->normal;
        differ|=(x[0]^y[0])|(x[1]^y[1])|(x[2]^y[2]);
        differ|=(x[0]|x[1]|x[2])&0x40000000u; /* |n| components below 2 */
        ok&=(hi->type>=3)&(lo->type>=3);
        const float *n=hi->normal;
        M[a]=g->m[0]*n[0]+g->m[1]*n[1]+g->m[2]*n[2]-(hi->dist+lo->dist)*0.5f;
        H[a]=g->h[0]*n[0]+g->h[1]*n[1]+g->h[2]*n[2];
        R[a]=(hi->dist-lo->dist)*0.5f+1.0f;
        /* finite (NaN fails every comparison), ordered, within 2^18 */
        ok&=(R[a]>=1.0f)&(fabsf(M[a])+fabsf(H[a])+R[a]<262144.0f);
    }
    if(!ok||differ)return 0;
    int miss=0;
    for(unsigned a=0;a<3;a++)miss|=fabsf(M[a])>R[a]+fabsf(H[a]);
    miss|=fabsf(M[1]*H[2]-M[2]*H[1])>R[1]*fabsf(H[2])+R[2]*fabsf(H[1]);
    miss|=fabsf(M[2]*H[0]-M[0]*H[2])>R[2]*fabsf(H[0])+R[0]*fabsf(H[2]);
    miss|=fabsf(M[0]*H[1]-M[1]*H[0])>R[0]*fabsf(H[1])+R[1]*fabsf(H[0]);
    return miss;
}
/* The hull is the shared box chain the walk above describes. */
static inline int HLP_HitboxHull(const hull_t *h)
{
    return world.version!=QBSP2_VERSION&&h->clipnodes16==box_clipnodes16&&
           h->firstclipnode==0&&h->lastclipnode==5&&h->planes;
}
#endif
