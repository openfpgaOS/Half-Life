/* SPDX-License-Identifier: GPL-3.0-or-later
 * Ordered deadline tree: active physics has deadline -infinity, inert
 * MOVETYPE_NONE objects their nextthink, disabled timers +infinity. The
 * minimum of each subtree skips inactive ranges without changing edict order.
 * Instrumented writes are visible before the next iterator step. */
#define HLP_SCHEDULE_LIMIT 1024u
extern void *hlp_zone_algorithm_malloc(size_t);
extern void hlp_zone_free(void *);
static struct {float min[HLP_SCHEDULE_LIMIT*2];uint32_t dirty[HLP_SCHEDULE_LIMIT/32];} *hlp_schedule_storage;
#define hlp_schedule_min (hlp_schedule_storage->min)
#define hlp_schedule_dirty (hlp_schedule_storage->dirty)
static int hlp_schedule_blocked;
static edict_t *hlp_schedule_pool;
static unsigned hlp_schedule_count,hlp_schedule_valid,hlp_schedule_pending;
static float hlp_schedule_deadline;
static convar_t *hlp_schedule_cv;
void HLP_ScheduleInvalidate(void){hlp_schedule_valid=0;}
int HLP_ScheduleReclaim(void){int had=hlp_schedule_storage!=NULL;hlp_schedule_valid=0;hlp_schedule_blocked=1;hlp_zone_free(hlp_schedule_storage);hlp_schedule_storage=NULL;return had;}
void HLP_ScheduleResetMemory(void){HLP_ScheduleReclaim();hlp_schedule_blocked=0;}
void HLP_ScheduleFieldChanged(const void *address)
{
    if(!hlp_schedule_valid)return;
    if(hlp_schedule_pool!=svgame.edicts||hlp_schedule_count!=(unsigned)svgame.numEntities){hlp_schedule_valid=0;return;}
    uintptr_t delta=(uintptr_t)address-(uintptr_t)hlp_schedule_pool;
    if(delta>=(uintptr_t)hlp_schedule_count*sizeof(edict_t))return;
    unsigned id=delta/sizeof(edict_t),offset=delta%sizeof(edict_t);
    if(offset!=offsetof(edict_t,v.movetype)&&offset!=offsetof(edict_t,v.nextthink)&&
       offset!=offsetof(edict_t,v.flags)&&
       !(offset>=offsetof(edict_t,v.basevelocity)&&offset<offsetof(edict_t,v.basevelocity)+sizeof(vec3_t)))return;
    if(offset!=offsetof(edict_t,v.movetype)&&hlp_schedule_pool[id].v.movetype!=MOVETYPE_NONE)return;
    hlp_schedule_dirty[id>>5]|=1u<<(id&31);hlp_schedule_pending|=1u<<(id>>5);
}
static float hlp_schedule_when(unsigned id)
{
    edict_t *e=svgame.edicts+id;
    if(e->v.movetype!=MOVETYPE_NONE||(e->v.flags&(FL_ONGROUND|FL_BASEVELOCITY|FL_KILLME))||!VectorIsNull(e->v.basevelocity))return -INFINITY;
    float t=e->v.nextthink;
    return isnan(t)?-INFINITY:t<=0?INFINITY:t;
}
static void HLP_ScheduleBegin(void)
{
    if(!hlp_schedule_cv)hlp_schedule_cv=Cvar_FindVar("sv_pocket_schedule");
    if(!hlp_schedule_cv)hlp_schedule_cv=Cvar_Get("sv_pocket_schedule","1",0,"ordered active physics and think deadlines");
    double deadline=sv.time+(double)(float)sv.frametime;
    hlp_schedule_deadline=(float)deadline;
    if((double)hlp_schedule_deadline>deadline)hlp_schedule_deadline=nextafterf(hlp_schedule_deadline,-INFINITY);
}
static int HLP_ScheduleNext(int after)
{
    unsigned count=svgame.numEntities,first=after+1;
    if(!hlp_schedule_cv->value||hlp_schedule_blocked){hlp_schedule_valid=0;return first;}
    if(!isfinite(hlp_schedule_deadline)||HLP_EntityIndexSuspended()||count>HLP_SCHEDULE_LIMIT||svgame.physFuncs.SV_PhysicsEntity||svgame.globals->force_retouch!=0)return first;
    if(!hlp_schedule_storage){hlp_schedule_storage=hlp_zone_algorithm_malloc(sizeof(*hlp_schedule_storage));if(!hlp_schedule_storage){hlp_schedule_blocked=1;return first;}}
    if(!hlp_schedule_valid||hlp_schedule_pool!=svgame.edicts||hlp_schedule_count!=count){
        hlp_schedule_pool=svgame.edicts;hlp_schedule_count=count;
        for(unsigned i=0;i<HLP_SCHEDULE_LIMIT;i++)hlp_schedule_min[HLP_SCHEDULE_LIMIT+i]=i<count?hlp_schedule_when(i):INFINITY;
        for(unsigned i=HLP_SCHEDULE_LIMIT-1;i;i--){float a=hlp_schedule_min[i*2],b=hlp_schedule_min[i*2+1];hlp_schedule_min[i]=a<b?a:b;}
        memset(hlp_schedule_dirty,0,sizeof hlp_schedule_dirty);hlp_schedule_pending=0;hlp_schedule_valid=1;
    }else if(hlp_schedule_pending){
        while(hlp_schedule_pending){
            unsigned word=__builtin_ctz(hlp_schedule_pending);hlp_schedule_pending&=hlp_schedule_pending-1;
            uint32_t bits=hlp_schedule_dirty[word];hlp_schedule_dirty[word]=0;
            while(bits){
                unsigned id=word*32+__builtin_ctz(bits);bits&=bits-1;if(id>=count)continue;
                unsigned n=HLP_SCHEDULE_LIMIT+id;float value=hlp_schedule_when(id);
                while(hlp_schedule_min[n]!=value){
                    hlp_schedule_min[n]=value;if(!(n>>=1))break;
                    float a=hlp_schedule_min[n*2],b=hlp_schedule_min[n*2+1];value=a<b?a:b;
                }
            }
        }hlp_schedule_pending=0;
    }
    if(first>=count)return count;
    unsigned n=HLP_SCHEDULE_LIMIT+first;
    if(hlp_schedule_min[n]<=hlp_schedule_deadline)return first;
    do{
        while(n&1)n>>=1;
        if(!n)return count;
        n++;
        if(hlp_schedule_min[n]<=hlp_schedule_deadline){
            while(n<HLP_SCHEDULE_LIMIT){n*=2;if(hlp_schedule_min[n]>hlp_schedule_deadline)n++;}
            return n-HLP_SCHEDULE_LIMIT;
        }
    }while(n>1);
    return count;
}
