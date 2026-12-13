/* SPDX-License-Identifier: GPL-3.0-or-later
 * Reuse the ordered BSP walk only for an identical camera/PVS. Leaves are
 * replayed too: their live entity fragments must be updated each frame (their
 * surface marks need not: only R_CullSurface reads them, during a walk that
 * sets them itself). Lighting, texture animation, decals and drawing remain live.
 * VBO/overview/non-static worlds retain the original traversal. */
#define HLP_WORLD_EVENTS 2048u
typedef struct {void *node;unsigned short children[2];} hlp_world_cluster;
static struct {uintptr_t events[HLP_WORLD_EVENTS];hlp_world_cluster clusters[HLP_WORLD_EVENTS/2];}hlp_world_storage;
#define hlp_world_events hlp_world_storage.events
static int hlp_cluster_ready;
static unsigned hlp_world_event_count,hlp_world_recording,hlp_world_overflow;
static int hlp_world_list_valid;
static cvar_t *hlp_world_list_cv;
static struct {
    const model_t *world;
    gl_frustum_t frustum;
    vec3_t origin;
    unsigned visframe,flags,cull;
    float nocull;
} hlp_world_list_key;
static unsigned hlp_world_list_hits,hlp_world_list_misses;

void HLP_GL_ResetWorldList(void)
{
    HLP_AdjReset(); /* the edge table lives in the old world model's pool */
    hlp_world_list_valid=hlp_world_recording=hlp_world_event_count=0;
    hlp_cluster_ready=0;
    if(!hlp_world_list_cv)
        hlp_world_list_cv=gEngfuncs.Cvar_Get("gl_pocket_worldlist","1",0,"reuse identical world visibility walks");
}
static void HLP_WorldRecord(const void *p,int leaf)
{
    if(!hlp_world_recording)return;
    if(hlp_world_event_count==HLP_WORLD_EVENTS){hlp_world_overflow=1;return;}
    hlp_world_events[hlp_world_event_count++]=(uintptr_t)p|(unsigned)leaf;
}
static int HLP_WorldListBegin(void)
{
    HLP_DecalFacesBegin(); /* completed by the replay or HLP_WorldClusters */
    hlp_world_recording=0;
    if(!hlp_world_list_cv||!hlp_world_list_cv->value||R_HasEnabledVBO()||
       !R_StaticEntity(RI.currententity)||FBitSet(RI.rvp.flags,RF_DRAW_OVERVIEW)){
        hlp_world_list_valid=0;return 0;
    }
    if(hlp_world_list_valid&&hlp_world_list_key.world==WORLDMODEL&&
       hlp_world_list_key.visframe==(unsigned)tr.visframecount&&
       hlp_world_list_key.flags==(unsigned)RI.rvp.flags&&
       hlp_world_list_key.cull==(unsigned)glState.faceCull&&
       hlp_world_list_key.nocull==r_nocull.value&&
       !memcmp(&hlp_world_list_key.frustum,&RI.frustum,sizeof RI.frustum)&&
       !memcmp(hlp_world_list_key.origin,tr.modelorg,sizeof tr.modelorg)){
        for(unsigned i=0;i<hlp_world_event_count;i++){
            uintptr_t event=hlp_world_events[i];
            if(event&1){
                mleaf_t *leaf=(mleaf_t *)(event&~(uintptr_t)1);
                /* No surface marks: only R_CullSurface reads them (for the
                 * world entity), and the replay chains without culling. */
                if(leaf->efrags)gEngfuncs.R_StoreEfrags(&leaf->efrags,tr.realframecount);
                r_stats.c_world_leafs++;
            }else{
                msurface_t *surf=(msurface_t *)event;
                if(surf->flags&SURF_DRAWSKY){surf->texturechain=skychain;skychain=surf;}
                else {
                    surf->texturechain=surf->texinfo->texture->texturechain;surf->texinfo->texture->texturechain=surf;
                    if(surf->pdecals)HLP_DecalFacesAdd(surf);
                }
            }
        }
        HLP_DecalFacesDone();
        hlp_world_list_hits++;return 1;
    }
    hlp_world_list_key.world=WORLDMODEL;
    hlp_world_list_key.frustum=RI.frustum;
    memcpy(hlp_world_list_key.origin,tr.modelorg,sizeof tr.modelorg);
    hlp_world_list_key.visframe=tr.visframecount;hlp_world_list_key.flags=RI.rvp.flags;
    hlp_world_list_key.cull=glState.faceCull;hlp_world_list_key.nocull=r_nocull.value;
    hlp_world_event_count=hlp_world_overflow=hlp_world_list_valid=0;
    hlp_world_recording=1;hlp_world_list_misses++;return 0;
}
static void HLP_WorldListEnd(void)
{
    if(hlp_world_recording)HLP_DecalFacesDone(); /* recursive fallback, no VBO */
    else if(hlp_decal_faces.state==1)hlp_decal_faces.state=0;
    if(hlp_world_recording)hlp_world_list_valid=!hlp_world_overflow;
    hlp_world_recording=0;
}
