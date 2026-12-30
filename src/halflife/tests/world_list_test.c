/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef float vec3_t[3];
typedef struct {float value;} cvar_t;
typedef struct {float planes[24];unsigned clipFlags;} gl_frustum_t;
typedef struct surface_s msurface_t;
typedef struct {msurface_t *texturechain;} texture_t;
typedef struct model_s {int numtextures;texture_t **textures;} model_t;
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
int hlp_efrags_used=1;
#include "../renderer/gpu/pocket_world_list.inc"
/* the tables of the walk (pocket_world_clusters.inc) */
static unsigned walk_resets,walk_decals;
static void HLP_WalkReset(void){walk_resets++;}
static void HLP_WalkDecal(const msurface_t *s){assert(s);walk_decals++;}
/* A replay may put the first face of each chain back instead of linking them
 * all again: the chains, the sky, the decal faces and the leaves must come out
 * as from a list that was linked face by face. */
static void heads(void)
{
    enum {T=6,F=40};
    static texture_t tex[T];static texinfo_t info[T];static texture_t *all[T+1];
    static msurface_t face[F],*link[F];
    mleaf_t leaf={.efrags=&world};
    for(unsigned i=0;i<T;i++){info[i].texture=tex+i;all[i+(i>2)]=tex+i;} /* one empty place */
    for(unsigned i=0;i<F;i++)face[i]=(msurface_t){.flags=i%9==4?SURF_DRAWSKY:0,.texinfo=info+i*7%(T-1),.pdecals=i%5==2?face:NULL};
    world=(model_t){T+1,all};
    for(unsigned kind=0;kind<2;kind++){
        hlp_efrags_used=(int)kind;
        HLP_GL_ResetWorldList();assert(!HLP_WorldListBegin());
        for(unsigned i=0;i<F;i++){if(i%8==0)HLP_WorldRecord(&leaf,1);HLP_WorldRecord(face+(i*11)%F,0);}
        HLP_WorldListEnd();
        assert(hlp_world_event_count==F+(kind?F/8:0)); /* leaves are only noted where something can be linked to them */
        struct {msurface_t *tex[T],*sky,*decal[64];unsigned decals,leafs,efrags;} want={0};
        for(unsigned pass=0;pass<9;pass++){
            /* what drawing the picture before left behind */
            for(unsigned i=0;i<T;i++)tex[i].texturechain=NULL;
            skychain=NULL;efrags_seen=r_stats.c_world_leafs=0;
            if(pass==4)HLP_DecalLinked(face+3); /* a new decal: the faces with decals are to be looked for again */
            if(pass==4)face[3].pdecals=face;
            if(pass==6){
                /* the overview walks in its own way and links the faces in another order */
                RI.rvp.flags=RF_DRAW_OVERVIEW;assert(!HLP_WorldListBegin());HLP_WorldListEnd();RI.rvp.flags=0;
                for(unsigned i=0;i<F;i++)face[i].texturechain=NULL;
                assert(!HLP_WorldListBegin()); /* and the list is gone */
                for(unsigned i=0;i<F;i++){if(i%8==0)HLP_WorldRecord(&leaf,1);HLP_WorldRecord(face+(i*11)%F,0);}
                HLP_WorldListEnd();
            }
            const unsigned linked=decal_faces_added;
            assert(HLP_WorldListBegin());HLP_WorldListEnd();
            if(pass==0||pass==4||pass==6)assert(decal_faces_added>linked); /* face by face */
            else assert(decal_faces_added==linked); /* by the heads */
            assert(hlp_decal_faces.state==2);
            if(pass==0||pass==4){
                for(unsigned i=0;i<T;i++)want.tex[i]=tex[i].texturechain;
                want.sky=skychain;want.decals=hlp_decal_faces.n;want.leafs=r_stats.c_world_leafs;want.efrags=efrags_seen;
                memcpy(want.decal,hlp_decal_faces.faces,sizeof want.decal);
                for(unsigned i=0;i<F;i++)link[i]=face[i].texturechain;
            }
            for(unsigned i=0;i<T;i++)assert(tex[i].texturechain==want.tex[i]);
            for(unsigned i=0;i<F;i++)assert(face[i].texturechain==link[i]);
            assert(skychain==want.sky&&skychain&&hlp_decal_faces.n==want.decals&&!memcmp(want.decal,hlp_decal_faces.faces,sizeof *want.decal*want.decals));
            assert(r_stats.c_world_leafs==want.leafs&&want.leafs==F/8&&efrags_seen==want.efrags&&efrags_seen==(kind?F/8:0));
        }
        face[3].pdecals=NULL;
    }
    assert(walk_decals==2&&walk_resets>=2);
    /* more chains than heads: every replay links the faces */
    enum {MANY=HLP_WORLD_HEADS+1};
    static texture_t many[MANY];static texinfo_t name[MANY];static msurface_t one[MANY];static texture_t *list[MANY];
    for(unsigned i=0;i<MANY;i++){name[i].texture=many+i;list[i]=many+i;one[i]=(msurface_t){.texinfo=name+i,.pdecals=one};}
    world=(model_t){MANY,list};
    HLP_GL_ResetWorldList();assert(!HLP_WorldListBegin());
    for(unsigned i=0;i<MANY;i++)HLP_WorldRecord(one+i,0);
    HLP_WorldListEnd();
    for(unsigned pass=0;pass<3;pass++){
        for(unsigned i=0;i<MANY;i++)many[i].texturechain=NULL;
        const unsigned linked=decal_faces_added;
        assert(HLP_WorldListBegin());HLP_WorldListEnd();
        assert(decal_faces_added==linked+MANY);
        for(unsigned i=0;i<MANY;i++)assert(many[i].texturechain==one+i&&!one[i].texturechain);
    }
    hlp_efrags_used=1;world=(model_t){0};skychain=NULL;efrags_seen=0;last_efrag=NULL;decal_faces_added=0;
}
int main(void)
{
    heads();
    adjacency_resets=0;
    HLP_GL_ResetWorldList();assert(adjacency_resets==1);
    texture_t tex={0};texinfo_t info={&tex};
    texture_t *all[]={&tex};world=(model_t){1,all};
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
    b.pdecals=&b;HLP_DecalLinked(&b);tex.texturechain=skychain=NULL;decal_faces_added=0;HLP_DecalFacesBegin();
    assert(HLP_WorldListBegin()&&decal_faces_added==1&&hlp_decal_faces.state==2&&hlp_decal_faces.faces[0]==&b);
    b.pdecals=NULL;hlp_decal_faces.state=0;
    /* Newly linked entities are read from the leaf on every replay. */
    HLP_DecalLinked(&b);
    leaf.efrags=&a;tex.texturechain=skychain=NULL;tr.framecount=tr.realframecount=4;
    assert(HLP_WorldListBegin()&&last_efrag==&a&&a.visframe==0);
    for(unsigned change=0;change<7;change++){
        if(change==0)tr.modelorg[0]++;
        if(change==1)RI.frustum.planes[5]++;
        if(change==2)tr.visframecount++;
        if(change==3)RI.rvp.flags|=4;
        if(change==4)glState.faceCull++;
        if(change==5)r_nocull.value=1;
        if(change==6)hlp_efrags_used++; /* another static entity: the leaves may be missing from the list */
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
    puts("World lists: ordered surfaces, live leaves/efrags, chain heads, camera/PVS/cull invalidation, overflow and reset passed");
}
