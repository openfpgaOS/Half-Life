/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_STUDIO_LIGHTING_H
#define HLP_STUDIO_LIGHTING_H
#include <stdint.h>
/* The light scale of every light index the fast loop forms, 0..1020:
 * LightToTexGamma(index)/1023.0f, that is (gamma ? gamma[index] : index)/1023.0f,
 * the same conversion and division as the original. One load per normal
 * replaces the gamma lookup and a second, dependent table load. Gamma is still
 * sampled live: the table is rebuilt whenever the gamma table pointer or its
 * rebuild serial changes (BuildGammaTable is the only writer and counts every
 * rebuild). One 4 KiB object, the size of the table it replaced, so the
 * renderer's other variables keep their places. */
#define HLP_STUDIO_LIGHT_INDICES 1021u
typedef struct {
    float table[HLP_STUDIO_LIGHT_INDICES];
    const uint16_t *gamma;
    unsigned serial,spare;
} hlp_studio_light_t;
static hlp_studio_light_t hlp_studio_normalized;
static inline void HLP_StudioLightInit(void){}
static inline float HLP_StudioLightScale(unsigned value)
{
    return value/1023.0f;
}
static inline const hlp_studio_light_t *HLP_StudioLightTable(const uint16_t *gamma,unsigned serial)
{
    static int ready;
    hlp_studio_light_t *t=&hlp_studio_normalized;
    if(!ready||gamma!=t->gamma||serial!=t->serial){
        for(unsigned i=0;i<HLP_STUDIO_LIGHT_INDICES;i++)t->table[i]=(gamma?gamma[i]:i)/1023.0f;
        t->gamma=gamma;t->serial=serial;ready=1;
    }
    return t;
}
#endif
