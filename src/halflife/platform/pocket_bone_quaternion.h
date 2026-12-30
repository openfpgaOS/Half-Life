/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_BONE_QUATERNION_H
#define HLP_BONE_QUATERNION_H
#include <stdint.h>
#include <string.h>
extern unsigned hlp_trig_visual_math; /* trig_cache.c */
typedef uint32_t __attribute__((may_alias)) hlp_bq_word;
/* Animation endpoints repeat across fractional frames and collision queries.
 * Cache the current kernel's result, including all three angle bit patterns.
 * Keep the visual kernel separate from the compensated simulation kernel. */
static void HLP_BoneQuaternion(const float *angles,float *q)
{
    static struct {uint32_t key[3],mode,age;float q[4];} cache[512];
    static unsigned age;
    uint32_t key[3];for(unsigned k=0;k<3;k++)key[k]=((const hlp_bq_word *)angles)[k]; /* no memcpy call */
    for(unsigned k=0;k<3;k++)if((key[k]&0x7f800000u)==0x7f800000u){
        AngleQuaternion(angles,q,1);return;
    }
    unsigned mode=1u+hlp_trig_visual_math;
    unsigned h=key[0]*2654435761u^key[1]*2246822519u^key[2]*3266489917u;
    h^=h>>16;h=(h&127u)*4;
    unsigned best=h;
    for(unsigned i=h;i<h+4;i++){
        if(cache[i].mode==mode&&!memcmp(cache[i].key,key,sizeof key)){
            cache[i].age=++age;for(unsigned w=0;w<4;w++)((hlp_bq_word *)q)[w]=((const hlp_bq_word *)cache[i].q)[w];return;
        }
        if(!cache[i].mode||cache[i].age<cache[best].age)best=i;
    }
    AngleQuaternion(angles,q,1);
    for(unsigned k=0;k<3;k++)cache[best].key[k]=key[k];
    for(unsigned w=0;w<4;w++)((hlp_bq_word *)cache[best].q)[w]=((const hlp_bq_word *)q)[w];
    cache[best].mode=mode;cache[best].age=++age;
}
#endif
