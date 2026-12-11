/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_STUDIO_KERNELS_H
#define HLP_STUDIO_KERNELS_H
#include <stdint.h>
#include <math.h>
#include "pocket_studio_lighting.h"
/* Scratch output never aliases model vertices or bone matrices. Express that
 * here so RV32 can retain the pointers, matrix rows and input XYZ in registers
 * instead of reloading the global studio structure after each store. */
static inline void HLP_StudioTransform(float *restrict out,const float *restrict positions,
    const uint8_t *restrict bones,const float *restrict matrices,unsigned count)
{
    for(unsigned i=0;i<count;i++,out+=3,positions+=3){
        const float *m=matrices+12*bones[i];
        float x=positions[0],y=positions[1],z=positions[2];
        out[0]=x*m[0]+y*m[1]+z*m[2]+m[3];
        out[1]=x*m[4]+y*m[5]+z*m[6]+m[7];
        out[2]=x*m[8]+y*m[9]+z*m[10]+m[11];
    }
}
/* Ordinary normals share material flags, gamma mode and lighting inputs.
 * Results are bit for bit those of the original operation order. The constant
 * division becomes a multiply with an exact correction (equal to the division
 * for every finite input, checked exhaustively). The light index is always
 * 0..1020 (illum is clamped to [0,255] first, a NaN clamps to 0), so the
 * gamma lookup and the division by 1023 are one load from the per-index table
 * (pocket_studio_lighting.h). Four normals go through the loop together
 * without branches, so the FMA latencies of their chains overlap. Chrome,
 * weighted normals and additive entities continue through their original loops. */
#define HLP_STUDIO_LAMBERT 1.4953241f
#define HLP_STUDIO_LAMBERT_INVERSE 0x1.566692p-1f
static inline __attribute__((always_inline)) unsigned HLP_StudioLightIndex(float cosine,float ambient,float shade)
{
    const float lambert=HLP_STUDIO_LAMBERT,inverse=HLP_STUDIO_LAMBERT_INVERSE;
    cosine=fminf(cosine,1.0f);
    float y=cosine+(lambert-1.0f),q=y*inverse;
    q=fmaf(fmaf(-q,lambert,y),inverse,q);           /* == y/lambert */
    float illum=(ambient+shade)-shade*fmaxf(q,0.0f);  /* q<=0 subtracts +0: unchanged */
    illum=fminf(fmaxf(illum,0.0f),255.0f);
    return illum*4;
}
static inline void HLP_StudioLightNormals(float *restrict out,const float *restrict normals,
    const uint8_t *restrict bones,unsigned count,const float *restrict vectors,
    const float *restrict color,float ambient,float shade,int fullbright,int flat,
    const hlp_studio_light_t *restrict light)
{
    const float *restrict table=light->table;
    float red=color[0],green=color[1],blue=color[2];
    if(fullbright||flat){
        float scale=1;
        if(!fullbright){
            float illum=fminf(ambient+shade*0.8f,255.0f);
            unsigned index=illum*4;
            /* An index out of range had light value 0: 0/1023.0f. A
             * negative illum converts to 0, so 1021..1023 are not formed;
             * they would read the gamma table as the original did. */
            scale=index<HLP_STUDIO_LIGHT_INDICES?table[index]:
                index<1024?(light->gamma?light->gamma[index]:index)/1023.0f:0.0f;
        }
        for(unsigned i=0;i<count;i++,out+=3){out[0]=red*scale;out[1]=green*scale;out[2]=blue*scale;}
        return;
    }
    unsigned i=0;
    for(;i+3<count;i+=4,out+=12,normals+=12){
        const float *v0=vectors+3*bones[i],*v1=vectors+3*bones[i+1];
        const float *v2=vectors+3*bones[i+2],*v3=vectors+3*bones[i+3];
        float c0=normals[0]*v0[0]+normals[1]*v0[1]+normals[2]*v0[2];
        float c1=normals[3]*v1[0]+normals[4]*v1[1]+normals[5]*v1[2];
        float c2=normals[6]*v2[0]+normals[7]*v2[1]+normals[8]*v2[2];
        float c3=normals[9]*v3[0]+normals[10]*v3[1]+normals[11]*v3[2];
        float s0=table[HLP_StudioLightIndex(c0,ambient,shade)];
        float s1=table[HLP_StudioLightIndex(c1,ambient,shade)];
        float s2=table[HLP_StudioLightIndex(c2,ambient,shade)];
        float s3=table[HLP_StudioLightIndex(c3,ambient,shade)];
        out[0]=red*s0;out[1]=green*s0;out[2]=blue*s0;
        out[3]=red*s1;out[4]=green*s1;out[5]=blue*s1;
        out[6]=red*s2;out[7]=green*s2;out[8]=blue*s2;
        out[9]=red*s3;out[10]=green*s3;out[11]=blue*s3;
    }
    for(;i<count;i++,out+=3,normals+=3){
        const float *v=vectors+3*bones[i];
        float s0=table[HLP_StudioLightIndex(normals[0]*v[0]+normals[1]*v[1]+normals[2]*v[2],ambient,shade)];
        out[0]=red*s0;out[1]=green*s0;out[2]=blue*s0;
    }
}
#endif
