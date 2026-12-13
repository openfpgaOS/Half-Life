"""Compare box rejection with Xash's unmodified recursive collision routine."""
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
class TraceBoundsTest(unittest.TestCase):
    def test_original_hulls(self):
        source=(ROOT/'src/halflife/vendor/xash3d/engine/common/pm_trace.c').read_text()
        model=(ROOT/'src/halflife/vendor/xash3d/engine/common/mod_bmodel.c').read_text()
        nodes=model[model.index('#define BOX_CLIPNODES_INITIALIZER'):model.index('\nconst mclipnode16_t box_clipnodes16')]
        code=r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include "pocket_trace_bounds.h"
typedef float vec3_t[3];typedef int qboolean;
typedef struct {vec3_t normal;float dist;int type,signbits;}mplane_t;
typedef struct {int planenum;short children[2];}mclipnode16_t;
typedef struct {int planenum;int children[2];}mclipnode32_t;
typedef struct {mclipnode16_t *clipnodes16;mclipnode32_t *clipnodes32;mplane_t *planes;int firstclipnode,lastclipnode;}hull_t;
typedef struct {int allsolid,startsolid,inopen,inwater;float fraction;vec3_t endpos;mplane_t plane;}pmtrace_t;
static struct {int version;}world;
#define GAME_EXPORT
#define QBSP2_VERSION 2
#define CONTENTS_NONE 0
#define CONTENTS_EMPTY -1
#define CONTENTS_SOLID -2
#define DIST_EPSILON 0.03125f
#define S_WARN ""
#define IS_NAN isnan
#define Host_Error(...) abort()
#define Con_Reportf(...) ((void)0)
#define VectorCopy(a,b) memcpy(b,a,sizeof(vec3_t))
#define VectorNegate(a,b) do{for(int k=0;k<3;k++)(b)[k]=-(a)[k];}while(0)
#define VectorLerp(a,f,b,out) do{for(int k=0;k<3;k++)(out)[k]=(a)[k]+(f)*((b)[k]-(a)[k]);}while(0)
#define DotProduct(x,y) ((x)[0]*(y)[0]+(x)[1]*(y)[1]+(x)[2]*(y)[2])
#define PlaneDiff(p,q) (((q)->type<3?(p)[(q)->type]:DotProduct((p),(q)->normal))-(q)->dist)
static mplane_t pm_boxplanes[6];static hull_t pm_boxhull;
'''
        code+=nodes+'\nconst mclipnode16_t box_clipnodes16[6]={BOX_CLIPNODES_INITIALIZER};\nconst mclipnode32_t box_clipnodes32[6]={BOX_CLIPNODES_INITIALIZER};\n'
        for sig in ('void PM_InitBoxHull(', 'static hull_t *PM_HullForBox(', 'int GAME_EXPORT PM_HullPointContents('):
            code+=function(source,sig)+'\n'
        recursive=function(source,'qboolean PM_RecursiveHullCheck(')
        code+=recursive.replace('PM_RecursiveHullCheck(', 'OriginalRecursiveHull(')+'\n'
        code+=specialize_hull(recursive)+'\n'
        code+=r'''
static uint32_t rng=197;
static float random_coord(void){rng=rng*1664525u+1013904223u;return (int32_t)rng*(1.0f/1048576);}
static unsigned j3(unsigned n){return n/5%3;}
int main(void){
 unsigned deep=0,points=0,longhits=0;
 PM_InitBoxHull();unsigned rejected=0,hits=0;
 for(unsigned i=0;i<400000;i++){
  vec3_t a,b,o,lo,hi,al,bl;
  for(unsigned j=0;j<3;j++){
   o[j]=random_coord();lo[j]=-fabsf(random_coord())*.05f;hi[j]=fabsf(random_coord())*.05f;
   a[j]=o[j]+random_coord()*.15f;b[j]=i%3?a[j]+random_coord()*.1f:a[j];
   if(i%19==0)a[j]=b[j]=o[j]+(i%2?lo[j]:hi[j])+((int)(i%5)-2)*DIST_EPSILON;
   al[j]=a[j]-o[j];bl[j]=b[j]-o[j];
  }
  world.version=i%2?QBSP2_VERSION:1;
  pmtrace_t result={.allsolid=1,.fraction=1},original=result;
  hull_t *hull=PM_HullForBox(lo,hi);
  int old_result=OriginalRecursiveHull(hull,0,0,1,al,bl,&original);
  int new_result=PM_RecursiveHullCheck(hull,0,0,1,al,bl,&result);
  assert(old_result==new_result&&!memcmp(&result,&original,sizeof result));
  int miss=HLP_TraceBoxMiss(a,b,o,lo,hi);
  if(miss){assert(result.fraction==1&&!result.startsolid&&!result.allsolid);rejected++;}
  if(result.fraction<1||result.startsolid)hits++;
 }
 vec3_t a={NAN,100,100},b={0,100,100},o={0},lo={-1,-1,-1},hi={1,1,1};
 assert(!HLP_TraceBoxMiss(a,b,o,lo,hi));
 assert(rejected>100000&&hits>1000);
 /* Real BSPs include non-axial planes and both node formats. Compare the
  * full trace and return value, including terminal solid/water/empty nodes. */
 mplane_t planes[31]={0};mclipnode16_t n16[31]={0};mclipnode32_t n32[31]={0};
 hull_t tree={.clipnodes16=n16,.clipnodes32=n32,.planes=planes,.firstclipnode=0,.lastclipnode=30};
 for(unsigned i=0;i<31;i++){
  planes[i].type=i%6;planes[i].dist=random_coord()*.02f;
  for(unsigned j=0;j<3;j++)planes[i].normal[j]=random_coord()*.001f;
  n16[i].planenum=n32[i].planenum=i;
  for(unsigned j=0;j<2;j++){
   int child=i<15?(int)(2*i+1+j):-(int)(1+(i+j)%3);
   n16[i].children[j]=n32[i].children[j]=child;
  }
 }
 for(unsigned i=0;i<40000;i++){
  vec3_t a,b;for(unsigned j=0;j<3;j++){a[j]=random_coord()*.1f;b[j]=random_coord()*.1f;}
  if(i%97==0)a[i%3]=NAN;
  if(i%89==0)b[(i+1)%3]=i%2?INFINITY:-INFINITY;
  world.version=i%2?QBSP2_VERSION:1;
  pmtrace_t old={.allsolid=1,.fraction=1},cur=old;
  int x=OriginalRecursiveHull(&tree,0,0,1,a,b,&old);
  int y=PM_RecursiveHullCheck(&tree,0,0,1,a,b,&cur);
  assert(x==y&&!memcmp(&old,&cur,sizeof old));
 }
 /* Short traces around few places, the case the region cache serves: the
  * same comparison with the tree registered as the world's first hull. */
 static mplane_t wp[255];static mclipnode16_t wn[255];hull_t hulls[4]={{0}};
 for(unsigned r=0;r<40;r++){
  for(unsigned i=0;i<255;i++){
   wp[i].type=i%5<3?i%3:3;wp[i].dist=random_coord()*.35f;
   if(wp[i].type<3)wp[i].normal[wp[i].type]=1;
   else{float l=0;for(unsigned j=0;j<3;j++){wp[i].normal[j]=random_coord();l+=wp[i].normal[j]*wp[i].normal[j];}for(unsigned j=0;j<3;j++)wp[i].normal[j]/=sqrtf(l);}
   wn[i].planenum=i;for(unsigned j=0;j<2;j++)wn[i].children[j]=i<127?(int)(2*i+1+j):-(int)(1+(rng>>(9+j))%3);
   if(i>=127)random_coord();
  }
  for(unsigned k=0;k<4;k++)hulls[k]=(hull_t){.clipnodes16=wn,.planes=wp,.firstclipnode=0,.lastclipnode=254};
  world.version=1;HLP_RegionReset(hulls);
  /* long traces across the whole tree: many splits, impacts, solid far sides */
  for(unsigned n=0;n<3000;n++){
   vec3_t a,b;hull_t *h=hulls+n%4;
   for(unsigned j=0;j<3;j++){a[j]=random_coord()*.5f;b[j]=random_coord()*.5f;}
   if(n%7==0)b[n%3]=a[n%3];
   pmtrace_t old={.allsolid=1,.fraction=1},cur=old;
   int x=OriginalRecursiveHull(h,0,0,1,a,b,&old),y=PM_RecursiveHullCheck(h,0,0,1,a,b,&cur);
   assert(x==y&&!memcmp(&old,&cur,sizeof old));
   if(old.fraction<1)longhits++;
  }
  for(unsigned i=0;i<200;i++){
   vec3_t c;for(unsigned j=0;j<3;j++)c[j]=random_coord()*.4f;
   for(unsigned n=0;n<60;n++){
    vec3_t a,b;hull_t *h=hulls+n%4;
    for(unsigned j=0;j<3;j++){a[j]=c[j]+random_coord()*.012f;b[j]=n%3?a[j]+random_coord()*.01f:a[j];}
    if(n%5==0)a[j3(n)]=b[j3(n)]=wp[n].dist+(n%2?DIST_EPSILON:0);
    pmtrace_t old={.allsolid=1,.fraction=1},cur=old;
    int x=OriginalRecursiveHull(h,0,0,1,a,b,&old),y=PM_RecursiveHullCheck(h,0,0,1,a,b,&cur);
    assert(x==y&&!memcmp(&old,&cur,sizeof old));
    if(hlp_region_root(h,a,b,0)>6)deep++;
    int contents;if(HLP_RegionContents(h,a,&contents)){assert(contents==PM_HullPointContents(h,0,a));points++;}
   }
  }
 }
 HLP_RegionReset(NULL);
 printf("Regions: 480000 short traces identical, %u began below the third level, %u contents\\n",deep,points);
 fflush(stdout);
 printf("Regions: %u of 120000 long traces hit\\n",longhits);
 assert(deep>60000&&points>100000&&longhits>20000);
 printf("Box rejection: 400000 original-hull comparisons, %u misses and %u hits\n",rejected,hits);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp);(p/'test.c').write_text(code)
            subprocess.run([os.environ.get('CC','cc'),'-std=c11','-O2','-fsanitize=address,undefined','-I'+str(ROOT/'src/halflife/platform'),'-I'+str(ROOT/'src/halflife/xash'),str(p/'test.c'),'-lm','-o',str(p/'test')],check=True)
            subprocess.run([p/'test'],check=True,env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'})

    def test_hitbox_miss(self):
        """Segments that HLP_HitboxMiss rejects leave Xash's own walk over a
        hitbox hull (planes from Mod_SetStudioHullPlane) untouched."""
        source=(ROOT/'src/halflife/vendor/xash3d/engine/common/pm_trace.c').read_text()
        model=(ROOT/'src/halflife/vendor/xash3d/engine/common/mod_bmodel.c').read_text()
        studio=(ROOT/'src/halflife/vendor/xash3d/engine/common/mod_studio.c').read_text()
        nodes=model[model.index('#define BOX_CLIPNODES_INITIALIZER'):model.index('\nconst mclipnode16_t box_clipnodes16')]
        code=r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
typedef float vec3_t[3];typedef int qboolean;typedef float matrix3x4[3][4];
typedef struct {vec3_t normal;float dist;unsigned char type,signbits,pad[2];}mplane_t;
typedef struct {int planenum;short children[2];}mclipnode16_t;
typedef struct {int planenum;int children[2];}mclipnode32_t;
typedef struct {union{mclipnode16_t *clipnodes16;mclipnode32_t *clipnodes32;};mplane_t *planes;int firstclipnode,lastclipnode;}hull_t;
typedef struct {int allsolid,startsolid,inopen,inwater;float fraction;vec3_t endpos;mplane_t plane;}pmtrace_t;
static struct {int version;}world;
#define QBSP2_VERSION 2
#define CONTENTS_NONE 0
#define CONTENTS_EMPTY -1
#define CONTENTS_SOLID -2
#define DIST_EPSILON 0.03125f
#define S_WARN ""
#define IS_NAN isnan
#define Host_Error(...) abort()
#define Con_Reportf(...) ((void)0)
#define VectorCopy(a,b) memcpy(b,a,sizeof(vec3_t))
#define VectorNegate(a,b) do{for(int k=0;k<3;k++)(b)[k]=-(a)[k];}while(0)
#define VectorLerp(a,f,b,out) do{for(int k=0;k<3;k++)(out)[k]=(a)[k]+(f)*((b)[k]-(a)[k]);}while(0)
#define PlaneDiff(p,q) (((q)->type<3?(p)[(q)->type]:(p)[0]*(q)->normal[0]+(p)[1]*(q)->normal[1]+(p)[2]*(q)->normal[2])-(q)->dist)
#define DotProductFabs(x,y) (fabsf((x)[0]*(y)[0])+fabsf((x)[1]*(y)[1])+fabsf((x)[2]*(y)[2]))
#define GAME_EXPORT
'''
        code+=nodes+'\nconst mclipnode16_t box_clipnodes16[6]={BOX_CLIPNODES_INITIALIZER};\n'
        code+='#include "pocket_hitbox_miss.h"\nstatic matrix3x4 studio_bones[8];static mplane_t studio_planes[6];\n'
        code+=function(source,'int GAME_EXPORT PM_HullPointContents(')+'\n'
        code+=function(source,'qboolean PM_RecursiveHullCheck(')+'\n'
        code+=function(studio,'static void Mod_SetStudioHullPlane(')+'\n'
        code+=r'''
static uint32_t rng=1971;
static float frand(void){rng=rng*1664525u+1013904223u;return (int32_t)rng*(1.0f/2147483648.0f);}
static void quat_matrix(float *q,matrix3x4 m){
 float l=sqrtf(q[0]*q[0]+q[1]*q[1]+q[2]*q[2]+q[3]*q[3]);for(int i=0;i<4;i++)q[i]/=l;
 float x=q[0],y=q[1],z=q[2],w=q[3];
 m[0][0]=1-2*(y*y+z*z);m[0][1]=2*(x*y-w*z);m[0][2]=2*(x*z+w*y);
 m[1][0]=2*(x*y+w*z);m[1][1]=1-2*(x*x+z*z);m[1][2]=2*(y*z-w*x);
 m[2][0]=2*(x*z-w*y);m[2][1]=2*(y*z+w*x);m[2][2]=1-2*(x*x+y*y);
}
int main(void){
 hull_t hull={.clipnodes16=(mclipnode16_t *)box_clipnodes16,.planes=studio_planes,.firstclipnode=0,.lastclipnode=5};
 unsigned rejected=0,near=0,hits=0,kept_miss=0;
 world.version=1;
 for(unsigned i=0;i<1500000;i++){
  float q[4]={frand(),frand(),frand(),frand()};
  if(i%7==0){q[0]=q[1]=q[2]=0;q[3]=1;}
  quat_matrix(q,studio_bones[0]);
  float scale=i%3==0?100.0f:i%3==1?2000.0f:30000.0f;
  for(int k=0;k<3;k++)studio_bones[0][k][3]=frand()*scale;
  float bmin[3],bmax[3],size[3];
  for(int k=0;k<3;k++){float c=frand()*12,h=fabsf(frand())*(i%5?10:0.5f);bmin[k]=c-h;bmax[k]=c+h;size[k]=i%4?0:fabsf(frand())*16;}
  for(int a=0;a<3;a++){Mod_SetStudioHullPlane(2*a,0,a,bmax[a],size);Mod_SetStudioHullPlane(2*a+1,0,a,bmin[a],size);}
  /* segments around the box: through it, grazing at about the margin, long bullet-like ones */
  float c[3],s[3],e[3];
  for(int k=0;k<3;k++)c[k]=studio_bones[0][k][3];
  float reach=i%4==0?8192.0f:i%4==1?64.0f:i%4==2?30.0f:2.0f;
  for(int k=0;k<3;k++){s[k]=c[k]+frand()*reach;e[k]=i%11?c[k]+frand()*reach:s[k];}
  if(i%2==0){ /* through a point a little outside a face, edge or corner */
   float X[3],out[3]={0,0,0},len=0;
   for(int a=0;a<3;a++){
    float lo=studio_planes[2*a+1].dist,hi=studio_planes[2*a].dist,r=frand();
    int pick=(rng>>(4+3*a))%3;
    X[a]=pick==0?lo:pick==1?hi:lo+(hi-lo)*(r*0.5f+0.5f);
    out[a]=pick==0?-1:pick==1?1:0;len+=out[a]*out[a];
   }
   if(len==0){out[0]=1;X[0]=studio_planes[0].dist;len=1;}
   float d=fabsf(frand())*2.5f;len=sqrtf(len);
   float pnt[3]={0,0,0},dir[3];
   for(int a=0;a<3;a++)for(int k=0;k<3;k++)pnt[k]+=studio_planes[2*a].normal[k]*(X[a]+out[a]/len*d);
   for(int k=0;k<3;k++)dir[k]=frand()*reach;
   float u=fabsf(frand());
   for(int k=0;k<3;k++){s[k]=pnt[k]-dir[k]*u;e[k]=pnt[k]+dir[k]*(1-u);}
  }
  pmtrace_t t={.allsolid=1,.fraction=1};
  PM_RecursiveHullCheck(&hull,0,0,1,s,e,&t);
  hlp_hitbox_segment_t g;
  int miss=HLP_HitboxHull(&hull)&&HLP_HitboxSegment(&g,s,e)&&HLP_HitboxMiss(studio_planes,&g);
  int untouched=t.fraction==1&&!t.startsolid&&!t.allsolid;
  if(miss){assert(untouched);rejected++;}
  else if(untouched)kept_miss++;
  if(!untouched)hits++;
  if(i%2==0)near++;
 }
 /* rejected inputs */
 float s[3]={NAN,0,0},e[3]={0,0,0};hlp_hitbox_segment_t g;assert(!HLP_HitboxSegment(&g,s,e));
 s[0]=40000;assert(!HLP_HitboxSegment(&g,s,e));
 s[0]=e[0]=30000;assert(HLP_HitboxSegment(&g,s,e)&&HLP_HitboxMiss(studio_planes,&g));
 studio_planes[1].normal[0]=nextafterf(studio_planes[1].normal[0],2);assert(!HLP_HitboxMiss(studio_planes,&g));
 printf("Hitbox rejection: %u untouched traces skipped, %u kept, %u hits (%u near the margin)\n",rejected,kept_miss,hits,near);fflush(stdout);
 assert(rejected>300000&&hits>50000&&kept_miss>50000);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp);(p/'test.c').write_text(code)
            subprocess.run([os.environ.get('CC','cc'),'-std=c11','-O2','-fsanitize=address,undefined','-I'+str(ROOT/'src/halflife/platform'),str(p/'test.c'),'-lm','-o',str(p/'test')],check=True)
            subprocess.run([p/'test'],check=True,env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'})
