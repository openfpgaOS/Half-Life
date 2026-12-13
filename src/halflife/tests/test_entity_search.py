"""Compare the actual original and generated entity search under mutations."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[3]
sys.path.insert(0,str(ROOT/'tools'))
from build_xash import configure

def search(text):
    start=text.index('static edict_t *GAME_EXPORT SV_FindEntityByString(')
    return text[start:text.index('\n/*',start)]

class EntitySearchTests(unittest.TestCase):
    def test_original_semantics(self):
        with tempfile.TemporaryDirectory() as directory:
            out=Path(directory)
            configure(ROOT/'src/halflife/vendor/xash3d',out/'port','gpu')
            original=(ROOT/'src/halflife/vendor/xash3d/engine/server/sv_game.c').read_text()
            optimized=(out/'port/overlay/engine/server/sv_game.c').read_text()
            begin=original.index('static const TYPEDESCRIPTION gEntvarsDescription[] =')
            fields=original[begin:original.index('\n};',begin)+3]
            code=r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
typedef unsigned char byte;
typedef int string_t;
typedef struct {string_t classname,globalname,model,viewmodel,weaponmodel,target,targetname,netname,message,noise,noise1,noise2,noise3;} entvars_t;
typedef struct {int free,client,spawned;entvars_t v;} edict_t;
typedef struct {const char *fieldName;int fieldType,fieldOffset;} TYPEDESCRIPTION;
enum {FIELD_STRING,FIELD_MODELNAME,FIELD_SOUNDNAME};
#define DEFINE_ENTITY_FIELD(n,t) {#n,t,offsetof(entvars_t,n)}
#define GAME_EXPORT
#define COM_StringEmptyOrNULL(s) (!(s)||!*(s))
#define Q_strcmp strcmp
#define ARRAYSIZE(a) (sizeof(a)/sizeof(*(a)))
#define NUM_FOR_EDICT(e) ((int)((e)-svgame.edicts))
#define ASSERT assert
#define S_ERROR ""
#define Con_Printf(...) ((void)0)
static struct {const char *pStringBase;} globals;
static struct {edict_t *edicts;int numEntities;struct {const char *(*pfnGetString)(string_t);} physFuncs;typeof(globals) *globals;} svgame;
static struct {int maxclients;} svs;
static struct {int max_edicts;} gi,*GI=&gi;
static edict_t pool[4096];
static const char strings[][32]={"","monster_scientist","monster_barney","func_door","func_door_rotating","alien","test_target","loop","MODEL.MDL"};
static void HLP_PhysicsChanged(void){}
static void HLP_BlockersChanged(void){}
static void HLP_PusherInvalidate(void){}
static void HLP_SpatialInvalidate(void){}
static void HLP_ScheduleInvalidate(void){}
static void HLP_PackInvalidate(void){}void HLP_AimInvalidate(void){}
static unsigned hook_calls;
static const char *hook(string_t id){hook_calls++;return id==32?NULL:globals.pStringBase+(id==64?0:id);}
static const char *SV_GetString(string_t id){return svgame.physFuncs.pfnGetString?svgame.physFuncs.pfnGetString(id):globals.pStringBase+id;}
static edict_t *SV_EdictNum(int n){return n>=0&&n<GI->max_edicts?svgame.edicts+n:NULL;}
static int SV_IsValidEdict(edict_t *p){return p&&p>=svgame.edicts&&p<svgame.edicts+GI->max_edicts&&!p->free;}
static void *SV_ClientFromEdict(edict_t *p,int spawned){return p->client&&(!spawned||p->spawned)?p:NULL;}
'''
            code+=fields+'\n'+search(original).replace('SV_FindEntityByString','reference')
            code+=(ROOT/'src/halflife/xash/pocket_entity_index.inc').read_text()+'\n'
            code+=search(optimized).replace('SV_FindEntityByString','optimized')
            code+=r'''
static uint32_t seed=197;
static uint32_t rnd(void){seed=seed*1664525u+1013904223u;return seed;}
int main(void){
    svgame.edicts=pool;svgame.globals=&globals;globals.pStringBase=&strings[0][0];
    for(unsigned i=0;i<4096;i++)for(unsigned f=0;f<13;f++)
        *(string_t *)((byte *)&pool[i].v+gEntvarsDescription[f].fieldOffset)=(rnd()%9)*32;
    char field[32],value[32];
    /* Whole-struct restore must bypass the index until the final store. */
    HLP_EntityIndexSuspend(1);memset(&pool[5].v,0,sizeof(pool[5].v));HLP_EntityIndexSuspend(-1);
    for(unsigned trial=0;trial<150000;trial++){
        gi.max_edicts=800;svgame.numEntities=trial%17==0?850:700;svs.maxclients=trial%11==0?8:1;
        if(trial%29==0){gi.max_edicts=4000;svgame.numEntities=3800;}
        unsigned change=rnd()%1024,f=rnd()%13;
        HLP_EntityStringStore((byte *)&pool[change].v+gEntvarsDescription[f].fieldOffset,(rnd()%9)*32);
        pool[change].free=rnd()&1;pool[change].client=rnd()&1;pool[change].spawned=rnd()&1;
        strcpy(field,trial%19?gEntvarsDescription[rnd()%13].fieldName:"invalid_field");
        strcpy(value,strings[rnd()%9]);
        svgame.physFuncs.pfnGetString=trial%7?NULL:hook;
        edict_t *start=trial%5?pool+rnd()%900:NULL;
        const char *query=trial%23?value:NULL;
        hook_calls=0;edict_t *a=reference(start,field,query);unsigned calls=hook_calls;
        hook_calls=0;edict_t *b=optimized(start,field,query);
        assert(a==b&&hook_calls==calls);
    }
    puts("Entity search: ordering, free/reused/renamed slots, changing query buffers, clients and custom string hooks match upstream");
}
'''
            (out/'test.c').write_text(code)
            subprocess.run([os.environ.get('CC','cc'),'-std=gnu11','-O2','-fno-strict-aliasing',
                            '-fsanitize=address,undefined',str(out/'test.c'),'-o',str(out/'test')],check=True)
            subprocess.run([str(out/'test')],env=dict(os.environ,ASAN_OPTIONS='detect_leaks=0'),check=True)

if __name__=='__main__':unittest.main()
