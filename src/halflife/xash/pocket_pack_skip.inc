/* SPDX-License-Identifier: GPL-3.0-or-later
 * Included by sv_frame.c. One byte per edict caches two facts that depend on
 * v.effects and v.modelindex alone:
 *   HLP_PACK_HIDDEN  the stock AddToFullPack returns 0 before it reads
 *                    anything else (EF_NODRAW on a non-client, or no model)
 *                    and the edict is no visibility portal;
 *   HLP_PACK_QUIET   the per-frame EF_MUZZLEFLASH|EF_NOINTERP clear is a no-op.
 * Every explicit store to those two fields in the engine and the statically
 * built stock game goes through HLP_PACK_WRITE; bulk stores (restore,
 * keyvalues, edict reuse, entvars copies) drop the whole cache through
 * HLP_EntityIndexInvalidate. Zeroing an edict keeps both facts true.
 * sv_pocket_entskip: 0 = scan every edict, 1 = use the cache, 2 = recheck the
 * fields on every skip and report a stale entry.
 */
#include "entity_index.h"
#define HLP_PACK_LIMIT 2048
static unsigned char hlp_pack_state[HLP_PACK_LIMIT];
static edict_t *hlp_pack_pool;
static int hlp_pack_valid,hlp_pack_clients;
int hlp_pack_verify;
static convar_t *hlp_pack_cv;
void HLP_PackInvalidate(void){hlp_pack_valid=0;}
void HLP_PackFieldChanged(const void *address)
{
    if(!hlp_pack_valid)return;
    uintptr_t delta=(uintptr_t)address-(uintptr_t)hlp_pack_pool;
    if(delta<(uintptr_t)HLP_PACK_LIMIT*sizeof(edict_t))hlp_pack_state[delta/sizeof(edict_t)]=0;
}
/* The cache for this frame's scans, or NULL to scan every edict. */
unsigned char *HLP_PackSkip(void)
{
    /* Looked up first so that "set sv_pocket_entskip N" on the command line holds. */
    if(!hlp_pack_cv)hlp_pack_cv=Cvar_FindVar("sv_pocket_entskip");
    if(!hlp_pack_cv)hlp_pack_cv=Cvar_Get("sv_pocket_entskip","1",0,"skip hidden edicts in per-frame server scans (0: scan all, 2: verify)");
    if(!hlp_pack_cv->value||svgame.numEntities>HLP_PACK_LIMIT||HLP_EntityIndexSuspended())return NULL;
    if(!hlp_pack_valid||hlp_pack_pool!=svgame.edicts||hlp_pack_clients!=svs.maxclients){
        memset(hlp_pack_state,0,sizeof hlp_pack_state);
        hlp_pack_pool=svgame.edicts;hlp_pack_clients=svs.maxclients;hlp_pack_valid=1;
    }
    hlp_pack_verify=hlp_pack_cv->value==2.0f;
    return hlp_pack_state;
}
static inline int HLP_PackHidden(const edict_t *ent)
{
    return !FBitSet(ent->v.effects,EF_MERGE_VISIBILITY)&&(FBitSet(ent->v.effects,EF_NODRAW)||!ent->v.modelindex);
}
/* Mode 2 only: recheck the fields behind a skip; 0 = stale, scan the edict. */
int HLP_PackSkipCheck(const edict_t *ent,int e,int fact)
{
    if(fact==HLP_PACK_HIDDEN?(e>svs.maxclients&&HLP_PackHidden(ent)):!FBitSet(ent->v.effects,EF_MUZZLEFLASH|EF_NOINTERP))return 1;
    Con_Printf(S_ERROR "HLP_PACKSKIP stale edict %d fact %d\n",e,fact);
    hlp_pack_state[e]=0;
    return 0;
}
