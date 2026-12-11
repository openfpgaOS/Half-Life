/* SPDX-License-Identifier: GPL-3.0-or-later
 * Whole world traces (the first SV_ClipMoveToEntity of SV_Move and
 * SV_MoveNoEnts). Their result is a pure function of start, mins, maxs and
 * end once the world BSP and the world edict are fixed: the walk reads the
 * immutable world hulls, the world edict's modelindex, solid, movetype,
 * origin and angles, world.flags and host.features, and calls no game code
 * unless the game supplies SV_HullForBsp (then the memo is off). SV_ClearWorld
 * starts a new generation; the world edict fields read above are compared
 * with the generation's snapshot on every lookup.
 *
 * An entry is one cache line. Key: start, end and the index of the exact
 * mins/maxs words in a per-generation table. Result: every trace_t member.
 * fraction, endpos and plane are stored as words; allsolid, startsolid,
 * inopen and inwater as one bit each; hitgroup is 0 and ent is the rule
 * SV_ClipMoveToEntity ends with (the world edict if fraction < 1 or
 * startsolid, else NULL). A result that does not fit that form (a flag other
 * than 0/1, hitgroup != 0, another ent) is simply not stored.
 * Without the trace memo block (memo_storage.h) every trace is walked. */
#include "memo_storage.h"
_Static_assert(offsetof(trace_t,fraction)==16&&offsetof(trace_t,plane)==32&&sizeof(trace_t)==offsetof(trace_t,hitgroup)+sizeof(int)&&offsetof(trace_t,hitgroup)==offsetof(trace_t,ent)+sizeof(void *),"trace layout: four flags, fraction, endpos, plane, ent, hitgroup, no padding");
_Static_assert(sizeof(((hlp_trace_memo_t *)0)->world_trace[0])==64,"one line per world trace");
typedef uint32_t hlp_wt_word __attribute__((may_alias));
static unsigned hlp_wtrace_gen=1; /* 24 bits */
static struct { uint32_t modelindex,solid,movetype,flags,features,origin[3],angles[3]; model_t *model,**slot; } hlp_wtrace_world;
static unsigned hlp_wtrace_world_gen;
static void HLP_WorldTraceReset(void){hlp_wtrace_gen=(hlp_wtrace_gen+1)&0xFFFFFFu;if(!hlp_wtrace_gen)hlp_wtrace_gen=1;hlp_wtrace_world_gen=0;}
static inline __attribute__((always_inline)) int HLP_WorldTraceWorld(const edict_t *w)
{
    const hlp_wt_word *o=(const hlp_wt_word *)w->v.origin,*a=(const hlp_wt_word *)w->v.angles;
    /* The model is SV_ModelHandle(modelindex): with modelindex unchanged it
     * is the snapshot's slot of sv.models. */
    if(__builtin_expect(hlp_wtrace_world_gen==hlp_wtrace_gen,1))
        return (((uint32_t)w->v.modelindex^hlp_wtrace_world.modelindex)|((uint32_t)w->v.solid^hlp_wtrace_world.solid)
            |((uint32_t)w->v.movetype^hlp_wtrace_world.movetype)|((uint32_t)world.flags^hlp_wtrace_world.flags)
            |((uint32_t)host.features^hlp_wtrace_world.features)
            |(o[0]^hlp_wtrace_world.origin[0])|(o[1]^hlp_wtrace_world.origin[1])|(o[2]^hlp_wtrace_world.origin[2])
            |(a[0]^hlp_wtrace_world.angles[0])|(a[1]^hlp_wtrace_world.angles[1])|(a[2]^hlp_wtrace_world.angles[2])
            |((uintptr_t)*hlp_wtrace_world.slot^(uintptr_t)hlp_wtrace_world.model))==0;
    /* First use in this generation: the snapshot defines the world. */
    if(w->v.modelindex<0||w->v.modelindex>=MAX_MODELS)return 0;
    hlp_wtrace_world.modelindex=w->v.modelindex;hlp_wtrace_world.solid=w->v.solid;
    hlp_wtrace_world.movetype=w->v.movetype;hlp_wtrace_world.flags=world.flags;
    hlp_wtrace_world.features=host.features;
    hlp_wtrace_world.slot=&sv.models[w->v.modelindex];hlp_wtrace_world.model=*hlp_wtrace_world.slot;
    for(int i=0;i<3;i++){hlp_wtrace_world.origin[i]=o[i];hlp_wtrace_world.angles[i]=a[i];}
    hlp_wtrace_world_gen=hlp_wtrace_gen;
    return 0; /* nothing stored for this generation can be older than the snapshot */
}
/* Index of the exact mins/maxs words in this generation, or -1 (table full). */
static inline int HLP_WorldTraceBox(hlp_trace_memo_t *m,const hlp_wt_word *lo,const hlp_wt_word *hi)
{
    typeof(m->world_trace_boxes) *b=&m->world_trace_boxes;
    if(b->gen!=hlp_wtrace_gen){b->gen=hlp_wtrace_gen;b->count=0;}
    const uint32_t l0=lo[0],l1=lo[1],l2=lo[2],h0=hi[0],h1=hi[1],h2=hi[2];
    unsigned i=0;
    for(;i<b->count;i++){
        const uint32_t *x=b->box[i];
        if(((x[0]^l0)|(x[1]^l1)|(x[2]^l2)|(x[3]^h0)|(x[4]^h1)|(x[5]^h2))==0)return i;
    }
    if(i==HLP_WORLD_TRACE_BOXES)return -1;
    uint32_t *x=b->box[i];x[0]=l0;x[1]=l1;x[2]=l2;x[3]=h0;x[4]=h1;x[5]=h2;b->count=i+1;
    return i;
}
#ifndef HLP_WTRACE_VERIFY
#define HLP_WTRACE_VERIFY 0
#endif
#if HLP_WTRACE_VERIFY
static unsigned hlp_wv_lookups,hlp_wv_hits,hlp_wv_point,hlp_wv_point_hits,hlp_wv_same_frame,hlp_wv_mismatch,hlp_wv_unstored;
static void HLP_WorldTraceReport(void)
{
    Con_Printf("HLP_WTRACE lookups=%u hits=%u point=%u point_hits=%u same_frame=%u unstored=%u mismatches=%u\n",
        hlp_wv_lookups,hlp_wv_hits,hlp_wv_point,hlp_wv_point_hits,hlp_wv_same_frame,hlp_wv_unstored,hlp_wv_mismatch);
}
#endif
static void HLP_WorldTrace(edict_t *w,const vec3_t start,vec3_t mins,vec3_t maxs,const vec3_t end,trace_t *trace)
{
    hlp_trace_memo_t *m=hlp_trace_memo;
    int box;
    if(!m||svgame.physFuncs.SV_HullForBsp||!w||!HLP_WorldTraceWorld(w)||
       (box=HLP_WorldTraceBox(m,(const hlp_wt_word *)mins,(const hlp_wt_word *)maxs))<0){
        SV_ClipMoveToEntity(w,start,mins,maxs,end,trace);
        return;
    }
    const hlp_wt_word *s=(const hlp_wt_word *)start,*d=(const hlp_wt_word *)end;
    const uint32_t k0=s[0],k1=s[1],k2=s[2],k3=d[0],k4=d[1],k5=d[2],tag=hlp_wtrace_gen<<8|(uint32_t)box<<4;
    uint32_t h=(k0^(k3<<16|k3>>16))*0x9E3779B1u^(k1^(k4<<16|k4>>16))*0x85EBCA77u^(k2^(k5<<16|k5>>16))*0xC2B2AE3Du^tag;
    h^=h>>15;h^=h>>8;
    typeof(m->world_trace[0]) *e=&m->world_trace[h&(HLP_WORLD_TRACE_SLOTS-1u)];
    const int hit=((e->tag&~15u)^tag|(e->start[0]^k0)|(e->start[1]^k1)|(e->start[2]^k2)
        |(e->end[0]^k3)|(e->end[1]^k4)|(e->end[2]^k5))==0;
    trace_t *out=trace;
#if HLP_WTRACE_VERIFY
    trace_t memo;
    hlp_wv_lookups++;hlp_wv_point+=box==0&&!(mins[0]||mins[1]||mins[2]||maxs[0]||maxs[1]||maxs[2]);
    if(!(hlp_wv_lookups&4095))HLP_WorldTraceReport();
    if(hit){
        hlp_wv_hits++;hlp_wv_point_hits+=box==0&&!(mins[0]||mins[1]||mins[2]||maxs[0]||maxs[1]||maxs[2]);
        hlp_wv_same_frame+=e->frame==host.framecount;
        out=&memo;
    }
    e->frame=host.framecount;
#endif
    hlp_wt_word *t=(hlp_wt_word *)out;
    if(hit){
        const uint32_t f=e->tag;
        t[0]=f&1;t[1]=f>>1&1;t[2]=f>>2&1;t[3]=f>>3&1;
        t[4]=e->fraction;t[5]=e->endpos[0];t[6]=e->endpos[1];t[7]=e->endpos[2];
        t[8]=e->plane[0];t[9]=e->plane[1];t[10]=e->plane[2];t[11]=e->plane[3];
        out->ent=(out->fraction<1.0f||out->startsolid)?w:NULL;
        out->hitgroup=0;
#if HLP_WTRACE_VERIFY
        SV_ClipMoveToEntity(w,start,mins,maxs,end,trace);
        if(memcmp(trace,&memo,sizeof *trace)&&++hlp_wv_mismatch<=16)
            Con_Printf("HLP_WTRACE_MISMATCH %f %f %f -> %f %f %f\n",start[0],start[1],start[2],end[0],end[1],end[2]);
#endif
        return;
    }
    SV_ClipMoveToEntity(w,start,mins,maxs,end,trace);
    if((t[0]|t[1]|t[2]|t[3])>1||trace->hitgroup||trace->ent!=((trace->fraction<1.0f||trace->startsolid)?w:NULL)){
#if HLP_WTRACE_VERIFY
        hlp_wv_unstored++;
#endif
        return;
    }
    e->tag=tag|t[0]|t[1]<<1|t[2]<<2|t[3]<<3;
    e->start[0]=k0;e->start[1]=k1;e->start[2]=k2;e->end[0]=k3;e->end[1]=k4;e->end[2]=k5;
    e->fraction=t[4];e->endpos[0]=t[5];e->endpos[1]=t[6];e->endpos[2]=t[7];
    e->plane[0]=t[8];e->plane[1]=t[9];e->plane[2]=t[10];e->plane[3]=t[11];
}
