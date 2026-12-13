"""Differential checks for mutable spatial queries and ordered scheduling."""
from pathlib import Path
import unittest
from test_simulation_work import native
from test_trace_bounds import function
from entity_index import instrument

ROOT=Path(__file__).resolve().parents[3]

COMMON=r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
typedef float vec3_t[3];
enum {MOVETYPE_NONE=0,MOVETYPE_NOCLIP,MOVETYPE_FOLLOW,MOVETYPE_COMPOUND,MOVETYPE_STEP,MOVETYPE_PUSHSTEP,MOVETYPE_FLY,MOVETYPE_TOSS,MOVETYPE_BOUNCE,MOVETYPE_FLYMISSILE,MOVETYPE_BOUNCEMISSILE,MOVETYPE_PUSH,MOVETYPE_WALK};
enum {FL_ONGROUND=1,FL_BASEVELOCITY=2,FL_KILLME=4,FL_MONSTER=8,FL_CLIENT=16,ss_active=1};
typedef struct {int free;struct {vec3_t absmin,absmax,basevelocity,velocity;int flags,movetype;float nextthink;}v;}edict_t;
static edict_t pool[2][8193];
static struct {float force_retouch,time;}globals;
static struct {edict_t *edicts;int numEntities;typeof(globals)*globals;struct {int (*SV_PhysicsEntity)(edict_t *);}physFuncs;struct {void (*pfnThink)(edict_t *);}dllFuncs;}svgame;
static struct {double time;float frametime;int state;}sv;
typedef struct {float value;}convar_t;
static convar_t cv={1};
static convar_t *Cvar_Get(const char*a,const char*b,int c,const char*d){return &cv;}
static convar_t *Cvar_FindVar(const char *name){return NULL;}
static unsigned allocations;static int no_memory;
void *hlp_zone_algorithm_malloc(size_t size){allocations++;return no_memory?NULL:malloc(size);}
void hlp_zone_free(void *p){free(p);}
static int suspended;
static int HLP_EntityIndexSuspended(void){return suspended;}
#define VectorIsNull(a) ((a)[0]==0&&(a)[1]==0&&(a)[2]==0)
static uint32_t seed=197;
static uint32_t rnd(void){return seed=seed*1664525u+1013904223u;}
'''

class AlgorithmIndexes(unittest.TestCase):
    def test_generated_store_semantics(self):
        body=r'''
static void update(void){
 if(mode&1)entities[cursor++].flags |= rhs();else entities[cursor++].flags &= ~rhs();
 entities[cursor++].nextthink += (float)rhs();
 entities[cursor++].basevelocity[1] = (float)rhs();
 entities[cursor++].absmin[2] = (float)rhs();
 SetBits(entities[cursor++].flags, rhs());
 ClearBits(entities[cursor++].flags, rhs());
}
'''
        code=r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
struct ent {int flags;float nextthink,basevelocity[3],absmin[3];};
static struct ent entities[6],saved[6];
static unsigned cursor,calls,mode,barriers;
static int rhs(void){return ++calls*17;}
static int reentrant(void){entities[0].flags=17;entities[0].nextthink=9;return 0;}
#define SetBits(a,b) ((a)|=(b))
#define ClearBits(a,b) ((a)&=~(b))
void HLP_ScheduleFieldChanged(const void *p){assert(p);barriers++;}
void HLP_SpatialFieldChanged(const void *p){assert(p);barriers++;}
void HLP_EntityFlagsChanged(const void *p,unsigned changed){assert(p&&changed);barriers++;}
'''+(ROOT/'src/halflife/platform/entity_index.h').read_text()+'\n'
        code+=body.replace('update','reference')+instrument(body).replace('update','generated')
        code+=r'''
int main(void){
 for(mode=0;mode<10000;mode++){
  memset(entities,mode,sizeof entities);cursor=calls=0;reference();memcpy(saved,entities,sizeof saved);
  unsigned want_cursor=cursor,want_calls=calls;
  memset(entities,mode,sizeof entities);cursor=calls=barriers=0;generated();
  assert(cursor==want_cursor&&calls==want_calls&&!memcmp(saved,entities,sizeof saved));assert(barriers>=3);
 }
 memset(entities,0,sizeof entities);barriers=0;
 HLP_FLAGS_WRITE(&entities[0].flags,=,reentrant());assert(barriers==1&&entities[0].flags==0);
 entities[0].nextthink=0;HLP_THINK_WRITE(&entities[0].nextthink,=,reentrant());assert(barriers==2&&entities[0].nextthink==0);
 puts("Generated stores: 10000 exact lvalue/RHS evaluations, compound assignments and branches");
}
'''
        native(code)

    def test_packet_scan_cache(self):
        # The per-frame edict scans with the cache must make the same calls
        # and stores as the full scans, under generated stores, zeroing,
        # bulk rewrites, pool switches and the cvar modes.
        body=r"""
static void mutate(void){
 edict_t *e=svgame.edicts+rnd()%svgame.numEntities;
 switch(rnd()%9){
 case 0:e->v.effects |= EF_NODRAW;break;
 case 1:e->v.effects &= ~EF_NODRAW;break;
 case 2:e->v.modelindex = rnd()%3;break;
 case 3:SetBits( e->v.effects, EF_MUZZLEFLASH );break;
 case 4:ClearBits( e->v.effects, EF_NOINTERP|EF_NODRAW );break;
 case 5:e->v.effects = rnd()%256;break;
 case 6:e->v.effects ^= EF_MERGE_VISIBILITY;break;
 case 7:memset(e,0,sizeof *e);break;
 default:e->free=rnd()%2;break;
 }
}
"""
        code=r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
enum {EF_NOINTERP=32,EF_MUZZLEFLASH=2,EF_NODRAW=128,EF_MERGE_VISIBILITY=2048};
#define FBitSet(a,b) ((a)&(b))
#define SetBits(a,b) ((a)|=(b))
#define ClearBits(a,b) ((a)&=~(b))
#define S_ERROR ""
#define Con_Printf(...) abort()
typedef struct edict_s {int free;struct {int effects,modelindex;}v;}edict_t;
typedef struct {float value;}convar_t;
static convar_t cv={1};
static convar_t *Cvar_FindVar(const char *n){(void)n;return &cv;}
static convar_t *Cvar_Get(const char*a,const char*b,int c,const char*d){(void)a;(void)b;(void)c;(void)d;return &cv;}
static edict_t pool[2][3000];
static struct {edict_t *edicts;int numEntities;}svgame;
static struct {int maxclients;}svs;
static int suspended;
int HLP_EntityIndexSuspended(void){return suspended;}
static uint32_t seed=197;
static uint32_t rnd(void){seed=seed*1664525u+1013904223u;return seed>>8;}
"""+(ROOT/'src/halflife/xash/pocket_pack_skip.inc').read_text().replace('#include "entity_index.h"',(ROOT/'src/halflife/platform/entity_index.h').read_text())
        code+=instrument(body)+r"""
/* The stock callback up to its first return 1, and the engine code around it. */
static unsigned calls,skips;
static unsigned pack(unsigned char *skip){
 unsigned h=0;
 for(int e=1;e<svgame.numEntities;e++){
  edict_t *ent=svgame.edicts+e;int player=e<=svs.maxclients;
  if(HLP_PACK_SKIP(skip,ent,e,HLP_PACK_HIDDEN)){skips++;continue;}
  calls++;
  int sent=!((ent->v.effects&EF_NODRAW)&&!player)&&ent->v.modelindex&&(e*7+ent->v.effects)%3;
  if(sent)h=h*31+e;
  else if(skip&&!player&&HLP_PackHidden(ent))skip[e]|=HLP_PACK_HIDDEN;
  if(FBitSet(ent->v.effects,EF_MERGE_VISIBILITY))h=h*37+e;
 }
 return h;
}
static void prep(unsigned char *skip){
 for(int i=1;i<svgame.numEntities;i++){
  edict_t *ent=svgame.edicts+i;
  if(HLP_PACK_SKIP(skip,ent,i,HLP_PACK_QUIET)){skips++;continue;}
  if(!ent->free)HLP_PACK_WRITE(&(ent->v.effects), &=, ~(EF_MUZZLEFLASH|EF_NOINTERP));
  if(skip&&!FBitSet(ent->v.effects,EF_MUZZLEFLASH|EF_NOINTERP))skip[i]|=HLP_PACK_QUIET;
 }
}
int main(void){
 static edict_t shadow[3000];
 svgame.edicts=pool[0];svgame.numEntities=400;svs.maxclients=1;
 for(unsigned frame=0;frame<20000;frame++){
  for(unsigned n=rnd()%6;n--;)mutate();
  if(frame%301==0){svgame.edicts=pool[(frame/301)%2];svgame.numEntities=2+rnd()%2100;}
  if(frame%97==0){ /* bulk store without barriers, announced like a restore */
   suspended=1;HLP_PackInvalidate();
   for(unsigned n=0;n<50;n++){edict_t *e=svgame.edicts+rnd()%svgame.numEntities;e->v.effects=rnd()%4096;e->v.modelindex=rnd()%2;}
   if(frame%194==0){assert(!HLP_PackSkip());}
   suspended=0;HLP_PackInvalidate();
  }
  if(frame%53==0)svs.maxclients=1+rnd()%4;
  cv.value=frame%7==0?0:frame%5==0?2:1;
  unsigned want=pack(NULL);
  unsigned char *skip=HLP_PackSkip();
  assert((skip!=NULL)==(cv.value!=0&&svgame.numEntities<=HLP_PACK_LIMIT));
  assert(pack(skip)==want);assert(pack(HLP_PackSkip())==want);
  memcpy(shadow,svgame.edicts,sizeof shadow);
  for(int i=1;i<svgame.numEntities;i++)if(!shadow[i].free)shadow[i].v.effects&=~(EF_MUZZLEFLASH|EF_NOINTERP);
  prep(HLP_PackSkip());assert(!memcmp(shadow,svgame.edicts,sizeof shadow));
  prep(HLP_PackSkip());assert(!memcmp(shadow,svgame.edicts,sizeof shadow));
 }
 assert(skips>1000000&&calls>1000000);
 printf("Packet scan cache: 20000 frames, %u skips and %u callback calls match the full scans\n",skips,calls);
}
"""
        native(code)

    def test_upstream_physics_callback_sequences(self):
        source=(ROOT/'src/halflife/vendor/xash3d/engine/server/sv_phys.c').read_text()
        code=COMMON+(ROOT/'src/halflife/xash/pocket_schedule.inc').read_text()+r'''
#include <stdbool.h>
typedef int qboolean;
#define FBitSet(a,b) ((a)&(b))
#define Host_Error(...) abort()
#define VectorMA(a,b,c,d) do{for(unsigned k=0;k<3;k++)(d)[k]=(a)[k]+(b)*(c)[k];}while(0)
#define VectorClear(a) memset(a,0,sizeof(vec3_t))
static unsigned events;
static void SV_FreeEdict(edict_t *e){events=events*31+(e-svgame.edicts)+19;e->free=1;}
static void SV_LinkEdict(edict_t *e,int touches){events=events*31+(e-svgame.edicts)+29;}
static void SV_UpdateBaseVelocity(edict_t *e){if(e->v.flags&FL_ONGROUND)e->v.basevelocity[0]+=0.25f;}
static void think(edict_t *e){
 events=events*31+(e-svgame.edicts)+7;
 for(unsigned j=0;j<3;j++){
  edict_t *t=svgame.edicts+rnd()%svgame.numEntities;
  t->v.nextthink=rnd()%3?(float)sv.time+(int)(rnd()%9-3)*0.03f:0;HLP_ScheduleFieldChanged(&t->v.nextthink);
  t->v.movetype=rnd()%5==0?MOVETYPE_NOCLIP:MOVETYPE_NONE;HLP_ScheduleFieldChanged(&t->v.movetype);
  t->v.flags=rnd()%31;HLP_ScheduleFieldChanged(&t->v.flags);t->free=rnd()%7==0;
 }
 if(rnd()%7==0){svgame.numEntities=2+rnd()%79;}
 if(rnd()%11==0){svgame.edicts=pool[rnd()%2];}
}
void HLP_EntityFlagsChanged(const void *p,unsigned bits){HLP_ScheduleFieldChanged(p);}
void HLP_PusherFieldChanged(const void *p){}
'''
        code+=(ROOT/'src/halflife/platform/entity_index.h').read_text()+'\n'
        for signature in ['static qboolean SV_TryThink(', 'static qboolean SV_RunThink(', 'static void SV_Physics_None(']:
            code+=instrument(function(source,signature))+'\n'
        code+='static void active(edict_t *e){events=events*31+(e-svgame.edicts)+43;SV_RunThink(e);}\n'
        for name in ('Noclip','Follow','Compound','Step','Toss','Pusher'):
            code+='#define SV_Physics_'+name+' active\n'
        code+=instrument(function(source,'static void SV_Physics_Entity('))+'\n'
        code+=r'''
static void reset(unsigned state){
 seed=state;events=0;cv.value=1;suspended=0;svgame.edicts=pool[0];svgame.numEntities=80;svgame.globals=&globals;
 svgame.dllFuncs.pfnThink=think;svgame.physFuncs.SV_PhysicsEntity=NULL;sv.time=1;sv.frametime=0.04f;sv.state=ss_active;
 memset(pool,0,sizeof pool);memset(&globals,0,sizeof globals);
 for(unsigned p=0;p<2;p++)for(unsigned i=0;i<80;i++){
  edict_t *e=pool[p]+i;e->v.nextthink=rnd()%3?1+(rnd()%10)*0.03f:0;e->v.flags=rnd()%32;
  e->v.movetype=rnd()%5==0?MOVETYPE_NOCLIP:MOVETYPE_NONE;
 }
 HLP_ScheduleResetMemory();
}
static void simulate(int indexed){
 for(unsigned tick=0;tick<12;tick++){
  sv.time+=0.04;HLP_ScheduleBegin();
  globals.force_retouch=tick%7==0;
  for(int i=indexed?HLP_ScheduleNext(-1):0;i<svgame.numEntities;i=indexed?HLP_ScheduleNext(i):i+1){
   edict_t *e=svgame.edicts+i;if(e->free||i==1)continue;SV_Physics_Entity(e);
  }
 }
}
int main(void){
 static edict_t saved[2][8193];
 for(unsigned trial=1;trial<=10000;trial++){
  reset(trial);simulate(0);memcpy(saved,pool,sizeof pool);unsigned state=seed,trace=events;
  unsigned count=svgame.numEntities,which=svgame.edicts==pool[1];float time=globals.time;
  reset(trial);simulate(1);
  assert(seed==state&&events==trace&&time==globals.time&&count==(unsigned)svgame.numEntities&&which==(svgame.edicts==pool[1]));
  assert(!memcmp(saved,pool,sizeof pool));
 }
 HLP_ScheduleResetMemory();
 puts("Scheduled physics: 10000 exact upstream callback sequences, slot reuse, pool/count changes and timer mutations");
}
'''
        native(code)

    def test_capacity_and_memory_fallbacks(self):
        code=COMMON+(ROOT/'src/halflife/xash/pocket_spatial.inc').read_text()+'\nvoid HLP_BlockersBoundsChanged(const void *p){(void)p;}\n'+'\n'+(ROOT/'src/halflife/xash/pocket_schedule.inc').read_text()+r'''
int main(void){
 svgame.edicts=pool[0];svgame.numEntities=4096;svgame.globals=&globals;
 float lo[3]={-1,-1,-1},hi[3]={1,1,1};unsigned short ids[4096];
 for(unsigned i=1;i<4096;i++){pool[0][i].v.flags=i%3?FL_CLIENT:FL_MONSTER;pool[0][i].free=i%17==0;}
 int count=HLP_EntityBoxQuery(lo,hi,FL_CLIENT|FL_MONSTER,ids,4096),cursor=0;
 for(unsigned i=1;i<4096;i++)if(!pool[0][i].free)assert(ids[cursor++]==i);
 assert(cursor==count&&allocations==0);
 svgame.numEntities=4097;assert(HLP_EntityBoxQuery(lo,hi,FL_CLIENT,ids,4096)==-1);
 svgame.numEntities=512;no_memory=1;cv.value=2;HLP_SpatialResetMemory();
 unsigned before=allocations;
 for(unsigned i=0;i<100;i++)assert(HLP_EntityBoxQuery(lo,hi,0,ids,4096)==-1);
 assert(allocations==before+1);
 cv.value=1;assert(HLP_EntityBoxQuery(lo,hi,FL_CLIENT,ids,4096)>=0);
 no_memory=0;HLP_SpatialResetMemory();assert(HLP_EntityBoxQuery(lo,hi,0,ids,4096)>=0);
 assert(HLP_SpatialReclaim());assert(!HLP_SpatialReclaim());
 cv.value=0;assert(HLP_EntityBoxQuery(lo,hi,FL_CLIENT,ids,4096)==-1);cv.value=1;
 svgame.numEntities=1025;HLP_ScheduleBegin();assert(HLP_ScheduleNext(8)==9);
 svgame.numEntities=512;no_memory=1;HLP_ScheduleResetMemory();before=allocations;
 for(unsigned i=0;i<100;i++)assert(HLP_ScheduleNext(8)==9);
 assert(allocations==before+1);
 no_memory=0;HLP_ScheduleResetMemory();HLP_ScheduleNext(-1);assert(HLP_ScheduleReclaim());
 assert(HLP_ScheduleNext(8)==9);HLP_ScheduleResetMemory();
 puts("Algorithm bounds: oversized pools, ordered sparse sets, memory failure, reclamation and map reset");
}
'''
        native(code)

    def test_spatial_live_bounds(self):
        code=COMMON+(ROOT/'src/halflife/xash/pocket_spatial.inc').read_text()+'\nvoid HLP_BlockersBoundsChanged(const void *p){(void)p;}\n'+r'''
int main(void){
 svgame.edicts=pool[0];svgame.numEntities=512;
 unsigned short ids[1024],ref[1024];
 for(unsigned trial=0;trial<20000;trial++){
  if(trial%97==0){svgame.edicts=pool[(trial/97)%2];svgame.numEntities=2+rnd()%511;HLP_SpatialInvalidate();}
  unsigned id=rnd()%svgame.numEntities;edict_t *e=svgame.edicts+id;
  e->free=rnd()%8==0;e->v.flags=rnd()%16;
  HLP_SpatialFlagsChanged(&e->v.flags);
  for(unsigned k=0;k<3;k++){
   e->v.absmin[k]=(int)(rnd()%4096)-2048;e->v.absmax[k]=e->v.absmin[k]+rnd()%400;
  }
  if(trial%137==0)e->v.absmin[0]=NAN;
  if(trial%139==0)e->v.absmax[1]=e->v.absmin[1]-10;
  HLP_SpatialFieldChanged(&e->v.absmin[2]);
  float lo[3],hi[3];for(unsigned k=0;k<3;k++){lo[k]=(int)(rnd()%4096)-2048;hi[k]=lo[k]+rnd()%2000;}
  if(trial%71==0)lo[0]=NAN;
  unsigned flags=rnd()%16,n=0;
  for(unsigned i=1;i<(unsigned)svgame.numEntities;i++){
   e=svgame.edicts+i;if(e->free||(flags&&!(flags&e->v.flags)))continue;
   if(lo[0]>e->v.absmax[0]||lo[1]>e->v.absmax[1]||lo[2]>e->v.absmax[2]||hi[0]<e->v.absmin[0]||hi[1]<e->v.absmin[1]||hi[2]<e->v.absmin[2])continue;
   ref[n++]=i;
  }
  int got=HLP_EntityBoxQuery(lo,hi,flags,ids,1024);assert(got==(int)n&&!memcmp(ids,ref,n*sizeof(*ids)));
  if(n)assert(HLP_EntityBoxQuery(lo,hi,flags,ids,n-1)==-1);
  suspended=1;assert(HLP_EntityBoxQuery(lo,hi,flags,ids,1024)==-1);suspended=0;
 }
 puts("Spatial BVH: 20000 exact ordered mutable queries");
}
'''
        native(code)

    def test_schedule_live_callbacks(self):
        code=COMMON+(ROOT/'src/halflife/xash/pocket_schedule.inc').read_text()+r'''
static int should_run(unsigned id){
 edict_t *e=svgame.edicts+id;
 if(e->v.movetype!=MOVETYPE_NONE||(e->v.flags&(FL_ONGROUND|FL_BASEVELOCITY|FL_KILLME))||!VectorIsNull(e->v.basevelocity))return 1;
 return !(e->v.nextthink<=0||e->v.nextthink>sv.time+(double)sv.frametime);
}
int main(void){
 svgame.edicts=pool[0];svgame.numEntities=512;svgame.globals=&globals;
 for(unsigned trial=0;trial<20000;trial++){
  if(trial%97==0){svgame.edicts=pool[(trial/97)%2];svgame.numEntities=2+rnd()%1000;HLP_ScheduleInvalidate();}
  sv.time=(rnd()%100000)*0.01;sv.frametime=0.04f;HLP_ScheduleBegin();
  unsigned after=rnd()%svgame.numEntities;
  for(unsigned edits=0;edits<8;edits++){
   unsigned id=rnd()%svgame.numEntities;edict_t *e=svgame.edicts+id;
   e->v.movetype=rnd()%8==0?3:0;HLP_ScheduleFieldChanged(&e->v.movetype);
   e->v.flags=rnd()%8==0?rnd()%8:0;HLP_ScheduleFieldChanged(&e->v.flags);
   e->v.nextthink=(rnd()%4==0)?0:(float)sv.time+((int)(rnd()%100)-5)*0.01f;
   if(trial%31==0)e->v.nextthink=nextafterf((float)(sv.time+(double)sv.frametime),INFINITY);
   if(trial%33==0)e->v.nextthink=NAN;
   HLP_ScheduleFieldChanged(&e->v.nextthink);
   e->v.basevelocity[0]=rnd()%19==0?1:0;HLP_ScheduleFieldChanged(&e->v.basevelocity[0]);
  }
  unsigned expected=after+1;while(expected<(unsigned)svgame.numEntities&&!should_run(expected))expected++;
  assert(HLP_ScheduleNext(after)==(int)expected);
  globals.force_retouch=1;assert(HLP_ScheduleNext(after)==(int)after+1);globals.force_retouch=0;
  suspended=1;assert(HLP_ScheduleNext(after)==(int)after+1);suspended=0;
 }
 puts("Physics schedule: 20000 exact live deadline selections");
}
'''
        native(code)
