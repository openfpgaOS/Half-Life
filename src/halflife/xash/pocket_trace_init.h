/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_TRACE_INIT_H
#define HLP_TRACE_INIT_H
#include <stdint.h>

/* These small, aligned structs are cleared hundreds of times per frame.
 * Fixed word stores avoid the generic memset's alignment and size dispatch.
 * Clear padding too, retaining the original byte representation and the
 * original behavior even when the end vector aliases the trace itself. */
typedef uint32_t hlp_trace_word __attribute__((may_alias));
_Static_assert(sizeof(trace_t)%4==0 && _Alignof(trace_t)>=4,"trace layout");
_Static_assert(sizeof(pmtrace_t)%4==0 && _Alignof(pmtrace_t)>=4,"pmtrace layout");
static inline __attribute__((always_inline)) void HLP_ZeroTrace(void *trace,unsigned size)
{
    hlp_trace_word *words=(hlp_trace_word *)trace;
#pragma GCC unroll 32
    for(unsigned i=0;i<size/4;i++)words[i]=0;
}
static inline void HLP_InitTrace(trace_t *trace,const vec3_t end)
{
    HLP_ZeroTrace(trace,sizeof *trace);
    VectorCopy(end,trace->endpos);
    trace->allsolid=true;
    trace->fraction=1.0f;
}
static inline void HLP_InitPMTrace(pmtrace_t *trace,const vec3_t end)
{
    HLP_ZeroTrace(trace,sizeof *trace);
    VectorCopy(end,trace->endpos);
    trace->allsolid=true;
    trace->fraction=1.0f;
}
#endif
