/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_FRAME_HISTOGRAM_H
#define HLP_FRAME_HISTOGRAM_H
#include <stdint.h>
#include <string.h>

/* A bounded five-second histogram. Bins are 16 ms wide; the last bin is
 * open-ended. The percentile is an upper bound, except for that last bin. */
typedef struct {
    uint32_t bins[32], count, max_us, start, previous;
    int started;
} hlp_frame_histogram;
static inline void hlp_frame_histogram_reset(hlp_frame_histogram *h)
{ memset(h,0,sizeof(*h)); }
static inline int hlp_frame_histogram_tick(hlp_frame_histogram *h,uint32_t now,
    uint32_t *p95_ms,uint32_t *max_ms,int *open_ended)
{
    if(!h->started){h->started=1;h->start=h->previous=now;return 0;}
    uint32_t elapsed=now-h->previous;h->previous=now;
    unsigned bin=elapsed/16000u;if(bin>31)bin=31;
    h->bins[bin]++;h->count++;if(elapsed>h->max_us)h->max_us=elapsed;
    if(now-h->start<5000000u)return 0;
    uint32_t rank=(uint32_t)(((uint64_t)h->count*95u+99u)/100u),sum=0;
    for(bin=0;bin<31;bin++){sum+=h->bins[bin];if(sum>=rank)break;}
    *open_ended=bin==31;*p95_ms=bin==31?496u:(bin+1)*16u;
    *max_ms=h->max_us/1000u;
    memset(h->bins,0,sizeof h->bins);h->count=h->max_us=0;h->start=now;
    return 1;
}
#endif
