/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_STUDIO_DENSE_H
#define HLP_STUDIO_DENSE_H
#include <math.h>
#include <stdint.h>
#include "pocket_studio_color.h"

/* These arrays belong to one live submodel, never to a GPU submission. The
 * submitted packet still owns its copy until its read epoch retires. Larger
 * models retain the bounded, direct-mapped conversion caches. */
#define HLP_STUDIO_DENSE_LIMIT 2048u
typedef struct {
    int32_t xyz[HLP_STUDIO_DENSE_LIMIT][3];
    uint16_t rgb[HLP_STUDIO_DENSE_LIMIT];
} hlp_studio_dense_t;

static inline int HLP_StudioDensePositions(hlp_studio_dense_t *restrict d,
    const float *restrict positions,unsigned count,float *restrict lo,float *restrict hi)
{
    if(!count||count>HLP_STUDIO_DENSE_LIMIT)return 0;
    for(unsigned k=0;k<3;k++)lo[k]=hi[k]=positions[k];
    for(unsigned i=0;i<count;i++)for(unsigned k=0;k<3;k++){
        float v=positions[i*3+k];
        /* Ordered comparisons reject NaNs/infinities too, without moving
         * every float through memory to inspect its exponent on RV32F. */
        if(!(v>=-8388600.0f&&v<=8388600.0f))return 0;
        if(v<lo[k])lo[k]=v;
        if(v>hi[k])hi[k]=v;
        d->xyz[i][k]=(int32_t)lrintf(v*256);
    }
    return 1;
}

static inline void HLP_StudioDenseColors(hlp_studio_dense_t *d,
    const float *lighting,unsigned count)
{
    for(unsigned i=0;i<count;i++)d->rgb[i]=HLP_StudioPackRGB(lighting+i*3);
}

/* Connectivity supplies source vertex/normal pairs directly. No tags, hash
 * lookups, float conversion or expanded triangle vertices in this loop. */
static inline void HLP_StudioDensePacket(uint32_t *restrict words,
    const uint32_t *restrict sources,unsigned count,
    const hlp_studio_dense_t *restrict d,int replace)
{
    for(unsigned i=0;i<count;i++,words+=6){
        unsigned source=sources[i];
        const int32_t *xyz=d->xyz[source&65535u];
        unsigned rgb=replace?65535u:d->rgb[source>>16];
        words[0]=i|(rgb<<16);
        words[1]=xyz[0];words[2]=xyz[1];words[3]=xyz[2];
    }
}
#endif
