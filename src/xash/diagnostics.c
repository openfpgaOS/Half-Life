/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "common.h"
#include "client.h"
#include "server.h"
#include "../fs/vfs.h"
#include "entity_index.h"

void HLP_EntityFlagsChanged(const void *address,unsigned changed)
{
    if(changed&(FL_MONSTER|FL_CLIENT|FL_ONGROUND))HLP_SpatialFlagsChanged(address);
    if(changed&(FL_ONGROUND|FL_BASEVELOCITY|FL_KILLME))HLP_ScheduleFieldChanged(address);
}

void HLP_AlgorithmMapReset(void)
{
    HLP_SpatialResetMemory();HLP_ScheduleResetMemory();HLP_PackInvalidate();
}

extern unsigned hlp_engine_frames;
unsigned hlp_active_frames, hlp_active_frame_limit, hlp_report_interval;

/* Both DLLs are statically linked. Box/sphere queries need only the allocated
 * edict prefix, as the engine's own entity scans do. Slots above numEntities
 * cannot contain a live entity; maxEntities is the much larger capacity. */
int HLP_ServerEntityLimit(void)
{
    return svgame.numEntities;
}

/* Autoaim tests every edict whose takedamage is DAMAGE_AIM, and read two
 * fields of every edict to find them: a cache miss or two each, about 1 ms per
 * frame in large levels. One bit per edict says the field may be DAMAGE_AIM:
 * every store in the stock game goes through HLP_AIM_WRITE, bulk stores drop
 * the bits (HLP_EntityIndexInvalidate) and the next query rescans. The caller
 * still tests free and takedamage itself, so a stale set bit costs one test.
 * sv_pocket_aimskip: 0 scan every edict, 1 use the bits, 2 verify them. */
#define HLP_AIM_LIMIT 2048
static uint32_t hlp_aim_bits[HLP_AIM_LIMIT/32];
static edict_t *hlp_aim_pool;
static int hlp_aim_valid;
void HLP_AimInvalidate(void){hlp_aim_valid=0;}
void HLP_AimFieldChanged(const void *address)
{
    if(!hlp_aim_valid)return;
    uintptr_t delta=(uintptr_t)address-(uintptr_t)hlp_aim_pool;
    if(delta>=(uintptr_t)HLP_AIM_LIMIT*sizeof(edict_t)||delta%sizeof(edict_t)!=offsetof(edict_t,v.takedamage))return;
    unsigned id=delta/sizeof(edict_t);
    if(hlp_aim_pool[id].v.takedamage==DAMAGE_AIM)hlp_aim_bits[id/32]|=1u<<(id%32);
    else hlp_aim_bits[id/32]&=~(1u<<(id%32));
}
int HLP_AimNext(int after,int limit)
{
    static convar_t *cv;
    if(!cv)cv=Cvar_FindVar("sv_pocket_aimskip");
    if(!cv)cv=Cvar_Get("sv_pocket_aimskip","1",0,"autoaim visits only edicts that may be aimed at (0: all, 2: verify)");
    if(!cv->value||limit>HLP_AIM_LIMIT||HLP_EntityIndexSuspended())return after+1;
    if(!hlp_aim_valid||hlp_aim_pool!=svgame.edicts){
        memset(hlp_aim_bits,0,sizeof hlp_aim_bits);hlp_aim_pool=svgame.edicts;
        for(int i=0;i<svgame.numEntities&&i<HLP_AIM_LIMIT;i++)
            if(svgame.edicts[i].v.takedamage==DAMAGE_AIM)hlp_aim_bits[i/32]|=1u<<(i%32);
        hlp_aim_valid=1;
    }
    if(cv->value==2.0f&&after==0)
        for(int i=1;i<limit;i++)
            if(svgame.edicts[i].v.takedamage==DAMAGE_AIM&&!(hlp_aim_bits[i/32]&(1u<<(i%32)))){
                Con_Printf(S_ERROR "HLP_AIMSKIP stale edict %d\n",i);hlp_aim_bits[i/32]|=1u<<(i%32);
            }
    for(int i=after+1;i<limit;){
        uint32_t w=hlp_aim_bits[i/32]>>(i%32);
        if(w)return i+__builtin_ctz(w);
        i=(i|31)+1;
    }
    return limit;
}

/* Steps of monsters' detour searches per frame, all monsters together; about
 * 0.08 ms each (tools/build_hlsdk.py, monsters.cpp). */
int HLP_PlanSteps(void)
{
    static convar_t *cv;
    if(!cv)cv=Cvar_Get("sv_pocket_plan","64",0,"steps per think for monsters' detour searches (0: unlimited)");
    return (int)cv->value;
}

int HLP_InPlay(void){return cls.state==ca_active&&cls.key_dest==key_game;}

/* The console is hidden during play: a save that did not reach the save
 * memory must be said on the screen. */
void HLP_SaveNotice(int full)
{
    if(cls.state!=ca_active)return;
    CL_CenterPrint(full?"SAVE MEMORY IS FULL\nThis save is lost when you quit.\nDelete a save in the Load menu.":
                        "SAVING FAILED\nThis save is lost when you quit.",0.35f);
}

/* Memory pressure in one line: shared page pool, arena footprints, writable
 * save files held in RAM, failed OS mappings, reclaim and failure counts and
 * the renderer's caches. compact=1 keeps only what fits a fatal-exit screen.
 * Cheap (no heap walk), safe during shutdown. */
void HLP_MemorySummary(char *out,size_t capacity,int compact)
{
    extern void hlp_zone_usage(unsigned *,unsigned *,unsigned [8]);
    extern unsigned hlp_zone_regions(void);
    extern unsigned hlp_zone_reclaim_calls,hlp_zone_failures,hlp_zone_map_failures;
    extern void HLP_PocketPressureStats(unsigned [13]);
    unsigned used,reserved,arena[8],gl[13]={0};
    hlp_zone_usage(&used,&reserved,arena);
    HLP_PocketPressureStats(gl);
    unsigned vfs=(unsigned)(hlp_vfs_writable_bytes()/1024);
    if(compact)snprintf(out,capacity,"pool=%u/%uK regions=%u vfs=%uK map_failures=%u reclaims=%u failures=%u lit_reclaims=%u",
        used,reserved,hlp_zone_regions(),vfs,hlp_zone_map_failures,hlp_zone_reclaim_calls,hlp_zone_failures,gl[0]);
    else snprintf(out,capacity,"pool=%u/%uK regions=%u engine=%u render=%u world=%u file=%u sound=%u model=%u save=%u cache=%uK "
        "vfs=%uK map_failures=%u reclaims=%u failures=%u lit_reclaims=%u topo_builds=%u topo_bytes=%u lod_bytes=%u "
        "skin_cpu_vertices=%u fast=%u world_exhausted=%u retired=%u topo_refused=%u rigs=%u rig_refused=%u skin_full=%u skin_slots=%u",
        used,reserved,hlp_zone_regions(),arena[0],arena[1],arena[2],arena[3],arena[4],arena[5],arena[6],arena[7],
        vfs,hlp_zone_map_failures,hlp_zone_reclaim_calls,hlp_zone_failures,gl[0],gl[1],gl[2],gl[3],gl[4],gl[5],gl[6],gl[7],gl[8],gl[9],gl[10],gl[11],gl[12]);
}

/* Optional, read-only state reporting for simulator and device qualification.
 * stdout deliberately avoids on-screen console notifications. */
void hlp_diagnostics_frame(void)
{
    if (cls.state != ca_active || !svgame.edicts) return;
    ++hlp_active_frames;
    if (hlp_report_interval && (hlp_active_frames == 1 || !(hlp_active_frames % hlp_report_interval))) {
        const edict_t *player = &svgame.edicts[1];
        const frame_t *frame = &cl.frames[cl.parsecountmod];
        int weapon = frame->clientdata.m_iId;
        int clip = weapon >= 0 && weapon < MAX_LOCAL_WEAPONS ? frame->weapondata[weapon].m_iClip : -1;
        printf("HLP_STATE {\"frame\":%u,\"active_frame\":%u,\"map\":\"%s\",\"time\":%.6f,"
               "\"origin\":[%.6f,%.6f,%.6f],\"angles\":[%.6f,%.6f,%.6f],"
               "\"health\":%.1f,\"buttons\":%d,\"weapons\":%d,\"weapon\":%d,\"clip\":%d}\n",
               hlp_engine_frames, hlp_active_frames, sv.name, sv.time,
               player->v.origin[0], player->v.origin[1], player->v.origin[2],
               cl.viewangles[0], cl.viewangles[1], cl.viewangles[2],
               player->v.health, player->v.button, player->v.weapons, weapon, clip);
        uint32_t reads; uint64_t bytes;
        hlp_vfs_read_counters(&reads,&bytes);
        printf("HLP_READS calls=%u bytes=%llu\n",reads,(unsigned long long)bytes);
        char memory[480];
        HLP_MemorySummary(memory,sizeof memory,0);
        printf("HLP_MEM %s\n",memory);
    }
    if (hlp_active_frame_limit && hlp_active_frames == hlp_active_frame_limit)
        Cbuf_AddText("quit\n");
}
