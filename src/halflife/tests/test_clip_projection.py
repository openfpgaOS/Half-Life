"""Compare deferred projection with the original eager clipping schedule."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


def function(text, signature):
    start = text.index(signature)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


class ClipProjectionTests(unittest.TestCase):
    def test_surviving_vertices_match(self):
        text = (ROOT / 'src/halflife/renderer/gpu/of_gl1.c').read_text()
        start = text.index('typedef struct\n{', text.index('/* A vertex already'))
        vertex = text[start:text.index('} ofgl_cvert_t;', start) + len('} ofgl_cvert_t;')]
        project = 'static void ' + function(text, 'ofgl_project_cvert(')
        project = project.replace('{\n', '{\n    projects++;\n', 1)
        dist = 'static inline float ' + function(text, 'ofgl_clip_dist(')
        plane = 'static int ' + function(text, 'ofgl_clip_plane(')
        polygon = 'static int ' + function(text, 'ofgl_clip_poly(')
        eager = plane.replace('o->projected_valid = 0;', 'ofgl_project_cvert(o);')
        self.assertNotEqual(plane, eager)
        code = r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#define OFGL_NPLANE 5
#define OFGL_CLIP_MAX 10
#define ofgl_finite(x) isfinite(x)
static unsigned projects;
static float ofgl_pc_xc=159.5f,ofgl_pc_yc=119.5f,ofgl_pc_xs=160,ofgl_pc_ys=160,ofgl_depth_scale=1;
typedef struct {float a,b,c,e;} ofgl_plane_t;
static ofgl_plane_t ofgl_cplane[5]={{0,0,1,-4},{160,0,671.5f,0},
 {-160,0,672.5f,0},{0,160,247.5f,0},{0,-160,248.5f,0}};
''' + vertex + '\n' + project + '\n'
        code += 'static inline float ' + function(text, 'ofgl_plane_dist(') + '\n' + dist + '\n'
        code += '#define ofgl_clip_plane eager_plane\n#define ofgl_clip_poly eager_polygon\n'
        code += eager + '\n' + polygon + '\n#undef ofgl_clip_plane\n#undef ofgl_clip_poly\n'
        code += plane + '\n' + polygon + '\n'
        code += r'''
static uint32_t seed=197;
static unsigned random32(void){return seed=seed*1664525u+1013904223u;}
static float coord(void){return ((int)(random32()%32769)-16384)*0.125f;}
int main(void){
 uint64_t eager_count=0,deferred_count=0;unsigned survived=0,removed=0;
 for(unsigned trial=0;trial<100000;trial++){
  ofgl_cvert_t a[3]={0},b[3]={0};
  ofgl_cvert_t pa[OFGL_NPLANE*OFGL_CLIP_MAX],pb[OFGL_NPLANE*OFGL_CLIP_MAX];
  const ofgl_cvert_t *la[2][OFGL_CLIP_MAX],*lb[2][OFGL_CLIP_MAX];
  const ofgl_cvert_t *const *ra,*const *rb;
  for(unsigned i=0;i<3;i++){
   a[i].x=coord();a[i].y=coord();a[i].z=coord();
   if(trial%7==0)a[i].z=4; /* exactly on the near plane */
   a[i].s=coord();a[i].t=coord();a[i].rgb=random32();a[i].a=random32();
   a[i].attrs_valid=1;b[i]=a[i];la[0][i]=a+i;lb[0][i]=b+i;
  }
  ofgl_depth_scale=(trial&1)?16:1;
  projects=0;
  for(unsigned i=0;i<3;i++)ofgl_project_cvert(a+i);
  int na=eager_polygon(la,3,pa,&ra);eager_count+=projects;
  projects=0;
  for(unsigned i=0;i<3;i++){
   int inside=1;
   for(unsigned j=0;j<5;j++)if(ofgl_plane_dist(ofgl_cplane+j,b+i)<0)inside=0;
   if(inside)ofgl_project_cvert(b+i);
  }
  int nb=ofgl_clip_poly(lb,3,pb,&rb);assert(na==nb);
  for(int i=0;i<nb;i++)if(!rb[i]->projected_valid)ofgl_project_cvert((ofgl_cvert_t *)rb[i]);
  deferred_count+=projects;
  if(nb)survived++;else removed++;
  for(int i=0;i<nb;i++){
   assert(ra[i]->projected_valid==rb[i]->projected_valid);
   assert(!memcmp(ra[i],rb[i],offsetof(ofgl_cvert_t,rgb)));
   assert(ra[i]->rgb==rb[i]->rgb&&ra[i]->a==rb[i]->a);
  }
 }
 assert(survived&&removed&&deferred_count<eager_count);
 printf("Clipped projection: 100000 polygons exact; %llu vs %llu projections\n",
  (unsigned long long)deferred_count,(unsigned long long)eager_count);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            p = Path(directory)
            (p / 'test.c').write_text(code)
            subprocess.run(['cc', '-std=c11', '-O3', '-ffp-contract=off',
                            '-fsanitize=address,undefined,float-cast-overflow',
                            str(p / 'test.c'), '-lm', '-o', str(p / 'test')], check=True)
            subprocess.run([str(p / 'test')], check=True,
                           env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})
