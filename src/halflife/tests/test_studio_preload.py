"""Check sequence warming's paths, bounded memory use and demand fallback."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[3]
class StudioPreloadTests(unittest.TestCase):
    def test_external_sequence_groups(self):
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#define MAXSTUDIOGROUPS 16
typedef unsigned char byte;
typedef long fs_offset_t;
enum {false=0,mod_studio=3};
typedef struct {void *data;} cache_user_t;
typedef struct {int numseqgroups,seqgroupindex,length;} studiohdr_t;
typedef struct {char name[64];} mstudioseqgroup_t;
typedef struct {int type;cache_user_t cache;void *submodels;} model_t;
static int com_studiocache,headroom=1,loads,allocations;
static unsigned pose_resets,cancels,hints;
static int idle=1;
void hlp_vfs_prefetch_cancel(void){cancels++;}
int hlp_vfs_prefetch_idle(void){return idle;}
static int ready,room=1;
int hlp_filesystem_HLP_PrefetchAsset(const char *name,int mode){
 assert(!strchr(name,'\\'));assert(strstr(name,"scientist"));
 if(mode==3)return ready; /* a question, never a read */
 assert(mode==1);hints++;return 0;
}
int HLP_ZoneCanWarm(size_t n){assert(n==200000);return room;}
void HLP_PrefetchLevelReset(void){}
void HLP_VisualPoseReset(void){pose_resets++;}
void HLP_RigidPoseReset(void){}
#define Q_strncpy(a,b,n) snprintf(a,n,"%s",b)
static void COM_FixSlashes(char *p){for(;*p;p++)if(*p=='\\')*p='/';}
static void *Mod_CacheCheck(cache_user_t *c){return c->data;}
static void *Mem_Calloc(int pool,size_t n){(void)pool;allocations++;return calloc(1,n);}
static fs_offset_t FS_FileSize(const char *name,int unused){
 (void)unused;assert(!strchr(name,'\\'));return strstr(name,"missing")?-1:200000;
}
static void Mod_LoadCacheFile(const char *name,cache_user_t *slot){
 assert(!strncmp(name,"models/scientist",16));assert(!slot->data);slot->data=(void *)(uintptr_t)(++loads);
}
int HLP_ZoneCanPreload(size_t n){assert(n==200000);return headroom;}
#include "pocket_studio_preload.inc"
int main(void){
 struct {studiohdr_t header;mstudioseqgroup_t groups[8];} data;
 memset(&data,0,sizeof data);data.header=(studiohdr_t){8,sizeof(studiohdr_t),sizeof data};
 for(int i=1;i<8;i++)snprintf(data.groups[i].name,64,"models\\scientist%02d.mdl",i);
 model_t model={mod_studio,{&data},NULL};
 HLP_StudioPreloadReset();headroom=0;HLP_StudioPreloadModel(&model);assert(!loads&&!allocations);
 assert(pose_resets==1&&cancels==1);
 idle=0;HLP_StudioPrefetchTick();assert(!hints);idle=1;
 HLP_StudioPrefetchTick();assert(hints==1&&!loads); /* asked for, not waited for */
 idle=0;HLP_StudioPrefetchTick();assert(hints==2&&!loads); /* its own read is running */
 ready=1;room=0;HLP_StudioPrefetchTick();assert(!loads&&!allocations); /* no memory to keep it: next */
 room=1;HLP_StudioPrefetchTick();assert(!loads); /* bridge busy with something else */
 idle=1;HLP_StudioPrefetchTick();assert(loads==1&&allocations==1); /* group 2, kept */
 HLP_StudioPrefetchTick();HLP_StudioPrefetchTick();assert(loads==3);
 ready=0;free(model.submodels);model.submodels=NULL;loads=allocations=0;hints=1;HLP_StudioPreloadReset();headroom=0;HLP_StudioPreloadModel(&model);
 assert(pose_resets==2);
 headroom=1;HLP_StudioPreloadModel(&model);assert(loads==5&&allocations==1&&HLP_StudioPreloadBytes()==1000000);
 HLP_StudioPreloadModel(&model);assert(loads==5&&allocations==1);
 cache_user_t *cache=model.submodels;assert(cache[5].data&&!cache[6].data&&!cache[7].data);
 ready=1;for(unsigned i=0;i<16;i++)HLP_StudioPrefetchTick();
 assert(loads==7&&cache[6].data&&cache[7].data); /* resident groups skipped, 6 and 7 kept */
 ready=0;loads=0;hints=3;
 free(cache);model.submodels=NULL;loads=allocations=0;HLP_StudioPreloadReset();
 for(unsigned i=0;i<16;i++)HLP_StudioPrefetchTick();assert(hints==3&&cancels==3);
 data.header.numseqgroups=3;strcpy(data.groups[1].name,"missing.mdl");memset(data.groups[2].name,'x',64);
 HLP_StudioPreloadModel(&model);assert(!loads&&!allocations);
 data.header.seqgroupindex=data.header.length;HLP_StudioPreloadModel(&model);assert(!loads&&!allocations);
 model.cache.data=NULL;HLP_StudioPreloadModel(&model);HLP_StudioPreloadModel(NULL);
 puts("Studio preload: Windows path normalization, shared cache reuse, 1 MiB limit, pressure and missing-file fallback passed");
}
'''
        with tempfile.TemporaryDirectory() as d:
            out=Path(d);(out/'test.c').write_text(code)
            subprocess.run([os.environ.get('CC','cc'),'-std=c11','-O2','-fsanitize=address,undefined',
                            '-I'+str(ROOT/'src/halflife/xash'),str(out/'test.c'),'-o',str(out/'test')],check=True)
            subprocess.run([str(out/'test')],env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'},check=True)

if __name__=='__main__':unittest.main()
