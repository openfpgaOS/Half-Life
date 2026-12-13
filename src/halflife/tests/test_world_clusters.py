"""Compare compiled PVS traversal with the pinned renderer's BSP walk."""
from pathlib import Path
import unittest
from test_trace_bounds import function
from test_simulation_work import native

ROOT=Path(__file__).resolve().parents[3]

class WorldClustersTests(unittest.TestCase):
    def test_ordered_moving_views(self):
        source=(ROOT/'src/halflife/vendor/xash3d/ref/gl/gl_rsurf.c').read_text()
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
typedef unsigned uint;typedef float vec3_t[3];
typedef struct {float value;}cvar_t;
typedef struct {int axis;float dist;}mplane_t;
typedef struct {mplane_t planes[6];uint clipFlags;}gl_frustum_t;
typedef struct surface_s msurface_t;
typedef struct {msurface_t *texturechain;}texture_t;
typedef struct {texture_t *texture;}texinfo_t;
struct surface_s {unsigned flags,visframe,id;msurface_t *texturechain;texinfo_t *texinfo;void *pdecals;};
typedef struct node_s {int contents;unsigned visframe;float minmaxs[6];mplane_t *plane;struct node_s *children[2];int first,count,nummarksurfaces;msurface_t **firstmarksurface;void *efrags;}mnode_t,mleaf_t;
typedef struct {mnode_t *nodes;msurface_t *surfaces;}model_t;
static model_t world;
#define WORLDMODEL (&world)
#define CONTENTS_SOLID -2
#define RF_DRAW_OVERVIEW 1
#define SURF_DRAWSKY 2
#define BIT(i) (1u<<(i))
#define FBitSet(a,b) ((a)&(b))
#define ClearBits(a,b) ((a)&=~(b))
#define node_child(n,i,m) ((n)->children[i])
#define node_firstsurface(n,m) ((n)->first)
#define node_numsurfaces(n,m) ((n)->count)
#define PlaneDiff(v,p) ((v)[(p)->axis]-(p)->dist)
static int box(const float *lo,const float *hi,const mplane_t *p){return lo[p->axis]>=p->dist?1:hi[p->axis]<p->dist?2:3;}
#define BOX_ON_PLANE_SIDE(a,b,p) box(a,b,p)
static struct {void *currententity;struct {unsigned flags;}rvp;gl_frustum_t frustum;}RI;
static struct {unsigned visframecount,framecount,realframecount;vec3_t modelorg;}tr;
static struct {unsigned faceCull;}glState;
static struct {unsigned c_world_leafs;}r_stats;
static cvar_t r_nocull,enabled={1};
static msurface_t *skychain;
static uint32_t events;
static cvar_t *get(const char*a,const char*b,int c,const char*d){return &enabled;}
static cvar_t *find(const char *n){return NULL;}
static void efrag(void **p,unsigned f){events=events*31+(uintptr_t)*p+f;}
static struct {cvar_t *(*Cvar_Get)(const char*,const char*,int,const char*);void(*R_StoreEfrags)(void**,unsigned);cvar_t *(*pfnGetCvarPointer)(const char *);}gEngfuncs={get,efrag,find};
static int R_HasEnabledVBO(void){return 0;}
static int R_StaticEntity(void *e){return 1;}
static int R_AddSurfToVBO(msurface_t *s,int world){return 0;}
static int R_CullSurface(msurface_t *s,const gl_frustum_t *f,uint bits){return s->visframe!=tr.framecount||(s->id%7==0&&tr.modelorg[0]<0);}
'''
        reference=function(source,'static void R_RecursiveWorldNode(')
        code+=reference+'\n'
        code+='static void HLP_AdjReset(void){}\n'
        # The renderer notes faces with decals while chaining (pocket_world_chain.inc).
        chain=(ROOT/'src/halflife/renderer/gpu/pocket_world_chain.inc').read_text()
        # Use a small list so the synthetic map also exercises overflows.
        decals=chain[chain.index('#define HLP_DECAL_FACES'):chain.index('/* 1: a decal of another face')]
        code+=decals.replace('#define HLP_DECAL_FACES 256','#define HLP_DECAL_FACES 8')+'\n'
        code+=(ROOT/'src/halflife/renderer/gpu/pocket_world_list.inc').read_text()+'\n'
        code+=(ROOT/'src/halflife/renderer/gpu/pocket_world_clusters.inc').read_text()+'\n'
        # The upstream fallback records the same leaf/surface events in the
        # shipping overlay; exercise it too when a compiled tree overflows.
        # Use the actual generated routine to avoid depending on formatting.
        import tempfile
        from build_xash import configure
        with tempfile.TemporaryDirectory() as tmp:
            out=Path(tmp)
            configure(ROOT/'src/halflife/vendor/xash3d',out,'gpu')
            fallback=function((out/'overlay/ref/gl/gl_rsurf.c').read_text(),
                              'static void R_RecursiveWorldNode(').replace('R_RecursiveWorldNode','recorded')
        code+=fallback+'\n'
        code+=r'''
static uint32_t seed=197;
static uint32_t rnd(void){return seed=seed*1664525u+1013904223u;}
static texture_t tex[4];
static uint32_t capture(void){
 uint32_t hash=events*31+r_stats.c_world_leafs;
 for(unsigned i=0;i<5;i++)for(msurface_t *s=i<4?tex[i].texturechain:skychain;s;s=s->texturechain)hash=hash*31+s->id;
 return hash;
}
int main(void){
 enum {N=4095};mnode_t nodes[N];mplane_t planes[N];msurface_t surf[N],*marks[N*3];texinfo_t info[4];
 world.nodes=nodes;world.surfaces=surf;
 for(unsigned i=0;i<4;i++)info[i].texture=tex+i;
 for(unsigned i=0;i<N;i++){
  planes[i]=(mplane_t){i%3,(int)(rnd()%100)-50};
  nodes[i]=(mnode_t){.contents=i<N/2?0:-1,.plane=planes+i,.first=i,.count=1,.nummarksurfaces=3,.firstmarksurface=marks+3*i,.efrags=(void *)(uintptr_t)i};
  if(i<N/2){nodes[i].children[0]=nodes+i*2+1;nodes[i].children[1]=nodes+i*2+2;}
  for(unsigned j=0;j<3;j++){nodes[i].minmaxs[j]=-100;nodes[i].minmaxs[j+3]=100;marks[i*3+j]=surf+(i+j*31)%N;}
  surf[i]=(msurface_t){.flags=i%17==0?SURF_DRAWSKY:0,.id=i+1,.texinfo=info+i%4};
 }
 HLP_GL_ResetWorldList();
 unsigned compiled=0,overflow=0,replays=0,decal_overflow=0;
 for(unsigned trial=0;trial<20000;trial++){
  if(trial%13==0){tr.visframecount++;for(unsigned i=0;i<N;i++)nodes[i].visframe=(trial%17==0||rnd()%5)?tr.visframecount:0;nodes[0].visframe=tr.visframecount;}
  if(trial%137==0)HLP_GL_ResetWorldList();
  for(unsigned k=0;k<3;k++)tr.modelorg[k]=(int)(rnd()%500)-250;
  for(unsigned k=0;k<6;k++)RI.frustum.planes[k]=(mplane_t){k%3,(int)(rnd()%250)-125};
  RI.frustum.clipFlags=rnd()%64;r_nocull.value=trial%7==0;
  for(unsigned i=0;i<N;i++)surf[i].pdecals=trial%3==0||(i+trial)%13==0?surf+i:NULL;
  uint32_t reference=0;
  for(unsigned pass=0;pass<3;pass++){
   events=r_stats.c_world_leafs=0;skychain=NULL;memset(tex,0,sizeof tex);tr.framecount=tr.realframecount=trial+1;
   for(unsigned i=0;i<N;i++){surf[i].visframe=0;surf[i].texturechain=NULL;}
   if(!pass){R_RecursiveWorldNode(nodes,RI.frustum.clipFlags);reference=capture();}
   else {
    if(HLP_WorldListBegin())replays++;
    else if(HLP_WorldClusters())compiled++;
    else {recorded(nodes,RI.frustum.clipFlags);overflow++;}
    HLP_WorldListEnd();assert(capture()==reference);
    /* The decal list must match a walk of the final non-sky chains,
     * including the recursive fallback when the PVS is oversized. */
    unsigned expected=0;
    for(unsigned z=0;z<4;z++)for(msurface_t*s=tex[z].texturechain;s;s=s->texturechain)if(s->pdecals){
      expected++;
      if(hlp_decal_faces.state==2){
       unsigned k=0;while(k<hlp_decal_faces.n&&hlp_decal_faces.faces[k]!=s)k++;assert(k<hlp_decal_faces.n);
      }
    }
    if(expected>HLP_DECAL_FACES){assert(!hlp_decal_faces.state);decal_overflow++;}
    else assert(hlp_decal_faces.n==expected&&hlp_decal_faces.state==2&&hlp_decal_faces.frame==tr.framecount);
   }
  }
 }
 assert(compiled&&overflow&&replays&&decal_overflow);
 puts("World clusters: 20000 exact moving-view/PVS traversal comparisons, replay, decals, overflow and map resets");
}
'''
        native(code)
