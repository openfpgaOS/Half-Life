"""Compare the monster trace fast paths with Xash's own code.

1. The MOVE_NOMONSTERS entity pass over member lists (pocket_blockers.inc)
   against the unmodified SV_ClipToLinks/SV_ClipToEntity walk, while edicts
   relink, change solid/movetype through the write barriers, change bounds
   and turn into stale SOLID_TRIGGER entries.
2. The world trace memo (pocket_world_trace.inc) against direct world
   traces, across world edict changes, generations and odd results.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[3]
sys.path.insert(0,str(ROOT/'tools'))
from build_xash import configure
from physics_overlay import BLOCK_MEMBER

def function(text,signature):
    start=text.index(signature)
    end=text.index('\n}',start)+2
    return text[start:end]

COMMON=r'''
#include <assert.h>
#include <setjmp.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include "entity_index.h"
typedef int qboolean;
#define true 1
#define false 0
typedef float vec3_t[3];
enum {SOLID_NOT,SOLID_TRIGGER,SOLID_BBOX,SOLID_SLIDEBOX,SOLID_BSP,SOLID_CUSTOM,SOLID_PORTAL};
enum {MOVETYPE_NONE=0,MOVETYPE_STEP=4,MOVETYPE_PUSH=7,MOVETYPE_PUSHSTEP=13};
enum {MOVE_NORMAL=0,MOVE_NOMONSTERS=1,MOVE_MISSILE=2};
enum {mod_brush=1,mod_studio=3,kRenderNormal=0};
#define FL_CLIENT (1U<<3)
#define FL_MONSTER (1U<<5)
#define FL_FAKECLIENT (1U<<13)
#define FL_MONSTERCLIP (1U<<23)
#define FL_WORLDBRUSH (1U<<25)
#define FBitSet(a,b) ((a)&(b))
#define VectorIsNull(a) (!(a)[0]&&!(a)[1]&&!(a)[2])
typedef struct link_s {struct link_s *next,*prev;} link_t;
typedef struct edict_s edict_t;
typedef struct {int solid,movetype,flags,groupinfo,modelindex,rendermode,skin;vec3_t absmin,absmax,size,origin,angles,mins,maxs;edict_t *owner;} entvars_t;
struct edict_s {int free;entvars_t v;link_t area;};
typedef struct {qboolean allsolid,startsolid,inopen,inwater;float fraction;vec3_t endpos;struct {vec3_t normal;float dist;} plane;edict_t *ent;int hitgroup;} __attribute__((packed,aligned(4))) trace_t;
typedef struct {int type;} model_t;
'''

class MonsterTraceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory=tempfile.TemporaryDirectory()
        out=Path(cls.directory.name)
        configure(ROOT/'src/halflife/vendor/xash3d',out/'port','gpu')
        cls.out=out
        cls.original=(ROOT/'src/halflife/vendor/xash3d/engine/server/sv_world.c').read_text()
        cls.changed=(out/'port/overlay/engine/server/sv_world.c').read_text()

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def run_c(self,name,code):
        (self.out/(name+'.c')).write_text(code)
        subprocess.run([os.environ.get('CC','cc'),'-std=gnu11','-O2','-fsanitize=address,undefined',
                        '-I'+str(ROOT/'src/halflife/platform'),str(self.out/(name+'.c')),'-lm','-o',str(self.out/name)],check=True)
        subprocess.run([str(self.out/name)],env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'},check=True)

    def test_nomonster_entity_pass(self):
        code=COMMON+r'''
#define AREA_NODES 32
#include "memo_storage.h"
hlp_trace_memo_t *hlp_trace_memo;unsigned hlp_trace_memo_serial;static hlp_trace_memo_t trace_memo;
typedef struct area_s {int axis;float dist;struct area_s *children[2];link_t solid_edicts;} areanode_t;
typedef struct moveclip_s {vec3_t boxmins,boxmaxs;float *mins,*maxs;vec3_t mins2,maxs2;const float *start,*end;
 edict_t *passedict;trace_t trace;int type;qboolean ignoretrans,monsterclip;} moveclip_t;
#define ENTITIES 140
static edict_t edicts[ENTITIES];
static struct {edict_t *edicts;struct {qboolean (*pfnShouldCollide)(edict_t *,edict_t *);} dllFuncs2;} svgame={edicts};
static struct {int max_edicts;} game_info={ENTITIES},*GI=&game_info;
static struct {int groupop;} svs;
static areanode_t sv_areanodes[AREA_NODES];
static int sv_numareanodes;
static model_t models[3]={{0},{mod_brush},{mod_studio}};
static int suspended,host_errors;static jmp_buf on_error;
int HLP_EntityIndexSuspended(void){return suspended;}
void HLP_PhysicsChanged(void){}
void HLP_PusherFieldChanged(const void *p){(void)p;}
void HLP_ScheduleFieldChanged(const void *p){(void)p;}
void HLP_BlockersBoundsChanged(const void *);
void HLP_SpatialFieldChanged(const void *p){HLP_BlockersBoundsChanged(p);}
#define Host_Error(...) do{host_errors++;longjmp(on_error,1);}while(0)
#define EDICT_FROM_AREA(p) ((edict_t *)((char *)(p)-offsetof(edict_t,area)))
#define SV_IsValidEdict(e) ((e)&&!(e)->free)
static qboolean SV_CheckGroupOp(int op,int a,int b){return op?!(a&b):!!(a&b);}
static qboolean SV_CheckGroupTrace(const edict_t *a,const edict_t *b){
 return a->v.groupinfo&&b->v.groupinfo?SV_CheckGroupOp(svs.groupop,a->v.groupinfo,b->v.groupinfo):true;}
static model_t *SV_ModelHandle(int n){return n>0&&n<3?models+n:NULL;}
static qboolean BoundsIntersect(const vec3_t a,const vec3_t b,const vec3_t c,const vec3_t d){
 for(int i=0;i<3;i++)if(a[i]>d[i]||b[i]<c[i])return false;return true;}
static qboolean SV_CheckSphereIntersection(edict_t *e,const vec3_t s,const vec3_t t){(void)s;(void)t;return e->v.skin!=3;}
static void SV_PortalCSG(edict_t *p,const vec3_t a,const vec3_t b,const vec3_t c,const vec3_t d,trace_t *t){(void)p;(void)a;(void)b;(void)c;(void)d;(void)t;}
static unsigned clips;
/* A deterministic stand-in for the exact hull clip of one entity. */
static void SV_ClipMoveToEntity(edict_t *e,const vec3_t s,float *mins,float *maxs,const vec3_t t,trace_t *trace){
 (void)mins;(void)maxs;clips++;memset(trace,0,sizeof *trace);trace->fraction=1;memcpy(trace->endpos,t,sizeof(vec3_t));
 unsigned id=e-edicts,h=id*2654435761u^(unsigned)(s[0]*7+t[1]*13);
 if(h%5==0){trace->fraction=(h>>8)%4*0.25f;trace->plane.normal[h%3]=1;}
 if(h%23==0)trace->startsolid=1;
 if(h%61==0){trace->allsolid=trace->startsolid=1;trace->fraction=0;}
 if(trace->fraction<1||trace->startsolid)trace->ent=e;
}
static void SV_CustomClipMoveToEntity(edict_t *e,const vec3_t s,float *mins,float *maxs,const vec3_t t,trace_t *trace){SV_ClipMoveToEntity(e,s,mins,maxs,t,trace);}
'''
        code+=function((ROOT/'src/halflife/vendor/xash3d/engine/common/world.h').read_text(),'static inline trace_t World_CombineTraces(')+'\n'
        for name,text in (('reference',self.original),('changed',self.changed)):
            entity=function(text,'static qboolean SV_ClipToEntity(').replace('SV_ClipToEntity(',name+'_ClipToEntity(')
            links=function(text,'static void SV_ClipToLinks(').replace('SV_ClipToLinks(',name+'_ClipToLinks(').replace('SV_ClipToEntity(',name+'_ClipToEntity(')
            code+=entity+'\n'+links+'\n'
        code+='#define SV_ClipToEntity changed_ClipToEntity\n#define SV_ClipToLinks changed_ClipToLinks\n'
        code+='#undef HLP_BLOCK_VERIFY\n#define HLP_BLOCK_VERIFY 0\n'+(ROOT/'src/halflife/xash/pocket_blockers.inc').read_text()+'\n'
        code+='static void RemoveLink(link_t *p){p->prev->next=p->next;p->next->prev=p->prev;}\n'
        code+=function(self.changed,'void SV_UnlinkEdict(')+'\n'
        code+='static int is_member(const edict_t *ent){return '+BLOCK_MEMBER+';}\n'
        code+=r'''
static uint32_t state=197;
static unsigned rnd(void){state=state*1664525u+1013904223u;return state>>8;}
static float coord(void){return (int)(rnd()%129)-64;}
static void link_in(edict_t *ent){
 SV_UnlinkEdict(ent);
 hlp_block_link_ent=ent;
 for(int k=0;k<3;k++){float a=coord(),b=coord();HLP_SPATIAL_WRITE(&ent->v.absmin[k],=,a<b?a:b);HLP_SPATIAL_WRITE(&ent->v.absmax[k],=,a<b?b:a);}
 hlp_block_link_ent=NULL;
 if(ent->v.solid==SOLID_NOT&&rnd()%2)return;
 areanode_t *node=sv_areanodes;
 while(node->axis!=-1){
  if(ent->v.absmin[node->axis]>node->dist)node=node->children[0];
  else if(ent->v.absmax[node->axis]<node->dist)node=node->children[1];
  else break;
 }
 if(ent->v.solid!=SOLID_TRIGGER&&ent->v.solid!=SOLID_PORTAL&&is_member(ent))HLP_BlockersChanged();
 if(ent->v.solid==SOLID_TRIGGER||ent->v.solid==SOLID_PORTAL)return; /* other lists */
 link_t *head=&node->solid_edicts,*p=&ent->area;
 p->prev=head->prev;p->next=head;head->prev->next=p;head->prev=p;
}
static areanode_t *create(int depth,float lo,float hi){
 areanode_t *n=&sv_areanodes[sv_numareanodes++];
 n->solid_edicts.next=n->solid_edicts.prev=&n->solid_edicts;
 if(depth==2){n->axis=-1;return n;}
 n->axis=depth%2;n->dist=(lo+hi)*0.5f;
 n->children[0]=create(depth+1,n->dist,hi);n->children[1]=create(depth+1,lo,n->dist);
 return n;
}
static const int solids[]={SOLID_NOT,SOLID_BBOX,SOLID_SLIDEBOX,SOLID_BSP,SOLID_CUSTOM,SOLID_BSP};
static const int movetypes[]={MOVETYPE_NONE,MOVETYPE_STEP,MOVETYPE_PUSH,MOVETYPE_PUSHSTEP,MOVETYPE_STEP};
int main(void){
 hlp_trace_memo=&trace_memo;hlp_trace_memo_serial++;
 create(0,-64,64);HLP_BlockersChanged();
 for(int i=1;i<ENTITIES;i++){
  edict_t *e=edicts+i;e->v.solid=solids[rnd()%6];e->v.movetype=movetypes[rnd()%5];
  e->v.modelindex=rnd()%3;e->v.size[0]=rnd()%4?16:0;
  link_in(e);
 }
 unsigned compared=0,fast=0,off=0;
 for(unsigned trial=0;trial<300000;trial++){
  edict_t *e=edicts+1+rnd()%(ENTITIES-1);
  switch(rnd()%10){
  case 0:HLP_PHYSICS_STORE(&e->v.solid,solids[rnd()%6]);break;
  case 1:HLP_MOVETYPE_STORE(&e->v.movetype,movetypes[rnd()%5]);break;
  case 2:link_in(e);break;
  case 3:if(rnd()%4==0)SV_UnlinkEdict(e);break;
  case 4:{int k=rnd()%3;HLP_SPATIAL_WRITE(&e->v.absmax[k],+=,(int)(rnd()%5)-2);}break;
  case 5:e->v.flags=(rnd()%3?0:FL_MONSTERCLIP)|(rnd()%3?0:FL_MONSTER)|(rnd()%9?0:FL_WORLDBRUSH);
         e->v.groupinfo=rnd()%4?0:rnd()%4;e->v.rendermode=rnd()%5==0;e->v.skin=rnd()%4;
         e->v.owner=rnd()%9?NULL:edicts+1+rnd()%(ENTITIES-1);break;
  case 6:if(rnd()%500==0)HLP_PHYSICS_STORE(&e->v.solid,SOLID_TRIGGER);break; /* stale trigger */
  case 7:if(rnd()%300==0){suspended=1;HLP_EntityIndexInvalidate_stub:;}break;
  case 8:if(suspended&&rnd()%3==0){suspended=0;HLP_BlockersChanged();}break;
  case 9:if(!hlp_trace_memo||rnd()%200==0){memset(&trace_memo,0,sizeof trace_memo);hlp_trace_memo=rnd()%2?&trace_memo:NULL;hlp_trace_memo_serial++;}break;
  default:break;
  }
  vec3_t start,end,mins={0,0,0},maxs={0,0,0};
  for(int k=0;k<3;k++){start[k]=coord();end[k]=rnd()%3?start[k]+((int)(rnd()%41)-20):coord();}
  moveclip_t a;memset(&a,0,sizeof a);
  a.start=start;a.end=end;a.mins=mins;a.maxs=maxs;a.type=rnd()%5?MOVE_NOMONSTERS:MOVE_NORMAL;
  a.ignoretrans=rnd()%2;a.monsterclip=rnd()%2;
  a.passedict=edicts+rnd()%ENTITIES;svs.groupop=rnd()%2;
  a.trace.fraction=1;memcpy(a.trace.endpos,end,sizeof end);a.trace.startsolid=rnd()%17==0;
  for(int k=0;k<3;k++){a.boxmins[k]=(start[k]<end[k]?start[k]:end[k])-1;a.boxmaxs[k]=(start[k]<end[k]?end[k]:start[k])+1;}
  moveclip_t b=a;
  int stale=0;
  for(int n=0;n<sv_numareanodes;n++)for(link_t *l=sv_areanodes[n].solid_edicts.next;l!=&sv_areanodes[n].solid_edicts;l=l->next)
   stale|=EDICT_FROM_AREA(l)->v.solid==SOLID_TRIGGER;
  int reference_error=0;
  if(setjmp(on_error))reference_error=1;else reference_ClipToLinks(sv_areanodes,&a);
  int done=hlp_block_clip(&b);
  if(!done){off++;continue;}
  assert(!stale&&!reference_error&&b.type==MOVE_NOMONSTERS&&!suspended);
  fast++;compared++;
  assert(!memcmp(&a.trace,&b.trace,sizeof a.trace));
 }
 assert(fast>100000&&off>1000);
 printf("NOMONSTERS entity pass: %u fast walks match upstream (%u on the upstream path)\n",fast,off);
}
'''
        code=code.replace('HLP_EntityIndexInvalidate_stub:;','HLP_BlockersChanged();')
        self.run_c('blockers',code)

    def test_world_trace_memo(self):
        code=COMMON+r'''
#define MAX_MODELS 8
#define QBSP2_VERSION 2
#include "memo_storage.h"
hlp_trace_memo_t *hlp_trace_memo;unsigned hlp_trace_memo_serial;
static edict_t edicts[4];
static struct {edict_t *edicts;struct {void *SV_HullForBsp;} physFuncs;} svgame={edicts};
static struct {int flags;} world;
static struct {unsigned features;int framecount;} host;
static model_t brush={mod_brush},other={mod_brush};
static struct {model_t *models[MAX_MODELS];} sv={{NULL,&brush,&other}};
static unsigned walks;
/* A deterministic stand-in for the world hull walk: depends on everything
 * the real one reads. Odd results exercise the store conditions. */
static void SV_ClipMoveToEntity(edict_t *e,const vec3_t s,float *mins,float *maxs,const vec3_t t,trace_t *trace){
 walks++;memset(trace,0,sizeof *trace);trace->allsolid=1;trace->fraction=1;memcpy(trace->endpos,t,sizeof(vec3_t));
 uint32_t h=2166136261u;const float *in[5]={s,t,mins,maxs,e->v.origin};
 for(int i=0;i<5;i++)for(int k=0;k<3;k++){uint32_t w;memcpy(&w,&in[i][k],4);h=(h^w)*16777619u;}
 h^=e->v.modelindex*31u^e->v.solid*7u^e->v.movetype^(uint32_t)world.flags*3u^host.features*5u;
 uint32_t w;memcpy(&w,&e->v.angles[1],4);h^=w;
 trace->allsolid=h%11==0;trace->startsolid=trace->allsolid||h%7==0;trace->inopen=h>>3&1;trace->inwater=h>>4&1;
 if(h%3){trace->fraction=(h>>5)%1000*0.001f;for(int k=0;k<3;k++)trace->endpos[k]=s[k]+trace->fraction*(t[k]-s[k]);
  trace->plane.normal[h%3]=h&64?1:-1;trace->plane.dist=(h>>9)%100;}
 if(h%97==0)trace->inwater=2;          /* not 0/1: must not be stored */
 if(h%89==0)trace->hitgroup=1;         /* must not be stored */
 if(trace->fraction<1.0f||trace->startsolid)trace->ent=e;
 if(h%83==0)trace->ent=edicts+2;       /* another ent: must not be stored */
}
'''
        code+='#define HLP_WTRACE_VERIFY 0\n'+(ROOT/'src/halflife/xash/pocket_world_trace.inc').read_text()+'\n'
        code+=r'''
static uint32_t state=197;
static unsigned rnd(void){state=state*1664525u+1013904223u;return state>>8;}
static hlp_trace_memo_t storage;
int main(void){
 edict_t *w=edicts;w->v.solid=SOLID_BSP;w->v.movetype=MOVETYPE_PUSH;w->v.modelindex=1;
 vec3_t pool[8][2];
 for(int i=0;i<8;i++)for(int j=0;j<2;j++)for(int k=0;k<3;k++)pool[i][j][k]=(int)(rnd()%2001)-1000+(rnd()%4)*0.25f;
 vec3_t boxes[11][2]={{{0}}};
 for(int i=1;i<11;i++)for(int k=0;k<3;k++){boxes[i][0][k]=-(float)(rnd()%40);boxes[i][1][k]=(float)(rnd()%40);}
 unsigned hits=0,lookups=0;
 for(unsigned trial=0;trial<400000;trial++){
  switch(rnd()%2000){
  case 0:hlp_trace_memo=NULL;break;
  case 1:memset(&storage,0,sizeof storage);hlp_trace_memo=&storage;break;
  case 2:w->v.origin[rnd()%3]=(rnd()%3)*0.5f;break;
  case 3:w->v.angles[1]=(rnd()%2)*90.0f;break;
  case 4:w->v.modelindex=1+rnd()%2;break;
  case 5:sv.models[1]=rnd()%2?&brush:&other;break;
  case 6:world.flags=rnd()%2;break;
  case 7:host.features=rnd()%2;break;
  case 8:HLP_WorldTraceReset();break;
  case 9:w->v.solid=rnd()%3?SOLID_BSP:SOLID_BBOX;break;
  case 10:svgame.physFuncs.SV_HullForBsp=rnd()%2?(void *)w:NULL;break;
  default:break;
  }
  if(trial==10||(!hlp_trace_memo&&rnd()%50==0)){memset(&storage,0,sizeof storage);hlp_trace_memo=&storage;}
  if(svgame.physFuncs.SV_HullForBsp&&rnd()%50==0)svgame.physFuncs.SV_HullForBsp=NULL;
  if(rnd()%100==0){ /* back to the usual world */
   memset(w->v.origin,0,sizeof w->v.origin);memset(w->v.angles,0,sizeof w->v.angles);
   w->v.modelindex=1;sv.models[1]=&brush;world.flags=0;host.features=0;w->v.solid=SOLID_BSP;
  }
  const float *s=pool[rnd()%8][0],*t=pool[rnd()%8][1];
  int b=rnd()%11;float *mins=boxes[b][0],*maxs=boxes[b][1];
  trace_t memo,direct;memset(&memo,0x55,sizeof memo);
  unsigned before=walks;
  HLP_WorldTrace(w,s,mins,maxs,t,&memo);
  lookups++;hits+=walks==before;
  SV_ClipMoveToEntity(w,s,mins,maxs,t,&direct);
  assert(!memcmp(&memo,&direct,sizeof memo));
 }
 assert(hits>lookups/8);
 printf("World trace memo: %u of %u traces served, all identical to the walk\n",hits,lookups);
}
'''
        self.run_c('world_trace',code)

if __name__=='__main__':unittest.main()
