/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "memo_storage.h"
#include <stddef.h>
/* The block is optional data during play (memo_storage.h). It is taken
 * once per level, after the level has been active for a while, and only
 * when the zone pool keeps 1.5 MiB plus twice the block free
 * (hlp_zone_optional_pages). Loading a level returns
 * it before anything else is allocated; so does a required allocation that
 * runs short (the zone allocator's memo reclaimer). */
extern void *hlp_zone_optional_pages(size_t bytes);
extern void hlp_zone_optional_pages_free(void *memory,size_t bytes);
extern void hlp_zone_set_memo_reclaimer(void (*callback)(void));
#define HLP_MEMO_ARM_FRAMES 16
static unsigned active_frames;
static int tried;
static void release_storage(void)
{
    if(hlp_trace_memo){
        hlp_trace_memo_t *trace=hlp_trace_memo;
        hlp_trace_memo=NULL;hlp_trace_memo_serial++;
        hlp_zone_optional_pages_free(trace,sizeof *trace);
    }
    if(!hlp_memo)return;
    hlp_memo_storage_t *m=hlp_memo;
    hlp_memo=NULL;
    hlp_zone_set_memo_reclaimer(NULL);
    hlp_zone_optional_pages_free(m,sizeof *m);
    hlp_studio_generation++; /* belt and braces: no key survives the block */
}
/* Level change (Mod_PurgeStudioCache): give the pool back, try again later. */
void HLP_MemoRelease(void)
{
    release_storage();
    active_frames=0;tried=0;
}
/* Once per host frame; active: the client is in the game. */
void HLP_MemoFrame(int active)
{
    if(!active){active_frames=0;return;}
    if(tried||++active_frames<HLP_MEMO_ARM_FRAMES)return;
    tried=1;
    hlp_memo_storage_t *m=(hlp_memo_storage_t *)hlp_zone_optional_pages(sizeof *m);
    if(!m)return;
    HLP_MemoInit(m);
    hlp_memo=m;
    hlp_zone_set_memo_reclaimer(release_storage);
    /* The trace memo only with room for it as well (same rule). */
    hlp_trace_memo_t *trace=(hlp_trace_memo_t *)hlp_zone_optional_pages(sizeof *trace);
    if(trace){memset(trace,0,sizeof *trace);hlp_trace_memo=trace;hlp_trace_memo_serial++;}
}
