/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_STUDIO_PACK_H
#define HLP_STUDIO_PACK_H
#include <math.h>
#include <stdint.h>
#include <string.h>

/* Source positions change for every animated submodel. Texture coordinates
 * change only with topology, skin dimensions or wrap mode. Keep these caches
 * separate so no pose/light state survives a draw accidentally. */
typedef struct { uint32_t tag[512], epoch; int32_t xyz[512][3]; } hlp_studio_positions_t;
static inline void HLP_StudioPositionsBegin(hlp_studio_positions_t *p)
{
    if (++p->epoch == 65536u) { memset(p->tag,0,sizeof p->tag); p->epoch=1; }
}
static inline const int32_t *HLP_StudioPosition(hlp_studio_positions_t *p,
    const float *positions,unsigned vertex)
{
    unsigned slot=vertex&511u,tag=(p->epoch<<16)|vertex;
    if(p->tag[slot]!=tag){
        const float *v=positions+vertex*3;
        for(unsigned k=0;k<3;k++)p->xyz[slot][k]=(int32_t)lrintf(v[k]*256);
        p->tag[slot]=tag;
    }
    return p->xyz[slot];
}
#endif
