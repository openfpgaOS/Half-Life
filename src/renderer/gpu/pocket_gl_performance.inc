/* SPDX-License-Identifier: GPL-3.0-or-later
 * Real wall-clock presentation rate and CPU time blocked on GPU transport /
 * buffer acquisition. GPU execution overlaps CPU work, so wait is not the
 * GPU's total execution time. Counter subtraction also handles timer wrap.
 */
static uint32_t hlp_profile_present_wait;
#include "pocket_frame_histogram.h"
static char hlp_profile_text[6][48];
static hlp_frame_histogram hlp_frame_hist;
static int hlp_profile_enabled(void)
{
    return hlp_profile_cv&&hlp_profile_cv->value!=0;
}
const char *HLP_GL_PerformanceLine(unsigned line)
{
    return hlp_profile_enabled()&&line<6&&hlp_profile_text[line][0]?hlp_profile_text[line]:NULL;
}
/* Model stage (R_StudioDrawModelInternal) bracket: GPU wait inside it. */
static uint32_t hlp_model_stage_wait_start,hlp_model_wait_us;
void HLP_GL_ModelStage(int begin)
{
    if(begin){if(!hlp_model_stage_depth++)hlp_model_stage_wait_start=HLP_GPU_WaitSample();}
    else if(hlp_model_stage_depth&&!--hlp_model_stage_depth)
        hlp_model_wait_us+=HLP_GPU_WaitSample()-hlp_model_stage_wait_start;
}
/* Readout rows 7-8 (non-detail builds): what memory pressure and model-stage
 * stalls look like on the device. Per frame: GPU wait inside model drawing,
 * full drains issued there, skin/pose pool exhaustion. Per second: optional
 * cache reclaims and failed page-pool mappings. Shared pool and the RAM held
 * by restored/written save files. */
static void hlp_profile_pressure(uint32_t elapsed,uint32_t frames)
{
    extern void hlp_zone_usage(unsigned *,unsigned *,unsigned [8]);
    extern unsigned hlp_zone_reclaim_calls,hlp_zone_map_failures;
    extern size_t hlp_vfs_writable_bytes(void);
    static uint32_t wait0,drains0,full0,reclaims0,mapf0;
    unsigned used,reserved,arena[8];
    hlp_zone_usage(&used,&reserved,arena);
    unsigned vfs=(unsigned)(hlp_vfs_writable_bytes()/1024);
    uint32_t ms=elapsed/1000u?elapsed/1000u:1;
    snprintf(hlp_profile_text[3],sizeof hlp_profile_text[3],"MODEL WAIT %ums DRAIN %u FULL %u",
        (hlp_model_wait_us-wait0)/frames/1000u,(hlp_model_drains-drains0)/frames,(hlp_skin_pool_full-full0)/frames);
    snprintf(hlp_profile_text[4],sizeof hlp_profile_text[4],"MEM %u.%u/%u.%uM VFS %u.%uM RCL %u MF %u",
        used/1024,used%1024*10/1024,reserved/1024,reserved%1024*10/1024,vfs/1024,vfs%1024*10/1024,
        (hlp_zone_reclaim_calls-reclaims0)*1000u/ms,(hlp_zone_map_failures-mapf0)*1000u/ms);
    wait0=hlp_model_wait_us;drains0=hlp_model_drains;full0=hlp_skin_pool_full;
    reclaims0=hlp_zone_reclaim_calls;mapf0=hlp_zone_map_failures;
}
static void hlp_profile_frame(void)
{
    static uint32_t start,wait_start,software_start,frames;
    static uint32_t detail_start,detail_frames,detail_world[4],detail_skin[8];
    static int detail_active;
    int enabled=hlp_profile_enabled();
    uint32_t wait=HLP_GPU_WaitTime(enabled)+hlp_profile_present_wait;
    if(!enabled){frames=0;start=0;detail_active=0;if(hlp_frame_hist.started)hlp_frame_histogram_reset(&hlp_frame_hist);hlp_profile_text[2][0]=hlp_profile_text[3][0]=hlp_profile_text[4][0]=hlp_profile_text[5][0]=0;return;}
    uint32_t now=of_time_us();
    uint32_t p95,max;int open_ended;
    if(hlp_frame_histogram_tick(&hlp_frame_hist,now,&p95,&max,&open_ended))
        snprintf(hlp_profile_text[2],sizeof hlp_profile_text[2],"5S P95 %s%ums MAX %ums",open_ended?">=":"<=",p95,max);
    if(!HLP_DETAIL){detail_active=0;hlp_profile_text[5][0]=0;}
    else {
        uint32_t world[4]={hlp_world_hits,hlp_world_misses,hlp_world_evictions,hlp_world_pressure};
        uint32_t skin[8]={hlp_skin_attempts,hlp_skin_reject[0],hlp_skin_reject[1],hlp_skin_reject[2],hlp_skin_reject[3],hlp_skin_reject[4],hlp_skin_vertices,hlp_skin_fallback_vertices};
        if(!detail_active){detail_active=1;detail_start=now;detail_frames=0;memcpy(detail_world,world,sizeof world);memcpy(detail_skin,skin,sizeof skin);}
        else if(++detail_frames&&now-detail_start>=500000u){
            snprintf(hlp_profile_text[3],sizeof hlp_profile_text[3],"WORLD H/M/E/P %u/%u/%u/%u",(world[0]-detail_world[0])/detail_frames,(world[1]-detail_world[1])/detail_frames,(world[2]-detail_world[2])/detail_frames,(world[3]-detail_world[3])/detail_frames);
            snprintf(hlp_profile_text[4],sizeof hlp_profile_text[4],"SKIN %u R %u/%u/%u/%u/%u",(skin[0]-detail_skin[0])/detail_frames,(skin[1]-detail_skin[1])/detail_frames,(skin[2]-detail_skin[2])/detail_frames,(skin[3]-detail_skin[3])/detail_frames,(skin[4]-detail_skin[4])/detail_frames,(skin[5]-detail_skin[5])/detail_frames);
            snprintf(hlp_profile_text[5],sizeof hlp_profile_text[5],"SKIN V GPU/LATE %u/%u",(skin[6]-detail_skin[6])/detail_frames,(skin[7]-detail_skin[7])/detail_frames);
            memcpy(detail_world,world,sizeof world);memcpy(detail_skin,skin,sizeof skin);detail_start=now;detail_frames=0;
        }
    }
    if(!start){start=now;wait_start=wait;software_start=hlp_cpu_triangles;frames=0;return;}
    frames++;
    uint32_t elapsed=now-start;
    if(elapsed<500000)return;
    uint32_t fps10=(uint64_t)frames*10000000u/elapsed;
    uint32_t frame_ms=elapsed/frames/1000u,wait_ms=(wait-wait_start)/frames/1000u;
    snprintf(hlp_profile_text[0],sizeof hlp_profile_text[0],"FPS %u.%u  FRAME %ums",fps10/10,fps10%10,frame_ms);
    if(!HLP_DETAIL)hlp_profile_pressure(elapsed,frames);
    snprintf(hlp_profile_text[1],sizeof hlp_profile_text[1],"WAIT %ums SW %u GPU %d%d%d%d W%d P%d",wait_ms,
        (hlp_cpu_triangles-software_start)/frames,ofgl_supports(OFQ2_CAP_VERT_TRI_RGB),
        ofgl_supports(OFQ2_CAP_GEOMETRY),ofgl_supports(HLP_GPU_CAP_FRAGMENT),ofgl_supports(HLP_GPU_CAP_ALPHA_PLANE),ofgl_supports(HLP_GPU_CAP_WIDE),ofgl_supports(HLP_GPU_CAP_OFFSET));
    start=now;wait_start=wait;software_start=hlp_cpu_triangles;frames=0;
}

/* Memory-pressure facts for the state report and readout: optional-cache
 * reclaims, topology rebuilds/bytes, studio LOD bytes, CPU-posed skin
 * vertices, fast-tier bytes in use and the world cache exhaustion flag. */
void HLP_GL_PressureStats(unsigned out[13])
{
    extern unsigned HLP_GL_StudioLODBytes(void);
    out[0]=hlp_lit_reclaims;out[1]=hlp_topology_builds;out[2]=hlp_topology_bytes;
    out[3]=HLP_GL_StudioLODBytes();out[4]=hlp_skin_fallback_vertices;
    out[5]=OFQ2_FastUsed();
    out[6]=hlp_world_cache_exhausted;out[7]=hlp_retired_count;
    out[8]=hlp_topology_refused;out[9]=hlp_rig_count;out[10]=hlp_rig_refused;out[11]=hlp_skin_pool_full;out[12]=hlp_model_slots;
}
