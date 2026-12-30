"""Typed local values must match the real network encoder/decoder."""
from pathlib import Path
import unittest
from test_trace_bounds import function
from test_simulation_work import native

ROOT=Path(__file__).resolve().parents[3]

class LocalSnapshotTests(unittest.TestCase):
    def test_snapshot_lifetime_and_baselines(self):
        encode=(ROOT/'src/halflife/vendor/xash3d/engine/common/net_encode.c').read_text()
        local=(ROOT/'src/halflife/xash/pocket_local_snapshot.inc').read_text()
        code=self.fixture()+r'''
#include <stddef.h>
#define ENTITY_BEAM 1
#define DELTA_ENTITY 0
#define DELTA_PLAYER 1
#define DELTA_STATIC 2
#define DT_ENTITY_STATE_T 0
#define DT_ENTITY_STATE_PLAYER_T 1
#define DT_CUSTOM_ENTITY_STATE_T 2
#define MAX_ENTITY_BITS 14
#define LAST_EDICT 16383
#define svc_packetentities 40
#define NA_LOOPBACK 1
#define ca_active 1
#define Host_Error(...) abort()
#define Con_Printf(...) ((void)0)
#define S_ERROR ""
#define Q_strcmp strcmp
#define Q_max(a,b) ((a)>(b)?(a):(b))
typedef struct {int number,entityType;uint32_t value[8];}entity_state_t;
typedef struct {int bInitialized,numFields;delta_t *pFields;}delta_info_t;
static delta_t fields[8];static delta_info_t table={1,8,fields};
static delta_info_t *Delta_FindStructByIndex(int id){return &table;}
static int inactive,callbacks;
static void Delta_CustomEncode(delta_info_t *dt,const void *a,const void *b){callbacks++;for(int i=0;i<8;i++)dt->pFields[i].bInactive=(inactive>>i)&1;}
typedef struct {float value;}convar_t;
static convar_t control={1};
static convar_t *Cvar_FindVar(const char *n){return &control;}
static convar_t *Cvar_Get(const char*a,const char*b,int c,const char*d){return &control;}
static struct {int max_edicts;}gameinfo={16384};
#define GI (&gameinfo)
static struct {int maxEntities,numStatics;struct {entity_state_t baseline;}static_entities[64];}clgame={16384};
static struct {int instanced_baseline_count;entity_state_t instanced_baseline[64];}cl;
static struct {int state,demorecording,demoplayback;struct {struct {int type;}remote_address;}netchan;int next_client_entities,num_client_entities;entity_state_t packet_entities[64];}cls;
/* pocket_client_states.h maps ring positions; here each has its own place. */
static entity_state_t *HLP_RingState(int position){return &cls.packet_entities[position%cls.num_client_entities];}
static int allocation_fail,allocation_count,live_allocations;
void *hlp_zone_algorithm_malloc(size_t size){if(++allocation_count==allocation_fail)return NULL;void *p=malloc(size);if(p)live_allocations++;return p;}
void hlp_zone_free(void *p){if(p){live_allocations--;free(p);}}
static void MSG_SeekToBit(sizebuf_t *msg,int bit,int base){msg->iCurBit=bit;}
static void MSG_BeginServerCmd(sizebuf_t *msg,int cmd){MSG_WriteUBitLong(msg,cmd,8);}
static void MSG_WriteLong(sizebuf_t *msg,int value){MSG_WriteSBitLong(msg,value,32);}
static int MSG_ReadLong(sizebuf_t *msg){return MSG_ReadSBitLong(msg,32);}
'''
        for signature in ['static qboolean Delta_CompareField(', 'static qboolean Delta_WriteField(',
                          'static void Delta_CopyField(', 'static qboolean Delta_ReadField(',
                          'void MSG_WriteDeltaEntity(', 'qboolean MSG_ReadDeltaEntity(']:
            code+=function(encode,signature)+'\n'
        local=local.replace('#include "pocket_local_snapshot.h"',(ROOT/'src/halflife/xash/pocket_local_snapshot.h').read_text())
        for signature in ['static uint32_t hlp_local_bits(', 'static uint32_t hlp_local_value(']:
            local=local.replace(function(local,signature),'')
        code+=local+r'''
static uint32_t seed=197;
static uint32_t rnd(void){return seed=seed*1664525u+1013904223u;}
int main(void){
 for(unsigned i=0;i<=32;i++)ExtraMasks[i]=i==32?UINT32_MAX:((UINT64_C(1)<<i)-1);
 for(unsigned start=0;start<32;start++)for(unsigned bits=1;bits<=32;bits++)BitWriteMasks[start][bits-1]=~(uint32_t)(((UINT64_C(1)<<bits)-1)<<start);
 cls.state=ca_active;cls.netchan.remote_address.type=NA_LOOPBACK;cls.num_client_entities=64;cls.next_client_entities=20;cl.instanced_baseline_count=8;
 int types[8]={DT_BYTE,DT_SHORT,DT_INTEGER,DT_FLOAT,DT_ANGLE,DT_TIMEWINDOW_8,DT_TIMEWINDOW_BIG,DT_INTEGER};
 for(unsigned i=0;i<8;i++)fields[i]=(delta_t){.offset=offsetof(entity_state_t,value)+i*4,.flags=types[i]|DT_SIGNED,.size=i==0?1:i==1?2:4,.bits=16,.multiplier=8,.post_multiplier=1};
 for(unsigned trial=0;trial<20000;trial++){
  entity_state_t raw,client,target,expected,actual;memset(&raw,0,sizeof raw);memset(&client,0xa5,sizeof client);
  raw.number=client.number=7;raw.entityType=client.entityType=trial%2;target=raw;
  for(unsigned i=0;i<8;i++){
   raw.value[i]=rnd()%1000;client.value[i]=rnd();target.value[i]=rnd()%1000;
   if(i>=3&&i<=6){float a=rnd()%10000*0.03125f,b=a+0.125f;memcpy(raw.value+i,&a,4);memcpy(target.value+i,&b,4);}
   if(trial%5==0)target.value[i]=raw.value[i];
  }
  inactive=rnd()%256;int force=trial%3==0,baseline=trial%11==0?3:trial%13==0?-4:0;
  int remove=trial%17==0;const entity_state_t *to=remove?NULL:&target;
  cls.packet_entities[17]=client;cl.instanced_baseline[3]=client;
  double time=trial*0.013123456789;
  uint32_t wire[128]={0};sizebuf_t msg={(byte *)wire,0,sizeof(wire)*8,0,0};
  callbacks=0;MSG_WriteDeltaEntity(&raw,to,&msg,force,DELTA_ENTITY,time,baseline);int wrote=msg.iCurBit,original_callbacks=callbacks;
  int alive=1;expected=client;
  if(wrote){msg.iCurBit=0;assert(MSG_ReadUBitLong(&msg,MAX_ENTITY_BITS)==7);alive=MSG_ReadDeltaEntity(&msg,&client,&expected,7,DELTA_ENTITY,(double)(float)time);}
  allocation_count=0;assert(HLP_LocalSnapshotBegin(1,2));callbacks=0;
  /* A byte-identical, unforced state keeps no record and needs no field mask. */
  int same=to&&!force&&!memcmp(&raw,to,sizeof raw);
  hlp_local_write(&raw,to,force,DELTA_ENTITY,time,baseline);assert(callbacks==(same?0:original_callbacks));
  uint32_t token[4]={0};sizebuf_t transport={(byte *)token,0,128,0,0};HLP_LocalSnapshotHeader(&transport,svc_packetentities);HLP_LocalSnapshotFinish(&transport);
  assert(!HLP_LocalSnapshotBegin(1,2));assert(HLP_LocalSnapshotWaitRecord());
  transport.iCurBit=8;HLP_LocalSnapshotRead(&transport);int number=0;
  int present=HLP_LocalSnapshotNumber(&number);assert(present==(wrote!=0));actual=client;
  if(present){assert(number==7);assert(hlp_local_read(&client,&actual,number)==alive);assert(!memcmp(&actual,&expected,sizeof actual));}
  assert(!HLP_LocalSnapshotNumber(&number));HLP_LocalSnapshotEndRead();assert(!live_allocations);
  assert(!HLP_LocalSnapshotWaitRecord());
 }
 for(int fail=1;fail<=2;fail++){allocation_fail=fail;allocation_count=0;assert(!HLP_LocalSnapshotBegin(1,2));assert(!live_allocations);}allocation_fail=0;
 assert(!HLP_LocalSnapshotBegin(0,2));assert(!HLP_LocalSnapshotBegin(1,HLP_LOCAL_RECORDS+1));
 cls.state=0;assert(!HLP_LocalSnapshotBegin(1,2));cls.state=ca_active;
 cls.demorecording=1;assert(!HLP_LocalSnapshotBegin(1,2));cls.demorecording=0;
 cls.demoplayback=1;assert(!HLP_LocalSnapshotBegin(1,2));cls.demoplayback=0;
 control.value=0;assert(!HLP_LocalSnapshotBegin(1,2));control.value=1;
 delta_t saved=fields[0];
 fields[0].flags=DT_STRING;assert(!HLP_LocalSnapshotBegin(1,2));
 fields[0].flags=DT_ANGLE;fields[0].bits=31;assert(!HLP_LocalSnapshotBegin(1,2));
 fields[0].flags=DT_INTEGER|DT_SIGNED;fields[0].bits=1;assert(!HLP_LocalSnapshotBegin(1,2));
 fields[0]=saved;fields[0].offset=sizeof(entity_state_t);assert(!HLP_LocalSnapshotBegin(1,2));fields[0]=saved;
 assert(HLP_LocalSnapshotBegin(1,2));HLP_LocalSnapshotReset();assert(!live_allocations&&!hlp_local_writing&&!hlp_local_pending);
 puts("Local snapshots: 20000 exact merges, baseline offsets, removals, callback counts, pending ownership and allocation failures");
}
'''
        native(code)

    def fixture(self):
        buffer=(ROOT/'src/halflife/vendor/xash3d/engine/common/net_buffer.c').read_text()
        header=(ROOT/'src/halflife/vendor/xash3d/engine/common/net_buffer.h').read_text()
        encode=(ROOT/'src/halflife/vendor/xash3d/engine/common/net_encode.c').read_text()
        local=(ROOT/'src/halflife/xash/pocket_local_snapshot.inc').read_text()
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
typedef int qboolean;typedef unsigned uint;typedef unsigned char byte;
#define Assert assert
#define LittleLong(x) (x)
#define BIT(n) (1u<<(n))
#define true 1
#define false 0
#define FBitSet(a,b) ((a)&(b))
#define bound(a,x,b) ((x)<(a)?(a):(x)>(b)?(b):(x))
#define Q_equal(a,b) ((a)>=(b)-0.001f&&(a)<=(b)+0.001f)
#define Q_rint(x) ((x)<0.0f?(int)((x)-0.5f):(int)((x)+0.5f))
#define Q_strncpy(a,b,n) strncpy((char *)(a),(const char *)(b),n)
typedef struct {byte *pData;int iCurBit,nDataBits,bOverflow,iAlternateSign;}sizebuf_t;
typedef struct {int offset,size,flags,bits,bInactive;float multiplier,post_multiplier;}delta_t;
static uint32_t BitWriteMasks[32][32],ExtraMasks[33];
static int MSG_GetNumBitsLeft(sizebuf_t *s){return s->nDataBits-s->iCurBit;}
static void MSG_WriteString(sizebuf_t *s,const char *t){assert(0);}
static const char *MSG_ReadString(sizebuf_t *s){assert(0);return "";}
'''
        code+=(ROOT/'src/halflife/platform/network_math.h').read_text()+'\n'
        code+='\n'.join(l for l in encode.splitlines() if l.startswith('#define DT_'))+'\n'
        for signature in ['static inline qboolean MSG_Overflow(', 'static inline void MSG_WriteOneBit(']:
            code+=function(header,signature)+'\n'
        for signature in ['void MSG_WriteUBitLong(', 'void MSG_WriteSBitLong(', 'void MSG_WriteBitLong(',
                          'int MSG_ReadOneBit(', 'uint MSG_ReadUBitLong(', 'int MSG_ReadSBitLong(', 'uint MSG_ReadBitLong(', 'void MSG_WriteBitAngle(']:
            code+=function(buffer,signature)+'\n'
        for signature in ['static int Delta_ClampIntegerField(', 'static double Delta_IntegerToDouble(',
                          'static uint Delta_IntegerFromDouble(', 'static uint Delta_PreMultiplyInteger(',
                          'static uint Delta_PostMultiplyInteger(', 'static void Delta_WriteField_(', 'static void Delta_ReadField_(']:
            code+=function(encode,signature)+'\n'
        code+=function(local,'static uint32_t hlp_local_bits(')+'\n'+function(local,'static uint32_t hlp_local_value(')+'\n'
        return code

    def test_wire_quantization(self):
        code=self.fixture()
        code+=r'''
static uint32_t seed=197;
static uint32_t rnd(void){return seed=seed*1664525u+1013904223u;}
int main(void){
 for(unsigned i=0;i<=32;i++)ExtraMasks[i]=i==32?UINT32_MAX:((UINT64_C(1)<<i)-1);
 for(unsigned start=0;start<32;start++)for(unsigned bits=1;bits<=32;bits++)BitWriteMasks[start][bits-1]=~(uint32_t)(((UINT64_C(1)<<bits)-1)<<start);
 int types[]={DT_BYTE,DT_SHORT,DT_INTEGER,DT_FLOAT,DT_ANGLE,DT_TIMEWINDOW_8,DT_TIMEWINDOW_BIG};
 for(unsigned trial=0;trial<300000;trial++){
  unsigned type=trial%7;int size=type==0?1:type==1?2:4;
  float mult[]={1,0.5f,8,100,1.001f,0.999f};
  delta_t f={.flags=types[type]|(rnd()&1?DT_SIGNED:0),.bits=1+rnd()%(type==4?30:32),.size=size,.multiplier=mult[rnd()%6],.post_multiplier=mult[rnd()%6]};
  /* The wire signed writer requires at least one magnitude bit. */
  if(f.bits==1&&((type!=4&&(f.flags&DT_SIGNED))||type>=5))f.bits=2;
  union {uint32_t u;float f;}src,dst={.u=0};src.u=rnd();
  if(type>=3)src.f=((int)(rnd()%200000)-100000)*0.0625f;
  double time=(rnd()%100000)*0.013123456789;
  uint32_t storage[8]={0};sizebuf_t msg={(byte *)storage,trial%32,256,0,0};int first=msg.iCurBit;
  Delta_WriteField_(&msg,&f,&src,&src,time);
  msg.iCurBit=first;Delta_ReadField_(&msg,&f,&dst,(double)(float)time);
  uint32_t actual=hlp_local_value(&f,&src,time);
  if(memcmp(&actual,&dst,size)){fprintf(stderr,"field mismatch type=%u flags=%d bits=%d input=%08x actual=%08x expected=%08x\n",type,f.flags,f.bits,src.u,actual,dst.u);return 1;}
 }
 puts("Local snapshots: 300000 exact wire quantization comparisons");
}
'''
        native(code)
