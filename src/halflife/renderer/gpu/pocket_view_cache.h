/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_VIEW_CACHE_H
#define HLP_VIEW_CACHE_H
#include <stdint.h>
#include <string.h>
/* The five model-space clip planes and near distance completely determine
 * box rejection and its depth interval. Intervening HUD/brush draws must not
 * force the static world's identical boxes to be tested again next frame.
 * Hashing selects a set only; every bit of the input is checked on a hit. */
#define HLP_VIEW_WORDS 21u
typedef struct {uint32_t key[HLP_VIEW_WORDS],serial,age;} hlp_view_entry;
typedef struct {hlp_view_entry slots[32];unsigned serial,age;} hlp_view_cache;
static inline unsigned HLP_ViewSerial(hlp_view_cache *cache,const float *planes,float near_clip)
{
    uint32_t key[HLP_VIEW_WORDS];
    memcpy(key,planes,20*sizeof(float));memcpy(key+20,&near_clip,sizeof(float));
    uint32_t hash=0;
    for(unsigned i=0;i<HLP_VIEW_WORDS;i++)hash=(hash^key[i])*16777619u;
    unsigned first=(hash>>29)*4,best=first;
    for(unsigned i=first;i<first+4;i++){
        hlp_view_entry *e=cache->slots+i;
        /* Word compare: equal to memcmp's zero test, without the library call. */
        unsigned same=e->serial!=0;
        for(unsigned k=0;same&&k<HLP_VIEW_WORDS;k++)same=key[k]==e->key[k];
        if(same){e->age=++cache->age;return e->serial;}
        if(!e->serial||e->age<cache->slots[best].age)best=i;
    }
    /* Zero disables per-surface reuse after serial exhaustion. */
    if(cache->serial==UINT32_MAX)return 0;
    hlp_view_entry *e=cache->slots+best;
    memcpy(e->key,key,sizeof key);e->age=++cache->age;
    return e->serial=++cache->serial;
}
#endif
