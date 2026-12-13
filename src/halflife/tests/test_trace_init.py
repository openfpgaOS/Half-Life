"""Compare trace bytes and move setup with the unmodified engine routines."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'tools'))
from build_xash import configure
from test_trace_bounds import function


def structure(text, name):
    end = text.index('} ' + name + ';') + len('} ' + name + ';')
    return text[text.rindex('typedef struct', 0, end):end]


class TraceInitTest(unittest.TestCase):
    def test_trace_bytes_and_move_setup(self):
        source = ROOT / 'src/halflife/vendor/xash3d'
        const = (source / 'common/const.h').read_text()
        pmove = (source / 'common/pmove.h').read_text()
        local = (source / 'engine/common/pm_local.h').read_text()
        world = (source / 'engine/server/sv_world.c').read_text()
        code = r'''
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef float vec3_t[3];
typedef int qboolean;
typedef struct edict_s { int id; } edict_t;
#define VectorCopy(a,b) do { for(int k=0;k<3;k++)(b)[k]=(a)[k]; } while(0)
#define VectorSet(a,x,y,z) do { (a)[0]=(x);(a)[1]=(y);(a)[2]=(z); } while(0)
#define Vec3(a) { (a)[0],(a)[1],(a)[2] }
#define FBitSet(a,b) ((a)&(b))
#define GAME_EXPORT
#define ENGINE_QUAKE_COMPATIBLE 1
#define MOVE_MISSILE 2
'''
        code += structure(const, 'plane_t') + '\n'
        code += structure(const, 'trace_t') + '\n'
        code += structure(pmove, 'pmplane_t') + '\n'
        code += structure(pmove, 'pmtrace_t') + '\n'
        code += '#include "pocket_trace_init.h"\n'
        code += function(local, 'static inline void PM_InitTrace(') + '\n'
        code += function(local, 'static inline void PM_InitPMTrace(') + '\n'
        code += structure(world, 'moveclip_t') + '\n'
        code += r'''
static struct { int features; } host;
static struct { edict_t *trace_ent; } globals;
static struct { void *unused; typeof(globals) *globals; } svgame={0,&globals};
static int sv_areanodes;
static edict_t entities[2];
static trace_t input_trace,global_trace;
static vec3_t start,finish,mins,maxs;
static int expected_type,expected_monster,expected_brush,calls;
static edict_t *expected_entity;
static edict_t *SV_EdictNum(int i){return entities+i;}
static void SV_ClipMoveToEntity(edict_t *e,const vec3_t a,vec3_t lo,vec3_t hi,
                              const vec3_t b,trace_t *out){
    assert(e==entities&&a==start&&b==finish&&lo==mins&&hi==maxs);
    memcpy(out,&input_trace,sizeof *out);
}
static void World_MoveBounds(const vec3_t a,vec3_t lo,vec3_t hi,const vec3_t b,
                             vec3_t outlo,vec3_t outhi){
    for(int k=0;k<3;k++){
        outlo[k]=fminf(a[k],b[k])+lo[k]-1;
        outhi[k]=fmaxf(a[k],b[k])+hi[k]+1;
    }
}
static void check_clip(moveclip_t *c){
    assert(c->start==start&&c->mins==mins&&c->maxs==maxs);
    assert(!memcmp(c->end,input_trace.endpos,sizeof(vec3_t)));
    assert(c->type==(expected_type&255)&&c->ignoretrans==(expected_type>>8));
    assert(c->passedict==(expected_entity?expected_entity:entities));
    assert(c->monsterclip==expected_monster);
    for(int k=0;k<3;k++){
        float lo=!expected_brush&&c->type==MOVE_MISSILE?-15:mins[k];
        float hi=!expected_brush&&c->type==MOVE_MISSILE?15:maxs[k];
        assert(c->mins2[k]==lo&&c->maxs2[k]==hi);
        assert(c->boxmins[k]==fminf(start[k],input_trace.endpos[k])+lo-1);
        assert(c->boxmaxs[k]==fmaxf(start[k],input_trace.endpos[k])+hi+1);
    }
    trace_t expected;
    memcpy(&expected,&input_trace,sizeof expected);
    expected.fraction=1;
    assert(!memcmp(&c->trace,&expected,sizeof expected));
    calls++;
}
static void SV_ClipToLinks(int node,moveclip_t *c){(void)node;assert(!expected_brush);check_clip(c);}
static void HLP_ClipToLinks(moveclip_t *c){SV_ClipToLinks(sv_areanodes,c);} /* the cache: test_clip_region.py */
/* The world trace memo serves the walk's exact result: test_monster_traces.py */
static void HLP_WorldTrace(edict_t *e,const vec3_t a,vec3_t lo,vec3_t hi,const vec3_t b,trace_t *out){SV_ClipMoveToEntity(e,a,lo,hi,b,out);}
static void SV_ClipToWorldBrush(int node,moveclip_t *c){(void)node;assert(expected_brush);check_clip(c);}
static void SV_ClipToPortals(int node,moveclip_t *c){(void)node;check_clip(c);}
static int hlp_portal_links=1; /* a portal is linked: the portal walk runs as in the original */
static void SV_CopyTraceToGlobal(trace_t *trace){memcpy(&global_trace,trace,sizeof *trace);}
'''
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            configure(source, out / 'port', 'gpu')
            changed = (out / 'port/overlay/engine/server/sv_world.c').read_text()
            for name in ('SV_Move', 'SV_MoveNoEnts'):
                signature = ('trace_t ' if name == 'SV_Move' else 'trace_t GAME_EXPORT ') + name + '('
                code += function(world, signature).replace(name+'(', 'Original_'+name+'(') + '\n'
                fast = function(changed, signature).replace(name+'(', 'Fast_'+name+'(')
                # Poison the removed initializer so a forgotten field is visible
                # regardless of what happened to be on the host's stack.
                for declaration in ('moveclip_t clip;', 'moveclip_t\tclip;'):
                    fast = fast.replace(declaration, declaration+'memset(&clip,0xa5,sizeof clip);')
                code += fast + '\n'
            code += r'''
static uint32_t rng=197;
static uint32_t random_word(void){return rng=rng*1664525u+1013904223u;}
int main(void){
    for(unsigned i=0;i<100000;i++){
        vec3_t end;
        for(int k=0;k<3;k++){uint32_t bits=random_word();memcpy(end+k,&bits,4);}
        trace_t a,b;pmtrace_t c,d;
        memset(&a,0xa5,sizeof a);memset(&b,0x5a,sizeof b);
        memset(&c,0xa5,sizeof c);memset(&d,0x5a,sizeof d);
        PM_InitTrace(&a,end);HLP_InitTrace(&b,end);
        PM_InitPMTrace(&c,end);HLP_InitPMTrace(&d,end);
        assert(!memcmp(&a,&b,sizeof a)&&!memcmp(&c,&d,sizeof c));
        if(i<sizeof a/4-2){
            PM_InitTrace(&a,(float *)&a+i);HLP_InitTrace(&b,(float *)&b+i);
            assert(!memcmp(&a,&b,sizeof a));
        }
        if(i<sizeof c/4-2){
            PM_InitPMTrace(&c,(float *)&c+i);HLP_InitPMTrace(&d,(float *)&d+i);
            assert(!memcmp(&c,&d,sizeof c));
        }
    }
    for(unsigned i=0;i<4096;i++){
        for(int k=0;k<3;k++){
            start[k]=(int)(random_word()%40000)-20000;
            finish[k]=(int)(random_word()%40000)-20000;
            mins[k]=-(int)(random_word()%32);maxs[k]=random_word()%32;
        }
        HLP_InitTrace(&input_trace,finish);
        input_trace.fraction=(i%5)*.25f;input_trace.ent=entities+1;
        input_trace.hitgroup=i%8;input_trace.startsolid=i&1;
        expected_type=(i%3)|((i%4)<<8);
        expected_entity=i&4?entities+1:NULL;host.features=i&1;
        for(expected_brush=0;expected_brush<2;expected_brush++){
            int monster=(i>>1)&1;
            expected_monster=!expected_brush&&monster&&!host.features;
            calls=0;
            trace_t a=expected_brush?Original_SV_MoveNoEnts(start,mins,maxs,finish,expected_type,expected_entity):
                Original_SV_Move(start,mins,maxs,finish,expected_type,expected_entity,monster);
            int original_calls=calls;
            trace_t global_expected=global_trace;
            calls=0;
            trace_t b=expected_brush?Fast_SV_MoveNoEnts(start,mins,maxs,finish,expected_type,expected_entity):
                Fast_SV_Move(start,mins,maxs,finish,expected_type,expected_entity,monster);
            assert(calls==original_calls&&calls==(input_trace.fraction?2:0));
            assert(!memcmp(&a,&b,sizeof a));
            assert(!memcmp(&global_trace,&global_expected,sizeof global_trace));
        }
    }
    puts("Trace setup: 200000 exact initializers, aliased ends, 8192 poisoned move comparisons");
}
'''
            (out / 'test.c').write_text(code)
            subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-O2', '-fno-strict-aliasing',
                            '-fsanitize=address,undefined', '-I'+str(ROOT / 'src/halflife/xash'),
                            str(out / 'test.c'), '-lm', '-o', str(out / 'test')], check=True)
            subprocess.run([out / 'test'], check=True,
                           env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})
