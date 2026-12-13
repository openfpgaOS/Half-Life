/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_TEXTURE_TIME_H
#define HLP_TEXTURE_TIME_H
#include <stdint.h>
#include <string.h>
/* Preserve the exact original tick at integer boundaries without repeating
 * software double multiplication and conversion for each animated face. */
static inline int HLP_TextureTick(double time,int speed)
{
    static struct {uint64_t time;int valid,tick;} cache[2];
    unsigned i=speed==10?0:1;
    uint64_t bits;memcpy(&bits,&time,sizeof bits);
    if(!cache[i].valid||cache[i].time!=bits){
        cache[i].tick=(int)(time*speed);
        cache[i].time=bits;cache[i].valid=1;
    }
    return cache[i].tick;
}
#endif
