/* SPDX-License-Identifier: GPL-3.0-or-later
 * Water is cut into 64-unit polygons. Neighbours share corners, so they are
 * stored as patches of at most 32 vertices and 30 triangles (one GPU packet)
 * in the renderer's own fixed point. A patch is a glpoly2_t whose vertices
 * hold seven integers instead of seven floats:
 *   x y z    24.8 world units
 *   s t      1/1024 of a 64th of a texture repeat, from the patch's own base
 *   ab cd    places in the 256-entry sine table, 8.8: both waves, both warps
 * and which is followed by hlp_water_mesh_t. Order of drawing, winding and
 * corners are those of the upstream polygon chain. */
#ifndef HLP_POCKET_WATER_MESH_H
#define HLP_POCKET_WATER_MESH_H
#include <math.h>
#include <stdint.h>
#include <string.h>
#define HLP_WATER_MESH_FLAG 0x40000000
#define HLP_WATER_VERTS 32
#define HLP_WATER_TRIS 30
#define HLP_WATER_REACH 384.0f /* patch size at which another one starts */
typedef struct {
    float center[3],extent[3],base[2],max_st; /* max_st: in 64ths of a repeat */
    uint16_t npolys,ntris;
    uint8_t index[]; /* per polygon: corner count, corners */
} hlp_water_mesh_t;
typedef struct { int32_t x,y,z,s,t; uint32_t ab,cd; } hlp_water_vert_t;
typedef struct {
    unsigned nv,np,nt,ni;
    float lo[3],hi[3];
    float v[HLP_WATER_VERTS][5];
    uint8_t index[HLP_WATER_TRIS*4],start[HLP_WATER_TRIS];
} hlp_water_build_t;

static inline uint32_t HLP_WaterPhase16(float a){return (uint32_t)lrintf((a-256.0f*floorf(a*(1.0f/256.0f)))*256.0f)&0xffffu;}

/* Adds one polygon of at most 32 corners (x y z s t); 0: the patch is full. */
static inline int HLP_WaterAdd(hlp_water_build_t *b,const float (*v)[5],unsigned n)
{
    uint8_t at[HLP_WATER_VERTS];unsigned fresh=0;float lo[3],hi[3];
    if(b->nt+n-2>HLP_WATER_TRIS||b->ni+n>sizeof b->index)return 0;
    for(unsigned k=0;k<3;k++){lo[k]=b->nv?b->lo[k]:1e30f;hi[k]=b->nv?b->hi[k]:-1e30f;}
    for(unsigned i=0;i<n;i++){
        unsigned j=0;
        while(j<b->nv&&memcmp(b->v[j],v[i],sizeof v[i]))j++;
        if(j==b->nv){j=b->nv+fresh++;if(j>=HLP_WATER_VERTS)return 0;}
        at[i]=j;
        for(unsigned k=0;k<3;k++){if(v[i][k]<lo[k])lo[k]=v[i][k];if(v[i][k]>hi[k])hi[k]=v[i][k];}
    }
    if(b->np)for(unsigned k=0;k<3;k++)if(hi[k]-lo[k]>HLP_WATER_REACH)return 0;
    for(unsigned i=0;i<n;i++)memcpy(b->v[at[i]],v[i],sizeof v[i]);
    memcpy(b->lo,lo,sizeof lo);memcpy(b->hi,hi,sizeof hi);
    b->start[b->np++]=b->ni;memcpy(b->index+b->ni,at,n);
    b->ni+=n;b->nt+=n-2;b->nv+=fresh;
    return 1;
}
static inline unsigned HLP_WaterMeshBytes(const hlp_water_build_t *b)
{return b->nv*sizeof(hlp_water_vert_t)+sizeof(hlp_water_mesh_t)+b->np+b->ni;}

/* Writes the vertices at out and the patch behind them. Polygons are added
 * in the order upstream creates them and drawn in the opposite one. */
static inline void HLP_WaterMeshWrite(const hlp_water_build_t *b,void *out)
{
    hlp_water_vert_t *q=out;hlp_water_mesh_t *m=(hlp_water_mesh_t *)(q+b->nv);
    float lo[2]={1e30f,1e30f},hi[2]={-1e30f,-1e30f};
    for(unsigned k=0;k<3;k++){
        m->center[k]=(b->lo[k]+b->hi[k])*0.5f;
        m->extent[k]=(b->hi[k]-b->lo[k])*0.5f+0.01f+fabsf(m->center[k])*0.00001f;
    }
    for(unsigned i=0;i<b->nv;i++)for(unsigned k=0;k<2;k++){
        if(b->v[i][3+k]<lo[k])lo[k]=b->v[i][3+k];if(b->v[i][3+k]>hi[k])hi[k]=b->v[i][3+k];
    }
    m->max_st=0;
    for(unsigned k=0;k<2;k++){
        /* Whole repeats below the lowest value the warp (8) can reach. */
        m->base[k]=floorf((lo[k]-8.5f)*(1.0f/64))*64;
        if(hi[k]+8.5f-m->base[k]>m->max_st)m->max_st=hi[k]+8.5f-m->base[k];
    }
    for(unsigned i=0;i<b->nv;i++){
        const float *v=b->v[i];const float scale=0.125f*(256.0f/(2*3.14159265358979f));
        q[i].x=(int32_t)lrintf(v[0]*256);q[i].y=(int32_t)lrintf(v[1]*256);q[i].z=(int32_t)lrintf(v[2]*256);
        q[i].s=(int32_t)lrintf((v[3]-m->base[0])*1024);q[i].t=(int32_t)lrintf((v[4]-m->base[1])*1024);
        q[i].ab=HLP_WaterPhase16(v[0]+v[1])|(HLP_WaterPhase16(v[0]*5-v[1])<<16);
        q[i].cd=HLP_WaterPhase16(v[4]*scale)|(HLP_WaterPhase16(v[3]*scale)<<16);
    }
    m->npolys=b->np;m->ntris=b->nt;
    uint8_t *d=m->index;
    for(unsigned p=b->np;p--;){
        unsigned n=(p+1<b->np?b->start[p+1]:b->ni)-b->start[p];
        *d++=n;memcpy(d,b->index+b->start[p],n);d+=n;
    }
}

typedef struct { uint32_t a,b,warp;int32_t height; } hlp_water_now_t;
/* z and texture coordinates of a vertex now; sine: 256 entries of 8*256. */
static inline void HLP_WaterMove(const hlp_water_vert_t *v,const hlp_water_now_t *now,const int16_t *sine,
    int ripples,int32_t *z,int32_t *s,int32_t *t)
{
    uint32_t ab=v->ab,cd=v->cd;
    *z=v->z;*s=v->s;*t=v->t;
    if(now->height){
        int a=sine[((ab+now->a)>>8)&255],b=sine[(((ab>>16)+now->b)>>8)&255];
        *z+=((5*a+4*b+9*2048)*now->height)>>14;
    }
    if(!ripples){
        *s+=4*sine[((cd+now->warp)>>8)&255];
        *t+=4*sine[(((cd>>16)+now->warp)>>8)&255];
    }
}
#endif
