/* SPDX-License-Identifier: GPL-3.0-or-later
 * The entity pass of MOVE_NOMONSTERS moves (line of sight, CheckBottom,
 * drops) over the area nodes' solid lists, without the entities that cannot
 * take part in it.
 *
 * With no ShouldCollide callback and a passedict that SV_IsValidEdict
 * checks without printing (HLP_ClipToLinks' precondition), SV_ClipToEntity
 * leaves the trace alone and returns true, with no side effect, for a
 * MOVE_NOMONSTERS clip whenever the edict is not SOLID_TRIGGER, not
 * SOLID_BSP/SOLID_CUSTOM and not MOVETYPE_PUSHSTEP: the group, passedict and
 * SOLID_NOT tests, the bounds test and "ignore all monsters but pushables"
 * all come before its only "return false" (allsolid). So the walk over just
 * the members (solid TRIGGER/BSP/CUSTOM or movetype PUSH/PUSHSTEP) of each
 * node's solid list, in list order, with the upstream recursion and early
 * returns, makes exactly the calls of the upstream walk that can matter, in
 * the same order. A SOLID_TRIGGER edict in a solid list (stale: its solid
 * changed after linking) makes the upstream walk raise a Host_Error, so its
 * presence turns this pass off until the members change.
 *
 * The member lists are rebuilt after any change that can add a member or
 * move one: linking or unlinking a member, a store that makes an edict a
 * member or a member SOLID_TRIGGER (HLP_BlockersStore, from the
 * solid/movetype write barriers), a
 * store to a member's absmin/absmax (HLP_SpatialFieldChanged), bulk restores
 * (HLP_EntityIndexInvalidate) and SV_ClearWorld. Leaving the member set
 * needs no rebuild: members are tested live by SV_ClipToEntity. So while the
 * lists are valid, every current member's bounds equal the copy taken at the
 * rebuild (the walk tests those bits) and no edict in a solid list is
 * SOLID_TRIGGER (so the walk need not read solid). */
#include "memo_storage.h"
_Static_assert(HLP_BLOCK_NODES==AREA_NODES,"area tree size");
/* The lists live in the optional trace memo block: without it every pass
 * takes the upstream walk. */
static unsigned hlp_block_serial=1,hlp_block_built;
static int hlp_block_ok;
static const edict_t *hlp_block_pool;
static unsigned hlp_block_pool_count;
static unsigned hlp_block_memo_serial=~0u;
#define hlp_block_ent (hlp_trace_memo->block_ent)
#define hlp_block_first (hlp_trace_memo->block_first)
#define hlp_block_node (hlp_trace_memo->block_node)
void HLP_BlockersChanged(void){if(!++hlp_block_serial)hlp_block_serial=1;}
static inline int HLP_BlockMember(const edict_t *e)
{
    const int s=e->v.solid,m=e->v.movetype;
    return s==SOLID_TRIGGER||s==SOLID_BSP||s==SOLID_CUSTOM||m==MOVETYPE_PUSH||m==MOVETYPE_PUSHSTEP;
}
/* From HLP_SpatialFieldChanged: a store to some edict's absmin/absmax (or
 * any address; others are ignored). Stores to the edict SV_LinkEdict is
 * setting the abs box of are skipped: that edict is not in any solid list
 * (SV_LinkEdict unlinked it first, which counts for a member) and linking
 * it in counts again. */
edict_t *hlp_block_link_ent;
void HLP_BlockersBoundsChanged(const void *address)
{
    const uintptr_t delta=(uintptr_t)address-(uintptr_t)svgame.edicts;
    if((uintptr_t)address-(uintptr_t)hlp_block_link_ent<sizeof(edict_t))return;
    if(!svgame.edicts||delta>=(uintptr_t)GI->max_edicts*sizeof(edict_t))return;
    if(HLP_BlockMember(svgame.edicts+delta/sizeof(edict_t)))HLP_BlockersChanged();
}
/* After a store made solid TRIGGER/BSP/CUSTOM (movetype 0) or movetype
 * PUSH/PUSHSTEP (movetype 1) at address. Other structs are ignored. */
void HLP_BlockersStore(const void *address,int movetype)
{
    const uintptr_t delta=(uintptr_t)address-(uintptr_t)svgame.edicts;
    if(!svgame.edicts||delta>=(uintptr_t)GI->max_edicts*sizeof(edict_t))return;
    const edict_t *e=svgame.edicts+delta/sizeof(edict_t);
    const uintptr_t field=delta%sizeof(edict_t);
    if(movetype){
        if(field!=offsetof(edict_t,v.movetype))return;
        /* Already a member through its solid: nothing changes. */
        if(e->v.solid==SOLID_TRIGGER||e->v.solid==SOLID_BSP||e->v.solid==SOLID_CUSTOM)return;
    }else{
        if(field!=offsetof(edict_t,v.solid))return;
        /* A member through its movetype stays one, unless it turned into a
         * SOLID_TRIGGER (the lists must then be checked for stale ones). */
        if(e->v.solid!=SOLID_TRIGGER&&(e->v.movetype==MOVETYPE_PUSH||e->v.movetype==MOVETYPE_PUSHSTEP))return;
    }
    HLP_BlockersChanged();
}
#ifndef HLP_BLOCK_VERIFY
#define HLP_BLOCK_VERIFY 0
#endif
#if HLP_BLOCK_VERIFY
static unsigned hlp_bv_walks,hlp_bv_builds,hlp_bv_mismatch,hlp_bv_off;
#endif
static void hlp_block_build(void)
{
    unsigned n=0;
    hlp_block_ok=1;
    if(sv_numareanodes<1||sv_numareanodes>AREA_NODES)hlp_block_ok=0;
    for(int i=0;i<sv_numareanodes&&i<AREA_NODES;i++){
        hlp_block_first[i]=n;
        areanode_t *node=sv_areanodes+i;
        hlp_block_node[i].axis=node->axis;hlp_block_node[i].dist=node->dist;
        if(node->axis!=-1)for(int k=0;k<2;k++){
            const ptrdiff_t c=node->children[k]-sv_areanodes;
            if(c<0||c>=sv_numareanodes)hlp_block_ok=0;
            hlp_block_node[i].child[k]=(unsigned char)c;
        }
        for(link_t *l=node->solid_edicts.next;l!=&node->solid_edicts;l=l->next){
            edict_t *e=EDICT_FROM_AREA(l);
            if(e->v.solid==SOLID_TRIGGER)hlp_block_ok=0;
            if(!HLP_BlockMember(e))continue;
            if(n==HLP_BLOCK_MAX){hlp_block_ok=0;break;}
            for(int k=0;k<3;k++){hlp_block_ent[n].lo[k]=e->v.absmin[k];hlp_block_ent[n].hi[k]=e->v.absmax[k];}
            hlp_block_ent[n++].e=(void *)e;
        }
    }
    hlp_block_first[sv_numareanodes<AREA_NODES?sv_numareanodes:AREA_NODES]=n;
    hlp_block_built=hlp_block_serial;hlp_block_pool=svgame.edicts;hlp_block_pool_count=GI->max_edicts;hlp_block_memo_serial=hlp_trace_memo_serial;
#if HLP_BLOCK_VERIFY
    hlp_bv_builds++;
#endif
}
/* The upstream recursion in preorder with an explicit stack: a node's list,
 * then its children[0] subtree, then its children[1] subtree; a list cut
 * short by allsolid skips that node's children only. */
static void hlp_block_walk(moveclip_t *clip)
{
    unsigned char stack[AREA_NODES];
    unsigned top=0,index=0;
    const float lo0=clip->boxmins[0],lo1=clip->boxmins[1],lo2=clip->boxmins[2];
    const float hi0=clip->boxmaxs[0],hi1=clip->boxmaxs[1],hi2=clip->boxmaxs[2];
    for(;;){
        const unsigned end=hlp_block_first[index+1];
        unsigned k=hlp_block_first[index];
        for(;k<end;k++){
            const typeof(hlp_block_ent[0]) *b=&hlp_block_ent[k];
            /* BoundsIntersect(boxmins,boxmaxs,lo,hi), same comparisons */
            if(lo0>b->hi[0]||lo1>b->hi[1]||lo2>b->hi[2]||hi0<b->lo[0]||hi1<b->lo[1]||hi2<b->lo[2])continue;
            if(!SV_ClipToEntity((edict_t *)b->e,clip))break; /* trace.allsolid */
        }
        const typeof(hlp_block_node[0]) *n=&hlp_block_node[index];
        if(k==end&&n->axis!=-1){
            const int left=clip->boxmaxs[n->axis]>n->dist,right=clip->boxmins[n->axis]<n->dist;
            if(right)stack[top++]=n->child[1];
            if(left){index=n->child[0];continue;}
        }
        if(!top)return;
        index=stack[--top];
    }
}
/* 1: done. The caller has checked HLP_ClipToLinks' precondition. */
static int hlp_block_clip(moveclip_t *clip)
{
    if(clip->type!=MOVE_NOMONSTERS||!hlp_trace_memo||HLP_EntityIndexSuspended())return 0;
    if(hlp_block_built!=hlp_block_serial||hlp_block_pool!=svgame.edicts||hlp_block_pool_count!=(unsigned)GI->max_edicts||hlp_block_memo_serial!=hlp_trace_memo_serial)
        hlp_block_build();
    if(!hlp_block_ok){
#if HLP_BLOCK_VERIFY
        hlp_bv_off++;
#endif
        return 0;
    }
#if HLP_BLOCK_VERIFY
    moveclip_t reference=*clip;
    SV_ClipToLinks(sv_areanodes,&reference);
#endif
    hlp_block_walk(clip);
#if HLP_BLOCK_VERIFY
    hlp_bv_walks++;
    if(memcmp(&reference.trace,&clip->trace,sizeof clip->trace)&&++hlp_bv_mismatch<=16)
        Con_Printf("HLP_BLOCK_MISMATCH %f %f %f -> %f %f %f\n",clip->start[0],clip->start[1],clip->start[2],clip->end[0],clip->end[1],clip->end[2]);
    if(!(hlp_bv_walks&1023))Con_Printf("HLP_BLOCK_VERIFY walks=%u builds=%u off=%u members=%u mismatches=%u\n",
        hlp_bv_walks,hlp_bv_builds,hlp_bv_off,hlp_block_first[sv_numareanodes],hlp_bv_mismatch);
#endif
    return 1;
}
