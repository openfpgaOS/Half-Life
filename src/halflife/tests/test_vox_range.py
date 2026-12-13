"""Hardware sentence ranges use the original word trimming, including silence."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_trace_bounds import function
ROOT=Path(__file__).resolve().parents[3]
class VoxRangeTest(unittest.TestCase):
    def test_original_word_loader(self):
        source=(ROOT/'src/halflife/vendor/xash3d/engine/client/sound/s_vox.c').read_text()
        code=r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
typedef int qboolean;
typedef struct {size_t size;unsigned samples,type;unsigned char channels,width;unsigned char buffer[];}wavdata_t;
typedef struct {wavdata_t *cache;}sfx_t;
typedef struct {sfx_t *sfx;unsigned char start,end;}voxword_t;
typedef struct {unsigned flags,word_index;voxword_t *words;wavdata_t *data;double sample,forced_end;}channel_t;
#define WF_PCMDATA 1
#define CVOXWORDMAX 64
#define FL_CHAN_SENTENCE_FINISHED 1
#define SetBits(x,b) ((x)|=(b))
#define ClearBits(x,b) ((x)&=~(b))
#define TRIM_SCAN_MAX 255
#define TRIM_SAMPLES_BELOW_8 2
#define TRIM_SAMPLES_BELOW_16 512
static wavdata_t *S_LoadSound(sfx_t *s){return s->cache;}
'''
        for sig in ('static qboolean S_ShouldTrimSample8(', 'static qboolean S_ShouldTrimSample16(', 'static int S_TrimStart(', 'static int S_TrimEnd(', 'static void S_TrimStartEndTimes(', 'void VOX_LoadWord('):
            code+=function(source,sig)+'\n'
        code+='#include "pocket_vox_range.inc"\n'
        code+=r'''
int main(void){
 unsigned checked=0;
 for(unsigned width=1;width<=2;width++){
  wavdata_t *w=calloc(1,sizeof(*w)+4096*width);assert(w);
  *w=(wavdata_t){.samples=4096,.size=4096*width,.channels=1,.width=width,.type=WF_PCMDATA};
  sfx_t s={w};
  for(unsigned silent=0;silent<2;silent++){
   memset(w->buffer,silent?0:63,w->size);
   if(!silent){memset(w->buffer,0,211*width);memset(w->buffer+(4096-173)*width,0,173*width);}
   for(unsigned a=0;a<=100;a+=5)for(unsigned b=0;b<=100;b+=5){
    voxword_t word={.sfx=&s,.start=a,.end=b};channel_t ch={.words=&word};
    VOX_LoadWord(&ch);
    unsigned start,end;int ok=HLP_VOXRange(&word,w,&start,&end);
    int expected=ch.sample>=0&&ch.sample<ch.forced_end&&ch.forced_end<=w->samples;
    assert(ok==expected);
    if(ok)assert(start==ch.sample&&end==ch.forced_end);
    checked++;
   }
  }
  free(w);
 }
 printf("Sentence ranges: %u original-loader comparisons, both widths, silence and trim endpoints\n",checked);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp);(p/'test.c').write_text(code)
            subprocess.run([os.environ.get('CC','cc'),'-std=c11','-O2','-fsanitize=address,undefined','-I'+str(ROOT/'src/halflife/xash'),str(p/'test.c'),'-lm','-o',str(p/'test')],check=True)
            subprocess.run([p/'test'],check=True,env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'})
