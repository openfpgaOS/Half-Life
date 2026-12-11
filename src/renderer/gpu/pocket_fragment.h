/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_POCKET_FRAGMENT_H
#define HLP_POCKET_FRAGMENT_H
#include <stdint.h>
#include <math.h>
#include "pocket_fog.h"
#define HLP_FRAGMENT_STATE 0x60u
#define HLP_FRAGMENT_TABLE 0x61u
#define HLP_FRAGMENT_ENABLE 128u
#define HLP_FRAGMENT_FOG 64u
/* These functions also define the independent integer oracle used by RTL
 * tests. Fog uses a bounded piecewise-linear function of stored inverse
 * depth; it never reads pixels or depth back to the CPU. */
static inline float hlp_fragment_fog_value(unsigned mode,float density,float start,
                                          float end,float depth_scale,float inverse)
{
    float distance=(1073741824.0f*depth_scale)/inverse,f;
    if(mode==0)f=(end-distance)/(end-start);
    else {float d=density*distance;f=hlp_fog_exp(mode==2?d*d:d);}
    return fmaxf(0,fminf(f,1));
}
static inline void hlp_fragment_fog_table(uint32_t table[512],unsigned mode,
                                         float density,float start,float end,float scale)
{
    for(unsigned i=0;i<512;i++){
        float base=ldexpf(1.0f,i>>4),lo=base*(1.0f+(i&15)*(1.0f/16));
        float hi=lo+base*(1.0f/16);
        unsigned a=(unsigned)(hlp_fragment_fog_value(mode,density,start,end,scale,lo)*256+0.5f);
        unsigned b=(unsigned)(hlp_fragment_fog_value(mode,density,start,end,scale,hi)*256+0.5f);
        table[i]=a|((b-a)<<9);
    }
}
static inline unsigned hlp_fragment_fog_factor(const uint32_t table[512],uint16_t depth)
{
    uint32_t entry=table[depth>>7];
    return (entry&511)+(((entry>>9)*(depth&127)+64)>>7);
}
static inline unsigned hlp_fragment_blend(unsigned src,unsigned dst,unsigned maximum,
                                         unsigned mode,unsigned alpha)
{
    unsigned q;
    if(mode==1)q=(src*alpha+dst*255+127)/255;
    else if(mode==2)q=src+dst;
    else if(mode==5)q=(src*alpha+dst*(255-alpha)+127)/255;
    else q=(src*dst*(mode==4?2:1)+maximum/2)/maximum;
    return q>maximum?maximum:q;
}
static inline int hlp_fragment_depth(unsigned fn,uint16_t incoming,uint16_t stored)
{
    switch(fn){
    case 0:return 0;case 1:return incoming>stored;case 2:return incoming==stored;
    case 3:return incoming>=stored;case 4:return incoming<stored;case 5:return incoming!=stored;
    case 6:return incoming<=stored;default:return 1;
    }
}
static inline int hlp_fragment_alpha_test(unsigned fn,unsigned a,unsigned b)
{
    switch(fn){
    case 0:return 0;case 1:return a<b;case 2:return a==b;case 3:return a<=b;
    case 4:return a>b;case 5:return a!=b;case 6:return a>=b;default:return 1;
    }
}
#endif
