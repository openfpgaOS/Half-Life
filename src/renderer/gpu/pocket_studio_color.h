/* SPDX-License-Identifier: GPL-3.0-or-later
 * Lighting is indexed by normal; the same normal is referenced by several
 * vertices/packets. Cache only within a draw, since mesh flags can relight it.
 */
#ifndef HLP_STUDIO_COLOR_H
#define HLP_STUDIO_COLOR_H
#include <stdint.h>
#include <string.h>
typedef struct {uint32_t tag[256],epoch;uint16_t rgb[256];} hlp_studio_colors_t;
static inline uint16_t HLP_StudioPackRGB(const float *v)
{
    uint8_t r=v[0]*255,g=v[1]*255,b=v[2]*255;
    return ((r&248)<<8)|((g&252)<<3)|(b>>3);
}
static inline void HLP_StudioColorsBegin(hlp_studio_colors_t *c)
{
    if(++c->epoch==65536u){memset(c->tag,0,sizeof c->tag);c->epoch=1;}
}
static inline uint16_t HLP_StudioColor(hlp_studio_colors_t *c,const float *lighting,unsigned normal)
{
    unsigned slot=normal&255u,tag=(c->epoch<<16)|normal;
    if(c->tag[slot]!=tag){
        c->rgb[slot]=HLP_StudioPackRGB(lighting+normal*3);c->tag[slot]=tag;
    }
    return c->rgb[slot];
}
#endif
