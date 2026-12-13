"""Compare the generated spatial filter with the original ordered water query."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[3]
sys.path.insert(0,str(ROOT/'tools'))
from build_xash import configure

def function(text,signature):
    start=text.index(signature)
    end=text.index('\n}',start)+2
    return text[start:end]

class WaterQueryTests(unittest.TestCase):
    def test_live_entities_and_cache_lifetimes(self):
        with tempfile.TemporaryDirectory() as directory:
            out=Path(directory)
            configure(ROOT/'src/halflife/vendor/xash3d',out/'port','gpu')
            original=(ROOT/'src/halflife/vendor/xash3d/engine/server/sv_world.c').read_text()
            changed=(out/'port/overlay/engine/server/sv_world.c').read_text()
            code=r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include "entity_index.h"
#define AREA_NODES 4
enum {SOLID_NOT=0,SOLID_TRIGGER=1,SOLID_BSP=4,SOLID_CUSTOM=5,mod_brush=1,MODEL_HAS_ORIGIN=1,MOVETYPE_PUSH=7,MOVETYPE_PUSHSTEP=13};
enum {CONTENTS_NONE=0,CONTENTS_EMPTY=-1,CONTENTS_SOLID=-2,CONTENTS_WATER=-3,
 CONTENTS_SLIME=-4,CONTENTS_LAVA=-5,CONTENTS_SKY=-6,CONTENTS_CURRENT_0=-9,
 CONTENTS_CURRENT_90=-10,CONTENTS_CURRENT_180=-11,CONTENTS_CURRENT_270=-12,
 CONTENTS_CURRENT_UP=-13,CONTENTS_CURRENT_DOWN=-14,CONTENTS_TRANSLUCENT=-15};
typedef float vec3_t[3],matrix4x4[4][4];
typedef struct link_s {struct link_s *next,*prev;} link_t;
typedef struct {int solid,movetype,groupinfo,modelindex,skin;vec3_t absmin,absmax,origin,angles;} entvars_t;
typedef struct {entvars_t v;link_t area;} edict_t;
typedef struct {int firstclipnode;vec3_t size;} hull_t;
typedef struct {int type,flags;hull_t hulls[1];} model_t;
typedef struct area_s {int axis;float dist;struct area_s *children[2];link_t solid_edicts;} areanode_t;
static areanode_t sv_areanodes[AREA_NODES];
static int sv_numareanodes=AREA_NODES;
static struct {int groupop,groupmask;} svs;
static struct {model_t *worldmodel;} sv;
static model_t models[3];static edict_t entities[80];static vec3_t vec3_origin;
static unsigned hull_queries;static int suspended;
int HLP_EntityIndexSuspended(void){return suspended;}
void HLP_BlockersChanged(void){}
void HLP_BlockersStore(const void *p,int m){(void)p;(void)m;}
/* Known surroundings are tested in test_trace_bounds.py; here: the point cache. */
int HLP_RegionContents(const hull_t *hull,const float *p,int *contents){(void)hull;(void)p;(void)contents;return 0;}
#define EDICT_FROM_AREA(p) ((edict_t *)((char *)(p)-offsetof(edict_t,area)))
#define FBitSet(a,b) ((a)&(b))
#define VectorIsNull(a) (!(a)[0]&&!(a)[1]&&!(a)[2])
#define VectorSubtract(a,b,c) do{for(unsigned k=0;k<3;k++)(c)[k]=(a)[k]-(b)[k];}while(0)
static int SV_CheckGroupOp(int op,int a,int b){return op?!(a&b):!!(a&b);}
static model_t *SV_ModelHandle(int n){return n>0&&n<3?models+n:NULL;}
static int BoundsIntersect(const vec3_t a,const vec3_t b,const vec3_t c,const vec3_t d){
 for(unsigned i=0;i<3;i++)if(a[i]>d[i]||b[i]<c[i])return 0;return 1;
}
static hull_t *SV_HullForBsp(edict_t *e,const vec3_t a,const vec3_t b,vec3_t offset){
 (void)a;(void)b;memcpy(offset,e->v.origin,sizeof(vec3_t));return &models[e->v.modelindex].hulls[0];
}
static void Matrix4x4_CreateFromEntity(matrix4x4 m,const vec3_t a,const vec3_t o,float scale){
 (void)scale;memset(m,0,sizeof(matrix4x4));float s=sinf(a[2]),c=cosf(a[2]);
 m[0][0]=c;m[0][1]=-s;m[1][0]=s;m[1][1]=c;m[2][2]=1;
 for(unsigned i=0;i<3;i++)m[i][3]=o[i];
}
static void Matrix4x4_VectorITransform(matrix4x4 m,const vec3_t in,vec3_t out){
 vec3_t p;for(unsigned i=0;i<3;i++)p[i]=in[i]-m[i][3];
 for(unsigned i=0;i<3;i++)out[i]=p[0]*m[0][i]+p[1]*m[1][i]+p[2]*m[2][i];
}
static int PM_HullPointContents(hull_t *h,int node,const vec3_t p){
 (void)node;hull_queries++;
 for(unsigned i=0;i<3;i++)if(p[i]<-h->size[i]||p[i]>h->size[i])return CONTENTS_EMPTY;
 return CONTENTS_SOLID;
}
'''
            code+=function((ROOT/'src/halflife/vendor/xash3d/engine/common/world.h').read_text(),'static inline int RankForContents(')+'\n'
            code+=(ROOT/'src/halflife/xash/pocket_water_links.inc').read_text()+'\n'
            for name,text in (('reference',original),('optimized',changed)):
                code+=function(text,'static void SV_WaterLinks(').replace('SV_WaterLinks',name)+'\n'
            code+='static void RemoveLink(link_t *p){p->prev->next=p->next;p->next->prev=p->prev;}\n'
            code+=function(changed,'void SV_UnlinkEdict(')+'\n'
            code+=r'''
static uint32_t random_state=197;
static unsigned rnd(void){random_state=random_state*1664525u+1013904223u;return random_state;}
static void relink(unsigned mode){
 for(unsigned n=0;n<AREA_NODES;n++){
  areanode_t *p=&sv_areanodes[n];p->axis=-1;p->dist=0;
  p->solid_edicts.next=p->solid_edicts.prev=&p->solid_edicts;
 }
 sv_areanodes[0].axis=0;sv_areanodes[0].children[0]=sv_areanodes+1;sv_areanodes[0].children[1]=sv_areanodes+2;
 for(unsigned i=0;i<80;i++){
  link_t *head=&sv_areanodes[mode?i%3:0].solid_edicts,*p=&entities[i].area;
  p->prev=head->prev;p->next=head;head->prev->next=p;head->prev=p;
 }
 HLP_PhysicsChanged();
}
static void compare(const vec3_t p,int contents){
 int a=contents,b=contents;hull_queries=0;reference(p,&a,sv_areanodes);unsigned first=hull_queries;
 hull_queries=0;if(HLP_WaterAny())optimized(p,&b,sv_areanodes);assert(a==b&&hull_queries<=first);
}
static void move_link(edict_t *e,unsigned node){
 SV_UnlinkEdict(e);
 if(e->v.solid==SOLID_NOT)HLP_PhysicsChanged();
 link_t *head=&sv_areanodes[node].solid_edicts,*p=&e->area;
 p->prev=head->prev;p->next=head;head->prev->next=p;head->prev=p;
}
int main(void){
 models[1].type=mod_brush;models[1].flags=MODEL_HAS_ORIGIN;
 models[2].type=2;sv.worldmodel=models+1;
 for(unsigned i=0;i<3;i++)models[1].hulls[0].size[i]=i+1;
 for(unsigned i=0;i<80;i++){
  entities[i].v.modelindex=1;entities[i].v.skin=CONTENTS_WATER;
  for(unsigned j=0;j<3;j++){entities[i].v.absmin[j]=-8;entities[i].v.absmax[j]=8;}
 }
 relink(0);unsigned count=0;assert(!HLP_WaterCandidates(sv_areanodes,&count)&&count==33);
 vec3_t p={0,0,0};compare(p,CONTENTS_EMPTY);relink(1);
 for(unsigned trial=0;trial<50000;trial++){
  edict_t *e=entities+rnd()%80;
  if(trial%13==0){suspended=1;HLP_PhysicsChanged();}
  if(suspended)e->v.solid=rnd()%6;else HLP_PHYSICS_STORE(&e->v.solid,rnd()%6);
  e->v.groupinfo=rnd()%8;e->v.skin=-(int)(1+rnd()%16);e->v.modelindex=rnd()%3;
  for(unsigned i=0;i<3;i++){
   e->v.origin[i]=((int)(rnd()%41)-20)*0.25f;e->v.angles[i]=(int)(rnd()%9)-4;
   e->v.absmin[i]=e->v.origin[i]-2;e->v.absmax[i]=e->v.origin[i]+2;
   p[i]=((int)(rnd()%41)-20)*0.25f;
  }
  svs.groupmask=rnd()%8;svs.groupop=rnd()%2;compare(p,-(int)(1+rnd()%16));
  if(trial%3==0){move_link(e,rnd()%3);compare(p,CONTENTS_EMPTY);}
  if(trial%5==0){SV_UnlinkEdict(e);compare(p,CONTENTS_EMPTY);}
  if(trial%19==0&&suspended){suspended=0;HLP_PhysicsChanged();}
  if(trial%97==0)relink(trial%2);
 }
 suspended=0;hlp_water_epoch=UINT32_MAX;HLP_PhysicsChanged();compare(p,CONTENTS_EMPTY);
 HLP_PHYSICS_STORE(&entities[0].v.solid,1);unsigned epoch=hlp_water_epoch;
 HLP_PHYSICS_STORE(&entities[0].v.solid,2);move_link(entities,1);assert(epoch==hlp_water_epoch);
 HLP_PHYSICS_STORE(&entities[0].v.solid,0);assert(epoch!=hlp_water_epoch);
 compare(p,CONTENTS_EMPTY);
 for(unsigned i=0;i<80;i++)HLP_PHYSICS_STORE(&entities[i].v.solid,1);
 assert(!HLP_WaterAny());compare(p,CONTENTS_EMPTY);
 HLP_PHYSICS_STORE(&entities[0].v.solid,0);assert(HLP_WaterAny());compare(p,CONTENTS_EMPTY);
 memset(hlp_point_cache,0,sizeof hlp_point_cache);p[0]=p[1]=p[2]=0;
 hull_queries=0;assert(HLP_WorldContents(p)==CONTENTS_SOLID);assert(HLP_WorldContents(p)==CONTENTS_SOLID);assert(hull_queries==1);
 p[0]=0.0f;p[1]=-0.0f;assert(HLP_WorldContents(p)==CONTENTS_SOLID);
 for(unsigned i=0;i<10000;i++){
  p[0]=(int)(rnd()%31)-15;p[1]=(int)(rnd()%31)-15;p[2]=(int)(rnd()%31)-15;
  assert(HLP_WorldContents(p)==PM_HullPointContents(&models[1].hulls[0],0,p));
 }
 puts("Water queries: live moving/rotating entities, groups, contents priority, link changes, overflow and restore suspension match upstream");
}
'''
            (out/'test.c').write_text(code)
            subprocess.run([os.environ.get('CC','cc'),'-std=gnu11','-O2','-fsanitize=address,undefined',
                            '-I'+str(ROOT/'src/halflife/platform'),str(out/'test.c'),'-lm','-o',str(out/'test')],check=True)
            subprocess.run([str(out/'test')],env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'},check=True)

if __name__=='__main__':unittest.main()
