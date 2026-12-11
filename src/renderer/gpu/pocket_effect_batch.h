/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_EFFECT_BATCH_H
#define HLP_EFFECT_BATCH_H
#include <stdint.h>
typedef struct {
    unsigned vertices,triangles,next;
    uint16_t source[32];
    uint32_t index[30];
} hlp_effect_batch_t;
/* Preserve primitive order and strip parity across the worker's 32 slots.
 * No allocation, welding, or source-data mutation is needed. */
static inline int HLP_EffectBatch(unsigned mode,unsigned count,unsigned first,
                                  hlp_effect_batch_t *p)
{
    unsigned available;
    if(mode==GL_TRIANGLES)available=count/3;
    else if(mode==GL_QUADS)available=(count/4)*2;
    else if(mode==GL_POLYGON||mode==GL_TRIANGLE_FAN||mode==GL_TRIANGLE_STRIP)
        available=count>2?count-2:0;
    else return 0;
    if(first>=available)return 0;
    unsigned n=available-first;
    unsigned limit=mode==GL_TRIANGLES?10:mode==GL_QUADS?16:30;
    if(n>limit)n=limit;
    p->triangles=n;p->next=first+n;
    if(mode==GL_TRIANGLES||mode==GL_QUADS){
        unsigned stride=mode==GL_TRIANGLES?3:2;
        unsigned base=mode==GL_TRIANGLES?first*3:first*2;
        p->vertices=mode==GL_TRIANGLES?n*3:n*2;
        for(unsigned i=0;i<p->vertices;i++)p->source[i]=base+i;
        for(unsigned i=0;i<n;i++){
            unsigned a=mode==GL_TRIANGLES?i*3:(i/2)*4;
            unsigned b=a+1,c=a+2;
            if(stride==2&&(i&1)){b=a+2;c=a+3;}
            p->index[i]=a|(b<<5)|(c<<10);
        }
    }else{
        p->vertices=n+2;
        int strip=mode==GL_TRIANGLE_STRIP;
        p->source[0]=strip?first:0;
        for(unsigned i=1;i<p->vertices;i++)p->source[i]=first+i;
        for(unsigned i=0;i<n;i++){
            unsigned a=strip?i:0,b=i+1,c=i+2;
            if(strip&&((first+i)&1)){unsigned swap=a;a=b;b=swap;}
            p->index[i]=a|(b<<5)|(c<<10);
        }
    }
    return 1;
}
#endif
