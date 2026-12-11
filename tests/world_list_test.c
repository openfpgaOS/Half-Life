/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef float vec3_t[3];
typedef struct {float value;} cvar_t;
typedef struct {float planes[24];unsigned clipFlags;} gl_frustum_t;
typedef struct model_s {int marker;} model_t;
typedef struct surface_s msurface_t;
typedef struct {msurface_t *texturechain;} texture_t;
typedef struct {texture_t *texture;} texinfo_t;
struct surface_s {unsigned flags,visframe;msurface_t *texturechain;texinfo_t *texinfo;void *pdecals;};
typedef struct {int nummarksurfaces;msurface_t **firstmarksurface;void *efrags;} mleaf_t;
static model_t world;
#define WORLDMODEL (&world)
#define FBitSet(a,b) ((a)&(b))
#define RF_DRAW_OVERVIEW 1
#define SURF_DRAWSKY 2
static int use_vbo,static_entity=1;
static int R_HasEnabledVBO(void){return use_vbo;}
static int R_StaticEntity(void *e){(void)e;return static_entity;}
static struct {void *currententity;struct {unsigned flags;} rvp;gl_frustum_t frustum;} RI;
static struct {unsigned visframecount,framecount,realframecount;vec3_t modelorg;} tr;
static struct {unsigned faceCull;} glState;
static struct {unsigned c_world_leafs;} r_stats;
static cvar_t r_nocull,enabled={1};
static msurface_t *skychain;
static unsigned efrags_seen;
static void *last_efrag;
static cvar_t *get(const char *a,const char *b,int c,const char *d)
{(void)a;(void)b;(void)c;(void)d;return &enabled;}
static void efrag(void **p,unsigned frame){assert(frame==tr.realframecount);last_efrag=*p;efrags_seen++;}
static struct {cvar_t *(*Cvar_Get)(const char *,const char *,int,const char *);void(*R_StoreEfrags)(void **,unsigned);}gEngfuncs={get,efrag};
static unsigned adjacency_resets;
static void HLP_AdjReset(void){adjacency_resets++;}
/* The renderer's decal-face list (pocket_world_chain.inc): replay notes the
 * faces with decals while it chains them. */
static struct {int state;unsigned n;msurface_t *faces[64];} hlp_decal_faces;
static unsigned decal_faces_added;
static void HLP_DecalFacesAdd(msurface_t *s){decal_faces_added++;if(hlp_decal_faces.state==1&&hlp_decal_faces.n<64)hlp_decal_faces.faces[hlp_decal_faces.n++]=s;}
static void HLP_DecalFacesDone(void){if(hlp_decal_faces.state==1)hlp_decal_faces.state=2;}
static void HLP_DecalFacesBegin(void){hlp_decal_faces.state=1;hlp_decal_faces.n=0;}
#include "../src/renderer/gpu/pocket_world_list.inc"
int main(void)
{
    HLP_GL_ResetWorldList();assert(adjacency_resets==1);
    texture_t tex={0};texinfo_t info={&tex};
    msurface_t a={.texinfo=&info},b={.texinfo=&info},sky={.flags=SURF_DRAWSKY};
    msurface_t *marks[]={&a,&b,&sky};
    mleaf_t leaf={3,marks,&world};
    HLP_GL_ResetWorldList();assert(!HLP_WorldListBegin());
    HLP_WorldRecord(&leaf,1);HLP_WorldRecord(&a,0);HLP_WorldRecord(&sky,0);HLP_WorldRecord(&b,0);
    HLP_WorldListEnd();
    tr.framecount=tr.realframecount=3;
    assert(HLP_WorldListBegin());
    assert(tex.texturechain==&b&&b.texturechain==&a&&a.texturechain==NULL&&skychain==&sky);
    /* Replay leaves surface marks alone (only R_CullSurface for the world
     * entity reads them, and every walk that calls it marks them first). */
    assert(a.visframe==0&&b.visframe==0&&sky.visframe==0&&efrags_seen==1);
    /* Faces with decals are noted for the adjacency walk while chained. */
    b.pdecals=&b;tex.texturechain=skychain=NULL;decal_faces_added=0;HLP_DecalFacesBegin();
    assert(HLP_WorldListBegin()&&decal_faces_added==1&&hlp_decal_faces.state==2&&hlp_decal_faces.faces[0]==&b);
    b.pdecals=NULL;hlp_decal_faces.state=0;
    /* Newly linked entities are read from the leaf on every replay. */
    leaf.efrags=&a;tex.texturechain=skychain=NULL;tr.framecount=tr.realframecount=4;
    assert(HLP_WorldListBegin()&&last_efrag==&a&&a.visframe==0);
    for(unsigned change=0;change<6;change++){
        if(change==0)tr.modelorg[0]++;
        if(change==1)RI.frustum.planes[5]++;
        if(change==2)tr.visframecount++;
        if(change==3)RI.rvp.flags|=4;
        if(change==4)glState.faceCull++;
        if(change==5)r_nocull.value=1;
        assert(!HLP_WorldListBegin());HLP_WorldListEnd();
        assert(HLP_WorldListBegin());
    }
    use_vbo=1;assert(!HLP_WorldListBegin()&&!hlp_world_recording);use_vbo=0;
    static_entity=0;assert(!HLP_WorldListBegin()&&!hlp_world_recording);static_entity=1;
    RI.rvp.flags=RF_DRAW_OVERVIEW;assert(!HLP_WorldListBegin()&&!hlp_world_recording);RI.rvp.flags=0;
    HLP_GL_ResetWorldList();assert(!HLP_WorldListBegin());
    for(unsigned i=0;i<=HLP_WORLD_EVENTS;i++)HLP_WorldRecord(&a,0);
    HLP_WorldListEnd();assert(!hlp_world_list_valid);
    assert(!HLP_WorldListBegin());HLP_WorldListEnd();
    HLP_GL_ResetWorldList();assert(!HLP_WorldListBegin());
    puts("World lists: ordered surfaces, live leaves/efrags, camera/PVS/cull invalidation, overflow and reset passed");
}
