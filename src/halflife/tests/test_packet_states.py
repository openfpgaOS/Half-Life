"""tools/client_work_overlay.py leaves out repeated work, and nothing else.

The engine's own client and server units are linked twice, with and without
that step, and run against each other over the same random world (see
packet_states_test.c). Both have to print the same trace."""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'tools'))
import build_xash
from test_simulation_work import native
from test_trace_bounds import function

XASH = ROOT / 'src/halflife/vendor/xash3d'
UNITS = ('engine/client/cl_frame.c', 'engine/client/dll_int/cl_pmove.c', 'engine/client/dll_int/cl_game.c',
         'engine/client/parse/cl_parse.c', 'engine/common/net_encode.c', 'engine/common/net_buffer.c',
         'public/crtlib.c', 'public/xash3d_mathlib.c')
# Units whose static functions the driver calls.
OPENED = {
    'engine/server/sv_frame.c': 'void test_write_frame( sv_client_t *cl, sizebuf_t *msg )\n'
                                '{ SV_WriteClientdataToMessage( cl, msg ); SV_WriteEntitiesToClient( cl, msg ); }\n',
    'engine/server/sv_client.c': 'void test_client_move( sv_client_t *cl, sizebuf_t *msg ) { SV_ParseClientMove( cl, msg ); }\n',
    'engine/client/cl_main.c': 'void test_write_packet( void )\n'
                               '{ cl_cmdbackup.value = 2.0f; cl_cmdrate.value = 60.0f; CL_WritePacket(); }\n'}
INCLUDES = ('public', 'common', 'engine', 'engine/common', 'engine/common/imagelib', 'engine/common/soundlib',
            'engine/client', 'engine/client/vgui', 'engine/server', 'engine/platform', 'pm_shared', 'filesystem',
            'ref/common', '3rdparty/library_suffix/include', '3rdparty/MultiEmulator/include', '3rdparty/miniz')
ENVIRONMENT = {**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'}


def overlay(out, shortened):
    """The engine's sources as the port builds them, with or without the step under test."""
    if shortened:
        build_xash.configure(XASH, out, 'gpu')
    else:
        with mock.patch.object(build_xash.client_work_overlay, 'apply', lambda overlay: None):
            build_xash.configure(XASH, out, 'gpu')
    return out


def program(sources, out, *options):
    out.mkdir()
    tree = sources / 'overlay'
    includes = [tree / p for p in ('common', 'public', '3rdparty/library_suffix/include', 'engine', 'engine/client')]
    includes += [sources / 'include', *(ROOT / 'src/halflife' / p for p in ('game', 'xash', 'platform')), tree, XASH]
    includes += [XASH / p for p in INCLUDES]
    flags = ['-std=gnu11', '-O1', '-w', '-fcommon', '-fno-pie', '-fno-strict-aliasing', '-fwrapv',
             '-ffunction-sections', '-fdata-sections', '-DENGINE_DLL=1', '-include',
             str(sources / 'include/pocket_config.h'), *options, *(f'-I{p}' for p in includes)]
    units = [ROOT / 'src/halflife/tests/packet_states_test.c']
    units += [tree / u if (tree / u).exists() else XASH / u for u in UNITS]
    for name, call in OPENED.items():
        units.append(out / ('open_' + Path(name).name))
        units[-1].write_text(f'#include "{tree / name}"\n{call}')
    compiler = os.environ.get('CC', 'cc')
    objects = [out / (unit.stem + '.o') for unit in units]
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        list(pool.map(lambda job: subprocess.run([compiler, *flags, '-c', str(job[0]), '-o', str(job[1])], check=True),
                      zip(units, objects)))
    # The units refer to most of the engine; what runs here is defined in the driver.
    subprocess.run([compiler, '-no-pie', *(o for o in options if o.startswith('-fsan')), *map(str, objects),
                    '-Wl,--gc-sections', '-Wl,--unresolved-symbols=ignore-all', '-lm', '-o', str(out / 'test')], check=True)
    return out / 'test'


def trace(path, seed, levels=3, packets=300):
    return subprocess.run([path, str(seed), str(levels), str(packets)], check=True, capture_output=True, text=True,
                          errors='replace', env=ENVIRONMENT)


class PacketStatesTests(unittest.TestCase):
    def test_same_trace_as_upstream(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            short, long = overlay(out / 'short', True), overlay(out / 'long', False)
            ring = '-DHLP_RingState(p)=(&cls.packet_entities[(p)%cls.num_client_entities])'
            programs = [program(short, out / 'a', '-fsanitize=address'), program(long, out / 'b', ring),
                        program(short, out / 'c', '-DHLP_CHECK_STATES=1')]
            with ThreadPoolExecutor(os.cpu_count()) as pool:
                for seed, runs in enumerate(zip(*(pool.map(lambda seed, p=p: trace(p, seed), range(1, 17)) for p in programs)), 1):
                    new, upstream, checked = runs
                    self.assertTrue(upstream.stdout.endswith('end\n'))
                    self.assertNotIn('UNNOTICED', new.stdout)
                    self.assertEqual(new.stdout, upstream.stdout, f'seed {seed}')
                    self.assertEqual(new.stdout, checked.stdout, f'seed {seed}')
                    # the comparison built into the engine (HLP_CHECK_STATES=1) agrees, and had something to compare
                    reports = [line for line in checked.stderr.splitlines() if 'HLP_' in line]
                    self.assertTrue(reports)
                    for line in reports:
                        self.assertRegex(line, r'packets \d+ .*differences 0$')
                    last = [line.split() for line in reports if 'settled' in line][-1]
                    self.assertGreater(int(last[last.index('settled') + 1]), 10000)

    def test_light_styles(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            code = LIGHT_STYLES
            for name, shortened in (('short', True), ('long', False)):
                tree = overlay(out / name, shortened) / 'overlay'
                light = (tree / 'ref/common/ref_light.c').read_text()
                tent = (tree / 'engine/client/cl_tent.c').read_text()
                if shortened:
                    code += 'static int hlp_client_styles_full=1;static unsigned char hlp_animated_styles[MAX_LIGHTSTYLES];static int hlp_animated_count;\n'
                for text, signature in ((light, 'void CL_RunLightStyles('), (tent, 'static void CL_ClearLightStyles('),
                                        (tent, 'void CL_SetLightstyle(')):
                    code += function(text, signature).replace('CL_', name + '_', 1).replace('cl.lightstyles', name + '_styles').replace(
                        'g_lightstylevalue', name + '_value') + '\n'
            native(code + LIGHT_STYLES_MAIN)


LIGHT_STYLES = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#define MAX_LIGHTSTYLES 256
#define STYLE_LERPING_THRESHOLD 3.0f
#define unlikely(x) (x)
#define true 1
#define false 0
#define S_WARN ""
#define Con_Printf(...) ((void)0)
#define Con_Reportf(...) ((void)0)
#define Q_strncpy(a,b,n) copy(a,b,n)
typedef int qboolean;
typedef struct {char pattern[256];float map[256];int length;float value;qboolean interp;float time;}lightstyle_t;
typedef struct {const void *lightdata;}model_t;
typedef struct {const model_t *models[2];double time,oldtime;int paused;}state_t;
typedef struct {float value;}convar_t;
static int copy(char *a,const char *b,int n){int i=0;for(;b[i]&&i<n-1;i++)a[i]=b[i];a[i]=0;return i;}
static state_t state;static const state_t *const gp_cl=&state;
static convar_t fullbright,lerping={1};static const convar_t *const r_fullbright=&fullbright,*const cl_lightstyle_lerping=&lerping;
static lightstyle_t short_styles[MAX_LIGHTSTYLES],long_styles[MAX_LIGHTSTYLES];
static int short_value[MAX_LIGHTSTYLES],long_value[MAX_LIGHTSTYLES];
'''
LIGHT_STYLES_MAIN = r'''
static unsigned seed=197;
static unsigned rnd(void){seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;return seed;}
int main(void){
 static const char *patterns[]={"m","a","","mmnmmommommnonmmonqnmmo","abcdefghijklmnopqrstuvwxyzyxwvutsrqponmlkjihgfedcba","mamamamamama","z","jklmnopqrstuvwxyzyxwvutsrqponmlkj","nmonqnmomnmomomno","mz"};
 model_t lit={&lit},dark={0};int animated=0;
 for(int trial=0;trial<60000;trial++){
  if(trial%5000==0){short_ClearLightStyles();long_ClearLightStyles();state.models[1]=0;
   for(int i=0;i<12;i++){const char *p=patterns[rnd()%10];short_SetLightstyle(i,p,0);long_SetLightstyle(i,p,0);}}
  if(rnd()%100==0){int s=rnd()%MAX_LIGHTSTYLES;const char *p=patterns[rnd()%10];float t=(rnd()%100)*0.05f;short_SetLightstyle(s,p,t);long_SetLightstyle(s,p,t);}
  if(rnd()%50==0)state.models[1]=rnd()%8?&lit:rnd()%2?&dark:0;
  if(rnd()%200==0)fullbright.value=rnd()%4==0;
  if(rnd()%100==0)lerping.value=rnd()%4!=0;
  if(rnd()%50==0)state.paused=rnd()%4==0;
  state.oldtime=state.time;state.time+=(rnd()%130)*0.001;
  short_RunLightStyles(short_styles);long_RunLightStyles(long_styles);
  assert(!memcmp(short_value,long_value,sizeof(short_value)));
  for(int i=0;i<MAX_LIGHTSTYLES;i++){
   assert(!memcmp(short_styles[i].pattern,long_styles[i].pattern,256)&&short_styles[i].length==long_styles[i].length);
   if(long_styles[i].length>1){animated++;assert(short_styles[i].time==long_styles[i].time);}
  }
 }
 assert(animated>100000);
 puts("Light styles: 60000 pictures with changing patterns, pauses and maps");
}
'''

if __name__ == '__main__':
    unittest.main()
