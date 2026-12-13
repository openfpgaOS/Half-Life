/* SPDX-License-Identifier: GPL-3.0-or-later
 * Cache only the broad phase: every candidate still uses live bounds, group
 * masks, model transforms and its exact hull. Only SOLID_NOT entities can be
 * candidates, so ordinary solid entity relinks cannot change this list.
 * Link/unlink of candidates, transitions to/from SOLID_NOT and bulk entvars
 * restores invalidate it. Candidate bounds/transforms are never cached. */
#include "entity_index.h"
static unsigned hlp_water_epoch=1;
static unsigned hlp_water_any_epoch,hlp_water_any;
static struct { unsigned epoch,count; edict_t *entities[32]; } hlp_water_nodes[AREA_NODES];
void HLP_PhysicsChanged(void)
{
    if(++hlp_water_epoch==0){
        memset(hlp_water_nodes,0,sizeof hlp_water_nodes);
        hlp_water_any_epoch=0;hlp_water_epoch=1;
    }
}
static edict_t **HLP_WaterCandidates(areanode_t *node,unsigned *count)
{
    /* Generic restore can issue callbacks between uninstrumented writes. */
    if(HLP_EntityIndexSuspended())return NULL;
    unsigned index=node-sv_areanodes;
    if(index>=AREA_NODES)return NULL;
    typeof(hlp_water_nodes[0]) *cached=&hlp_water_nodes[index];
    if(cached->epoch!=hlp_water_epoch){
        cached->count=0;
        for(link_t *l=node->solid_edicts.next;l!=&node->solid_edicts;l=l->next){
            edict_t *e=EDICT_FROM_AREA(l);
            if(e->v.solid!=SOLID_NOT)continue;
            if(cached->count==32){cached->count=33;break;}
            cached->entities[cached->count++]=e;
        }
        cached->epoch=hlp_water_epoch;
    }
    *count=cached->count;
    return cached->count<=32?cached->entities:NULL;
}
/* The walk's per-node fast path: a valid cached list needs no call. */
static inline edict_t **HLP_WaterCandidatesCached(areanode_t *node,unsigned *count)
{
    unsigned index=node-sv_areanodes;
    if(index<AREA_NODES&&hlp_water_nodes[index].epoch==hlp_water_epoch){
        *count=hlp_water_nodes[index].count;
        return hlp_water_nodes[index].count<=32?hlp_water_nodes[index].entities:NULL;
    }
    return HLP_WaterCandidates(node,count);
}
static int HLP_WaterAny(void)
{
    /* Most dry maps have no candidates. Avoid walking five area nodes for
     * every foot/eye/ground query in that case. Do not cache during restore. */
    if(HLP_EntityIndexSuspended())return 1;
    if(hlp_water_any_epoch!=hlp_water_epoch){
        hlp_water_any=0;
        for(int i=0;i<sv_numareanodes;i++){
            unsigned count=0;
            HLP_WaterCandidates(sv_areanodes+i,&count);
            if(count){hlp_water_any=1;break;}
        }
        hlp_water_any_epoch=hlp_water_epoch;
    }
    return hlp_water_any;
}
/* Only the immutable world BSP is memoized; moving brushes and temporary
 * box/studio hulls always use the ordinary collision path. */
#define HLP_POINT_CACHE 1024u	/* power of two */
static struct { uint32_t point[3]; int contents,valid; } hlp_point_cache[HLP_POINT_CACHE];
extern int HLP_RegionContents(const hull_t *,const float *,int *);
static int HLP_WorldContents(const vec3_t p)
{
    int near;
    if(HLP_RegionContents(&sv.worldmodel->hulls[0],p,&near))return near;
    uint32_t point[3];memcpy(point,p,sizeof point);
    unsigned h=(point[0]*2654435761u)^(point[1]*2246822519u)^point[2];h=(h^(h>>16))&(HLP_POINT_CACHE-1u);
    if(hlp_point_cache[h].valid&&!memcmp(hlp_point_cache[h].point,point,sizeof point))
        return hlp_point_cache[h].contents;
    int result=PM_HullPointContents(&sv.worldmodel->hulls[0],0,p);
    memcpy(hlp_point_cache[h].point,point,sizeof point);
    hlp_point_cache[h].contents=result;hlp_point_cache[h].valid=1;
    return result;
}
