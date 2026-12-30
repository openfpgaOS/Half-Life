"""The short ways of tools/unused_work_overlay.py against upstream's own code.

Most tests build one driver twice, around upstream's file and around the port's,
and compare what both write for the same random questions.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'tools'))
from build_xash import configure
from test_monster_traces import COMMON
from test_trace_bounds import function

VENDOR = ROOT / 'src/halflife/vendor/xash3d'
PORT = ROOT / 'src/halflife'

DRIVER = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint32_t rng=197;
static uint32_t rnd(void){rng=rng*1664525u+1013904223u;return rng>>8;}
static float unit(void){return (int)(rnd()%200001-100000)*1e-5f;}
static FILE *results;
static void keep(const void *p,size_t n){fwrite(p,1,n,results);}
#define KEEP(x) keep(&(x),sizeof(x))
'''

# platform/trig_cache.c rounds differently from the host's library, on purpose:
# here the port's side has upstream's formula instead.
ANGLES = r'''
#ifdef PORT
unsigned hlp_trig_visual_math;
void HLP_DegSinCos(float x,float *s,float *c){const float angle=x*((M_PI*2)/360.0f);*s=sin(angle);*c=cos(angle);}
float HLP_SinOnce(float x){return sin(x);}
void HLP_SlerpAngle(float c,float *omega,float *s){*omega=acos(c);*s=sin(*omega);}
#endif
'''


class UnusedWorkTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory()
        cls.out = Path(cls.directory.name)
        configure(VENDOR, cls.out / 'port', 'gpu')
        cls.overlay = cls.out / 'port/overlay'

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def flags(self, port, renderer):
        """The include path of a unit, as tools/build_xash.py has it, with or without the port's changes."""
        shared = ['public', '3rdparty/library_suffix/include', 'engine', 'engine/client', 'common']
        gpu = ['ref/gl', 'ref/common'] if renderer else []
        places = [self.overlay / p for p in [*gpu, *shared]] + [PORT / p for p in ('renderer/gpu', 'renderer', 'xash', 'platform', 'game')] if port else []
        places += [self.out / 'port/include']
        places += [VENDOR / p for p in [*gpu, *shared, 'engine/common', 'engine/common/imagelib', 'engine/common/soundlib', 'engine/client/vgui',
                                        'engine/server', 'engine/platform', 'pm_shared', 'filesystem']]
        return ['-I' + str(p) for p in places] + ['-include', str(self.out / 'port/include/pocket_config.h'),
                                                  *(['-DREF_DLL=1', '-DXASH_GL_STATIC=1'] if renderer else ['-DENGINE_DLL=1']), *(['-DPORT=1'] if port else [])]

    def unit(self, port, name):
        changed = self.overlay / name
        return changed if port and changed.exists() else VENDOR / name

    def compare(self, name, driver, unit, renderer=False, more=()):
        """The driver includes the unit; `more` are engine units it is linked with."""
        written = []
        for port in (0, 1):
            kind = self.out / f'{name}-{"port" if port else "upstream"}'
            kind.with_suffix('.c').write_text(DRIVER + f'#include "{self.unit(port, unit)}"\n' + ANGLES + driver)
            objects = []
            for extra in [self.unit(port, name) for name in [*more, 'public/xash3d_mathlib.c', 'public/matrixlib.c']]:
                objects.append(f'{kind}-{extra.stem}.o')
                subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-O2', '-w', '-ffp-contract=off', '-c', *self.flags(port, False),
                                str(extra), '-o', objects[-1]], check=True)
            # what no test calls stays unresolved
            subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-O2', '-w', '-ffp-contract=off', '-fsanitize=address', '-no-pie',
                            '-Wl,--unresolved-symbols=ignore-all', *self.flags(port, renderer), str(kind.with_suffix('.c')), *objects,
                            '-lm', '-o', str(kind)], check=True)
            result = kind.with_suffix('.out')
            subprocess.run([str(kind), str(result)], check=True, timeout=300, env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})
            written.append(result.read_bytes())
        self.assertGreater(len(written[0]), 1000)
        self.assertEqual(written[0], written[1], name)

    def test_software_renderer(self):
        """Its engine has the same changes, but none of those to files of the GPU renderer."""
        configure(VENDOR, self.out / 'soft', 'soft')
        changed = self.out / 'soft/overlay'
        self.assertFalse((changed / 'ref/gl').exists())
        for name, text in (('engine/server/sv_world.c', 'pocket_sight.inc'), ('engine/common/pm_trace.c', 'pocket_glow_trace.inc'),
                           ('engine/client/sound/s_main.c', 'hlp_sound_news')):
            self.assertIn(text, (changed / name).read_text())
        for path in changed.rglob('*.c'):
            self.assertNotIn('HLP_GL_', path.read_text(), path.name)

    def test_glows_and_visible_traces(self):
        boxes = (VENDOR / 'engine/common/mod_bmodel.c').read_text()
        boxes = boxes[boxes.index('#define BOX_CLIPNODES_INITIALIZER'):]
        boxes = boxes[:boxes.index('const mclipnode32_t box_clipnodes32[6]')] + 'const mclipnode32_t box_clipnodes32[6] = { BOX_CLIPNODES_INITIALIZER };\n'
        self.compare('glows', '#include "mod_local.h"\n' + boxes + r'''
world_static_t world;host_parm_t host;
int CL_Initialized(void){return 1;}int SV_Initialized(void){return 0;}
void Host_Error(const char *f,...){(void)f;abort();}void Con_Printf(const char *f,...){(void)f;abort();}void Con_Reportf(const char *f,...){(void)f;}
#ifdef PORT
int HLP_GlowHidden(playermove_t *,vec3_t,vec3_t,int,int,physent_t *,unsigned,float);
pmtrace_t HLP_VisTraceCached(playermove_t *,vec3_t,vec3_t,int,int,physent_t *,unsigned);
#endif
enum {NODES=400,MODELS=24,ENTS=60};
static mclipnode16_t nodes[NODES];static mplane_t planes[NODES];static int used;
static void plane(mplane_t *p,int axis,float sign)
{
 memset(p,0,sizeof *p);
 if(axis<3){p->type=sign>0?axis:3;p->normal[axis]=sign;}
 else{float l;do{for(int k=0;k<3;k++)p->normal[k]=unit();l=sqrtf(DotProduct(p->normal,p->normal));}while(l<0.1f);for(int k=0;k<3;k++)p->normal[k]/=l;p->type=3;}
 for(int k=0;k<3;k++)if(p->normal[k]<0)p->signbits|=1<<k;
}
/* Solid blocks one after the other: outside a plane of one, on to the next. */
static void solid(hull_t *h,int blocks,float range,float size,vec3_t mins,vec3_t maxs)
{
 h->clipnodes16=nodes;h->planes=planes;h->firstclipnode=used;
 for(int b=0;b<blocks;b++){
  const int first=used,sides=6+rnd()%2;
  vec3_t at;for(int k=0;k<3;k++)at[k]=unit()*range;
  for(int s=0;s<sides;s++,used++){
   mplane_t *p=planes+used;assert(used<NODES);
   plane(p,s<6?s/2:3,s%2?-1:1);
   const float reach=(0.2f+fabsf(unit()))*size;
   p->dist=DotProduct(p->normal,at)+reach;
   if(s<6){if(s%2)mins[s/2]=-p->dist;else maxs[s/2]=p->dist;}
   nodes[used]=(mclipnode16_t){used,{b+1<blocks?first+sides:CONTENTS_EMPTY,s+1<sides?used+1:CONTENTS_SOLID}};
   if(b+1<blocks)nodes[used].children[0]=-1000; /* the next block, as soon as it is known */
  }
  for(int n=h->firstclipnode;n<used;n++)if(nodes[n].children[0]==-1000)nodes[n].children[0]=used;
 }
 h->lastclipnode=used-1;
}
int main(int argc,char **argv)
{
 (void)argc;results=fopen(argv[1],"wb");
 static physent_t ent[ENTS];static model_t model[MODELS];static playermove_t pm;
 pm.usehull=2;
 for(int i=0;i<4;i++)for(int k=0;k<3;k++){host.player_mins[i][k]=i==2?0:-16;host.player_maxs[i][k]=i==2?0:16;}
 unsigned hidden=0,asked=0,gen=1;
 for(unsigned scene=0;scene<2500;scene++){
  memset(ent,0,sizeof ent);memset(model,0,sizeof model);used=0;
  for(int m=0;m<MODELS;m++){model[m].type=mod_brush;solid(&model[m].hulls[0],m?1:12,m?40:900,m?100:120,model[m].mins,model[m].maxs);}
  const int n=1+rnd()%ENTS;
  for(int i=0;i<n;i++){
   physent_t *e=ent+i;
   if(!i){e->model=model;e->solid=SOLID_BSP;continue;}
   for(int k=0;k<3;k++)e->origin[k]=unit()*900;
   if(rnd()%3){
    e->model=model+1+rnd()%(MODELS-1);e->solid=rnd()%9?SOLID_BSP:SOLID_NOT;e->skin=rnd()%2?CONTENTS_NONE:CONTENTS_WATER;
    e->rendermode=rnd()%5?kRenderNormal:kRenderTransTexture;
    if(rnd()%2)for(int k=0;k<3;k++)e->angles[k]=rnd()%2?unit()*180:(int)(rnd()%5)*45.0f;
   }else{
    e->solid=rnd()%2?SOLID_BBOX:SOLID_SLIDEBOX;
    for(int k=0;k<3;k++){e->mins[k]=-8-fabsf(unit())*40;e->maxs[k]=8+fabsf(unit())*40;}
    if(rnd()%4==0)e->angles[1]=unit()*180;
   }
  }
  gen++;
  for(unsigned line=0;line<50;line++){
   vec3_t start,end,d;
   for(int k=0;k<3;k++){start[k]=unit()*1000;end[k]=line%5?unit()*1000:start[k]+unit()*20;}
   if(line%7==0)end[rnd()%3]=start[rnd()%3];
   if(line%11==0){const physent_t *e=ent+rnd()%n;for(int k=0;k<3;k++)end[k]=e->origin[k];}
   VectorSubtract(end,start,d);
   const float dist=sqrtf(DotProduct(d,d));
   const int flags=line%3?PM_GLASS_IGNORE|PM_STUDIO_IGNORE:PM_STUDIO_IGNORE;
#ifdef PORT
   const int gone=HLP_GlowHidden(&pm,start,end,flags,n,ent,gen,dist);
   pmtrace_t t=HLP_VisTraceCached(&pm,start,end,flags,n,ent,gen);
#else
   pmtrace_t t=PM_PlayerTraceExt(&pm,start,end,flags,n,ent,-1,NULL);
   const int gone=(1.0f-t.fraction)*dist>8.0f;
#endif
   KEEP(gone);KEEP(t);hidden+=gone;asked++;
  }
 }
 assert(hidden>asked/10&&hidden<asked*9/10);
 printf("Glows: %u lines through turned and straight models, %u of them hidden\n",asked,hidden);
 fclose(results);
}
''', 'engine/common/pm_trace.c', more=['engine/common/world.c'])

    def test_light_under_models(self):
        self.compare('light', r'''
ref_api_t gEngfuncs;ref_globals_t *gpGlobals;ref_client_t *gp_cl;ref_host_t *gp_host;dlight_t *gp_dlights;struct movevars_s *gp_movevars;
int g_lightstylevalue[MAX_LIGHTSTYLES];int hlp_client_styles_full;
static cvar_t zero;cvar_t *cl_lightstyle_lerping=&zero,*r_dynamic=&zero,*r_fullbright=&zero,*v_direct=&zero;
enum {NODES=127,FACES=NODES*3,MODELS=9};
static model_t model[MODELS];static physent_t ent[MODELS];static int ents;
static physent_t *get_physent(int i){return i<ents?ent+i:NULL;}
static int sample_size(const msurface_t *s){(void)s;return 16;}
static cvar_t *get(const char *n,const char *v,int f,const char *d){(void)n;(void)v;(void)f;(void)d;static cvar_t on={.value=1};return &on;}
static mnode_t leaf[2];
static void make(model_t *m,unsigned count,float range)
{
 m->type=mod_brush;m->nodes=calloc(count,sizeof *m->nodes);m->surfaces=calloc(count*3,sizeof *m->surfaces);
 mplane_t *p=calloc(count,sizeof *p);mextrasurf_t *info=calloc(count*3,sizeof *info);
 m->lightdata=calloc(1,4);
 for(unsigned i=0;i<count;i++,p++){
  mnode_t *n=m->nodes+i;
  float l;do{for(int k=0;k<3;k++)p->normal[k]=rnd()%2?unit():0;l=sqrtf(DotProduct(p->normal,p->normal));}while(l<0.1f);
  for(int k=0;k<3;k++)p->normal[k]/=l;
  p->type=3;if(i%3!=1){p->type=i%3;memset(p->normal,0,sizeof p->normal);p->normal[p->type]=1;}
  p->dist=unit()*range;n->plane=p;
  for(int c=0;c<2;c++)n->children_[c]=2*i+1+c<count?m->nodes+2*i+1+c:leaf+(rnd()&1);
  n->firstsurface_0=3*i;n->numsurfaces_0=rnd()%4;
  for(int f=0;f<3;f++){
   msurface_t *s=m->surfaces+3*i+f;
   s->plane=p;s->info=info+3*i+f;s->flags=rnd()%40==0?SURF_DRAWTILED:0;
   for(int a=0;a<2;a++){
    for(int k=0;k<4;k++)s->info->lmvecs[a][k]=unit()*(k<3?0.2f:100);
    s->info->lightmapmins[a]=(short)(-16*(int)(rnd()%16));s->info->lightextents[a]=(short)(16*(rnd()%8?8+rnd()%10:rnd()%8));
   }
   int styles=0;while(styles<4&&rnd()%3)styles++;
   for(int k=0;k<4;k++)s->styles[k]=k<styles?rnd()%12:255;
   const unsigned luxels=(s->info->lightextents[0]/16+1)*(s->info->lightextents[1]/16+1)*4;
   if(rnd()%12){s->samples=calloc(luxels,sizeof *s->samples);for(unsigned k=0;k<luxels;k++)s->samples[k]=(color24){rnd(),rnd(),rnd()};}
   if(rnd()%4==0&&s->samples){s->info->deluxemap=calloc(luxels,sizeof(color24));for(unsigned k=0;k<luxels;k++)s->info->deluxemap[k]=(color24){rnd(),rnd(),rnd()};}
  }
 }
}
int main(int argc,char **argv)
{
 (void)argc;results=fopen(argv[1],"wb");
 static ref_client_t client;static ref_host_t host_state;gp_cl=&client;gp_host=&host_state;
 gEngfuncs.EV_GetPhysent=get_physent;gEngfuncs.Mod_SampleSizeForFace=sample_size;gEngfuncs.Cvar_Get=(void *)get;
 leaf[0].contents=-1;leaf[1].contents=-2;
 r_lighting_extended.value=1;
 for(int i=0;i<MODELS;i++){make(model+i,i?7:NODES,i?60:600);ent[i].model=model+i;}
 static model_t other;make(&other,NODES,600);model_t first=model[0];
 enum {PLACES=60};
 static struct {vec3_t from,to;} place[PLACES];
 unsigned lit=0,asked=0;
 for(unsigned frame=0;frame<4000;frame++){
  /* a new level where the old one was */
  if(frame%1000==0){model[0]=frame%2000?other:first;client.models[1]=NULL;}
  client.models[1]=model;
  ents=1+rnd()%MODELS;
  for(int i=0;i<12;i++)if(rnd()%4==0)g_lightstylevalue[i]=rnd()%500;
  for(int i=1;i<MODELS;i++)if(rnd()%5==0){for(int k=0;k<3;k++)ent[i].origin[k]=unit()*500;ent[i].angles[1]=rnd()%2?unit()*180:0;}
  for(int i=0;i<PLACES;i++){
   if(frame&&rnd()%12==0)(rnd()%2?place[i].from:place[i].to)[rnd()%3]+=unit()*60; /* one word of the line */
   if(!frame||rnd()%30==0){
    for(int k=0;k<3;k++){place[i].from[k]=unit()*500;place[i].to[k]=k==2?place[i].from[k]-unit()*900-900:place[i].from[k]+(rnd()%2?unit()*30:0);}
    if(rnd()%8==0)place[i].from[rnd()%3]=0; /* 0 and -0 are one place, but not one key */
   }
   if(place[i].from[0]==0&&rnd()%2)place[i].from[0]=-place[i].from[0];
   vec3_t spot={1,2,3},way={4,5,6};
   colorVec c=R_LightVec(place[i].from,place[i].to,i%3?spot:NULL,i%4==1?way:NULL);
   KEEP(c);KEEP(spot);KEEP(way);KEEP(g_trace_fraction);lit+=c.r+c.g+c.b>0;asked++;
  }
 }
 printf("Light under models: %u places asked, %u lit\n",asked,lit);
 fflush(stdout);assert(lit>asked/10&&lit<asked);
 fclose(results);
}
''', 'ref/common/ref_light.c', renderer=True)

    def test_beam_noise(self):
        self.compare('noise', r'''
ref_api_t gEngfuncs;
float COM_RandomFloat(float,float);int COM_RandomLong(int,int);void COM_SetRandomSeed(int);
int main(int argc,char **argv)
{
 (void)argc;results=fopen(argv[1],"wb");
 gEngfuncs.COM_RandomFloat=COM_RandomFloat;
 for(unsigned beam=0;beam<30000;beam++){
  float noise[NOISE_DIVISIONS+1];
  for(int i=0;i<=NOISE_DIVISIONS;i++)noise[i]=beam%3?0:unit();
  if(beam%50==0)COM_SetRandomSeed((int)(rnd()%5)?(int)rnd()+1:-(int)(rnd()+1));
  /* the numbers belong to everybody */
  for(unsigned n=rnd()%3;n;n--){const int a=COM_RandomLong(0,rnd()%1000);const float b=COM_RandomFloat(-unit(),2);KEEP(a);KEEP(b);}
#ifdef PORT
  if(beam%4)HLP_FracNoise(noise);else HLP_SineNoise(noise);
#else
  if(beam%4)FracNoise(noise,NOISE_DIVISIONS);else SineNoise(noise,NOISE_DIVISIONS);
#endif
  KEEP(noise);
 }
 const int last=COM_RandomLong(0,1<<30);KEEP(last);
 puts("Beam noise: 30000 beams and the random numbers between them");
 fclose(results);
}
''', 'ref/gl/gl_beams.c', renderer=True, more=['engine/common/common.c'])

    def test_sparks(self):
        self.compare('sparks', r'''
ref_api_t gEngfuncs;ref_client_t *gp_cl;struct movevars_s *gp_movevars;ref_instance_t RI;gl_globals_t tr;ref_speeds_t r_stats;
static cvar_t colour[4]={{.value=0.8f},{.value=0.8f},{.value=0.4f},{.value=0.5f}};
cvar_t *tracerred=colour,*tracergreen=colour+1,*tracerblue=colour+2,*traceralpha=colour+3;
static int dot(int which){(void)which;return 1;}
int TriSpriteTexture(model_t *m,int f){(void)m;(void)f;return 1;}
int TriWorldToScreen(const float *p,float *s){s[0]=p[0]*0.01f;s[1]=p[1]*0.01f+p[2]*0.02f;s[2]=1;return 0;}
qboolean R_CullBox(const vec3_t a,const vec3_t b){(void)b;return a[0]>900;}
void R_AllowFog(qboolean on){(void)on;}
void glBegin(GLenum m){KEEP(m);}void glEnd(void){}void glEnable(GLenum m){KEEP(m);}void glDisable(GLenum m){KEEP(m);}
void glBlendFunc(GLenum a,GLenum b){KEEP(a);KEEP(b);}void glDepthMask(GLboolean m){KEEP(m);}
void glTexCoord2f(GLfloat a,GLfloat b){KEEP(a);KEEP(b);}void glVertex3fv(const GLfloat *v){keep(v,12);}
void glColor4ub(GLubyte r,GLubyte g,GLubyte b,GLubyte a){KEEP(r);KEEP(g);KEEP(b);KEEP(a);}
int main(int argc,char **argv)
{
 (void)argc;results=fopen(argv[1],"wb");
 static ref_client_t client;static struct movevars_s move={.gravity=800};gp_cl=&client;gp_movevars=&move;
 gEngfuncs.GetDefaultSprite=(void *)dot;
 RI.cull_vup[2]=1;RI.cull_vright[1]=1;
 enum {SPARKS=400};static particle_t spark[SPARKS];
 double now=1.0;unsigned moved=0;
 for(unsigned frame=0;frame<2500;frame++){
  /* the engine keeps the frame time as a float */
  const float step=rnd()%20?0.01f+fabsf(unit())*0.04f:rnd()%2?0:0.1f;
  now+=step;if(frame%500==499)now+=3000*fabsf(unit());client.time=now;
  for(int i=0;i<SPARKS;i++){
   particle_t *p=spark+i;
   if(!frame||p->die<now){
    for(int k=0;k<3;k++){p->org[k]=unit()*1000;p->vel[k]=unit()*600;}
    p->die=(float)(now+fabsf(unit())*(rnd()%4?0.5f:4));p->ramp=0.5f+fabsf(unit());p->type=rnd()%3?pt_grav:rnd()%2?pt_slowgrav:pt_static;p->color=rnd()%14;p->unused=255;
   }
   if(i%16==0)p->die=(float)(now+(rnd()%256)/510.0); /* right at a step of the glow */
   p->next=i+1<SPARKS?p+1:NULL;
  }
  CL_DrawTracers(step,spark);
  for(int i=0;i<SPARKS;i++){KEEP(spark[i].org);KEEP(spark[i].vel);KEEP(spark[i].unused);KEEP(spark[i].color);moved++;}
 }
 printf("Sparks: %u steps\n",moved);
 fclose(results);
}
''', 'ref/gl/gl_rpart.c', renderer=True)

    def run_c(self, name, code):
        path = self.out / (name + '.c')
        path.write_text(code)
        subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-O2', '-fsanitize=address,undefined', '-I' + str(PORT / 'xash'),
                        '-I' + str(PORT / 'renderer/gpu'), '-I' + str(PORT / 'platform'), str(path), '-lm', '-o', str(path.with_suffix(''))], check=True)
        subprocess.run([str(path.with_suffix(''))], check=True, timeout=300, env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})

    def test_sight(self):
        """HLP_SightBlocked against the trace of UTIL_TraceLine, and what both leave in the global trace."""
        server = (VENDOR / 'engine/server/sv_world.c').read_text()
        code = COMMON + r'''
static void Con_Printf(const char *f,...){(void)f;abort();}
'''.replace('abort', '__builtin_trap') + r'''
#define Vec3(v) {(v)[0],(v)[1],(v)[2]}
#define VectorCopy(a,b) memcpy(b,a,sizeof(vec3_t))
#define VectorClear(a) memset(a,0,sizeof(vec3_t))
#define VectorSet(v,x,y,z) ((v)[0]=(x),(v)[1]=(y),(v)[2]=(z))
#define ENGINE_QUAKE_COMPATIBLE 1
static vec3_t vec3_origin;
typedef struct area_s {int axis;float dist;struct area_s *children[2];link_t solid_edicts,portal_edicts;} areanode_t;
typedef struct moveclip_s {vec3_t boxmins,boxmaxs;float *mins,*maxs;vec3_t mins2,maxs2;const float *start,*end;
 edict_t *passedict;trace_t trace;int type;qboolean ignoretrans,monsterclip;} moveclip_t;
#define ENTITIES 90
static edict_t edicts[ENTITIES];
typedef struct {int trace_allsolid,trace_startsolid,trace_inopen,trace_inwater;float trace_fraction,trace_plane_dist;vec3_t trace_endpos,trace_plane_normal;int trace_hitgroup,trace_flags;edict_t *trace_ent;} globals_t;
static globals_t globals;
static struct {edict_t *edicts;globals_t *globals;struct {qboolean (*pfnShouldCollide)(edict_t *,edict_t *);} dllFuncs2;} svgame={edicts,&globals};
static struct {int groupop;} svs;static struct {unsigned features;} host;
typedef struct {int contents;} mleaf_t;
static struct {struct {mleaf_t *nodes;} *worldmodel;} sv;static typeof(*sv.worldmodel) level;
static areanode_t sv_areanodes[3];
static model_t models[3]={{0},{mod_brush},{mod_studio}};
#define Host_Error(...) __builtin_trap()
#define EDICT_FROM_AREA(p) ((edict_t *)((char *)(p)-offsetof(edict_t,area)))
#define EDICT_FROM_PORTAL EDICT_FROM_AREA
#define NUM_FOR_EDICT(e) ((int)((e)-edicts))
#define SV_IsValidEdict(e) ((e)&&!(e)->free)
static edict_t *SV_EdictNum(int i){return edicts+i;}
static qboolean SV_CheckGroupOp(int op,int a,int b){return op?!(a&b):!!(a&b);}
static qboolean SV_CheckGroupTrace(const edict_t *a,const edict_t *b){return a->v.groupinfo&&b->v.groupinfo?SV_CheckGroupOp(svs.groupop,a->v.groupinfo,b->v.groupinfo):true;}
static model_t *SV_ModelHandle(int n){return n>0&&n<3?models+n:NULL;}
static qboolean BoundsIntersect(const vec3_t a,const vec3_t b,const vec3_t c,const vec3_t d){for(int i=0;i<3;i++)if(a[i]>d[i]||b[i]<c[i])return false;return true;}
static qboolean SV_CheckSphereIntersection(edict_t *e,const vec3_t s,const vec3_t t){(void)s;(void)t;return e->v.skin!=3;}
static void SV_PortalCSG(edict_t *p,const vec3_t a,const vec3_t b,const vec3_t c,const vec3_t d,trace_t *t){(void)p;(void)a;(void)b;(void)c;(void)d;(void)t;}
static unsigned walks;static int world_kind;
/* A stand-in for the exact clip: any fraction, also of things the line starts in. */
static void SV_ClipMoveToEntity(edict_t *e,const vec3_t s,float *mins,float *maxs,const vec3_t t,trace_t *trace)
{
 (void)mins;(void)maxs;memset(trace,0,sizeof *trace);trace->fraction=1;memcpy(trace->endpos,t,sizeof(vec3_t));
 const unsigned id=(unsigned)(e-edicts),h=(id*2654435761u^(unsigned)(int)(s[0]*7+t[1]*13+t[2]))*2654435761u>>7;
 if(id?h%6==0:world_kind){static const float stop[]={0,0.25f,0.5f,0.99999994f,1};trace->fraction=stop[id?(h>>8)%5:world_kind-1];trace->plane.normal[h%3]=1;trace->plane.dist=(float)(h%100);}
 if(h%9==0)trace->startsolid=1;
 if(h%31==0){trace->allsolid=trace->startsolid=1;if(h%2)trace->fraction=0;}
 trace->inopen=h%3==0;trace->inwater=h%5==0;trace->hitgroup=(int)(h%4);
 for(int k=0;k<3;k++)trace->endpos[k]=s[k]+trace->fraction*(t[k]-s[k]);
 if(trace->fraction<1||trace->startsolid)trace->ent=e;
}
static void SV_CustomClipMoveToEntity(edict_t *e,const vec3_t s,float *mins,float *maxs,const vec3_t t,trace_t *trace){SV_ClipMoveToEntity(e,s,mins,maxs,t,trace);}
static mleaf_t leaves[64];
static mleaf_t *Mod_PointInLeaf(const vec3_t p,mleaf_t *nodes,const void *m){(void)m;walks++;return nodes+((unsigned)(int)(p[0]+100)*7+(unsigned)(int)(p[1]+100)+(unsigned)(int)(p[2]+100)*3)%32;}
''' + function((VENDOR / 'engine/common/world.h').read_text(), 'static inline trace_t World_CombineTraces(') + '\n'
        code += function((VENDOR / 'engine/common/world.h').read_text(), 'static inline void World_MoveBounds(') + '\n'
        code += function((VENDOR / 'engine/server/sv_game.c').read_text(), 'void SV_CopyTraceToGlobal(') + '\n'
        for signature in ('static qboolean SV_ClipToEntity(', 'static void SV_ClipToLinks(', 'static void SV_ClipToPortals(', 'trace_t SV_Move('):
            code += function(server, signature) + '\n'
        code += r'''
static int hlp_portal_links;
/* the memo and the lists behind these two: test_monster_traces.py */
static void HLP_WorldTrace(edict_t *e,const vec3_t a,vec3_t lo,vec3_t hi,const vec3_t b,trace_t *t){SV_ClipMoveToEntity(e,a,lo,hi,b,t);}
static void HLP_ClipToLinks(moveclip_t *clip){SV_ClipToLinks(sv_areanodes,clip);}
#include "pocket_sight.inc"
static uint32_t state=197;
static unsigned rnd(void){state=state*1664525u+1013904223u;return state>>8;}
static float coord(void){return (int)(rnd()%129)-64;}
int main(void)
{
 static const int solids[]={SOLID_BBOX,SOLID_SLIDEBOX,SOLID_BSP,SOLID_CUSTOM};
 for(int i=0;i<3;i++){
  areanode_t *n=sv_areanodes+i;n->axis=i?-1:0;
  n->solid_edicts.next=n->solid_edicts.prev=&n->solid_edicts;n->portal_edicts.next=n->portal_edicts.prev=&n->portal_edicts;
 }
 sv_areanodes[0].children[0]=sv_areanodes+1;sv_areanodes[0].children[1]=sv_areanodes+2;
 unsigned blocked=0,by_world=0,undone=0;
 for(unsigned trial=0;trial<150000;trial++){
  if(trial%50==0){
   /* other entities, and now and then a portal */
   for(int i=0;i<3;i++){sv_areanodes[i].solid_edicts.next=sv_areanodes[i].solid_edicts.prev=&sv_areanodes[i].solid_edicts;sv_areanodes[i].portal_edicts.next=sv_areanodes[i].portal_edicts.prev=&sv_areanodes[i].portal_edicts;}
   hlp_portal_links=trial%350==0;
   const int count=1+rnd()%(ENTITIES-1);edicts[0].v.groupinfo=rnd()%4?0:rnd()%4;
   for(int i=1;i<count;i++){
    edict_t *e=edicts+i;memset(e,0,sizeof *e);
    e->v.solid=solids[rnd()%4];e->v.modelindex=rnd()%3;e->v.movetype=rnd()%3?MOVETYPE_PUSH:MOVETYPE_STEP;e->v.size[0]=rnd()%4?16:0;
    e->v.flags=(rnd()%3?0:FL_MONSTERCLIP)|(rnd()%3?0:FL_MONSTER)|(rnd()%9?0:FL_WORLDBRUSH);e->v.rendermode=rnd()%5==0;e->v.skin=rnd()%4;e->v.groupinfo=rnd()%4?0:rnd()%4;
    e->v.owner=rnd()%9?NULL:edicts+(rnd()%3?rnd()%ENTITIES:0);
    for(int k=0;k<3;k++){const float a=coord(),b=coord();e->v.absmin[k]=a<b?a:b;e->v.absmax[k]=a<b?b:a;}
    areanode_t *n=e->v.absmin[0]>0?sv_areanodes+1:e->v.absmax[0]<0?sv_areanodes+2:sv_areanodes;
    link_t *head=hlp_portal_links&&i%5==0?&n->portal_edicts:&n->solid_edicts,*p=&e->area;
    p->prev=head->prev;p->next=head;head->prev->next=p;head->prev=p;
   }
  }
  vec3_t start,end;for(int k=0;k<3;k++){start[k]=coord();end[k]=coord();}
  world_kind=rnd()%2?0:1+rnd()%5;svs.groupop=rnd()%2;
  edict_t *skip=rnd()%8?edicts+rnd()%ENTITIES:NULL;
  const trace_t full=SV_Move(start,vec3_origin,vec3_origin,end,MOVE_NOMONSTERS|0x100,skip,false);
  const globals_t left=globals;memset(&globals,0xa5,sizeof globals);
  const int open=!HLP_SightBlocked(start,end,skip);
  assert(open==(full.fraction==1.0f));
  trace_t world;SV_ClipMoveToEntity(edicts,start,vec3_origin,vec3_origin,end,&world);
  if(world.fraction<1&&!hlp_portal_links){
   by_world++;assert(!open&&globals.trace_fraction==world.fraction&&!memcmp(globals.trace_endpos,world.endpos,sizeof(vec3_t))&&globals.trace_ent==edicts&&!globals.trace_flags);
  }else assert(!memcmp(&globals,&left,sizeof left));
  blocked+=!open;undone+=full.startsolid&&open;
 }
 assert(by_world>10000&&blocked>by_world+1000&&blocked<140000&&undone);
 /* the leaf of the eyes */
 sv.worldmodel=&level;level.nodes=leaves;
 static vec3_t eye[ENTITIES];unsigned asked=0;walks=0;
 for(unsigned frame=0;frame<20000;frame++){
  if(frame%5000==0){level.nodes=frame%10000?leaves+32:leaves;HLP_EyeLeafReset();} /* a new level */
  for(int i=0;i<ENTITIES;i+=1+rnd()%30){
   if(rnd()%4==0)eye[i][rnd()%3]=rnd()%5?coord():-0.0f;
   const mleaf_t *leaf=HLP_EyeLeaf(edicts+i,eye[i]);asked++;
   const unsigned made=walks;assert(leaf==Mod_PointInLeaf(eye[i],level.nodes,&level));walks=made;
  }
 }
 assert(walks<asked);
 printf("Sight: 150000 lines, %u stopped by the world, %u by something else; %u of %u leaves walked\n",by_world,blocked-by_world,walks,asked);
}
'''
        self.run_c('sight', '#include <stdlib.h>\n' + code)

    def test_hitbox_hulls(self):
        """Hulls built in the cache from the bones they need (pocket_studio_hulls.inc)."""
        self.compare('hitbox-hulls', r'''
convar_t mod_studiocache;
host_parm_t host;world_static_t world;server_t sv;svgame_static_t svgame;
const mclipnode16_t box_clipnodes16[6];const mclipnode32_t box_clipnodes32[6];
#ifdef PORT
unsigned hlp_studio_generation=1;
hlp_memo_storage_t *hlp_memo;
static hlp_memo_storage_t storage;
#endif
enum {MODELS=7,SEQUENCES=6,FRAMES=9};
static struct model_data {
 studiohdr_t h;mstudiobone_t bone[MAXSTUDIOBONES];mstudiobonecontroller_t control[6];mstudiobbox_t box[MAXSTUDIOBONES];
 mstudioseqdesc_t sequence[SEQUENCES];mstudioattachment_t attachment[4];
 struct {mstudioanim_t bone[MAXSTUDIOBONES];mstudioanimvalue_t value[60][FRAMES+1];} blend[SEQUENCES][4];
} data[MODELS];
static model_t models[MODELS];
static void make(int m){
 static const int bones[MODELS]={1,30,49,52,128,30,17},boxes[MODELS]={1,24,20,21,60,0,17},blends[4]={1,2,4,1};
 struct model_data *d=data+m;
#define AT(member) (int)((byte *)(member)-(byte *)d)
 d->h.numbones=bones[m];d->h.boneindex=AT(d->bone);
 d->h.numbonecontrollers=m%3?4:0;d->h.bonecontrollerindex=AT(d->control);
 d->h.numhitboxes=boxes[m];d->h.hitboxindex=AT(d->box);
 d->h.numseq=SEQUENCES;d->h.seqindex=AT(d->sequence);
 d->h.numattachments=4;d->h.attachmentindex=AT(d->attachment);
 for(int i=0;i<6;i++){
  mstudiobonecontroller_t *c=d->control+i;
  c->index=i;c->type=i%2?STUDIO_YR|STUDIO_RLOOP:STUDIO_ZR;c->start=-30-i;c->end=40+i;
 }
 for(int b=0;b<bones[m];b++){
  mstudiobone_t *p=d->bone+b;
  p->parent=b?rnd()%4?b-1-(int)(rnd()%(b<4?b:4)):(int)(rnd()%b):-1;
  if(b&&rnd()%23==0)p->parent=-1; /* a second root */
  for(int k=0;k<6;k++){
   p->bonecontroller[k]=m%3&&rnd()%9==0?(int)(rnd()%4):-1;
   p->value[k]=unit()*(k<3?12:1.5f);p->scale[k]=(k<3?0.02f:0.0008f)*(1+unit()*0.5f);
  }
 }
 for(int i=0;i<boxes[m];i++){
  mstudiobbox_t *b=d->box+i;
  b->bone=m==4?(int)(rnd()%40):(int)(rnd()%bones[m]);b->group=rnd()%8;
  for(int k=0;k<3;k++){b->bbmin[k]=-1-rnd()%700*0.01f;b->bbmax[k]=1+rnd()%700*0.01f;}
 }
 for(int i=0;i<4;i++){
  d->attachment[i].bone=rnd()%bones[m];
  for(int k=0;k<3;k++)d->attachment[i].org[k]=unit()*9;
 }
 for(int q=0;q<SEQUENCES;q++){
  mstudioseqdesc_t *s=d->sequence+q;
  s->numframes=q?FRAMES:1;s->numblends=blends[q%4];s->animindex=AT(d->blend[q][0].bone);
  if(q%3==1){s->motiontype=STUDIO_X|STUDIO_Y;s->motionbone=0;}
  /* The animations of a sequence's blends follow each other, one record a bone. */
  mstudioanim_t *a=d->blend[q][0].bone;mstudioanimvalue_t *v=d->blend[q][0].value[0];
  for(int b=0;b<s->numblends*bones[m];b++)for(int k=0;k<6;k++){
   if(rnd()%5==0)continue; /* the bone's own value */
   v=d->blend[q][3].value[rnd()%60];
   if((byte *)v-(byte *)(a+b)<65536&&(byte *)v>(byte *)(a+b))a[b].offset[k]=(uint16_t)((byte *)v-(byte *)(a+b));
  }
  for(int n=0;n<60;n++){
   v=d->blend[q][3].value[n];
   const int valid=1+rnd()%FRAMES;
   v[0].num.valid=(uint8_t)valid;v[0].num.total=FRAMES;
   for(int f=1;f<=valid;f++)v[f].value=(int16_t)(rnd()%3000-1500);
  }
 }
 models[m].type=mod_studio;models[m].cache.data=d;
}
typedef struct {int model,sequence;float frame;vec3_t angles,origin,size;byte control[4],blending[2];} question;
static question ask(void){
 static question last[32];static unsigned n;
 static const float sizes[4][3]={{0,0,0},{16,16,36},{1,1,1},{32,32,32}};
 question q;
 if(n&&rnd()%3==0){
  q=last[rnd()%(n<32?n:32)];
  if(rnd()%4==0)memcpy(q.size,sizes[rnd()%4],12); /* the same pose for another hull */
  return q;
 }
 memset(&q,0,sizeof q);
 q.model=rnd()%8?(int)(rnd()%3)+1:(int)(rnd()%MODELS);q.sequence=rnd()%SEQUENCES;q.frame=rnd()%5?rnd()%25600*0.01f:0;
 for(int k=0;k<3;k++){q.angles[k]=rnd()%4?unit()*180:0;q.origin[k]=unit()*2000;}
 memcpy(q.size,sizes[rnd()%4],12);
 for(int k=0;k<4;k++)q.control[k]=rnd();
 for(int k=0;k<2;k++)q.blending[k]=rnd();
 last[n++%32]=q;
 return q;
}
int main(int argc,char **argv){
 results=fopen(argv[1],"wb");assert(results);
 for(int m=0;m<MODELS;m++){make(m);sv.models[m+1]=models+m;}
 pBlendAPI=&gBlendAPI;
 Mod_InitStudioHull();
 for(int trial=0;trial<60000;trial++){
#ifdef PORT
  if(trial%20000==10000){HLP_MemoInit(&storage);hlp_memo=&storage;}
  if(trial%20000==0)hlp_memo=NULL;
#endif
  if(trial%3001==0)Mod_ClearStudioCache();
  if(trial%7001==0)mod_studiocache.value=trial%14002!=7001;
  question q=ask();
  int n=-1;
  hull_t *hull=Mod_HullForStudio(models+q.model,q.frame,q.sequence,q.angles,q.origin,q.size,q.control,q.blending,&n,NULL);
  assert(hull&&n==data[q.model].h.numhitboxes);
  KEEP(n);
  for(int i=0;i<n;i++){
   const int group=Mod_HitgroupForStudioHull(i);
   assert(hull[i].firstclipnode==0&&hull[i].lastclipnode==5&&hull[i].clipnodes16==box_clipnodes16);
   KEEP(group);
   for(int k=0;k<6;k++){KEEP(hull[i].planes[k].normal);KEEP(hull[i].planes[k].dist);KEEP(hull[i].planes[k].type);}
  }
  /* One bone and its parents: attachments and bone positions. */
  if(trial%4==0){
   static edict_t e;vec3_t at={0},turn={0};
   e.v.modelindex=q.model+1;e.v.frame=q.frame;e.v.sequence=q.sequence;
   VectorCopy(q.origin,e.v.origin);VectorCopy(q.angles,e.v.angles);
   memcpy(e.v.controller,q.control,4);memcpy(e.v.blending,q.blending,2);
   Mod_StudioGetAttachment(&e,rnd()%4,at,NULL);KEEP(at);
   Mod_GetBonePosition(&e,rnd()%data[q.model].h.numbones,at,turn);KEEP(at);KEEP(turn);
  }
 }
 fclose(results);return 0;
}
''', 'engine/common/mod_studio.c')

    def test_sound_updates(self):
        """The extra updates of a picture: none is lost that could be heard."""
        sound = (self.overlay / 'engine/client/sound/s_main.c').read_text()
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef unsigned uint;
static struct {int initialized;} snd={1};static struct {struct {int pfnGetSoundInterface;} dllFuncs;} clgame;
int hlp_sound_news;static uint hlp_sound_time,clock_now;static int dry=1;static unsigned updates,ticks;
uint HLP_AudioMicroseconds(void){return clock_now;}int HLP_HWAudioDry(void){return dry;}void hlp_vfs_prefetch_tick(void){ticks++;}
void HLP_ProfileAudio(int on){(void)on;}
static void S_UpdateChannelsImpl(void){updates++;}
''' + function(sound, 'static void S_UpdateChannels( void )\n{') + '\n' + function(sound, 'void S_ExtraUpdate( void )') + r'''
static void ask(int expected){const unsigned before=updates,read=ticks;S_ExtraUpdate();assert(updates==before+(expected>0)&&ticks==read+(expected==0));}
int main(void)
{
 clock_now=0xffffff00u; /* the clock turns over */
 S_UpdateChannels();ask(0);
 clock_now+=14999;ask(0);clock_now+=1;ask(1);ask(0);
 /* something new goes out with the next one */
 hlp_sound_news=1;ask(1);assert(!hlp_sound_news);ask(0);
 /* a sound that starts while the channels are being updated is still news */
 /* software mixing and a client library with its own sound keep every update */
 dry=0;ask(1);ask(1);dry=1;clgame.dllFuncs.pfnGetSoundInterface=1;ask(1);ask(1);clgame.dllFuncs.pfnGetSoundInterface=0;ask(0);
 snd.initialized=0;clock_now+=99999;ask(-1);snd.initialized=1;ask(1);
 /* four asks a picture of 20 to 60 ms: the gap stays below 15 ms and one ask */
 unsigned last=clock_now,longest=0,asks=0,before=updates;
 for(unsigned i=0;i<200000;i++){
  clock_now+=rand()%15000;asks++;const unsigned n=updates;S_ExtraUpdate();
  if(updates!=n){if(clock_now-last>longest)longest=clock_now-last;last=clock_now;}
 }
 assert(longest<30000&&updates-before<asks);
 printf("Sound updates: %u of %u, at most %u us apart\n",updates-before,asks,longest);
}
'''
        self.assertIn('hlp_sound_news = 0;hlp_sound_time = HLP_AudioMicroseconds();', sound)
        self.run_c('sound', code)

    def test_light_levels(self):
        """The luxels of a changed light style against R_BuildLightMap and the upload; kept words stay what they were."""
        surf = (VENDOR / 'ref/gl/gl_rsurf.c').read_text()
        gl = (PORT / 'renderer/gpu/of_gl1.c').read_text()
        style = (PORT / 'renderer/gpu/pocket_gl_stylelight.inc').read_text()
        world = (PORT / 'renderer/gpu/of_world.h').read_text()
        start = world.rindex('typedef struct', 0, world.index('} hlp_style_face;'))
        code = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned uint;typedef unsigned char byte;typedef int qboolean;typedef struct {byte r,g,b;} color24;
#define FBitSet(a,b) ((a)&(b))
#define SURF_DRAWTURB 1
#define ENGINE_LINEAR_GAMMA_SPACE 1
#define MAXLIGHTMAPS 4
#define true 1
#define false 0
#define Q_max(a,b) ((a)>(b)?(a):(b))
#define Q_rint(x) ((int)lrintf(x))
typedef struct {short lightextents[2];} mextrasurf_t;
typedef struct {int flags,dlightframe;byte styles[4];color24 *samples;mextrasurf_t *info;} msurface_t;
static struct {unsigned features;} *gp_host,host;static struct {uint16_t lightgammatable[1024];int framecount;} tr={.framecount=1};
static struct {float value;} gl_overbright={1},r_vbo_overbrightmode,*v_lightgamma=&gl_overbright;
static int R_HasEnabledVBO(void){return 0;}static int Mod_LightmappedWaterMinlight(void){return 0;}static float Mod_LightmappedWaterScale(void){return 1;}
static int size16(const msurface_t *s){(void)s;return 16;}static struct {int (*Mod_SampleSizeForFace)(const msurface_t *);} gEngfuncs={size16};
static int g_lightstylevalue[64];static uint r_blocklights[32*32*3];
static void R_AddDynamicLights(const msurface_t *s,int a,int b,int c){(void)s;(void)a;(void)b;(void)c;abort();}
''' + function(surf, 'static void R_BuildLightMap(') + '\n' + function(gl, 'static uint32_t hlp_row_to_565(') + '\n'
        code += world[start:world.index('} hlp_style_face;')] + '} hlp_style_face;\n'
        code += function(style, 'static void hlp_style_build(') + '\n#define HLP_LEVEL_WORDS 4096u\n#include "pocket_light_levels.inc"\n' + r'''
static uint32_t seed=197;static uint32_t rnd(void){seed=seed*1664525u+1013904223u;return seed>>8;}
int main(void)
{
 gp_host=&host;
 enum {FACES=40};static color24 samples[FACES][32*32*4];static msurface_t face[FACES];static mextrasurf_t info[FACES];
 static struct {uint32_t id[HLP_LEVEL_ID];uint16_t words[1024];unsigned n;} book[4000];unsigned pages=0,found=0,full=0;
 for(unsigned f=0;f<FACES;f++){
  face[f]=(msurface_t){.samples=samples[f],.info=info+f,.styles={255,255,255,255}};
  info[f].lightextents[0]=(short)(rnd()%(f%2?32:9)*16);info[f].lightextents[1]=(short)(rnd()%(f%2?32:9)*16);
  for(unsigned m=0,n=1+rnd()%4;m<n;m++)face[f].styles[m]=(byte)(rnd()%64);
  for(unsigned i=0;i<32*32*4;i++)samples[f][i]=(color24){(byte)rnd(),(byte)rnd(),(byte)(i%7?rnd():0)};
 }
 for(unsigned trial=0;trial<30000;trial++){
  if(trial%3000==0){
   for(unsigned i=0;i<1024;i++)tr.lightgammatable[i]=(uint16_t)(trial?powf((float)i/1023,0.4f+(float)trial/20000)*1023:i);
   pages++;
   for(unsigned i=0;i<sizeof book/sizeof *book;i++)book[i].n=0;
  }
  for(unsigned i=0;i<3;i++)g_lightstylevalue[rnd()%64]=(int)(rnd()%8*78)/(trial%2?1:3);
  const unsigned f=rnd()%FACES;msurface_t *s=face+f;
  const unsigned w=(unsigned)info[f].lightextents[0]/16+1,h=(unsigned)info[f].lightextents[1]/16+1,n=w*h;
  hlp_style_face style={.face=s,.samples=(const uint8_t *)s->samples,.gamma=tr.lightgammatable,.value={-1,-1,-1,-1},.w=(int)w,.h=(int)h};
  for(int m=0;m<4&&s->styles[m]!=255;m++)style.value[m]=g_lightstylevalue[s->styles[m]];
  static byte rgba[32*32*4];static uint16_t want[1024],built[1024];
  R_BuildLightMap(s,rgba,(int)w*4,true);
  for(unsigned j=0;j<h;j++)hlp_row_to_565(want+j*w,(const uint32_t *)(rgba+j*w*4),(int)w,0);
  hlp_style_build(built,&style,n);
  assert(!memcmp(built,want,n*2));
  /* the store */
  const uint32_t id[HLP_LEVEL_ID]={f+1,pages,(uint32_t)style.value[0],(uint32_t)style.value[1],(uint32_t)style.value[2],(uint32_t)style.value[3],trial%5==0};
  int known;const unsigned used=hlp_level_used;
  uint16_t *kept=(uint16_t *)hlp_level_find(id,(n+1)/2,&known);
  if(!kept){assert((n+1)/2>HLP_LEVEL_WORDS/16u&&!known);continue;}
  if(known){found++;assert(!memcmp(kept,want,n*2)&&hlp_level_used==used);}
  else{assert(kept>=(uint16_t *)hlp_level_words&&kept+n<=(uint16_t *)(hlp_level_words+HLP_LEVEL_WORDS));full+=hlp_level_used<used;memcpy(kept,want,n*2);}
 }
 assert(found>1000&&full);
 /* ids that differ in a single word */
 memset(hlp_level_slots,0,sizeof hlp_level_slots);hlp_level_used=0;
 unsigned again=0;
 for(unsigned trial=0;trial<200000;trial++){
  uint32_t id[HLP_LEVEL_ID]={1,1,1,1,1,1,1};
  const unsigned at=rnd()%HLP_LEVEL_ID,value=1+rnd()%200;id[at]=value;
  const uint32_t mark=value>1?at*256+value:1;
  int known;uint32_t *word=hlp_level_find(id,1,&known);
  if(known){again++;assert(*word==mark);}else *word=mark;
 }
 assert(again>50000&&again<200000);
 printf("Light levels: 30000 faces as R_BuildLightMap makes them, %u found again, store emptied %u times\n",found,full);
}
'''
        self.run_c('levels', code)

    def test_keyed_copies(self):
        """A keyed copy leaves out exactly the texels the alpha test rejects."""
        gpu = PORT / 'renderer/gpu'
        state = (gpu / 'pocket_gl_state_key.inc').read_text()
        code = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define GL_GREATER 0x204
#define GL_GEQUAL 0x206
#define GL_ALWAYS 0x207
#define GL_SRC_ALPHA 0x302
#define GL_ONE_MINUS_SRC_ALPHA 0x303
#define OFQ2_CAP_VERT_TRI_RGB 1
static int hlp_paint;
typedef struct {uint32_t addr;uint16_t width,height;} ofq2_texture_t;
typedef struct {uint16_t *texels;uint8_t *alpha;int w,h;uint32_t version;uint8_t keyed;int dynamic,gtex_valid,partial_alpha;ofq2_texture_t gtex;} ofgl_tex_t;
static int ofgl_blend_on,hlp_alpha_test=1,hlp_alpha_func=GL_GREATER,ofgl_depth_test,ofgl_depth_mask,hlp_depth_func,hlp_blend_src,hlp_blend_dst;
static int hlp_fog_on,hlp_scissor_on,hlp_shader_ready,hlp_color_mask=65535,hlp_state_new,hlp_light_active,ofgl_gpu_pending;
static float hlp_alpha_ref;static struct {float value;} key_on={1},*hlp_alphakey_cv=&key_on;
static int hlp_fragment_blend_mode(void){return 0;}static int hlp_alpha_enabled(void){return 1;}static int hlp_fragment_enabled(void){return 1;}
static int ofgl_supports(int c){(void)c;return 1;}static int hlp_cpu_state_required(const ofgl_tex_t *t){(void)t;return 0;}static void hlp_state_forget(void){hlp_state_new=1;}
static uint32_t epoch=1;static uint32_t OFQ2_FastEpoch(void){return epoch;}
static uint8_t tier[1<<16];static uint32_t tier_used;static int slow_port;
static uint32_t OFQ2_FastAlloc(uint32_t n){if(tier_used+n>sizeof tier)return ~0u;tier_used+=n;return tier_used-n;}
static int OFQ2_TexIsFast(const ofq2_texture_t *t){return t->addr!=0;}static void OFQ2_Finish(void){}
static int hlp_upload_cmd(void){return !slow_port;}
static void put(uint32_t to,const void *p,unsigned n){assert(to+n<=sizeof tier);memcpy(tier+to,p,n);}
static void HLP_GPU_FastUpload(uint32_t to,const void *p,unsigned n,int flush){(void)flush;put(to,p,n);}static void OFQ2_FastWrite(uint32_t to,const void *p,unsigned n){put(to,p,n);}
static void OFQ2_TexSetFast(ofq2_texture_t *t,uint32_t at,uint16_t w,uint16_t h){*t=(ofq2_texture_t){at,w,h};}
#include "pocket_gl_keyed.inc"
''' + state.replace('static unsigned hlp_state_reference(void)', 'static __attribute__((unused)) unsigned hlp_state_reference(void)') + r'''
static uint32_t seed=197;static uint32_t rnd(void){seed=seed*1664525u+1013904223u;return seed>>8;}
/* the test of the material shader and of the CPU rasterizer for a batch of full alpha (hlp_alpha_key) */
static int passes(unsigned alpha){const float ref=hlp_alpha_ref*65025.0f,a=(float)(alpha*255u);return hlp_alpha_func==GL_GREATER?a>ref:a>=ref;}
int main(void)
{
 unsigned copies=0,none=0,refused=0;
 for(unsigned n=0;n<60000;n++){
  hlp_alpha_func=n%2?GL_GREATER:GL_GEQUAL;
  hlp_alpha_ref=n<1024?(float)(n/2)/255.0f:n%3?(float)(rnd()%65026)/65025.0f:(float)(rnd()%1000)/997.0f;
  hlp_state_look();
  for(unsigned a=0;a<256;a++)assert(!hlp_state_least||(a>=hlp_state_least)==passes(a));
  if(!hlp_state_least){none++;assert(hlp_alpha_ref>=1.0f||(hlp_alpha_func==GL_GEQUAL&&hlp_alpha_ref==0));}
 }
 static uint16_t texels[64*64];static uint8_t alpha[64*64];
 for(unsigned n=0;n<3000;n++){
  ofgl_tex_t t={.texels=texels,.alpha=alpha,.w=2<<rnd()%5,.h=1<<rnd()%6,.version=n+1,.gtex_valid=1,.gtex={.addr=4}};
  for(int i=0;i<t.w*t.h;i++){texels[i]=(uint16_t)(1+rnd()%65535);alpha[i]=(uint8_t)(rnd()%3?255*(rnd()&1):rnd());}
  hlp_alpha_func=GL_GREATER;hlp_alpha_ref=(float)(rnd()%255)/255.0f;slow_port=n%5==0;hlp_state_look();
  assert(!hlp_keyed_find(&t));
  const ofq2_texture_t *c=hlp_keyed_make(&t);
  if(!c){refused++;epoch++;tier_used=0;continue;} /* all places taken; the tier begins again */
  copies++;assert(c->width==t.w&&c->height==t.h&&hlp_keyed_find(&t)==c);
  const uint16_t *k=(const uint16_t *)(tier+c->addr);
  for(int i=0;i<t.w*t.h;i++)assert(k[i]==(passes(alpha[i])?texels[i]:0));
  /* stale with another reference, another picture, another epoch */
  const unsigned least=hlp_state_least;hlp_state_least=least+1;assert(!hlp_keyed_find(&t));hlp_state_least=least;
  t.version++;assert(!hlp_keyed_find(&t));t.version--;epoch++;assert(!hlp_keyed_find(&t));epoch--;assert(hlp_keyed_find(&t)==c);
 }
 assert(copies>2000&&none&&refused&&refused<100);
 printf("Keyed copies: least alpha for 60000 references, %u copies texel by texel\n",copies);
}
'''
        self.run_c('keyed', code)


if __name__ == '__main__':
    unittest.main()
