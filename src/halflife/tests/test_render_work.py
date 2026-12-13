"""Check batched math against upstream and sparse passes against dense lists."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


class RenderWorkTests(unittest.TestCase):
    def compile(self, source):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / 'test.c').write_text(source)
            subprocess.run(['cc', '-std=gnu11', '-O3', '-ffp-contract=off',
                            '-fsanitize=address,undefined,float-cast-overflow',
                            '-I' + str(ROOT / 'src/halflife/renderer/gpu'), str(path / 'test.c'),
                            '-lm', '-o', str(path / 'test')], check=True)
            subprocess.run([str(path / 'test')], check=True,
                           env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})

    def test_model_kernels(self):
        text = (ROOT / 'src/halflife/vendor/xash3d/ref/gl/gl_studio.c').read_text()
        start = text.index('static void R_StudioLighting(')
        reference = text[start:text.index('\n}', start) + 2]
        self.compile(r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "pocket_studio_kernels.h"
#include "pocket_studio_lighting.h"
typedef float vec3_t[3];
#define FBitSet(a,b) ((a)&(b))
#define STUDIO_NF_FULLBRIGHT 1
#define STUDIO_NF_FLATSHADE 2
#define SHADE_LAMBERT 1.4953241
#define DotProduct(a,b) ((a)[0]*(b)[0]+(a)[1]*(b)[1]+(a)[2]*(b)[2])
#define Q_max(a,b) ((a)>(b)?(a):(b))
#define Q_min(a,b) ((a)<(b)?(a):(b))
static struct {float ambientlight,shadelight;vec3_t lightvec,blightvec[128];}g_studio;
static uint16_t table[1024];
static int linear;
static unsigned LightToTexGamma(unsigned i){return i<1024?(linear?i:table[i]):0;}
''' + reference + r'''
static uint32_t rng=197;
static uint32_t random32(void){return rng=rng*1664525u+1013904223u;}
static float sample(void){return ((int)(random32()%20001)-10000)*0.0001f;}
int main(void){
 HLP_StudioLightInit();
 vec3_t normals[64],out[64],color;
 uint8_t bones[64];
 for(unsigned trial=0;trial<20000;trial++){
  for(unsigned i=0;i<1024;i++)table[i]=random32()%1024;
  for(unsigned b=0;b<128;b++)for(unsigned k=0;k<3;k++)g_studio.blightvec[b][k]=sample();
  for(unsigned i=0;i<64;i++){
   bones[i]=random32()%128;
   for(unsigned k=0;k<3;k++)normals[i][k]=sample();
  }
  for(unsigned k=0;k<3;k++)color[k]=fabsf(sample());
  g_studio.ambientlight=random32()%256;g_studio.shadelight=random32()%256;
  unsigned flags=trial%4;linear=trial&1;
  /* Every remainder of the four-normal loop. */
  const unsigned count=61+trial/4%4;
  HLP_StudioLightNormals(out[0],normals[0],bones,count,g_studio.blightvec[0],color,
   g_studio.ambientlight,g_studio.shadelight,flags&1,flags&2,HLP_StudioLightTable(linear?NULL:table,trial));
  for(unsigned i=0;i<count;i++){
   float scale;R_StudioLighting(&scale,bones[i],flags,normals[i]);
   for(unsigned k=0;k<3;k++){float expected=color[k]*scale;assert(!memcmp(&expected,&out[i][k],4));}
  }
 }
 float matrices[128][12];
 for(unsigned trial=0;trial<10000;trial++){
  for(unsigned b=0;b<128;b++)for(unsigned k=0;k<12;k++)matrices[b][k]=sample()*1024;
  const unsigned count=63+trial%2; /* both parities of the two-vertex loop */
  HLP_StudioTransform(out[0],normals[0],bones,matrices[0],count);
  for(unsigned i=0;i<count;i++)for(unsigned k=0;k<3;k++){
   float *m=matrices[bones[i]]+4*k;
   float expected=normals[i][0]*m[0]+normals[i][1]*m[1]+normals[i][2]*m[2]+m[3];
   assert(!memcmp(&expected,&out[i][k],4));
  }
 }
 puts("Studio kernels: 1250000 upstream lighting and 635000 bone-transform comparisons passed");
}
''')

    def test_sparse_surface_lists(self):
        # Use the actual generated production range functions.
        source = (ROOT / 'build/xash-gpu/overlay/ref/gl/gl_rsurf.c').read_text()
        funcs = []
        for name in ('R_AddToSeparatePass', 'R_ResetSeparatePass'):
            start = source.index('static inline void ' + name + '(')
            funcs.append(source[start:source.index('\n}', start) + 2])
        self.compile(r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "pocket_surface_lists.h"
typedef struct {int first,last;} separate_pass_t;
''' + '\n'.join(funcs) + r'''
int main(void){
 uintptr_t actual[2048]={0},expected[2048]={0};
 separate_pass_t range={0,-1};uint32_t seed=197;
 for(unsigned frame=0;frame<10000;frame++){
  HLP_ClearSurfaceRange(actual,sizeof(*actual),range.first,range.last);
  R_ResetSeparatePass(&range);memset(expected,0,sizeof expected);
  assert(!memcmp(actual,expected,sizeof actual));
  for(unsigned i=0;i<frame%32;i++){
   seed=seed*1664525u+1013904223u;unsigned id=(seed>>16)%2048;
   actual[id]=expected[id]=i+1;R_AddToSeparatePass(&range,id);
  }
  /* A skipped pass leaves heads for the next world's clear. */
  if(frame%3==0)continue;
  unsigned order[32],n=0;
  for(unsigned i=0;i<2048;i++)if(expected[i])order[n++]=i;
  unsigned seen=0;
  for(int i=range.first;i<=range.last;i++)if(actual[i]){
   assert(seen<n&&order[seen++]==(unsigned)i);actual[i]=0;
  }
  assert(n==seen);R_ResetSeparatePass(&range);
 }
 puts("Surface lists: 10000 dense-reference passes, draw order, duplicates and skipped-pass cleanup passed");
}
''')


if __name__ == '__main__':
    unittest.main()
