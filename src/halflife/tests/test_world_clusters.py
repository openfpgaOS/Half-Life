"""Compare the walk through tables (world, brush models) with the pinned renderer's own."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'tools'))
from build_xash import configure
from test_trace_bounds import function

VENDOR = ROOT / 'src/halflife/vendor/xash3d'
GPU = ROOT / 'src/halflife/renderer/gpu'

# The parts of the engine's headers these functions see.
HEADER = r'''
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned char byte;typedef unsigned uint;typedef int qboolean;typedef float vec3_t[3];
typedef struct {float value;} cvar_t;
typedef struct mplane_s {vec3_t normal;float dist;byte type,signbits,pad[2];} mplane_t;
#define FRUSTUM_PLANES 6
typedef struct {mplane_t planes[FRUSTUM_PLANES];uint clipFlags;} gl_frustum_t;
struct surface_s;
typedef struct texture_s {char name[16];unsigned width,height;int gl_texturenum;struct surface_s *texturechain;
 int anim_total,anim_min,anim_max;struct texture_s *anim_next,*alternate_anims;} texture_t;
typedef struct {texture_t *texture;} mtexinfo_t;
typedef struct {vec3_t mins,maxs;} mextrasurf_t;
typedef struct surface_s {int visframe,flags;mplane_t *plane;int texturemins[2];struct surface_s *texturechain;
 mtexinfo_t *texinfo;void *pdecals;mextrasurf_t *info;} msurface_t;
typedef struct node_s {int contents,visframe;float minmaxs[6];mplane_t *plane;struct node_s *children[2];int first,count;
 int nummarksurfaces;msurface_t **firstmarksurface;void *efrags;unsigned stored;} mnode_t,mleaf_t;
typedef struct model_s {mnode_t *nodes;msurface_t *surfaces,**marksurfaces;texture_t **textures;
 int numnodes,numsurfaces,nummarksurfaces,numtextures,firstmodelsurface,nummodelsurfaces,flags;} model_t;
typedef struct {struct {float frame;int rendermode,effects;} curstate;vec3_t origin,angles;} cl_entity_t;
typedef struct {unsigned flags;} gl_texture_t;
#define CONTENTS_SOLID -2
#define RF_DRAW_OVERVIEW 1
#define SURF_PLANEBACK 2
#define SURF_DRAWSKY 4
#define SURF_DRAWTURB 16
#define EF_WATERSIDES 64
#define ENGINE_QUAKE_COMPATIBLE 1
#define MODEL_LIQUID 4
#define TF_QUAKEPAL 1
#define PLANE_Z 2
#define GL_NONE 0
#define GL_FRONT 0x404
#define GL_BACK 0x405
#define BACKFACE_EPSILON 0.01f
#define ANIM_CYCLE 2
#define MOD_FRAMES 20
enum {CULL_VISIBLE,CULL_BACKSIDE,CULL_FRUSTUM,CULL_VISFRAME,CULL_OTHER};
enum {kRenderNormal,kRenderTransColor,kRenderTransTexture,kRenderGlow,kRenderTransAlpha,kRenderTransAdd};
#define BIT(i) (1u<<(i))
#define FBitSet(a,b) ((a)&(b))
#define ClearBits(a,b) ((a)&=~(b))
#define unlikely(x) (x)
#define DotProduct(x,y) ((x)[0]*(y)[0]+(x)[1]*(y)[1]+(x)[2]*(y)[2])
#define VectorCopy(a,b) ((b)[0]=(a)[0],(b)[1]=(a)[1],(b)[2]=(a)[2])
#define VectorScale(a,s,b) ((b)[0]=(a)[0]*(s),(b)[1]=(a)[1]*(s),(b)[2]=(a)[2]*(s))
#define VectorIsNull(v) ((v)[0]==0.0f&&(v)[1]==0.0f&&(v)[2]==0.0f)
#define PlaneDiff(point,plane) (((plane)->type<3?(point)[(plane)->type]:DotProduct((point),(plane)->normal))-(plane)->dist)
#define Matrix4x4_VectorRotate(m,a,b) VectorCopy(a,b)
#define node_child(n,i,m) ((n)->children[i])
#define node_firstsurface(n,m) ((n)->first)
#define node_numsurfaces(n,m) ((n)->count)
#define R_StaticEntity(e) (VectorIsNull((e)->origin)&&VectorIsNull((e)->angles))
static model_t *worldmodel;
#define WORLDMODEL worldmodel
static cl_entity_t world_entity;
static cl_entity_t *CL_GetEntityByIndex(int i){(void)i;return &world_entity;}
static struct {cl_entity_t *currententity;struct {unsigned flags;} rvp;gl_frustum_t frustum;} RI;
static struct {int visframecount,framecount,realframecount;vec3_t modelorg;} tr;
static struct {unsigned faceCull;} glState;
static struct {unsigned c_world_leafs;} r_stats;
static struct {unsigned features;} host,*gp_host=&host;
static struct {float time;} client,*gp_cl=&client;
static cvar_t r_nocull,enabled={1},gl_nosort;
static msurface_t *skychain;
static int rtable[MOD_FRAMES][MOD_FRAMES];
static gl_texture_t stored;
static const gl_texture_t *R_GetTexture(int n){(void)n;return &stored;}
static int R_HasEnabledVBO(void){return 0;}
static int R_AddSurfToVBO(msurface_t *s,int world){(void)s;(void)world;return 0;}
static uint32_t events;static unsigned walk_number;
static cvar_t *get(const char *a,const char *b,int c,const char *d){(void)a;(void)b;(void)c;(void)d;return &enabled;}
static cvar_t *find(const char *n){(void)n;return NULL;}
/* Asked again in the same picture the engine does nothing. */
static void efrag(void **p,unsigned f)
{
 mleaf_t *leaf=*p;
 assert(f==(unsigned)tr.realframecount);if(leaf->stored==walk_number)return;
 leaf->stored=walk_number;events=events*31+(uint32_t)(uintptr_t)leaf;
}
static struct {cvar_t *(*Cvar_Get)(const char*,const char*,int,const char*);void(*R_StoreEfrags)(void**,unsigned);
 cvar_t *(*pfnGetCvarPointer)(const char *);} gEngfuncs={get,efrag,find};
static void *r_temppool;
static void *Mem_Realloc(void *pool,void *p,size_t n){(void)pool;return realloc(p,n);}
int hlp_efrags_used;
static void HLP_AdjReset(void){}
/* what HLP_DrawModelFaces calls */
typedef struct {int fast,detail;texture_t *bound;} hlp_model_run;
static int lightmapped_water,moving_lights;
static int Mod_HaveLightmappedWater(void){return lightmapped_water;}
static int HLP_MovingLights(void){return moving_lights;}
static int HLP_GL_CullBrushBounds(const float *mins,const float *maxs);
static int HLP_ModelQuick(msurface_t *fa,hlp_model_run *run);
static void HLP_RenderModelSurface(msurface_t *fa,int cull,hlp_model_run *run);
static void HLP_RenderSurfaceIn(msurface_t *fa,int cull,int fast,int detail,texture_t **bound);
#define HLP_GL_QuickCompare(fa) ((void)0)
static uint32_t seed=197;
static uint32_t rnd(void){seed=seed*1664525u+1013904223u;return seed>>8;}
static float unit(void){return (int)(rnd()%200001-100000)*1e-5f;}
/* whole numbers as in most maps, sixteenths, anything */
static float coordinate(float range)
{
 const float v=unit()*range;
 switch(rnd()%4){case 0:return floorf(v*16)/16;case 1:return v;default:return floorf(v);}
}
static void plane_kind(mplane_t *p)
{
 p->signbits=0;for(int k=0;k<3;k++)if(p->normal[k]<0)p->signbits|=1<<k;
}
static void slanted(mplane_t *p)
{
 float l;
 do{
  for(int k=0;k<3;k++)p->normal[k]=rnd()%8?unit():0;
  if(rnd()%8==0)p->normal[rnd()%3]*=1e-4f;
  l=sqrtf(DotProduct(p->normal,p->normal));
 }while(l<0.01f);
 for(int k=0;k<3;k++)p->normal[k]/=l;
 p->type=3+rnd()%3;plane_kind(p);
}
static void random_box(float *mins,float *maxs,float range,float size)
{
 for(int k=0;k<3;k++){mins[k]=coordinate(range);maxs[k]=mins[k]+fabsf(coordinate(size));}
 if(rnd()%64==0)for(int k=0;k<3;k++){mins[k]*=9;maxs[k]*=9;} /* too large for the records */
 if(rnd()%256==0){for(int k=0;k<3;k++){mins[k]=99999;maxs[k]=-99999;}}
}
/* A plane that just touches a corner of a box, or misses it by the smallest step. */
static float touching(const mplane_t *p,const float *mins,const float *maxs)
{
 const int at=p->signbits^(rnd()%2?7:0);
 float d=p->normal[0]*(at&1?mins:maxs)[0]+p->normal[1]*(at&2?mins:maxs)[1]+p->normal[2]*(at&4?mins:maxs)[2];
 switch(rnd()%6){case 0:d=nextafterf(d,1e9f);break;case 1:d=nextafterf(d,-1e9f);break;case 2:d+=unit()*0.01f;break;case 3:d+=unit()*2;break;}
 return d;
}
'''

NO_MODELS = r'''
static int HLP_GL_CullBrushBounds(const float *mins,const float *maxs){(void)mins;(void)maxs;abort();}
static int HLP_ModelQuick(msurface_t *fa,hlp_model_run *run){(void)fa;(void)run;abort();}
static void HLP_RenderModelSurface(msurface_t *fa,int cull,hlp_model_run *run){(void)fa;(void)cull;(void)run;abort();}
static void HLP_RenderSurfaceIn(msurface_t *fa,int cull,int fast,int detail,texture_t **bound){(void)fa;(void)cull;(void)fast;(void)detail;(void)bound;abort();}
'''


def variations():
    chain = (GPU / 'pocket_world_chain.inc').read_text()
    return chain[chain.index('#define HLP_FACE_VARIATION 4'):chain.index('/* The table knows the first frames')]


def engine_functions():
    text = function((VENDOR / 'public/xash3d_mathlib.c').read_text(), 'int BoxOnPlaneSide(')
    text += '\n#define BOX_ON_PLANE_SIDE BoxOnPlaneSide\n'
    text += function((VENDOR / 'ref/gl/gl_frustum.c').read_text(), 'qboolean GL_FrustumCullBox(') + '\n'
    text += function((VENDOR / 'ref/gl/gl_cull.c').read_text(), 'int R_CullSurface(') + '\n'
    surf = (VENDOR / 'ref/gl/gl_rsurf.c').read_text()
    text += function(surf, 'static texture_t *R_TextureAnimation(') + '\n'
    text += function(surf, 'static void R_RecursiveWorldNode(') + '\n'
    return text


def patched_renderer():
    with tempfile.TemporaryDirectory() as tmp:
        configure(VENDOR, Path(tmp), 'gpu')
        return (Path(tmp) / 'overlay/ref/gl/gl_rsurf.c').read_text()


def walk_source(records):
    # The renderer notes faces with decals while chaining (pocket_world_chain.inc); a small list, so that it overflows too.
    chain = (GPU / 'pocket_world_chain.inc').read_text()
    decals = chain[chain.index('#define HLP_DECAL_FACES'):chain.index('/* 1: a decal of another face')]
    return (decals.replace('#define HLP_DECAL_FACES 256', '#define HLP_DECAL_FACES 24') + variations() +
            '#define HLP_WALK_NODES %du\n' % records + (GPU / 'pocket_world_list.inc').read_text() +
            (GPU / 'pocket_world_clusters.inc').read_text())


def fused():
    """The Pocket's compiler fuses the sums; so can this machine's, if the processor knows how."""
    try:
        flags = Path('/proc/cpuinfo').read_text()
    except OSError:
        return False
    return ' fma ' in flags


class WorldClustersTests(unittest.TestCase):
    def run_both(self, code, name):
        """Once with every product rounded, once with fused sums."""
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            (out / 'test.c').write_text(code)
            kinds = [('rounded', ['-ffp-contract=off', '-D__builtin_fmaf(a,b,c)=((a)*(b)+(c))'])]
            if fused():
                kinds.append(('fused', ['-ffp-contract=fast', '-mfma']))
            for kind, flags in kinds:
                with self.subTest(kind):
                    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-O2', '-fsanitize=address,undefined',
                                    '-DTEST_NAME="%s, %s"' % (name, kind), *flags,
                                    str(out / 'test.c'), '-lm', '-o', str(out / kind)], check=True)
                    subprocess.run([str(out / kind)], check=True, timeout=300,
                                   env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})

    def test_ordered_moving_views(self):
        code = HEADER + engine_functions() + walk_source(700) + NO_MODELS
        # The way taken when the tables cannot be used: the same walk with the notes for a camera that stands still.
        code += function(patched_renderer(), 'static void R_RecursiveWorldNode(').replace('R_RecursiveWorldNode', 'recorded') + '\n'
        code += r'''
enum {TEXTURES=9};
static texture_t *grown;static unsigned leafs_used;
typedef struct {model_t model;mnode_t *leafs;unsigned numleafs;int deep;} level_t;
static mnode_t *grow(level_t *l,unsigned size,unsigned *next)
{
 if(!size){
  if(rnd()%4==0)return l->leafs; /* the shared solid leaf */
  assert(leafs_used<l->numleafs);return l->leafs+leafs_used++;
 }
 mnode_t *n=l->model.nodes+(*next)++;
 const unsigned left=l->deep?(rnd()%2?size-1:0):rnd()%size;
 n->children[0]=grow(l,left,next);n->children[1]=grow(l,size-1-left,next);
 return n;
}
static void make(level_t *l,unsigned nodes,int deep,int efrags)
{
 model_t *m=&l->model;
 l->deep=deep;l->numleafs=nodes+2;leafs_used=1;
 m->nodes=calloc(nodes,sizeof *m->nodes);m->numnodes=nodes;l->leafs=calloc(l->numleafs,sizeof *l->leafs);
 mplane_t *planes=calloc(nodes+8,sizeof *planes);
 unsigned next=0;grow(l,nodes,&next);assert(next==nodes);
 /* faces: those of the nodes in turn, then those of brush models */
 const unsigned faces=nodes*2+100,marks=leafs_used*24;
 m->surfaces=calloc(faces,sizeof *m->surfaces);m->numsurfaces=faces;mextrasurf_t *info=calloc(faces,sizeof *info);
 mtexinfo_t *texinfo=calloc(TEXTURES+1,sizeof *texinfo);
 m->textures=calloc(TEXTURES+1,sizeof *m->textures);m->numtextures=TEXTURES+1; /* the last one is missing */
 for(unsigned i=0;i<TEXTURES;i++){
  texture_t *t=m->textures[i]=calloc(1,sizeof *t);
  t->width=t->height=64;texinfo[i].texture=t;t->name[0]='A'+i;
  if(i==4||i==7){ /* one that varies */
   t->name[0]='-';t->anim_total=(i-1)*ANIM_CYCLE;t->anim_max=ANIM_CYCLE;t->anim_next=t;
   for(unsigned k=i-2;k;k--){
    grown=calloc(1,sizeof *grown);*grown=*t;grown->anim_min=k*ANIM_CYCLE;grown->anim_max=grown->anim_min+ANIM_CYCLE;
    grown->anim_next=t->anim_next;t->anim_next=grown;
   }
  }
 }
 unsigned f=0;
 for(unsigned i=0;i<nodes;i++){
  mnode_t *n=m->nodes+i;mplane_t *p=n->plane=planes+i;
  if(rnd()%3)slanted(p);else {p->type=rnd()%3;p->normal[p->type]=1;}
  p->dist=i<2||rnd()%4==0?0:coordinate(2000); /* 0: the eye can be exactly BACKFACE_EPSILON away */
  random_box(n->minmaxs,n->minmaxs+3,2500,3000);
  n->first=f;n->count=rnd()%5;if(f+n->count>(unsigned)nodes*2)n->count=0;
  for(int k=0;k<n->count;k++)m->surfaces[f+k].plane=p;
  f+=n->count;
 }
 m->firstmodelsurface=0;m->nummodelsurfaces=nodes*2;
 for(unsigned i=0;i<faces;i++){
  msurface_t *s=m->surfaces+i;
  s->info=info+i;random_box(s->info->mins,s->info->maxs,3000,400);
  s->flags=(rnd()%2?SURF_PLANEBACK:0)|(rnd()%19==0?SURF_DRAWSKY:0);
  s->texinfo=texinfo+rnd()%TEXTURES;s->texturemins[0]=(int)(rnd()%4096)-2048;s->texturemins[1]=(int)(rnd()%4096)-2048;
  if(rnd()%97==0)s->texinfo=rnd()%2?NULL:texinfo+TEXTURES;
  if(!s->plane||rnd()%61==0)s->plane=planes+nodes+rnd()%8; /* some compilers' files have such faces */
 }
 for(unsigned i=0;i<8;i++){planes[nodes+i].type=3;if(i)slanted(planes+nodes+i);} /* and one plane without a normal */
 m->marksurfaces=calloc(marks,sizeof *m->marksurfaces);m->nummarksurfaces=marks;
 for(unsigned i=0;i<marks;i++)m->marksurfaces[i]=m->surfaces+rnd()%(nodes*2);
 l->leafs[0].contents=CONTENTS_SOLID;
 for(unsigned i=1;i<leafs_used;i++){
  mnode_t *n=l->leafs+i;
  n->contents=rnd()%8?-1:-3;random_box(n->minmaxs,n->minmaxs+3,2500,2000);
  n->firstmarksurface=m->marksurfaces+i*24;n->nummarksurfaces=rnd()%25;
  if(efrags&&rnd()%3==0)n->efrags=n;
 }
 l->numleafs=leafs_used;
}
static uint32_t capture(void)
{
 uint32_t hash=events*31+r_stats.c_world_leafs;
 int left=worldmodel->numsurfaces;
 for(int i=0;i<=TEXTURES;i++){
  for(msurface_t *s=i<TEXTURES?worldmodel->textures[i]->texturechain:skychain;s;s=s->texturechain){
   hash=hash*31+(unsigned)(s-worldmodel->surfaces)+1;assert(left--); /* else a ring */
  }
  hash=hash*31+99991;
 }
 return hash;
}
int main(void)
{
 enum {LEVELS=5,TRIALS=6000};
 static level_t level[LEVELS];
 make(level+0,300,0,0);make(level+1,600,0,1);make(level+2,1500,0,0);make(level+3,1000,1,1);make(level+4,200,0,0);
 level[4].model.nummarksurfaces=70000; /* more than the lists can name: the recursion does it */
 for(unsigned x=0;x<MOD_FRAMES;x++)for(unsigned y=0;y<MOD_FRAMES;y++)rtable[x][y]=rnd()%(TEXTURES*ANIM_CYCLE);
 glState.faceCull=GL_FRONT;RI.currententity=&world_entity;
 unsigned walked=0,recursive=0,replayed=0,retried=0,many_decals=0,faces=0,overflown=0,asked=0,before=0,seen=0;
 level_t *l=NULL;
 for(unsigned trial=0;trial<TRIALS;trial++){
  tr.framecount=tr.realframecount=trial+1;
  if(trial%600==0){
   l=level+trial/600%LEVELS;worldmodel=&l->model;hlp_efrags_used=l==level+1||l==level+3;
   HLP_GL_ResetWorldList();before=0;
  }
  model_t *m=worldmodel;
  if(trial%13==0||trial%600==0){
   /* another set of visible leaves with the nodes above them */
   tr.visframecount++;before=0;
   const unsigned rare=rnd()%5;
   for(int i=0;i<m->numnodes;i++)m->nodes[i].visframe=rare&&rnd()%16==0?0:tr.visframecount;
   for(unsigned i=0;i<l->numleafs;i++)l->leafs[i].visframe=rare&&rnd()%rare?0:tr.visframecount;
   m->nodes[0].visframe=tr.visframecount;
  }
  /* decals come and go; everything that is linked is announced */
  for(unsigned n=trial%50==0?90:rnd()%3;n;n--){msurface_t *s=m->surfaces+rnd()%m->numsurfaces;s->pdecals=s;HLP_DecalLinked(s);}
  if(trial%9==0){HLP_DecalLinked(NULL);for(int i=0;i<m->numsurfaces;i++)if(rnd()%2)m->surfaces[i].pdecals=NULL;}
  for(int k=0;k<3;k++)tr.modelorg[k]=coordinate(2000);
  if(trial%4==0){
   /* the eye in the plane of a node, or as far from it as a face must be to be seen */
   const mplane_t *p=m->nodes[rnd()%(trial%8?m->numnodes:3)].plane;
   const float away[]={0,-0.0f,BACKFACE_EPSILON,-BACKFACE_EPSILON,0.0101f,-0.0101f,1e-7f,-1e-7f};
   if(p->type<3)tr.modelorg[p->type]=p->dist+away[rnd()%8];
   else{const float d=PlaneDiff(tr.modelorg,p)-away[rnd()%8];for(int k=0;k<3;k++)tr.modelorg[k]-=d*p->normal[k];}
  }
  RI.frustum.clipFlags=rnd()%8?rnd()%64:trial%3?0:63;
  for(int i=0;i<FRUSTUM_PLANES;i++){
   mplane_t *p=RI.frustum.planes+i;
   slanted(p);p->type=3;
   const mnode_t *n=rnd()%3?m->nodes+rnd()%(rnd()%2?3:m->numnodes):l->leafs+1+rnd()%(l->numleafs-1);
   const msurface_t *s=m->surfaces+rnd()%m->numsurfaces;
   switch(rnd()%4){
   case 0:p->dist=touching(p,n->minmaxs,n->minmaxs+3);break;
   case 1:p->dist=touching(p,s->info->mins,s->info->maxs);break;
   default:p->dist=coordinate(4000);if(trial%8)p->dist=-fabsf(p->dist); /* most views see a good part of the level */
   }
  }
  if(trial%101==0){mplane_t *p=RI.frustum.planes+rnd()%6;*p=(mplane_t){.type=trial%3};p->normal[p->type]=1;} /* BOX_ON_PLANE_SIDE differs there */
  r_nocull.value=trial%67==0;glState.faceCull=trial%71==0?GL_NONE:trial%73==0?GL_BACK:GL_FRONT;
  world_entity.curstate.frame=trial%79==0;
  uint32_t reference=0;
  for(unsigned pass=0;pass<4;pass++){
   events=r_stats.c_world_leafs=0;skychain=NULL;walk_number++;
   for(int i=0;i<TEXTURES;i++)m->textures[i]->texturechain=NULL;
   for(int i=0;i<m->numsurfaces;i++){m->surfaces[i].visframe=0;if(pass<2)m->surfaces[i].texturechain=NULL;}
   if(!pass){R_RecursiveWorldNode(m->nodes,RI.frustum.clipFlags);reference=capture();continue;}
   const int replay=HLP_WorldListBegin();
   if(replay)replayed++;
   else if(HLP_WorldClusters()){
    walked++;seen+=hlp_walk.nodes;
    if(hlp_walk.nodes<before)retried++; /* full of other directions: begun again */
    before=hlp_walk.nodes;
    for(unsigned i=0;i<hlp_world_event_count;i++)if(!(hlp_world_events[i]&1)){
     const unsigned f=(unsigned)((msurface_t *)hlp_world_events[i]-m->surfaces);faces++;asked+=hlp_walk.kind[f]&HLP_FACE_ASK?1:0;
     if(hlp_walk.kind[f]>>HLP_FACE_VARIATION&&hlp_walk.kind[f]>>HLP_FACE_VARIATION<HLP_VARIATIONS)
      assert(m->surfaces[f].texinfo->texture->name[0]=='-');
    }
   }else {recorded(m->nodes,RI.frustum.clipFlags);recursive++;}
   assert(pass==1?!replay:replay||hlp_world_overflow);
   overflown+=hlp_world_overflow;
   HLP_WorldListEnd();assert(capture()==reference);
   /* the faces with decals are those of the chains */
   unsigned expected=0;
   for(int i=0;i<TEXTURES;i++)for(msurface_t *s=m->textures[i]->texturechain;s;s=s->texturechain)if(s->pdecals){
    expected++;
    if(hlp_decal_faces.state==2){unsigned k=0;while(k<hlp_decal_faces.n&&hlp_decal_faces.faces[k]!=s)k++;assert(k<hlp_decal_faces.n);}
   }
   if(expected>HLP_DECAL_FACES){assert(!hlp_decal_faces.state);many_decals++;}
   else assert(hlp_decal_faces.n==expected&&hlp_decal_faces.state==2&&hlp_decal_faces.frame==tr.framecount);
  }
 }
 assert(walked>TRIALS/2&&recursive&&replayed&&retried&&many_decals&&overflown&&asked);
 printf("World walk (" TEST_NAME "): %u table walks (%u begun again), %u recursions, %u replays; %u faces, %u of them by R_CullSurface\n",
  walked,retried,recursive,replayed,faces,asked);
}
'''
        # A list that a large view does not fit into.
        self.run_both(code.replace('#define HLP_WORLD_EVENTS 2048u', '#define HLP_WORLD_EVENTS 600u'), 'random levels')

    def test_brush_model_faces(self):
        renderer = patched_renderer()
        code = HEADER + engine_functions() + walk_source(64) + r'''
typedef struct {msurface_t *surf;int cull;} sortedface_t;
static sortedface_t drawn_surfaces[4096];
static struct {sortedface_t *draw_surfaces;int max_surfaces;} globals={drawn_surfaces,4096},*gpGlobals=&globals;
static int R_SurfaceCompare(const void *a,const void *b){(void)a;(void)b;return 0;}
''' + function(renderer, 'static int R_SortBrushModelSurfaces(') + r'''
/* what became of each face: drawn, by which way, seen from which side */
static struct {msurface_t *fa;int cull;} want[4096],got[4096];
static unsigned wants,gots,quick,offscreen;
static int off(const float *mins){uint32_t h;memcpy(&h,mins,4);return h*2654435761u>>29==0;}
static int HLP_GL_CullBrushBounds(const float *mins,const float *maxs){(void)maxs;return off(mins);}
static int short_way(const msurface_t *fa){return (fa-worldmodel->surfaces)%3!=0;}
/* The short way knows by itself what is not on the screen. */
static int HLP_ModelQuick(msurface_t *fa,hlp_model_run *run)
{
 if(!run->fast||!short_way(fa))return 0;
 quick++;
 if((R_StaticEntity(RI.currententity)&&RI.frustum.clipFlags&&GL_FrustumCullBox(&RI.frustum,fa->info->mins,fa->info->maxs,RI.frustum.clipFlags))||off(fa->info->mins)){offscreen++;return 1;}
 got[gots].fa=fa;got[gots++].cull=CULL_VISIBLE;return 1;
}
static void HLP_RenderModelSurface(msurface_t *fa,int cull,hlp_model_run *run){(void)run;got[gots].fa=fa;got[gots++].cull=cull;}
static void HLP_RenderSurfaceIn(msurface_t *fa,int cull,int fast,int detail,texture_t **bound){(void)fast;(void)detail;(void)bound;got[gots].fa=fa;got[gots++].cull=cull;}
int main(void)
{
 enum {WORLD=50,MODELS=40,FACES=WORLD+MODELS*24};
 static msurface_t face[FACES];static mextrasurf_t info[FACES];static mplane_t plane[FACES];
 static texture_t tex={.width=64,.height=64},*textures[1]={&tex};static mtexinfo_t texinfo[2]={{&tex},{NULL}};
 static mnode_t root={.contents=0};static msurface_t *marks[1]={face};
 static model_t world={&root,face,marks,textures,0,FACES,1,1,0,WORLD,0},model[MODELS];
 worldmodel=&world;
 for(unsigned i=0;i<FACES;i++){
  mplane_t *p=plane+i;
  if(rnd()%2)slanted(p);else {p->type=rnd()%3;p->normal[p->type]=1;}
  if(rnd()%40==0){p->type=rnd()%3;p->normal[(p->type+1)%3]=1e-3f;} /* nearly along an axis, but called axial */
  if(rnd()%50==0)memset(p->normal,0,sizeof p->normal);
  plane_kind(p);p->dist=rnd()%3?coordinate(500):0;
  face[i]=(msurface_t){.flags=(rnd()%2?SURF_PLANEBACK:0)|(rnd()%9==0?SURF_DRAWTURB:0)|(rnd()%31==0?SURF_DRAWSKY:0),.plane=p,.texinfo=texinfo+(rnd()%60==0),.info=info+i};
  random_box(info[i].mins,info[i].maxs,600,300);
 }
 for(unsigned i=0;i<MODELS;i++){model[i]=world;model[i].firstmodelsurface=WORLD+24*i;model[i].nummodelsurfaces=24;}
 HLP_WalkLevel();assert(hlp_walk.state==1&&hlp_walk.own==WORLD);
 unsigned ready=0,refused=0,total=0,behind=0;
 for(unsigned trial=0;trial<60000;trial++){
  cl_entity_t e={0};RI.currententity=&e;tr.framecount=trial+1;
  const model_t *m=model+rnd()%MODELS;
  if(rnd()%2){e.origin[rnd()%3]=coordinate(100);if(rnd()%2)e.angles[1]=90;}
  e.curstate.rendermode=rnd()%6;e.curstate.effects=rnd()%2?EF_WATERSIDES:0;
  for(int k=0;k<3;k++)tr.modelorg[k]=coordinate(700);
  if(trial%4==0){
   const msurface_t *s=face+m->firstmodelsurface+rnd()%24;const mplane_t *p=s->plane;
   const float away[]={0,BACKFACE_EPSILON,-BACKFACE_EPSILON,0.0101f,-0.0101f,1e-7f};
   if(p->type<3)tr.modelorg[p->type]=p->dist+away[rnd()%6];
   else{const float d=PlaneDiff(tr.modelorg,p)-away[rnd()%6];for(int k=0;k<3;k++)tr.modelorg[k]-=d*p->normal[k];}
  }
  RI.frustum.clipFlags=rnd()%64;
  for(int i=0;i<6;i++){
   mplane_t *p=RI.frustum.planes+i;slanted(p);p->type=3;
   const msurface_t *s=face+m->firstmodelsurface+rnd()%24;
   p->dist=rnd()%3?-fabsf(coordinate(900)):touching(p,s->info->mins,s->info->maxs);
  }
  float mins[3]={-600,-600,coordinate(500)};
  glState.faceCull=trial%31==0?GL_BACK:trial%37==0?GL_NONE:GL_FRONT;
  r_nocull.value=trial%41==0;RI.rvp.flags=trial%43==0?RF_DRAW_OVERVIEW:0;
  host.features=trial%47==0?ENGINE_QUAKE_COMPATIBLE:0;moving_lights=trial%53==0;lightmapped_water=rnd()%2;
  if(!HLP_ModelFacesReady(&e,m)){refused++;continue;}
  ready++;
  wants=(unsigned)R_SortBrushModelSurfaces(&e,(model_t *)m,mins);
  for(unsigned i=0;i<wants;i++){want[i].fa=drawn_surfaces[i].surf;want[i].cull=drawn_surfaces[i].cull;behind+=want[i].cull==CULL_BACKSIDE;}
  hlp_model_run run={.fast=trial%5!=0};
  gots=0;HLP_DrawModelFaces(&e,m,mins,&run);
  assert(gots==wants);
  for(unsigned i=0;i<gots;i++)assert(got[i].fa==want[i].fa&&got[i].cull==want[i].cull);
  total+=gots;
 }
 assert(ready>30000&&refused&&quick&&offscreen&&behind);
 /* models that are not part of the level's file, and those before the table exists */
 model_t other=model[0];other.surfaces=face+1;assert(!HLP_ModelFaceKinds(&other));
 assert(HLP_ModelFaceKinds(model+1)==hlp_walk.kind+WORLD+24);
 HLP_WalkReset();assert(!HLP_ModelFaceKinds(model+1));
 printf("Brush models (" TEST_NAME "): %u models, %u faces, %u asked the short way\n",ready,total,quick);
}
'''
        self.run_both(code, 'random models')

    def test_texture_variations(self):
        """Which frame a face of a '-0' texture shows: from the table as from R_TextureAnimation."""
        chain = (GPU / 'pocket_world_chain.inc').read_text()
        known = function(chain, 'static inline int HLP_VariationsKnown(')
        code = HEADER + engine_functions() + variations() + known + r'''
int main(void)
{
 (void)R_RecursiveWorldNode;
 enum {FACES=64};
 static msurface_t face[FACES];static mtexinfo_t info;static model_t world={.surfaces=face,.numsurfaces=FACES};
 static unsigned char kinds[FACES];static texture_t tex[10],other;
 cl_entity_t e={0};
 worldmodel=&world;RI.currententity=&e;
 unsigned known=0,asked=0,alternate=0;
 for(unsigned x=0;x<MOD_FRAMES;x++)for(unsigned y=0;y<MOD_FRAMES;y++)rtable[x][y]=(int)(rnd()%2010u);
 for(unsigned trial=0;trial<20000;trial++){
  /* "-0" to "-9" as a ring, some of them missing or (a broken file) twice */
  const unsigned n=1+rnd()%10,first=rnd()%n;
  for(unsigned i=0;i<n;i++){
   tex[i]=(texture_t){.name="-0floor",.width=16u<<rnd()%4,.height=16u<<rnd()%4,.anim_total=(int)n*ANIM_CYCLE,
    .anim_min=(int)i*ANIM_CYCLE,.anim_max=(int)(i+1)*ANIM_CYCLE,.anim_next=tex+(i+1)%n};
   if(trial%7==0&&rnd()%4==0){tex[i].anim_min=(int)(rnd()%24);tex[i].anim_max=tex[i].anim_min+(int)(rnd()%4);}
   if(trial%5==0)tex[i].alternate_anims=&other;
  }
  if(trial%11==0)tex[rnd()%n].anim_next=NULL;
  info.texture=tex+first;other=(texture_t){.name="+0other"};
  assert(HLP_Varies(info.texture)&&!HLP_Varies(&other));
  hlp_face_kinds=NULL;assert(!HLP_VariationsKnown(info.texture));
  e.curstate.frame=0;hlp_face_kinds=kinds;
  for(unsigned i=0;i<FACES;i++){
   face[i]=(msurface_t){.texturemins={(int)(rnd()%8192)-4096,(int)(rnd()%8192)-4096},.texinfo=&info};
   kinds[i]=(unsigned char)(HLP_VariationNumber(face+i)<<HLP_FACE_VARIATION|(rnd()&15u));
  }
  hlp_variations v;HLP_VariationsOf(&v,info.texture);
  for(unsigned i=0;i<FACES;i++){
   assert(HLP_Variation(face+i,&v)==R_TextureAnimation(face+i));
   if(v.shown[kinds[i]>>HLP_FACE_VARIATION])known++;else asked++;
  }
  /* an entity that shows its other frames is not in the table */
  e.curstate.frame=1;assert(HLP_VariationsKnown(info.texture)==!info.texture->alternate_anims);
  if(info.texture->alternate_anims){assert(R_TextureAnimation(face)==&other);alternate++;}
 }
 assert(known>1000000&&asked&&alternate);
 printf("Texture variations: %u faces from the table, %u asked\n",known,asked);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            (out / 'test.c').write_text(code)
            subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-O2', '-fsanitize=address,undefined',
                            str(out / 'test.c'), '-lm', '-o', str(out / 'test')], check=True)
            subprocess.run([str(out / 'test')], check=True, env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})


if __name__ == '__main__':
    unittest.main()
