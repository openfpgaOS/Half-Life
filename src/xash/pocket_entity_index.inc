/* SPDX-License-Identifier: GPL-3.0-or-later
 * Included by sv_game.c. Only the statically built, write-barrier-instrumented
 * stock game enables this index. Other fields/custom resolvers keep scanning.
 * Every query checks live free/client state and returns the lowest edict id.
 */
#define HLP_ENTITY_LIMIT 2048
static unsigned short hlp_entity_heads[2][256],hlp_entity_next[2][HLP_ENTITY_LIMIT];
static unsigned char hlp_entity_bucket[2][HLP_ENTITY_LIMIT];
static edict_t *hlp_entity_pool;
static const char *hlp_entity_strings;
static int hlp_entity_count,hlp_entity_valid,hlp_entity_suspended;
void HLP_EntityIndexInvalidate(void) { hlp_entity_valid=0; HLP_PhysicsChanged(); HLP_BlockersChanged(); HLP_PusherInvalidate(); HLP_SpatialInvalidate(); HLP_ScheduleInvalidate(); HLP_PackInvalidate(); HLP_AimInvalidate(); }
void HLP_EntityIndexSuspend(int change)
{ hlp_entity_suspended+=change;HLP_EntityIndexInvalidate(); }
int HLP_EntityIndexSuspended(void) { return hlp_entity_suspended!=0; }
static unsigned hlp_entity_hash(const char *s)
{
    unsigned h=2166136261u;
    while(*s)h=(h^(unsigned char)*s++)*16777619u;
    return (h^(h>>16))&255u;
}
static string_t *hlp_entity_field(edict_t *e,unsigned field)
{ return field?&e->v.targetname:&e->v.classname; }
static void hlp_entity_insert(unsigned id,unsigned field)
{
    string_t value=*hlp_entity_field(svgame.edicts+id,field);
    if(!value){hlp_entity_next[field][id]=0;return;}
    unsigned bucket=hlp_entity_hash(svgame.globals->pStringBase+value);
    hlp_entity_bucket[field][id]=bucket;
    hlp_entity_next[field][id]=hlp_entity_heads[field][bucket];
    hlp_entity_heads[field][bucket]=id;
}
/* Keep the field store itself in this shared function: invalidation cannot
 * occur before an RHS engine callback that might rebuild the index. */
void HLP_EntityStringStore(void *address,int value)
{
    string_t *dst=address,old=*dst;
    *dst=value;
    if(!hlp_entity_valid||old==value)return;
    if(hlp_entity_pool!=svgame.edicts||hlp_entity_strings!=svgame.globals->pStringBase||
       hlp_entity_count!=svgame.numEntities){hlp_entity_valid=0;return;}
    uintptr_t offset=(uintptr_t)address-(uintptr_t)hlp_entity_pool;
    unsigned id=offset/sizeof(edict_t),member=offset%sizeof(edict_t),field;
    if(id==0||id>=(unsigned)hlp_entity_count)return;
    if(member==offsetof(edict_t,v.classname))field=0;
    else if(member==offsetof(edict_t,v.targetname))field=1;
    else return;
    if(old){
        unsigned short *link=&hlp_entity_heads[field][hlp_entity_bucket[field][id]];
        while(*link&&*link!=id)link=&hlp_entity_next[field][*link];
        if(*link)*link=hlp_entity_next[field][id];
    }
    hlp_entity_insert(id,field);
}
static edict_t *HLP_EntityIndexedSearch(int start,const TYPEDESCRIPTION *desc,const char *value)
{
    unsigned field;
    if(hlp_entity_suspended||svgame.numEntities>HLP_ENTITY_LIMIT)return NULL;
    if(desc->fieldOffset==offsetof(entvars_t,classname))field=0;
    else if(desc->fieldOffset==offsetof(entvars_t,targetname))field=1;
    else return NULL;
    if(!hlp_entity_valid||hlp_entity_pool!=svgame.edicts||
       hlp_entity_strings!=svgame.globals->pStringBase||hlp_entity_count!=svgame.numEntities){
        memset(hlp_entity_heads,0,sizeof hlp_entity_heads);
        hlp_entity_pool=svgame.edicts;hlp_entity_strings=svgame.globals->pStringBase;
        hlp_entity_count=svgame.numEntities;
        /* Include free slots too: validity can change without changing text.
         * Init/reuse invalidates before its bulk clear. */
        for(unsigned i=1;i<(unsigned)hlp_entity_count;i++){
            hlp_entity_insert(i,0);hlp_entity_insert(i,1);
        }
        hlp_entity_valid=1;
    }
    unsigned best=svgame.numEntities;
    for(unsigned i=hlp_entity_heads[field][hlp_entity_hash(value)];i;i=hlp_entity_next[field][i]){
        if(i<=(unsigned)start||i>=best)continue;
        edict_t *e=svgame.edicts+i;
        if(e->free||(i<=(unsigned)svs.maxclients&&!SV_ClientFromEdict(e,svs.maxclients!=1)))continue;
        string_t id=*hlp_entity_field(e,field);
        if(id&&!Q_strcmp(hlp_entity_strings+id,value))best=i;
    }
    return best<(unsigned)svgame.numEntities?svgame.edicts+best:svgame.edicts;
}
