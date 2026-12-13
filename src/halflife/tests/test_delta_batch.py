"""Batching entity delta bits preserves upstream writes, including overflow."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_trace_bounds import function
ROOT=Path(__file__).resolve().parents[3]
class DeltaBatchTest(unittest.TestCase):
    def test_original_writer(self):
        buffer=(ROOT/'src/halflife/vendor/xash3d/engine/common/net_buffer.c').read_text()
        header=(ROOT/'src/halflife/vendor/xash3d/engine/common/net_buffer.h').read_text()
        encode=(ROOT/'src/halflife/vendor/xash3d/engine/common/net_encode.c').read_text()
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
typedef int qboolean;typedef unsigned uint;
#define Assert assert
#define LittleLong(x) (x)
#define BIT(x) (1u<<(x))
typedef struct {unsigned char *pData;int iCurBit,nDataBits,bOverflow;}sizebuf_t;
typedef struct {unsigned offset,bits,bInactive;}delta_t;
static uint32_t BitWriteMasks[32][32];
'''
        code+=function(header,'static inline qboolean MSG_Overflow(')+'\n'
        code+=function(header,'static inline void MSG_WriteOneBit(')+'\n'
        code+=function(buffer,'void MSG_WriteUBitLong(')+'\n'
        code+=r'''
static int Delta_CompareField(delta_t *f,const void *a,const void *b){
 return f->bInactive||((const uint32_t *)a)[f->offset]==((const uint32_t *)b)[f->offset];
}
static void Delta_WriteField_(sizebuf_t *m,delta_t *f,const void *a,const void *b,double t){
 (void)a;(void)t;uint32_t value=((const uint32_t *)b)[f->offset];
 if(f->bits<32)value&=(1u<<f->bits)-1;
 MSG_WriteUBitLong(m,value,f->bits);
}
'''
        code+=function(encode,'static qboolean Delta_WriteField(')+'\n'
        code+='#include "pocket_delta_batch.inc"\n'
        code+=r'''
static uint32_t seed=197;
static unsigned random_value(void){seed=seed*1664525u+1013904223u;return seed;}
int main(void){
 for(unsigned start=0;start<32;start++)for(unsigned bits=1;bits<=32;bits++){
  uint64_t mask=((UINT64_C(1)<<bits)-1)<<start;BitWriteMasks[start][bits-1]=~(uint32_t)mask;
 }
 for(unsigned trial=0;trial<30000;trial++){
  uint32_t a[128],b[128],ma[256],mb[256];delta_t fields[128];
  for(unsigned i=0;i<128;i++){
   a[i]=random_value();b[i]=trial%8==0||random_value()%8?a[i]:random_value();
   fields[i]=(delta_t){.offset=i,.bits=1+random_value()%32,.bInactive=random_value()%13==0};
  }
  memset(ma,0xa5,sizeof ma);memcpy(mb,ma,sizeof ma);
  int start=random_value()%64,count=random_value()%128;
  int limit=trial%3?8192:start+(random_value()%1000);
  sizebuf_t x={(unsigned char *)ma,start,limit,0},y={(unsigned char *)mb,start,limit,0};
  int changed=0;for(int i=0;i<count;i++)changed+=Delta_WriteField(&x,fields+i,a,b,0);
  int actual=HLP_DeltaWriteFields(&y,fields,count,a,b,0);
  assert(changed==actual&&x.iCurBit==y.iCurBit&&x.bOverflow==y.bOverflow&&!memcmp(ma,mb,sizeof ma));
 }
 puts("Entity deltas: 30000 byte-exact upstream comparisons, arbitrary alignment, inactive fields and overflow");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp);(p/'test.c').write_text(code)
            subprocess.run([os.environ.get('CC','cc'),'-std=c11','-O2','-fsanitize=address,undefined','-I'+str(ROOT/'src/halflife/xash'),str(p/'test.c'),'-o',str(p/'test')],check=True)
            subprocess.run([p/'test'],check=True,env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'})
