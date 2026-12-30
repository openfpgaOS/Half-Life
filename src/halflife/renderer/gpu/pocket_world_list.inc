/* SPDX-License-Identifier: GPL-3.0-or-later
 * Reuse the ordered BSP walk only for an identical camera/PVS. Entity fragments
 * of the visible leaves are updated each frame (surface marks are not: only
 * R_CullSurface reads them, during a walk that sets them itself). Lighting,
 * texture animation, decals and drawing remain live. The faces of the last walk
 * are still linked to each other, so a second replay only puts the first face of
 * each texture back in its place.
 * VBO/overview/non-static worlds retain the original traversal. */
#define HLP_WORLD_EVENTS 2048u
static uintptr_t hlp_world_events[HLP_WORLD_EVENTS]; /* faces in the order of the walk; |1: leaves, noted only where static entities exist */
static unsigned hlp_world_event_count,hlp_world_leafs,hlp_world_recording,hlp_world_overflow;
static int hlp_world_list_valid;
static cvar_t *hlp_world_list_cv;
extern int hlp_efrags_used; /* static entities put into leaves in this level (engine, cl_efrag.c) */
static unsigned hlp_decal_links; /* changes with every decal put on a face or taken off (gl_decals.c, HLP_DecalLinked) */
static void HLP_WalkDecal(const msurface_t *s);
void HLP_DecalLinked(const msurface_t *s){hlp_decal_links++;if(s)HLP_WalkDecal(s);}
static struct {
    const model_t *world;
    gl_frustum_t frustum;
    vec3_t origin;
    unsigned visframe,flags,cull;
    float nocull;
    int efrags;
} hlp_world_list_key;
/* The heads of the chains the listed faces form. */
#define HLP_WORLD_HEADS 128u
static struct {
    int valid;	/* the heads of the listed faces are known */
    unsigned count,decal_links,decal_faces;int decal_state;
    msurface_t *sky;
    struct {texture_t *texture;msurface_t *face;} head[HLP_WORLD_HEADS];
} hlp_world_heads;
static unsigned hlp_world_list_hits,hlp_world_list_misses;
static void HLP_WalkReset(void);

void HLP_GL_ResetWorldList(void)
{
    HLP_AdjReset(); /* the edge table lives in the old world model's pool */
    HLP_WalkReset(); /* and so do the walk's tables */
    hlp_world_list_valid=hlp_world_recording=hlp_world_event_count=0;
    hlp_world_heads.valid=0;
    if(!hlp_world_list_cv)
        hlp_world_list_cv=gEngfuncs.Cvar_Get("gl_pocket_worldlist","1",0,"reuse identical world visibility walks");
}
static void HLP_WorldRecord(const void *p,int leaf)
{
    if(!hlp_world_recording)return;
    if(leaf){
        hlp_world_leafs++;
        if(!hlp_efrags_used)return;
    }
    if(hlp_world_event_count==HLP_WORLD_EVENTS){hlp_world_overflow=1;return;}
    hlp_world_events[hlp_world_event_count++]=(uintptr_t)p|(unsigned)leaf;
}
/* After a replay: the first face of each chain. */
static __attribute__((noinline)) void hlp_world_heads_note(void)
{
    hlp_world_heads.count=0;
    for(int i=0;i<WORLDMODEL->numtextures;i++){
        texture_t *t=WORLDMODEL->textures[i];
        if(!t||!t->texturechain)continue;
        if(hlp_world_heads.count==HLP_WORLD_HEADS)return;
        hlp_world_heads.head[hlp_world_heads.count].texture=t;
        hlp_world_heads.head[hlp_world_heads.count++].face=t->texturechain;
    }
    hlp_world_heads.sky=skychain;
    hlp_world_heads.decal_links=hlp_decal_links;
    hlp_world_heads.decal_faces=hlp_decal_faces.n;hlp_world_heads.decal_state=hlp_decal_faces.state;
    hlp_world_heads.valid=1;
}
static void hlp_world_replay(void)
{
    const int heads=hlp_world_heads.valid&&hlp_world_heads.decal_links==hlp_decal_links;
    r_stats.c_world_leafs+=hlp_world_leafs;
    if(!heads||hlp_efrags_used)for(unsigned i=0;i<hlp_world_event_count;i++){
        const uintptr_t event=hlp_world_events[i];
        if(event&1){
            mleaf_t *leaf=(mleaf_t *)(event&~(uintptr_t)1);
            if(leaf->efrags)gEngfuncs.R_StoreEfrags(&leaf->efrags,tr.realframecount);
        }else if(!heads){
            msurface_t *surf=(msurface_t *)event;
            if(surf->flags&SURF_DRAWSKY){surf->texturechain=skychain;skychain=surf;}
            else {
                texture_t *t=surf->texinfo->texture;
                surf->texturechain=t->texturechain;t->texturechain=surf;
                if(surf->pdecals)HLP_DecalFacesAdd(surf);
            }
        }
    }
    if(heads){
        for(unsigned i=0;i<hlp_world_heads.count;i++)
            hlp_world_heads.head[i].texture->texturechain=hlp_world_heads.head[i].face;
        skychain=hlp_world_heads.sky;
        /* hlp_decal_faces.faces still holds the last replay's */
        hlp_decal_faces.n=hlp_world_heads.decal_faces;hlp_decal_faces.state=hlp_world_heads.decal_state;
    }else{
        HLP_DecalFacesDone();
        hlp_world_heads.valid=0;
        hlp_world_heads_note();
    }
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
       hlp_world_list_key.efrags==hlp_efrags_used&&
       !memcmp(&hlp_world_list_key.frustum,&RI.frustum,sizeof RI.frustum)&&
       !memcmp(hlp_world_list_key.origin,tr.modelorg,sizeof tr.modelorg)){
        hlp_world_replay();
        hlp_world_list_hits++;return 1;
    }
    hlp_world_list_key.world=WORLDMODEL;
    hlp_world_list_key.frustum=RI.frustum;
    memcpy(hlp_world_list_key.origin,tr.modelorg,sizeof tr.modelorg);
    hlp_world_list_key.visframe=tr.visframecount;hlp_world_list_key.flags=RI.rvp.flags;
    hlp_world_list_key.cull=glState.faceCull;hlp_world_list_key.nocull=r_nocull.value;
    hlp_world_list_key.efrags=hlp_efrags_used;
    hlp_world_event_count=hlp_world_leafs=hlp_world_overflow=hlp_world_list_valid=0;
    hlp_world_heads.valid=0;
    hlp_world_recording=1;hlp_world_list_misses++;return 0;
}
/* After every walk of the world, whatever way it went. */
static void HLP_WorldListEnd(void)
{
    if(hlp_world_recording)HLP_DecalFacesDone(); /* recursive fallback, no VBO */
    else if(hlp_decal_faces.state==1)hlp_decal_faces.state=0;
    if(hlp_world_recording)hlp_world_list_valid=!hlp_world_overflow;
    hlp_world_recording=0;
}
