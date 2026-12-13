"""Exercise range resolution and the finite first-use lookahead lifecycle."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


def native(code):
    with tempfile.TemporaryDirectory() as directory:
        out = Path(directory)
        (out/'test.c').write_text(code)
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-O2', '-Wall', '-Wextra',
                        '-fsanitize=address,undefined', '-I'+str(ROOT/'src/halflife/xash'),
                        str(out/'test.c'), '-o', str(out/'test')], check=True)
        subprocess.run([str(out/'test')], check=True,
                       env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})


class CommonAssetTests(unittest.TestCase):
    def test_archive_ranges(self):
        native(r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#define MAX_SYSPATH 1024
#define ATTR_COMPRESSED 2
enum {SEARCHPATH_PLAIN,SEARCHPATH_PAK,SEARCHPATH_WAD,SEARCHPATH_ZIP};
typedef int64_t fs_offset_t;
typedef struct {int handle;fs_offset_t offset,real_length,position;unsigned flags;void *ztk;} file_t;
typedef struct {int filepos,filelen;} dpackfile_t;
typedef struct {int filepos,disksize,attribs;} dlumpinfo_t;
typedef struct {file_t *handle;int numfiles;dpackfile_t files[2];} pack_t;
typedef struct {file_t *handle;int numlumps;dlumpinfo_t *lumps;} wfile_t;
typedef struct {int type;pack_t *pack;wfile_t *wad;} searchpath_t;
static searchpath_t *winner;
static int index_,requests,last_fd,last_mode,searches;
static uint32_t last_offset,last_length;
static int FS_CheckNastyPath(const char *s){return !*s||strstr(s,"..")!=NULL;}
static searchpath_t *FS_FindFile(const char *s,int *index,char *fixed,size_t cap,int flags){
 (void)s;(void)fixed;(void)cap;assert(flags==0);searches++;*index=index_;return winner;
}
static void record(int fd,uint32_t offset,uint32_t length,int mode){
 requests++;last_fd=fd;last_offset=offset;last_length=length;last_mode=mode;
}
void hlp_vfs_prefetch_fd(int fd,uint32_t at,uint32_t n){record(fd,at,n,0);}
void hlp_vfs_warm_fd(int fd,uint32_t at,uint32_t n){record(fd,at,n,1);}
void hlp_vfs_warm_common_fd(int fd,uint32_t at,uint32_t n){record(fd,at,n,2);}
int hlp_vfs_ready_fd(int fd,uint32_t at,uint32_t n){record(fd,at,n,3);return 1;}
#include "pocket_wad_prefetch.inc"
#include "pocket_asset_prefetch.inc"
int main(void){
 file_t f={.handle=1036,.offset=12345,.real_length=1000000,.position=678};
 pack_t pak={.handle=&f,.numfiles=2,.files={{100,300},{900000,9000}}};
 dlumpinfo_t lumps[2]={{200,1152,0},{999999,2,0}};
 wfile_t wad={.handle=&f,.numlumps=2,.lumps=lumps};
 searchpath_t sp={SEARCHPATH_PAK,&pak,&wad};winner=&sp;
 for(int mode=0;mode<4;mode++){
  HLP_PrefetchAsset("spserver.cfg",mode);
  assert(last_fd==1036&&last_offset==12445&&last_length==300&&last_mode==mode&&f.position==678);
 }
 sp.type=SEARCHPATH_WAD;HLP_PrefetchAsset("{shot1.mip",2);
 assert(last_offset==12545&&last_length==1152&&last_mode==2&&f.position==678);
 lumps[0].attribs=1;HLP_PrefetchAsset("{shot1.mip",2); /* readonly is readable */
 int before=requests;
 lumps[0].attribs=ATTR_COMPRESSED;HLP_PrefetchAsset("{shot1.mip",2);assert(requests==before);
 lumps[0].attribs=0;
 for(index_=-1;index_<=2;index_++)if(index_!=0){HLP_PrefetchAsset("bad.mip",2);assert(requests==before);}
 index_=0;sp.type=SEARCHPATH_PLAIN;HLP_PrefetchAsset("spserver.cfg",2);assert(requests==before);
 sp.type=SEARCHPATH_ZIP;HLP_PrefetchAsset("spserver.cfg",2);assert(requests==before);
 winner=NULL;HLP_PrefetchAsset("missing",2);assert(requests==before);winner=&sp;
 int looked=searches;HLP_PrefetchAsset(NULL,2);HLP_PrefetchAsset("../bad",2);assert(searches==looked);
 for(int type=SEARCHPATH_PAK;type<=SEARCHPATH_WAD;type++){
  sp.type=type;f.flags=1;HLP_PrefetchAsset("bad",2);f.flags=0;
  f.ztk=&pak;HLP_PrefetchAsset("bad",2);f.ztk=NULL;
  f.offset=UINT32_MAX-10;HLP_PrefetchAsset("bad",2);
  f.offset=-1;HLP_PrefetchAsset("bad",2);f.offset=12345;
  f.real_length=50;HLP_PrefetchAsset("bad",2);f.real_length=1000000;
  assert(requests==before&&f.position==678);
 }
 puts("Common asset ranges: PACK/WAD offsets, search precedence, bounds, compression and untouched cursors passed");
}
''')

    def test_finite_idle_queue(self):
        source = (ROOT/'src/halflife/xash/prefetch.c').read_text()
        queue = source[source.index('static unsigned common_next'):source.index('void HLP_PrefetchStartup')]
        native(r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
static int idle=1,hints;
static char seen[16][64];
int hlp_vfs_prefetch_idle(void){return idle;}
int hlp_filesystem_HLP_PrefetchAsset(const char *name,int mode){
 assert(mode==2&&hints<16);snprintf(seen[hints++],64,"%s",name);return 0;
}
''' + queue + r'''
static void weapon_reset(void){}
static void prefetch_weapon(void){}
int main(void){
 prefetch_weapon();prefetch_common();assert(!hints);HLP_PrefetchLevelReady();idle=0;
 for(int i=0;i<20;i++)prefetch_common();
 assert(!hints);
 idle=1;for(int i=0;i<9;i++){prefetch_common();assert(hints==i+1);}
 assert(!strcmp(seen[0],"spserver.cfg"));
 for(int i=1;i<=5;i++){char n[64];snprintf(n,64,"{shot%d.mip",i);assert(!strcmp(seen[i],n));}
 for(int i=1;i<=3;i++){char n[64];snprintf(n,64,"sound/player/pl_shell%d.wav",i);assert(!strcmp(seen[5+i],n));}
 for(int i=0;i<100;i++)prefetch_common();
 assert(hints==9);
 HLP_PrefetchLevelReset();prefetch_common();assert(hints==9);
 HLP_PrefetchLevelReady();prefetch_common();assert(hints==10&&!strcmp(seen[9],"spserver.cfg"));
 puts("Common asset queue: once per level, idle-only, one hint per tick, all decal/shell variants passed");
}
''')

    def test_held_weapon_sounds(self):
        source = (ROOT/'src/halflife/xash/prefetch.c').read_text()
        weapon = source[source.index('static const struct { const char *model,*sounds'):source.index('void HLP_PrefetchServerSound')]
        native(r'''
#include <assert.h>
#include <stdio.h>
#include <stddef.h>
#include <string.h>
#define HLP_GPU_RENDERER 1
typedef struct {char name[64];} model_t;
typedef int sound_t;
typedef struct {char name[64];void *cache;} sfx_t;
static struct {struct {model_t *model;} viewent;} clgame;
static sfx_t sfx[32];static int known,idle=1,room=1,ready,loads;
#define Q_stristr strstr
static int hlp_vfs_prefetch_idle(void){return idle;}
int HLP_ZoneCanWarm(size_t n){(void)n;return room;}
static sound_t S_RegisterSound(const char *n){for(int i=0;i<known;i++)if(!strcmp(sfx[i].name,n))return i;assert(known<32);snprintf(sfx[known].name,64,"%s",n);return known++;}
static sfx_t *S_GetSfxByHandle(sound_t h){return sfx+h;}
static void *S_LoadSound(sfx_t *s){assert(ready>0);loads++;return s->cache=s;}
int HLP_SoundResident(const char *n){for(int i=0;i<known;i++)if(!strcmp(sfx[i].name,n))return sfx[i].cache!=NULL;return 0;}
int HLP_SoundReady(const char *n){assert(n&&*n);return ready;}
static void weapon_reset(void);
''' + weapon + r'''
int main(void){
 model_t gun={"models/v_shotgun.mdl"},hand={"models/v_hands.mdl"};
 weapon_reset();for(int i=0;i<5;i++)prefetch_weapon();assert(!loads);      /* nothing held */
 clgame.viewent.model=&hand;for(int i=0;i<5;i++)prefetch_weapon();assert(!loads);
 clgame.viewent.model=&gun;idle=0;for(int i=0;i<5;i++)prefetch_weapon();assert(!loads); /* bridge busy */
 idle=1;for(int i=0;i<5;i++)prefetch_weapon();assert(!loads);              /* asked for, not there yet */
 ready=1;prefetch_weapon();assert(loads==1&&HLP_SoundResident("weapons/sbarrel1.wav"));
 for(int i=0;i<40;i++)prefetch_weapon();
 assert(loads==7&&HLP_SoundResident("weapons/reload3.wav"));               /* the whole list, once */
 clgame.viewent.model=&hand;prefetch_weapon();clgame.viewent.model=&gun;
 for(int i=0;i<40;i++)prefetch_weapon();assert(loads==7);                  /* resident: nothing again */
 for(int i=0;i<known;i++)sfx[i].cache=NULL;
 weapon_reset();room=0;for(int i=0;i<40;i++)prefetch_weapon();assert(loads==7); /* no memory to spare */
 weapon_reset();room=1;ready=-1;for(int i=0;i<40;i++)prefetch_weapon();assert(loads==7); /* unsupported file */
 puts("Held weapon sounds: idle-only, one at a time, once, memory limit and missing files passed");
}
''')

    def test_deferred_decals(self):
        native(r'''
#include <assert.h>
#include <stdio.h>
#include <stddef.h>
#include <string.h>
#define MAX_QPATH 64
#define Q_snprintf snprintf
#define VectorCopy(a,b) memcpy(b,a,sizeof(vec3_t))
#define GAME_EXPORT
enum {ca_disconnected,ca_active};
typedef float vec3_t[3];
static struct {int state;} cls={ca_active};
static struct {char draw_decals[8][16];} host={{"","{scorch1","{blood1"}};
static int materials,enabled=1,have[8],avail[8],asks,blocked,shots,order[64],replay_textures;
static int find(const char *n){for(int i=1;i<8;i++)if(!strcmp(host.draw_decals[i],n))return have[i];return 0;}
static void shoot(int t,int e,int m,vec3_t p,int f,float s){assert(t>0&&e==7&&m==3&&f==2&&s==1.5f&&p[0]==t-100);order[shots++]=t;}
static struct {struct {int (*GL_FindTexture)(const char *);void (*R_DecalShoot)(int,int,int,vec3_t,int,float);} dllFuncs;} ref={{find,shoot}};
static int Mod_AllowMaterials(void){return materials;}
int HLP_PrefetchEnabled(void){return enabled;}
int hlp_filesystem_HLP_PrefetchAsset(const char *n,int mode){
 for(int i=1;i<8;i++){char m[32];snprintf(m,32,"%s.mip",host.draw_decals[i]);if(!strcmp(m,n)){if(mode==3)return avail[i];assert(mode==1);asks++;return 0;}}
 assert(0);return -1;
}
static int CL_DecalIndex(int id);
#include "pocket_deferred_decal.inc"
static int CL_DecalIndex(int id){
 if(!have[id]&&hlp_decal_waits(id))return HLP_DECAL_PENDING|id;
 if(!have[id]){if(avail[id]!=1)blocked++;have[id]=100+id;}
 return have[id];
}
static void fire(int id){vec3_t p={(float)id,0,0};int t=CL_DecalIndex(id);if((t&HLP_DECAL_PENDING)&&!(t=hlp_decal_queue(t,7,3,p,2,1.5f)))return;shoot(t,7,3,p,2,1.5f);}
int main(void){
 fire(1);assert(!shots&&!blocked&&asks);HLP_DeferredDecalTick();assert(!shots);
 fire(2);avail[2]=1;HLP_DeferredDecalTick();assert(!shots);              /* made later: waits its turn */
 avail[1]=1;HLP_DeferredDecalTick();assert(shots==2&&order[0]==101&&order[1]==102&&!blocked);
 fire(1);assert(shots==3);                                               /* loaded: at once */
 have[1]=avail[1]=0;fire(1);for(int i=0;i<59;i++)HLP_DeferredDecalTick();assert(shots==3);
 for(int i=0;i<3;i++)HLP_DeferredDecalTick();
 assert(shots==4&&blocked==1);                                           /* never arrived: original loader */
 have[1]=0;for(int i=0;i<HLP_DECAL_QUEUE;i++)fire(1);assert(shots==4);fire(1);assert(shots==5&&blocked==2); /* queue full */
 have[1]=0;cls.state=ca_disconnected;HLP_DeferredDecalTick();cls.state=ca_active;avail[1]=1;HLP_DeferredDecalTick();assert(shots==5); /* level gone */
 avail[1]=0;enabled=0;fire(1);assert(shots==6&&blocked==3);enabled=1;     /* switched off */
 have[1]=0;avail[1]=-1;fire(1);assert(shots==7);                         /* cannot be read ahead */
 (void)replay_textures;puts("Deferred decals: order, readiness, time-out, overflow, level change and fallbacks passed");
}
''')


if __name__ == '__main__':
    unittest.main()
