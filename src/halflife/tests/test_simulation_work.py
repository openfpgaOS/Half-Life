"""Differential tests against the actual upstream collision/physics routines."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'tools'))
import physics_overlay
from test_trace_bounds import function


def native(code):
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp)
        (out / 'test.c').write_text(code)
        subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-O2',
                        '-fsanitize=address,undefined', str(out / 'test.c'),
                        '-lm', '-o', str(out / 'test')], check=True)
        subprocess.run([out / 'test'], check=True,
                       env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})


class SimulationWorkTests(unittest.TestCase):
    def test_visibility_leaf_cache(self):
        source = (ROOT / 'src/halflife/vendor/xash3d/engine/server/sv_world.c').read_text()
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef float vec3_t[3];
#define CONTENTS_SOLID -2
#define MODEL_QBSP2 1
#define MAX_ENT_LEAFS_32 24
#define MAX_ENT_LEAFS_16 48
#define MAX_ENT_LEAFS(ext) ((ext)?MAX_ENT_LEAFS_32:MAX_ENT_LEAFS_16)
#define FBitSet(a,b) ((a)&(b))
typedef struct {int axis;float dist;}plane_t;
typedef struct node_s {int contents,cluster;plane_t *plane;struct node_s *children[2];}mnode_t,mleaf_t;
typedef struct {mnode_t *nodes;int flags;}model_t;
typedef struct {int num_leafs,headnode;union {int leafnums32[24];short leafnums16[48];};
 struct {vec3_t absmin,absmax;}v;}edict_t;
#define node_child(n,i,m) ((n)->children[i])
static int side(const vec3_t a,const vec3_t b,const plane_t *p){
 return (b[p->axis]>=p->dist?1:0)|(a[p->axis]<p->dist?2:0);
}
#define BOX_ON_PLANE_SIDE(a,b,p) side(a,b,p)
'''
        code += function(source, 'static void SV_FindTouchedLeafs(') + '\n'
        code += (ROOT / 'src/halflife/xash/pocket_link_leafs.inc').read_text() + '\n'
        code += r'''
static uint32_t rng=197;
static unsigned rnd(void){return rng=rng*1664525u+1013904223u;}
int main(void){
 enum {N=255};mnode_t nodes[N];plane_t planes[N];model_t model={nodes,0};
 edict_t a,b;
 for(unsigned i=0;i<N;i++){
  nodes[i]=(mnode_t){i<127?0:(i%11==0?CONTENTS_SOLID:-1),(int)i,planes+i,{0}};
  planes[i]=(plane_t){i%3,(int)(rnd()%101)-50};
  if(i<127){nodes[i].children[0]=nodes+2*i+1;nodes[i].children[1]=nodes+2*i+2;}
 }
 unsigned hits=0,overflow=0;
 for(unsigned trial=0;trial<50000;trial++){
  if(trial%107==0){
   /* Reload a different map into exactly the same storage. */
   planes[rnd()%127].dist=(int)(rnd()%101)-50;
   memset(hlp_link_leafs,0,sizeof hlp_link_leafs);
  }
  model.flags=(trial/100)%2;
  memset(&a,(int)rnd(),sizeof a);a.num_leafs=0;a.headnode=-1;
  for(int k=0;k<3;k++){
   a.v.absmin[k]=(int)(rnd()%101)-50;a.v.absmax[k]=a.v.absmin[k]+rnd()%64;
   if(trial%3==0){a.v.absmin[k]=-100;a.v.absmax[k]=100;}
  }
  if(trial%71==0)a.v.absmin[0]=-0.0f;
  b=a;int x=-1,y=-1;
  SV_FindTouchedLeafs(&a,&model,nodes,&x);HLP_LinkLeafs(&b,&model,nodes,&y);
  assert(x==y&&!memcmp(&a,&b,sizeof a));
  if(a.num_leafs>MAX_ENT_LEAFS(model.flags))overflow++;
  /* Restored/followed entities can have arbitrary previous leaf arrays.
   * Only the prefix overwritten by the original query may be restored. */
  memset(a.leafnums32,(int)rnd(),sizeof a.leafnums32);b=a;
  a.num_leafs=b.num_leafs=0;x=y=-1;
  SV_FindTouchedLeafs(&a,&model,nodes,&x);HLP_LinkLeafs(&b,&model,nodes,&y);
  assert(x==y&&!memcmp(&a,&b,sizeof a));hits++;
  /* The helper must keep non-root/nonempty calls on the original path. */
  a.num_leafs=b.num_leafs=trial%5;x=y=trial%7;
  SV_FindTouchedLeafs(&a,&model,nodes+1,&x);HLP_LinkLeafs(&b,&model,nodes+1,&y);
  assert(x==y&&!memcmp(&a,&b,sizeof a));
 }
 assert(hits==50000&&overflow>10000);
 puts("Visibility leaves: 150000 exact queries including cache hits, map reloads, overflow and mutable entity tails");
}
'''
        native(code)

    def test_idle_step_water(self):
        server = ROOT / 'src/halflife/vendor/xash3d/engine/server'
        source = (server / 'sv_phys.c').read_text()
        changed = physics_overlay.physics_loop(source)
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <math.h>
#include <string.h>
#include <stdio.h>
typedef int qboolean;
typedef float vec3_t[3];
enum {FL_ONGROUND=1,FL_FLOAT=2,FL_FLY=4,FL_SWIM=8,FL_MONSTERCLIP=16,FL_KILLME=32};
enum {CONTENTS_EMPTY=-1,CONTENTS_WATER=-3,CONTENTS_CURRENT_0=-9,CONTENTS_CURRENT_DOWN=-14,CONTENTS_TRANSLUCENT=-15};
typedef struct edict_s {
 int free;
 struct {
  int flags,groupinfo,waterlevel,watertype,skin,health;
  float friction;
  vec3_t velocity,basevelocity,origin,mins,maxs,absmin,absmax,view_ofs;
  struct edict_s *groundentity;
 } v;
} edict_t;
typedef struct {int startsolid;float fraction;edict_t *ent;} trace_t;
static struct {float frametime;double time;} sv={0.04f,1};
static struct {int groupmask;} svs;
static struct {int force_retouch;} globals;
static struct {typeof(globals) *globals;} svgame={&globals};
static struct {float value;} sv_friction={1},sv_stopspeed={3};
static vec3_t current_table[6]={{1,0,0}};
static int wet,think,sounds,queries,calls;
#define GAME_EXPORT
#define FBitSet(x,y) ((x)&(y))
#define SetBits(x,y) ((x)|=(y))
#define VectorIsNull(x) (!(x)[0]&&!(x)[1]&&!(x)[2])
#define VectorMA(a,b,c,d) do{for(int j=0;j<3;j++)(d)[j]=(a)[j]+(b)*(c)[j];}while(0)
#define VectorAdd(a,b,c) VectorMA(a,1,b,c)
#define VectorSubtract(a,b,c) VectorMA(a,-1,b,c)
#define SV_CheckVelocity(e) ((void)0)
#define SV_WaterMove(e) ((void)0)
#define SV_CheckMover(e) 0
#define SV_Submerged(e) 0
#define SV_CheckBottom(e,f) 0
#define SV_AddGravity(e) ((e)->v.velocity[2]-=1)
#define SV_FlyMove(...) ((void)0)
#define SV_Move(...) ((trace_t){1,0,NULL})
#define SV_IsValidEdict(e) 1
#define SV_LinkEdict(...) (wet=!wet)
#define SV_Impact(...) (wet=!wet)
#define SV_FreeEdict(e) ((e)->free=1)
#define SoundList_GetRandom(x) "sound"
#define SV_StartSound(...) (sounds++)
static int SV_TruePointContents(const vec3_t p){
 queries++;return !wet?CONTENTS_EMPTY:wet==2?CONTENTS_CURRENT_0:CONTENTS_WATER;
}
static int SV_TryThink(edict_t *e,float step,double time){
 calls++;if(!think)return 0;
 wet=!wet;e->v.groupinfo++;e->v.velocity[2]=8;
 if(think==2)e->v.flags|=FL_KILLME;
 if(think==3)e->free=1;
 return 1;
}
'''
        code += function((server / 'sv_world.c').read_text(), 'int GAME_EXPORT SV_PointContents(') + '\n'
        for sig in ('static qboolean SV_CheckWater(', 'static void SV_CheckWaterTransition('):
            code += function(source, sig) + '\n'
        code += function(source, 'static qboolean SV_RunThink(') + '\n'
        code += function(changed, 'static qboolean HLP_ContinueAfterThink(') + '\n'
        for name, text in (('reference', source), ('optimized', changed)):
            code += function(text, 'static void SV_Physics_Step(').replace('SV_Physics_Step', name) + '\n'
        native(code + r'''
int main(void){
 unsigned saved=0,total=0;
 for(int flags=0;flags<64;flags++)
 for(int move=0;move<3;move++)
 for(int t=0;t<4;t++)
 for(int w=0;w<3;w++)
 for(int force=0;force<2;force++){
  edict_t a={0};a.v.flags=flags;a.v.absmax[2]=12;a.v.groupinfo=23;
  a.v.velocity[0]=move==1;a.v.basevelocity[0]=move==2;
  edict_t b=a;
  globals.force_retouch=force;think=t;wet=w;calls=sounds=queries=svs.groupmask=0;
  reference(&a);
  int q=queries,c=calls,s=sounds,g=svs.groupmask,v=wet;
  wet=w;calls=sounds=queries=svs.groupmask=0;
  optimized(&b);
  assert(!memcmp(&a,&b,sizeof a)&&v==wet&&c==calls&&s==sounds&&g==svs.groupmask);
  int skip=(flags&FL_ONGROUND)&&!(flags&FL_KILLME)&&!move&&!t&&!w&&!force;
  assert(q-queries==skip);saved+=skip;total++;
 }
 assert(saved>0);
 printf("Step water: %u combinations, %u idle duplicate queries avoided\n",total,saved);
}
''')

    def test_live_physics_iteration(self):
        source = (ROOT / 'src/halflife/vendor/xash3d/engine/server/sv_phys.c').read_text()
        changed = physics_overlay.physics_loop(source)
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct {int free,id;}edict_t;
static edict_t pool[2][64];
static struct {double time;unsigned framecount;}sv;
static struct {float time,force_retouch;}globals;
static struct {int max_edicts;}gameinfo;
#define GI (&gameinfo)
static struct {int maxclients;}svs;
static struct {int numEntities;edict_t *edicts;typeof(globals) *globals;
 struct {void (*pfnStartFrame)(void);}dllFuncs;
 struct {void (*SV_EndFrame)(void);}physFuncs;}svgame;
static uint32_t rng,events;
static unsigned calls,lights,checks;
static uint32_t rnd(void){return rng=rng*1664525u+1013904223u;}
static edict_t *SV_EdictNum(int n){return n>=0&&n<GI->max_edicts?svgame.edicts+n:0;}
static int SV_IsValidEdict(edict_t *e){
 if(!e)return 0;int n=e-svgame.edicts;
 return n>=0&&n<GI->max_edicts&&!e->free;
}
static void SV_CheckAllEnts(void){checks++;}
static void SV_RunLightStyles(void){lights++;}
static void event(void){events=events*31+rnd();}
static void SV_Physics_Entity(edict_t *e){
 calls++;events=events*31+e->id;
 if(rnd()%11==0)svgame.numEntities=rnd()%81;
 if(rnd()%17==0)GI->max_edicts=rnd()%65;
 if(rnd()%13==0)svgame.edicts=pool[rnd()%2];
 if(rnd()%7==0)svgame.edicts[rnd()%64].free^=1;
 if(rnd()%19==0)svs.maxclients=rnd()%9;
}
'''
        for name, text in (('reference', source), ('optimized', changed)):
            code += function(text, 'void SV_Physics( void )').replace(
                'void SV_Physics(', 'void '+name+'(') + '\n'
        code += r'''
static void reset(unsigned seed){
 rng=seed;events=calls=lights=checks=0;sv.time=1234.5;sv.framecount=5;
 globals.time=0;globals.force_retouch=seed%3;
 svgame.edicts=pool[0];svgame.numEntities=seed%81;svgame.globals=&globals;
 svgame.dllFuncs.pfnStartFrame=event;svgame.physFuncs.SV_EndFrame=seed%2?event:0;
 GI->max_edicts=seed%65;svs.maxclients=seed%8;
 for(unsigned i=0;i<2;i++)for(unsigned j=0;j<64;j++){
  pool[i][j].id=i*64+j;pool[i][j].free=rnd()%7==0;
 }
}
int main(void){
 for(unsigned i=1;i<=20000;i++){
  reset(i);reference();
  uint32_t state=rng,order=events;unsigned count=calls;
  edict_t saved[2][64];memcpy(saved,pool,sizeof saved);
  int number=svgame.numEntities,limit=GI->max_edicts,clients=svs.maxclients;
  reset(i);optimized();
  assert(state==rng&&order==events&&count==calls&&!memcmp(saved,pool,sizeof saved));
  assert(number==svgame.numEntities&&limit==GI->max_edicts&&clients==svs.maxclients);
  assert(sv.framecount==6&&lights==1&&checks==1&&globals.time==1234.5f);
  assert(globals.force_retouch==(i%3?i%3-1:0));
 }
 puts("Physics iteration: 20000 exact callback sequences with live entity creation, removal and pool changes");
}
'''
        native(code)

    def test_entity_clip_callback_order(self):
        source = (ROOT / 'src/halflife/vendor/xash3d/engine/server/sv_world.c').read_text()
        changed = physics_overlay.clip_entity(source)
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <setjmp.h>
typedef float vec3_t[3];typedef int qboolean;
enum {SOLID_NOT,SOLID_TRIGGER,SOLID_BBOX,SOLID_SLIDEBOX,SOLID_BSP,SOLID_CUSTOM,SOLID_PORTAL};
enum {FL_MONSTERCLIP=1,FL_WORLDBRUSH=2,FL_CLIENT=4,FL_FAKECLIENT=8,FL_MONSTER=16};
enum {MOVE_NOMONSTERS=1,MOVETYPE_PUSHSTEP=2,mod_brush=1,kRenderNormal=0};
typedef struct edict_s {int free;struct {int solid,flags,movetype,modelindex,rendermode,groupinfo;
 vec3_t absmin,absmax,size;struct edict_s *owner;}v;}edict_t;
typedef struct {int type;}model_t;
typedef struct {int allsolid,startsolid;float fraction;unsigned value;}trace_t;
typedef struct {edict_t *passedict;int monsterclip,type,ignoretrans;
 vec3_t boxmins,boxmaxs,start,end,mins,maxs,mins2,maxs2;trace_t trace;}moveclip_t;
static struct {struct {int (*pfnShouldCollide)(edict_t *,edict_t *);}dllFuncs2;}svgame;
static edict_t entities[4];static model_t models[3];
static unsigned events,mode;static jmp_buf error_jump;
#define FBitSet(a,b) ((a)&(b))
#define VectorIsNull(a) (!(a)[0]&&!(a)[1]&&!(a)[2])
#define Host_Error(...) longjmp(error_jump,1)
static int SV_IsValidEdict(edict_t *e){return e&&!e->free;}
static int SV_CheckGroupTrace(edict_t *a,edict_t *b){return !(a->v.groupinfo&b->v.groupinfo);}
static int BoundsIntersect(const vec3_t a,const vec3_t b,const vec3_t c,const vec3_t d){
 for(int k=0;k<3;k++)if(a[k]>d[k]||b[k]<c[k])return 0;return 1;
}
static model_t *SV_ModelHandle(int i){return i>=0&&i<3?models+i:0;}
static int SV_CheckSphereIntersection(edict_t *e,const vec3_t a,const vec3_t b){
 (void)e;(void)a;(void)b;return mode%3!=0;
}
static int filter(edict_t *e,edict_t *p){
 events=events*31+1;
 if(mode%7==0){e->v.absmin[0]=-1;e->v.absmax[0]=1;}
 if(mode%11==0)e->v.solid=SOLID_CUSTOM;
 if(p&&mode%13==0)p->free=1;
 return mode%5!=0;
}
static void SV_PortalCSG(edict_t *e,const vec3_t lo,const vec3_t hi,
                         const vec3_t a,const vec3_t b,trace_t *t){
 (void)e;(void)lo;(void)hi;(void)a;(void)b;events=events*31+2;t->value++;
}
static void SV_ClipMoveToEntity(edict_t *e,const vec3_t a,const vec3_t lo,
                                const vec3_t hi,const vec3_t b,trace_t *t){
 (void)a;(void)b;events=events*31+3;
 *t=(trace_t){0,mode%2,0.5f,e->v.solid+(unsigned)(lo[0]+hi[0]+100)};
}
static void SV_CustomClipMoveToEntity(edict_t *e,const vec3_t a,const vec3_t lo,
                                      const vec3_t hi,const vec3_t b,trace_t *t){
 events=events*31+4;SV_ClipMoveToEntity(e,a,lo,hi,b,t);
}
static trace_t World_CombineTraces(trace_t *a,trace_t *b,edict_t *e){
 (void)e;events=events*31+5;trace_t t=*b;t.value+=a->value;return t;
}
'''
        for name, text in (('reference', source), ('optimized', changed)):
            code += function(text, 'static qboolean SV_ClipToEntity(').replace(
                'SV_ClipToEntity(', name+'(') + '\n'
        code += r'''
static uint32_t rng=197;
static unsigned rnd(void){return rng=rng*1664525u+1013904223u;}
int main(void){
 models[1].type=mod_brush;
 for(mode=0;mode<100000;mode++){
  memset(entities,0,sizeof entities);
  for(int i=0;i<4;i++){
   edict_t *e=entities+i;
   e->v.solid=rnd()%7;e->v.flags=rnd()%32;e->v.movetype=rnd()%4;
   e->v.modelindex=rnd()%5;e->v.rendermode=rnd()%3;e->v.groupinfo=rnd()%4;
   e->v.owner=entities+rnd()%4;e->free=rnd()%5==0;
   for(int k=0;k<3;k++){
    e->v.absmin[k]=(int)(rnd()%21)-10;e->v.absmax[k]=e->v.absmin[k]+5;
    e->v.size[k]=mode%17==0?0:1;
   }
  }
  moveclip_t a={0},b;
  a.passedict=mode%3==0?0:entities+rnd()%4;a.monsterclip=rnd()%2;
  a.type=rnd()%3;a.ignoretrans=rnd()%2;a.trace.allsolid=mode%2;
  a.trace.fraction=1;a.mins2[0]=2;a.maxs2[0]=3;
  for(int k=0;k<3;k++){a.boxmins[k]=-1;a.boxmaxs[k]=1;}
  b=a;edict_t saved[4];memcpy(saved,entities,sizeof saved);
  svgame.dllFuncs2.pfnShouldCollide=mode%2?filter:0;
  volatile int r=-1,s=-1;
  events=0;if(!setjmp(error_jump))r=reference(entities,&a);
  unsigned order=events;edict_t result[4];memcpy(result,entities,sizeof result);
  memcpy(entities,saved,sizeof saved);events=0;
  if(!setjmp(error_jump))s=optimized(entities,&b);
  assert(r==s&&order==events&&!memcmp(result,entities,sizeof result));
  assert(!memcmp(&a,&b,sizeof a));
 }
 puts("Entity clipping: 100000 exact traces and callback/error sequences with live filter mutations");
}
'''
        native(code)


if __name__ == '__main__':
    unittest.main()
