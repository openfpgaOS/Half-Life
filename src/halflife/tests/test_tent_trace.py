"""Compare the temporary entities' world trace with the trace it replaces."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from tools.specialize_hull import specialize_hull
ROOT=Path(__file__).resolve().parents[3]
def function(text, signature):
    start=text.index(signature)
    brace=text.index('{',start)
    depth=1;end=brace+1
    while depth:
        depth+=(text[end]=='{')-(text[end]=='}');end+=1
    return text[start:end]
def player_trace_world():
    """HLP_PlayerTraceWorld as tools/build_xash.py writes it into pm_trace.c,
    with the same later replacements (pocket_trace_init.h)."""
    text=(ROOT/'tools/build_xash.py').read_text()
    start=text.index('static pmtrace_t __attribute__((noinline)) HLP_PlayerTraceWorld(')
    end=text.index('\n}\n',start)+2
    return (text[start:end].replace('\\t','\t').replace('PM_InitPMTrace(','HLP_InitPMTrace(')
            .replace('memset( &trace_total, 0, sizeof( trace_total ));','HLP_ZeroTrace( &trace_total, sizeof( trace_total ));'))
class TentTraceTest(unittest.TestCase):
    def test_world_trace(self):
        source=(ROOT/'src/halflife/vendor/xash3d/engine/common/pm_trace.c').read_text()
        code=r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
typedef float vec3_t[3];typedef int qboolean;
typedef struct {vec3_t normal;float dist;int type,signbits;}mplane_t;
typedef struct {int planenum;short children[2];}mclipnode16_t;
typedef struct {int planenum;int children[2];}mclipnode32_t;
typedef struct {mclipnode16_t *clipnodes16;mclipnode32_t *clipnodes32;mplane_t *planes;int firstclipnode,lastclipnode;vec3_t clip_mins,clip_maxs;}hull_t;
typedef struct {vec3_t normal;float dist;}pmplane_t;
typedef struct {qboolean allsolid,startsolid,inopen,inwater;float fraction;vec3_t endpos;pmplane_t plane;int ent;vec3_t deltavelocity;int hitgroup;}pmtrace_t;
typedef struct {qboolean allsolid;float fraction;vec3_t endpos;}trace_t;
typedef struct model_s {hull_t hulls[4];}model_t;
typedef struct {char name[32];int player;vec3_t origin;model_t *model,*studiomodel;vec3_t mins,maxs;int info;vec3_t angles;int solid,skin,rendermode;}physent_t;
typedef struct {int usehull,numphysent;physent_t physents[4];}playermove_t;
typedef int (*pfnIgnore)(physent_t *);
static struct {int version;}world;
static struct {vec3_t player_mins[4],player_maxs[4];}host;
#define GAME_EXPORT
#define QBSP2_VERSION 2
#define CONTENTS_NONE 0
#define CONTENTS_EMPTY -1
#define CONTENTS_SOLID -2
#define SOLID_NOT 0
#define SOLID_BSP 4
#define SOLID_CUSTOM 5
#define PM_GLASS_IGNORE 0x04
#define PM_WORLD_ONLY 0x08
#define kRenderNormal 0
#define DIST_EPSILON 0.03125f
#define S_WARN ""
#define IS_NAN isnan
#define Assert(x) assert(x)
#define Host_Error(...) abort()
#define Con_Reportf(...) ((void)0)
#define VectorCopy(a,b) memcpy(b,a,sizeof(vec3_t))
#define VectorNegate(a,b) do{for(int k=0;k<3;k++)(b)[k]=-(a)[k];}while(0)
#define VectorSubtract(a,b,c) do{for(int k=0;k<3;k++)(c)[k]=(a)[k]-(b)[k];}while(0)
#define VectorAdd(a,b,c) do{for(int k=0;k<3;k++)(c)[k]=(a)[k]+(b)[k];}while(0)
#define VectorIsNull(a) (!(a)[0]&&!(a)[1]&&!(a)[2])
#define VectorLerp(a,f,b,out) do{for(int k=0;k<3;k++)(out)[k]=(a)[k]+(f)*((b)[k]-(a)[k]);}while(0)
#define DotProduct(x,y) ((x)[0]*(y)[0]+(x)[1]*(y)[1]+(x)[2]*(y)[2])
#define PlaneDiff(p,q) (((q)->type<3?(p)[(q)->type]:DotProduct((p),(q)->normal))-(q)->dist)
#include "pocket_trace_init.h"
'''
        code+=function(source,'hull_t *PM_HullForBsp(')+'\n'
        code+=specialize_hull(function(source,'qboolean PM_RecursiveHullCheck('))+'\n'
        code+=player_trace_world()+'\n'
        code+=r'''
/* The generic loop is not under test: a recognisable result when it is asked. */
static unsigned generic;
static pmtrace_t PM_PlayerTraceExt(playermove_t *pmove,vec3_t start,vec3_t end,int flags,int numents,physent_t *ents,int ignore_pe,pfnIgnore filter)
{
 (void)pmove;(void)start;(void)end;(void)flags;(void)numents;(void)ents;(void)ignore_pe;(void)filter;
 generic++;pmtrace_t t;memset(&t,0x5a,sizeof t);return t;
}
#include "pocket_tent_trace.inc"
static uint32_t rng=1997;
static float random_coord(void){rng=rng*1664525u+1013904223u;return (int32_t)rng*(1.0f/1048576);}
static unsigned hits,solid,open,cells,leaves,shared;
/* A root may start the walk of a trace if the walks of both of its points
 * from the top meet it, or end in it after the same last node (a leaf). */
static int walk(const hull_t *h,const float *p,int *path,int *depth)
{
 int num=h->firstclipnode;*depth=0;
 while(num>=0){
  path[(*depth)++]=num;
  const mplane_t *q=h->planes+h->clipnodes16[num].planenum;
  num=h->clipnodes16[num].children[!((q->type<3?p[q->type]:DotProduct(p,q->normal))>=q->dist)];
 }
 return num;
}
static int valid_root(const hull_t *h,int root,const float *a,const float *b)
{
 int pa[64],pb[64],da,db,ca=walk(h,a,pa,&da),cb=walk(h,b,pb,&db);
 if(root<0)return ca==root&&cb==root&&da==db&&!memcmp(pa,pb,sizeof(int)*da);
 for(int i=0;i<da&&i<db&&pa[i]==pb[i];i++)if(pa[i]==root)return 1;
 return 0;
}
/* The original result: CL_PlayerTrace copies PM_PlayerTraceExt's, which is
 * HLP_PlayerTraceWorld's for a world-only trace of an unrotated world. */
static void check(playermove_t *pm,vec3_t a,vec3_t b,int flags)
{
 pmtrace_t want=HLP_PlayerTraceWorld(pm,a,b,flags,&pm->physents[0],-1),got;
 memset(&got,0xa5,sizeof got);
 HLP_PM_WorldTrace(pm,a,b,flags,&got);
 if(memcmp(&want,&got,sizeof want)){
  fprintf(stderr,"mismatch %a %a %a -> %a %a %a: %a/%a %d/%d\n",a[0],a[1],a[2],b[0],b[1],b[2],want.fraction,got.fraction,want.startsolid,got.startsolid);
  abort();
 }
 if(want.startsolid)solid++;else if(want.fraction<1)hits++;else open++;
}
int main(void){
 static mplane_t wp[255];static mclipnode16_t wn[255];static mclipnode32_t wn32[255];static model_t worldmodel;
 playermove_t pm={.usehull=2,.numphysent=1};
 static vec3_t centres[40];
 for(unsigned c=0;c<40;c++){
  for(unsigned j=0;j<3;j++)centres[c][j]=random_coord()*.35f;
  if(c%5==0)for(unsigned j=0;j<3;j++)centres[c][j]=roundf(centres[c][j]/32)*32; /* on cell corners */
  /* a column: casings falling past cells above each other */
  if(c%5==1){memcpy(centres[c],centres[c-1],sizeof centres[c]);centres[c][2]+=32*(1+c%3);}
  /* 128 cells (4096 units) above: the same slot of the table of cells */
  if(c%5==2){memcpy(centres[c],centres[c-2],sizeof centres[c]);centres[c][2]+=4096;}
 }
 pm.physents[0]=(physent_t){.model=&worldmodel,.solid=SOLID_BSP};
 for(unsigned r=0;r<60;r++){
  /* random trees, a new world each time: cells of the last must not be used */
  for(unsigned i=0;i<255;i++){
   memset(wp[i].normal,0,sizeof wp[i].normal);
   wp[i].type=i%5<3?i%3:3;wp[i].dist=random_coord()*.35f;
   if(wp[i].type<3)wp[i].normal[wp[i].type]=1;
   else{float l=0;for(unsigned j=0;j<3;j++){wp[i].normal[j]=random_coord();l+=wp[i].normal[j]*wp[i].normal[j];}for(unsigned j=0;j<3;j++)wp[i].normal[j]/=sqrtf(l);}
   wn[i].planenum=i;for(unsigned j=0;j<2;j++)wn[i].children[j]=i<127?(int)(2*i+1+j):-(int)(1+(rng>>(9+j))%3);
   wn32[i].planenum=i;wn32[i].children[0]=wn[i].children[0];wn32[i].children[1]=wn[i].children[1];
   if(i>=127)random_coord();
  }
  for(unsigned k=0;k<4;k++)worldmodel.hulls[k]=(hull_t){.clipnodes16=wn,.clipnodes32=wn32,.planes=wp,.firstclipnode=0,.lastclipnode=254};
  world.version=r%13==12?QBSP2_VERSION:1;
  HLP_RegionReset(world.version==QBSP2_VERSION?NULL:worldmodel.hulls);
  /* the world moved off the origin now and then (an offset for the walk) */
  for(unsigned j=0;j<3;j++)pm.physents[0].origin[j]=r%4==3?random_coord()*.01f:0;
  /* debris around a few places: casings and drips falling, bouncing, at rest */
  for(unsigned c=0;c<40;c++){
   /* the same places in every world: cells known from the last are at hand */
   vec3_t centre;for(unsigned j=0;j<3;j++)centre[j]=centres[c][j];
   for(unsigned n=0;n<150;n++){
    vec3_t a,b;
    for(unsigned j=0;j<3;j++){a[j]=centre[j]+random_coord()*.02f;b[j]=a[j]+random_coord()*(n%4==0?.004f:.011f);}
    if(n%9==0)memcpy(b,a,sizeof b);
    if(n%11==0)b[n%3]=a[n%3]+(n%2?60.0f:-200.0f); /* leaves its cell's box */
    if(n%13==0){unsigned j=n%3;a[j]=nextafterf(roundf(a[j]/32)*32+(n%2?16:0),n%4<2?-INFINITY:INFINITY);}
    if(n%17==0){const mplane_t *p=&wp[(n*7)%127];if(p->type<3)a[p->type]=b[p->type]=p->dist+(n%2?DIST_EPSILON:0);}
    if(n%29==0)a[n%3]=NAN;
    if(n%31==0)b[n%3]=n%2?INFINITY:-INFINITY;
    if(n%37==0)a[n%3]=n%2?20000.0f:-17000.0f;
    pm.usehull=n%23==0?(int)(n%4):2; /* other hulls go the shared way */
    int flags=PM_WORLD_ONLY|(n%19==0?PM_GLASS_IGNORE:0);
    check(&pm,a,b,flags);
    if(pm.usehull==2&&world.version!=QBSP2_VERSION&&!isnan(a[0]+a[1]+a[2]+b[0]+b[1]+b[2])){
     vec3_t al,bl;VectorSubtract(a,pm.physents[0].origin,al);VectorSubtract(b,pm.physents[0].origin,bl);
     int finite,root=hlp_tent_root(&worldmodel.hulls[0],al,bl,&finite);
     assert(valid_root(&worldmodel.hulls[0],root,al,bl));
     if(finite&&fabsf(al[0])<16384&&fabsf(al[1])<16384&&fabsf(al[2])<16384&&fabsf(al[0]-bl[0])<=16&&fabsf(al[1]-bl[1])<=16&&fabsf(al[2]-bl[2])<=16)cells++;else shared++;
     if(root<0)leaves++;
    }
   }
  }
 }
 /* the rest of PM_PlayerTraceExt's test: anything else is the generic loop's */
 vec3_t a={1,2,3},b={4,5,6};pmtrace_t t;
 unsigned before=generic;
 HLP_PM_WorldTrace(&pm,a,b,0,&t);assert(generic==before+1&&t.ent==0x5a5a5a5a);
 pm.physents[0].solid=SOLID_CUSTOM;HLP_PM_WorldTrace(&pm,a,b,PM_WORLD_ONLY,&t);assert(generic==before+2);
 pm.physents[0].solid=SOLID_BSP;pm.physents[0].angles[1]=90;HLP_PM_WorldTrace(&pm,a,b,PM_WORLD_ONLY,&t);assert(generic==before+3);
 pm.physents[0].angles[1]=0;pm.numphysent=0;HLP_PM_WorldTrace(&pm,a,b,PM_WORLD_ONLY,&t);assert(generic==before+4);
 pm.numphysent=1;pm.physents[0].model=NULL;HLP_PM_WorldTrace(&pm,a,b,PM_WORLD_ONLY,&t);assert(generic==before+5);
 printf("Temporary entity traces: %u hits, %u start solid, %u open identical; %u from cells (%u leaves), %u shared\n",hits,solid,open,cells,leaves,shared);
 assert(hits>20000&&solid>20000&&open>40000&&cells>150000&&leaves>10000&&shared>30000);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp);(p/'test.c').write_text(code)
            subprocess.run([os.environ.get('CC','cc'),'-std=c11','-O2','-fsanitize=address,undefined','-I'+str(ROOT/'src/halflife/platform'),'-I'+str(ROOT/'src/halflife/xash'),str(p/'test.c'),'-lm','-o',str(p/'test')],check=True)
            subprocess.run([p/'test'],check=True,env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'})
