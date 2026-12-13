/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Included after SV_CanPushed. Only movetype determines membership; free,
 * solid, bounds, rider state and callback changes are checked live by the
 * original loop. Never snapshot candidate IDs across game callbacks. */
#define HLP_PUSHER_LIMIT 8192u
static uint32_t hlp_pusher_bits[HLP_PUSHER_LIMIT/32];
static edict_t *hlp_pusher_pool;
static unsigned hlp_pusher_count,hlp_pusher_valid;
void HLP_PusherInvalidate(void){hlp_pusher_valid=0;}
static void hlp_pusher_update(unsigned id)
{
    uint32_t mask=1u<<(id&31);
    if(SV_CanPushed(svgame.edicts+id))hlp_pusher_bits[id>>5]|=mask;
    else hlp_pusher_bits[id>>5]&=~mask;
}
void HLP_PusherFieldChanged(const void *address)
{
    if(!hlp_pusher_valid)return;
    if(hlp_pusher_pool!=svgame.edicts||hlp_pusher_count!=(unsigned)svgame.numEntities){
        hlp_pusher_valid=0;return;
    }
    uintptr_t offset=(uintptr_t)address-(uintptr_t)svgame.edicts;
    if(offset>=(uintptr_t)hlp_pusher_count*sizeof(edict_t))return;
    unsigned id=offset/sizeof(edict_t),member=offset%sizeof(edict_t);
    if(id<hlp_pusher_count&&member==offsetof(edict_t,v.movetype))hlp_pusher_update(id);
}
static int HLP_PusherNext(int after)
{
    unsigned count=svgame.numEntities,first=after+1;
    if(HLP_EntityIndexSuspended()||count>HLP_PUSHER_LIMIT)return first;
    if(!hlp_pusher_valid||hlp_pusher_pool!=svgame.edicts||hlp_pusher_count!=count){
        memset(hlp_pusher_bits,0,sizeof hlp_pusher_bits);
        for(unsigned i=1;i<count;i++)hlp_pusher_update(i);
        hlp_pusher_pool=svgame.edicts;hlp_pusher_count=count;hlp_pusher_valid=1;
    }
    if(first>=count)return count;
    unsigned word=first>>5;uint32_t bits=hlp_pusher_bits[word]&(~0u<<(first&31));
    for(;;){
        if(bits)return (int)(word*32+__builtin_ctz(bits));
        if(++word>=(count+31)/32)return count;
        bits=hlp_pusher_bits[word];
    }
}
