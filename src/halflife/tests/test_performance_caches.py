"""Mutation/ownership tests for the actual caches used by the Pocket build."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[3]
sys.path.insert(0,str(ROOT/'tools'))
from build_xash import configure

class PerformanceCacheTests(unittest.TestCase):
    def test_think_time_boundaries(self):
        self.compile_run(r'''
#include <assert.h>
#include <stdio.h>
#include "pocket_think_time.h"
static uint32_t rng=197;
static uint32_t random32(void){return rng=rng*1664525u+1013904223u;}
static void check(float next,float step,double time)
{
 float a=next,b=123;int expected=!(next<=0.0f || next>(time+(double)step));
 if(expected&&next<time)a=time;
 for(unsigned i=0;i<3;i++){
  int actual=HLP_ThinkTime(next,step,time,&b);
  assert(actual==expected);
  if(actual)assert((isnan(a)&&isnan(b))||!memcmp(&a,&b,sizeof a));
 }
}
int main(void)
{
 const float corners[]={0.0f,-0.0f,0.04f,-0.04f,INFINITY,-INFINITY,NAN,
    0x1p-149f,0x1.fffffep127f,-0x1.fffffep127f};
 for(unsigned i=0;i<10;i++)for(unsigned j=0;j<10;j++)for(unsigned k=0;k<10;k++)
  check(corners[i],corners[j],corners[k]);
 for(unsigned i=0;i<100000;i++){
  uint32_t bits=random32();float next;memcpy(&next,&bits,4);
  float step=(int32_t)random32()*(1.0f/2147483648.0f);
  double exact=next;
  check(next,step,exact);
  check(next,step,nextafter(exact,INFINITY));
  check(next,step,nextafter(exact,-INFINITY));
  check(next,step,exact-(double)step);
  check(next,step,nextafter(exact-(double)step,INFINITY));
  check(next,step,nextafter(exact-(double)step,-INFINITY));
  check(next,0.04f,i*0.04);
 }
 puts("Think times: 701000 boundary/input cases preserve due decisions and callback times");
}
''', libraries=['-lm'])

    def test_think_spread(self):
        """Monsters in step are spread out: never more than a frame late, none lost."""
        self.compile_run(r'''
#include <assert.h>
#include <stdio.h>
#include "pocket_think_spread.inc"
enum {MONSTERS=24,FRAMES=3000};
static unsigned run(int enabled,int monsters,double dt,unsigned cost,double *peak,double *mean)
{
 double next[MONSTERS],time=0;unsigned waited[MONSTERS]={0},total=0,worst=0;double sum=0;
 for(int i=0;i<monsters;i++)next[i]=0.05; /* after one long frame: all at once */
 for(unsigned f=1;f<=FRAMES;f++,time+=dt){
  unsigned work=0;
  for(int i=0;i<monsters;i++){
   if(next[i]>time+dt)continue;
   if(HLP_ThinkLater(i+2,f,enabled)){assert(enabled&&!waited[i]);waited[i]=1;continue;}
   waited[i]=0;double at=next[i]<time?time:next[i];next[i]=at+0.1;
   hlp_think_steps+=cost;work+=cost+HLP_THINK_BASE;total++;
  }
  if(f>200){if(work>worst)worst=work;sum+=work;}
 }
 *peak=worst;*mean=sum/(FRAMES-200);return total;
}
int main(void)
{
 double p0,p1,m0,m1;
 unsigned all=run(0,MONSTERS,0.04,20,&p0,&m0),left=hlp_spread.left_total;
 assert(!left);
 unsigned spread=run(1,MONSTERS,0.04,20,&p1,&m1);
 printf("24 monsters, 40 ms: peak %.0f -> %.0f steps, mean %.0f -> %.0f, thinks %u -> %u\n",p0,p1,m0,m1,all,spread);
 assert(p1<=p0*0.6&&spread>=all*0.97);
 assert(hlp_spread.left_total>0&&hlp_spread.left_total<all/4);
 /* A frame as long as the think interval has nothing to spread. */
 all=run(0,MONSTERS,0.12,20,&p0,&m0);spread=run(1,MONSTERS,0.12,20,&p1,&m1);assert(spread>=all*0.97);
 /* A few idle monsters are never left. */
 left=hlp_spread.left_total;run(1,5,0.04,0,&p1,&m1);assert(hlp_spread.left_total==left);
 return 0;
}
''')

    def compile_run(self,source,libraries=()):
        with tempfile.TemporaryDirectory() as directory:
            out=Path(directory);(out/'test.c').write_text(source)
            subprocess.run(['cc','-std=gnu11','-O2','-fno-strict-aliasing',
                '-fsanitize=address,undefined','-I'+str(ROOT/'src/halflife/platform'),
                '-I'+str(ROOT/'src/halflife/xash'),'-I'+str(ROOT/'src/halflife/renderer/gpu'),
                str(out/'test.c'),'-o',str(out/'test'),*libraries],check=True)
            subprocess.run([str(out/'test')],env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'},check=True)

    def test_pusher_mutations(self):
        text=(ROOT/'src/halflife/vendor/xash3d/engine/server/sv_phys.c').read_text()
        start=text.index('static qboolean SV_CanPushed(')
        predicate=text[start:text.index('\n}',start)+2]
        self.compile_run(r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdbool.h>
#include "entity_index.h"
typedef int qboolean;
enum {MOVETYPE_NONE,MOVETYPE_PUSH,MOVETYPE_FOLLOW,MOVETYPE_NOCLIP,MOVETYPE_COMPOUND,MOVETYPE_WALK,MOVETYPE_STEP};
typedef struct {int movetype,other;} entvars_t;
typedef struct {int free;entvars_t v;} edict_t;
static edict_t pool[8300],other_pool[8300];
static struct {edict_t *edicts;int numEntities;} svgame;
static int suspended;
int HLP_EntityIndexSuspended(void){return suspended;}
void HLP_BlockersStore(const void *p,int m){(void)p;(void)m;}
void HLP_ScheduleFieldChanged(const void *p){(void)p;}
''' + predicate + r'''
#include "pocket_pusher_candidates.inc"
static unsigned seed=197;
static unsigned rnd(void){seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;return seed;}
int main(void){
 svgame.edicts=pool;svgame.numEntities=400;
 for(unsigned trial=0;trial<30000;trial++){
  unsigned id=rnd()%8300;
  HLP_MOVETYPE_STORE(&svgame.edicts[id].v.movetype,rnd()%10);
  svgame.edicts[id].free=rnd()&1;
  HLP_MOVETYPE_STORE(&svgame.edicts[id].v.other,rnd()%10);
  if(trial%31==0)svgame.numEntities=1+rnd()%8300;
  if(trial%67==0){svgame.edicts=svgame.edicts==pool?other_pool:pool;}
  if(trial%109==0){HLP_PusherInvalidate();memset(svgame.edicts+id,0,sizeof(edict_t));}
  suspended=trial%17==0;
  if(suspended){HLP_PusherInvalidate();svgame.edicts[id].v.movetype=rnd()%10;}
  int last=0;
  for(int next=HLP_PusherNext(0);next<svgame.numEntities;next=HLP_PusherNext(next)){
   assert(next>last);
   if(!SV_CanPushed(svgame.edicts+next))continue;
   int expected=last+1;
   while(expected<svgame.numEntities&&!SV_CanPushed(svgame.edicts+expected))expected++;
   assert(next==expected);last=next;
   // A push callback can change later candidates while iteration is live.
   if((rnd()&31)==0){unsigned change=next+1+rnd()%40;
    if(change<8300)HLP_MOVETYPE_STORE(&svgame.edicts[change].v.movetype,rnd()%10);
   }
  }
  for(int i=last+1;i<svgame.numEntities;i++)assert(!SV_CanPushed(svgame.edicts+i));
 }
 puts("Pusher candidates: 30000 live mutation, callback, pool, restore and overflow cases preserve edict order");
}
''')

    def test_bone_cache_inputs(self):
        self.compile_run(r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#define MAXSTUDIOBONES 128
#define MAXSTUDIOCONTROLLERS 32
#define STUDIO_MOUTH 4
typedef unsigned char byte;
typedef struct {float values[6];} mstudiobone_t;
typedef struct {unsigned value;} mstudioanim_t;
typedef struct {int index;} mstudiobonecontroller_t;
typedef struct {unsigned value;int numbones,numbonecontrollers,bonecontrollerindex;} studiohdr_t;
static struct {studiohdr_t h;mstudiobonecontroller_t c[5];} models[3];
static studiohdr_t *mod_studiohdr=&models[0].h;
unsigned hlp_studio_generation=1,hlp_trig_visual_math;
static unsigned calculations;
#include "memo_storage.h"
hlp_memo_storage_t *hlp_memo;
static hlp_memo_storage_t storage;
/* Depends on every input the real one reads, plus the model contents and
 * the trig mode, so a stale reuse shows up as a different result. */
static void R_StudioCalcBones(int frame,float s,const mstudiobone_t *b,
 const mstudioanim_t *a,const float *adj,float *pos,float *q){
 calculations++;
 float m=mod_studiohdr->value*0.5f+hlp_trig_visual_math*0.25f;
 for(unsigned i=0;i<3;i++)pos[i]=b->values[i]+s*frame+adj[i]+a->value+m;
 for(unsigned i=0;i<4;i++)q[i]=b->values[i+1]-s*frame+adj[i]+a->value-m;
}
#include "pocket_server_bones.inc"
int main(void){
 static mstudiobone_t bones[MAXSTUDIOBONES];static mstudioanim_t animations[12][MAXSTUDIOBONES];
 for(unsigned i=0;i<MAXSTUDIOBONES;i++){
  for(unsigned j=0;j<6;j++)bones[i].values[j]=i*0.125f+j;
  for(unsigned a=0;a<12;a++)animations[a][i].value=a*7+i;
 }
 for(unsigned m=0;m<3;m++){
  models[m].h.numbones=m==1?MAXSTUDIOBONES:40;models[m].h.numbonecontrollers=5;
  models[m].h.bonecontrollerindex=(int)((byte *)models[m].c-(byte *)&models[m].h);
  for(unsigned k=0;k<5;k++)models[m].c[k].index=k; /* 0-3 and the mouth */
 }
 models[2].c[2].index=5; /* an index past the edict's four bytes: uncached */
 HLP_MemoInit(&storage);
 for(unsigned trial=0;trial<24000;trial++){
  /* No storage: every bone computed. Storage again: a fresh, empty block. */
  if(trial==20000)hlp_memo=NULL;
  else if(trial==0||trial==22000){HLP_MemoInit(&storage);hlp_memo=&storage;}
  byte controls[8];float adj[4];
  for(unsigned i=0;i<8;i++)controls[i]=(trial/13+i)%256;
  for(unsigned i=0;i<4;i++)adj[i]=controls[i]*0.125f;
  unsigned anim=trial%12;int frame=trial%19;float s=(trial%31)*0.03125f;
  mod_studiohdr=&models[(trial/83)%3].h;hlp_trig_visual_math=(trial/41)&1;
  /* Freed model memory reused at the same address with new contents. */
  if(trial%997==0){hlp_studio_generation++;models[0].h.value++;}
  if(trial%1009==0)HLP_ServerBonesClear();
  hlp_bone_pose_t *cache=HLP_ServerBonePose(animations[anim],frame,s,controls);
  assert(!cache==(mod_studiohdr==&models[2].h||!hlp_memo));
  for(int i=0;i<mod_studiohdr->numbones;i+=3){
   float p[3],q[4],ep[3],eq[4];
   R_StudioCalcBones(frame,s,bones+i,animations[anim]+i,adj,ep,eq);
   unsigned before=calculations;
   HLP_ServerBone(cache,i,frame,s,bones+i,animations[anim]+i,adj,p,q);
   assert(!memcmp(p,ep,sizeof p)&&!memcmp(q,eq,sizeof q));
   unsigned once=calculations;
   for(unsigned repeat=0;repeat<3;repeat++){
    HLP_ServerBone(cache,i,frame,s,bones+i,animations[anim]+i,adj,p,q);
    assert(!memcmp(p,ep,sizeof p)&&!memcmp(q,eq,sizeof q));
   }
   assert(calculations==once+(cache?0:3));
  }
  /* The next tick asks again: nothing is recomputed. */
  unsigned before=calculations;
  hlp_bone_pose_t *again=HLP_ServerBonePose(animations[anim],frame,s,controls);
  for(int i=0;cache&&i<mod_studiohdr->numbones;i+=3){
   float p[3],q[4];
   HLP_ServerBone(again,i,frame,s,bones+i,animations[anim]+i,adj,p,q);
  }
  if(cache)assert(calculations==before);
 }
 puts("Server bones: exact reuse across ticks, partial chains, all key fields, generations, modes, ring wrap, uncached controllers and no storage passed");
}
''')

    def test_make_vectors_memo(self):
        self.compile_run(r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
typedef float vec3_t[3];
#define VectorCopy(a,b) ((b)[0]=(a)[0],(b)[1]=(a)[1],(b)[2]=(a)[2])
unsigned hlp_trig_visual_math,hlp_studio_generation=1;
static unsigned made;
#include "memo_storage.h"
hlp_memo_storage_t *hlp_memo;
static hlp_memo_storage_t storage;
/* Reads every angle before writing, and depends on the kernel mode. */
static void AngleVectors(const vec3_t a,vec3_t f,vec3_t r,vec3_t u){
 made++;float x=a[0],y=a[1],z=a[2],m=hlp_trig_visual_math?0.5f:0.25f;
 f[0]=x*m;f[1]=y-m;f[2]=z;r[0]=y;r[1]=z*m;r[2]=x+y;u[0]=z-x;u[1]=m;u[2]=x*y;
}
#include "pocket_make_vectors.inc"
int main(void){
 uint32_t rng=197;
 HLP_MemoInit(&storage);
 for(unsigned i=0;i<200000;i++){
  hlp_memo=i<150000?&storage:NULL;
  rng=rng*1664525u+1013904223u;
  vec3_t a={(float)(rng>>28),(i&2)?-0.0f:0.0f,(float)((rng>>20)&3)},f,r,u,ef,er,eu;
  hlp_trig_visual_math=(rng>>9)&1;
  AngleVectors(a,ef,er,eu);
  unsigned before=made;
  if(i%11==0){ /* the angles are the forward output */
   vec3_t in;VectorCopy(a,in);HLP_MakeVectors(in,in,r,u);VectorCopy(in,f);
  }else HLP_MakeVectors(a,f,r,u);
  assert(!memcmp(f,ef,12)&&!memcmp(r,er,12)&&!memcmp(u,eu,12));
  assert(made==before+1||(hlp_memo&&made==before));
  HLP_MakeVectors(a,f,r,u);assert(made<=before+(hlp_memo?1:2));
 }
 puts("Make vectors: exact outputs, all angle bits, modes and aliased angles passed");
}
''')

    def test_indexed_packet_ownership(self):
        self.compile_run(r'''
#include <assert.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
typedef struct {unsigned uv_serial,count,triangles;uint32_t indices[30];} hlp_array_packet;
typedef struct {const uint32_t *words;unsigned count;} hlp_gpu_list_t;
#define HLP_GPU_CAP_INDEXED_FETCH 1
static struct {int value;} enabled={1},*hlp_indexed_cv=&enabled;
static unsigned epoch=1,submitted;
static int ofgl_supports(unsigned x){return x;}
static unsigned HLP_GPU_ReadEpoch(void){return epoch;}
static struct {const uint32_t *pointer;uint32_t copy[256];unsigned count;} flight[512];
static unsigned flying;
static void check_flight(void){for(unsigned i=0;i<flying;i++)assert(!memcmp(flight[i].pointer,flight[i].copy,flight[i].count*4));}
static void retire(void){check_flight();flying=0;epoch++;}
static void OFQ2_CacheClean(const void *p,unsigned size){assert(!((uintptr_t)p&63)&&size<=1024);check_flight();}
static int HLP_GPU_DrawLists(const hlp_gpu_list_t *p,unsigned count){
 assert(count&&count<=8);check_flight();
 if(submitted++%13==0)retire(); // retirement inside submission must tag AFTER it
 for(unsigned i=0;i<count;i++){
  assert(flying<512);flight[flying].pointer=p[i].words;flight[flying].count=p[i].count;
  memcpy(flight[flying++].copy,p[i].words,p[i].count*4);
 }
 return 1;
}
void *hlp_zone_pool_malloc(size_t n,const char *pool){(void)pool;return submitted%3?malloc(n):NULL;}
void hlp_zone_free(void *p){free(p);}
#include "pocket_model_packets.inc"
int main(void){
 int32_t uv[32][2];for(unsigned i=0;i<32;i++){uv[i][0]=i<<16;uv[i][1]=(31-i)<<16;}
 for(unsigned trial=0;trial<40000;trial++){
  unsigned serial=1+(trial%127);
  hlp_array_packet p={.uv_serial=serial,.count=3+serial%30,.triangles=1+serial%30};
  for(unsigned i=0;i<p.triangles;i++)p.indices[i]=(i%p.count)|(((i+1)%p.count)<<5)|(((i+2)%p.count)<<10);
  unsigned slot,cull=trial%3;int fresh=0;uint32_t *w=hlp_model_packet(&p,trial%4,64,32,cull,uv,&slot,&fresh);
  if(w){
   for(unsigned i=0;i<p.count;i++){
    w[i*6]=i|(trial<<16);w[i*6+1]=trial;w[i*6+2]=i;w[i*6+3]=0;
    assert(w[i*6+4]==(uint32_t)uv[i][0]&&w[i*6+5]==(uint32_t)uv[i][1]);
   }
   for(unsigned i=0;i<p.triangles;i++){
    assert(w[p.count*6+i*2]==0x5b000001u);
    assert(w[p.count*6+i*2+1]==(p.indices[i]|(cull<<15)));
   }
   hlp_model_submit(slot,p.count,p.triangles,fresh);
  }
  check_flight();
  if(trial%7==0)hlp_model_flush();
  if(trial%311==0)retire();
  if(trial%9973==0){hlp_model_flush();retire();hlp_model_shrink();}
 }
 hlp_model_flush();retire();assert(submitted>100);
 puts("Model packets: 40000 animated reuse/UV/state/eviction cases, queued ownership and submission-time retirement passed");
}
''')

if __name__=='__main__':unittest.main()
