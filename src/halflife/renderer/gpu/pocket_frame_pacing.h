/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_FRAME_PACING_H
#define HLP_FRAME_PACING_H

#include <stdint.h>
#include <string.h>

/* The async renderer keeps at most one swap outstanding. All time counters
 * below use the low 32 bits of monotonic microseconds, like of_time_us(). */
typedef struct {
    uint32_t start, vblanks, presents;
    uint32_t last_count, last_time, gap;
    uint32_t queued, latency;
    uint32_t drain, acquire, swap;
    uint32_t frames, samples;
    int16_t pending;
    uint16_t early;
} hlp_frame_pacing;

static inline void hlp_pace_begin(hlp_frame_pacing *p, uint32_t now,
    uint32_t vblanks, uint32_t presents, uint32_t shown)
{
    memset(p, 0, sizeof(*p));
    p->start = now;
    p->vblanks = vblanks;
    p->presents = p->last_count = presents;
    p->last_time = shown;
    p->pending = -1;
}

/* Account only adjacent OS observations. A missed sample, a reused index or
 * an early-blank timestamp before submission cannot identify a latency. */
static inline void hlp_pace_observe(hlp_frame_pacing *p, uint32_t now,
    uint32_t presents, uint32_t index, uint32_t shown)
{
    p->frames++;
    uint32_t count = presents - p->last_count;
    if (!count) return;
    if (count == 1) {
        uint32_t gap = shown - p->last_time;
        if (p->last_time && gap <= now - p->last_time && gap > p->gap)
            p->gap = gap;
        uint32_t latency = shown - p->queued;
        if (p->pending >= 0 && index == (unsigned)p->pending && latency <= now - p->queued) {
            p->latency += latency;
            p->samples++;
        }
    }
    p->last_time = shown;
    p->last_count = presents;
    p->pending = -1;
}

#endif
