"""Exact animation endpoints; visual and collision math may not alias."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[3]

class BoneQuaternionTest(unittest.TestCase):
    def test_original_math_and_scope(self):
        header=(ROOT/'src/halflife/vendor/xash3d/public/xash3d_mathlib.h').read_text()
        start=header.index('static inline void AngleQuaternion(')
        original=header[start:header.index('\n}',start)+2]
        program=r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef float vec3_t[3],vec4_t[4];
typedef int qboolean;
enum {PITCH,YAW,ROLL};
#define DEG2RAD(x) ((x)*(3.14159265358979323846/180.0))
static void SinCos(float a,float *s,float *c){*s=sinf(a);*c=cosf(a);}
extern int HLP_TrigVisual(int);
#include "memo_storage.h"
hlp_memo_storage_t *hlp_memo;
unsigned hlp_studio_generation=1;
'''
        program+=original+'\n#include "pocket_bone_quaternion.h"\n'
        program+=r'''
int main(void){
 uint32_t rng=197;
 float angles[700][3];
 for(unsigned i=0;i<700;i++)for(unsigned k=0;k<3;k++){
  rng=rng*1664525u+1013904223u;angles[i][k]=(int32_t)rng*(1.0f/16777216.0f);
 }
 angles[0][0]=-0.0f;angles[0][1]=0;angles[0][2]=1e-20f;
 for(unsigned trial=0;trial<80000;trial++){
  unsigned i=(trial*37)%700;
  HLP_TrigVisual((trial/13)&1);
  float expected[4],actual[4];
  AngleQuaternion(angles[i],expected,1);
  for(unsigned j=0;j<3;j++){
   HLP_BoneQuaternion(angles[i],actual);
   assert(!memcmp(expected,actual,sizeof actual));
  }
 }
 puts("Bone quaternions: exact original results, all angle bits, collisions and visual scope isolation");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp);(p/'test.c').write_text(program)
            subprocess.run([os.environ.get('CC','cc'),'-std=c11','-O2','-fno-builtin',
                '-fsanitize=address,undefined','-I'+str(ROOT/'src/halflife/platform'),str(p/'test.c'),
                str(ROOT/'src/halflife/platform/trig_cache.c'),'-Wl,--wrap=sinf','-Wl,--wrap=cosf',
                '-Wl,--wrap=sin','-Wl,--wrap=cos','-lm','-o',str(p/'test')],check=True)
            subprocess.run([p/'test'],check=True,env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'})

    def run_c(self,program,*extra):
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp);(p/'test.c').write_text(program)
            subprocess.run([os.environ.get('CC','cc'),'-std=gnu11','-O2','-fno-strict-aliasing',
                '-fsanitize=address,undefined','-I'+str(ROOT/'src/halflife/platform'),str(p/'test.c'),
                *extra,'-lm','-o',str(p/'test')],check=True)
            subprocess.run([p/'test'],check=True,env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'})

    def test_client_slerp_angle_and_quaternion_memo(self):
        self.run_c(r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "render_slerp.h"
hlp_memo_storage_t *hlp_memo;
unsigned hlp_studio_generation=1;
static hlp_memo_storage_t storage;
int main(void){
 uint32_t rng=197;
 HLP_MemoInit(&storage);
 for(unsigned i=0;i<300000;i++){
  hlp_memo=i<200000?&storage:NULL; /* without storage: computed, no slot */
  rng=rng*1664525u+1013904223u;
  float c=(i%5)?(float)(rng>>8)*(2.0f/16777216.0f)-1.0f:(float)((rng>>24)&15)*0.125f-1.0f;
  float omega,sinom,eo=acosf(c),es=hlp_render_sin(eo);
  HLP_RenderSlerpAngle(c,&omega,&sinom);
  assert(!memcmp(&omega,&eo,4)&&!memcmp(&sinom,&es,4));
  /* Quaternion slots: a hit returns what the miss stored for the same bits. */
  float angles[3]={(float)(rng&255)*0.5f,(float)((rng>>8)&3),(i&1)?-0.0f:0.0f};
  int hit;float *slot=HLP_RenderQuatSlot(angles,&hit);
  float expected[4]={angles[0],angles[1]*2,angles[2]+1,(float)(rng&255)};
  if(!hlp_memo){assert(!slot&&!hit);continue;}
  if(hit)assert(!memcmp(slot,expected,12)&&slot[3]==(float)(rng&255));
  else memcpy(slot,expected,sizeof expected);
 }
 puts("Client slerp angles and quaternion slots: exact acos/sine pairs, all key bits passed");
}
''')

    def test_pose_ring(self):
        self.run_c(r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pose_memo.h"
unsigned hlp_studio_generation=1;
#define RECORDS 256
static hlp_pose_tag_t tags[4*HLP_POSE_MEMO_WAYS];
static uint32_t data[RECORDS];
static hlp_pose_ring_t ring={tags,4,RECORDS,0,0};
int main(void){
 uint32_t rng=197;unsigned hits=0;
 for(unsigned trial=0;trial<400000;trial++){
  rng=rng*1664525u+1013904223u;
  uint32_t key[HLP_POSE_MEMO_WORDS]={1+(trial>200000),rng>>28,(rng>>20)&3};
  unsigned count=1+key[1]%9+key[2]*3; /* sizes follow the key, as bone counts follow the model */
  int hit;hlp_pose_tag_t *t=HLP_PoseMemoFind(&ring,key,count,&hit);
  uint32_t *d=data+HLP_PoseMemoRecord(&ring,t);
  assert(HLP_PoseMemoRecord(&ring,t)+count<=RECORDS);
  if(hit){hits++;for(unsigned i=0;i<count;i++)assert(d[i]==key[0]*7919u+key[1]*31u+key[2]*131u+i);}
  else{
   for(unsigned i=0;i<count;i++)d[i]=key[0]*7919u+key[1]*31u+key[2]*131u+i;
   HLP_PoseMemoStore(t,key,count);
  }
 }
 assert(hits>50000&&hits<390000);
 puts("Pose ring: exact reuse, eviction, wrap and record ownership passed");
}
''')
