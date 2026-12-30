/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "common.h"
#include "client.h"
#include "sound.h"
#include "of_file.h"
#include "of_error.h"
#include <errno.h>
#include "../fs/vfs.h"
static convar_t *async_assets;
static int async_default=1;
static unsigned common_next,common_ready;
static void weapon_reset(void);
static void prefetch_weapon(void);
void HLP_PrefetchLevelReset(void){common_next=common_ready=0;weapon_reset();}
void HLP_PrefetchLevelReady(void){common_next=0;common_ready=1;}
static void prefetch_common(void)
{
    /* Raw bytes only: preserve texture IDs, sound registration, RNG and the
     * command buffer. One optional request per idle frame, once per level. */
    static const char *const names[]={
        "spserver.cfg","{shot1.mip","{shot2.mip","{shot3.mip","{shot4.mip","{shot5.mip",
        "sound/player/pl_shell1.wav","sound/player/pl_shell2.wav","sound/player/pl_shell3.wav"
    };
    if(!common_ready||common_next>=sizeof names/sizeof names[0]||!hlp_vfs_prefetch_idle())return;
    extern int hlp_filesystem_HLP_PrefetchAsset(const char *,int);
    hlp_filesystem_HLP_PrefetchAsset(names[common_next++],2);
}
void HLP_PrefetchStartup(int enabled){async_default=enabled!=0;}
int HLP_PrefetchEnabled(void)
{
    if(!async_assets){
        async_assets=Cvar_FindVar("cl_pocket_async_assets");
        if(!async_assets)async_assets=Cvar_Get("cl_pocket_async_assets",async_default?"1":"0",0,
            "Read predictable assets ahead using the asynchronous SD bridge");
    }
    return async_assets->value!=0;
}
static void prefetch_poll(void)
{
    of_file_async_poll();
    /* Already painted PCM can be submitted without recursively loading data. */
    if(of_file_async_busy())SNDDMA_Submit();
}
static int prefetch_start(int slot,uint32_t offset,void *dest,uint32_t length,void (*callback)(int,int))
{
    int result=of_file_read_async(slot,offset,dest,length,callback);
    return result==OF_ERR_BUSY?-EAGAIN:result;
}
void HLP_PrefetchInit(void)
{
    unsigned bytes=of_file_async_max_read();
    if(bytes>65536)bytes=65536;
    unsigned capacity=bytes*4;
    void *memory=capacity?of_file_dma_stage_alloc(capacity,64):NULL;
    if(!memory){capacity=bytes;memory=bytes?of_file_dma_stage_alloc(bytes,64):NULL;}
    hlp_vfs_set_prefetch_io(memory,capacity,prefetch_start,prefetch_poll);
#ifdef HLP_GPU_RENDERER
    extern void *hlp_zone_algorithm_malloc(size_t);
    extern void hlp_zone_free(void *);
    extern void hlp_zone_set_prefetch_reclaimer(int (*)(int));
    hlp_vfs_set_warm_allocator(hlp_zone_algorithm_malloc,hlp_zone_free);
    hlp_zone_set_prefetch_reclaimer(hlp_vfs_reclaim_warm);
#endif
}
void HLP_PrefetchFrame(void)
{
    if(HLP_PrefetchEnabled()&&cls.state==ca_active){
        hlp_vfs_prefetch_frame();
        prefetch_common();
        extern void HLP_StudioPrefetchTick(void);
        HLP_StudioPrefetchTick();
        prefetch_weapon();
    }else{
        hlp_vfs_warm_reset();
        hlp_vfs_prefetch_tick();
    }
    extern void HLP_DeferredSoundTick(void);
    HLP_DeferredSoundTick();
    extern void HLP_DeferredDecalTick(void);
    HLP_DeferredDecalTick();
}
void HLP_PrefetchSoundName(const char *sound)
{
    if(!sound||!sound[0]||sound[0]=='*'||Q_strlen(sound)>=MAX_QPATH)return;
    extern int HLP_SoundResident(const char *);
    if(HLP_SoundResident(sound))return;
    /* Resolve through Xash's search order; do not build another PACK index. */
    extern int hlp_filesystem_HLP_PrefetchAsset(const char *,int);
    char name[MAX_QPATH+16],base[MAX_QPATH];
    const char *extension=COM_FileExtension(sound);
    if(extension[0]&&Q_stricmp(extension,"wav"))return;
    Q_strncpy(base,sound,sizeof(base));COM_StripExtension(base);
    Q_snprintf(name,sizeof(name),"sound/%s.wav",base);
    hlp_filesystem_HLP_PrefetchAsset(name,HLP_PrefetchEnabled());
}
/* Readiness is separate from hinting: never open or decode a sound merely to
 * decide whether the audio consumer can continue without an SD wait. */
int HLP_SoundReady(const char *sound)
{
    if(!sound||!sound[0]||sound[0]=='*'||Q_strlen(sound)>=MAX_QPATH)return -1;
    extern int HLP_SoundResident(const char *);
    if(HLP_SoundResident(sound))return 1;
    const char *extension=COM_FileExtension(sound);
    if(extension[0]&&Q_stricmp(extension,"wav"))return -1;
    char name[MAX_QPATH+16],base[MAX_QPATH];
    Q_strncpy(base,sound,sizeof base);COM_StripExtension(base);
    Q_snprintf(name,sizeof name,"sound/%s.wav",base);
    extern int hlp_filesystem_HLP_PrefetchAsset(const char *,int);
    int ready=hlp_filesystem_HLP_PrefetchAsset(name,3);
    if(ready==0){
        hlp_filesystem_HLP_PrefetchAsset(name,1);
        ready=hlp_filesystem_HLP_PrefetchAsset(name,3);
    }
    return ready;
}
void HLP_PrefetchSound(sfx_t *sfx)
{
    if(sfx&&!sfx->cache)HLP_PrefetchSoundName(sfx->name);
}
/* S_RegisterSound during play: 1 = leave the loading to the caller's start,
 * which waits for the background read begun here instead of blocking. */
int HLP_RegisterLate(sfx_t *sfx)
{
    if(!sfx||sfx->cache||cls.state!=ca_active||!HLP_PrefetchEnabled())return sfx&&sfx->cache;
    HLP_PrefetchSound(sfx);
    return 1;
}
/* Length of a word for a comparison, without reading it: nearly all speech is
 * 8-bit mono, so the file size is the sample count. -1: use the loader. */
int HLP_WordSamples(sfx_t *sfx)
{
    if(sfx->cache)return (int)sfx->cache->samples;
    if(cls.state!=ca_active||!HLP_PrefetchEnabled()||Q_strlen(sfx->name)>=MAX_QPATH)return -1;
    /* Looking a file up lists its folder (40 to 70 k cycles), and the same few
     * sounds are asked about whenever another one starts. */
    static struct {char name[MAX_QPATH];int samples;}known[8];static unsigned next;
    for(unsigned i=0;i<sizeof known/sizeof *known;i++)
        if(!Q_strcmp(known[i].name,sfx->name))return known[i].samples;
    char name[MAX_QPATH+16],base[MAX_QPATH];
    Q_strncpy(base,sfx->name,sizeof base);COM_StripExtension(base);
    Q_snprintf(name,sizeof name,"sound/%s.wav",base);
    fs_offset_t bytes=FS_FileSize(name,false);
    unsigned slot=next++%(sizeof known/sizeof *known);
    Q_strncpy(known[slot].name,sfx->name,sizeof known[slot].name);
    return known[slot].samples=bytes>44?(int)(bytes-44):-1;
}
/* The first shot, reload and hit of a weapon need sounds the map has not used
 * yet. Read them while the weapon is only being held, one at a time and only
 * when nothing else is being read. */
static const struct { const char *model,*sounds[9]; } weapon_sounds[]={
    {"v_shotgun",{"weapons/sbarrel1.wav","weapons/dbarrel1.wav","weapons/scock1.wav","weapons/sshell1.wav","weapons/sshell3.wav","weapons/reload1.wav","weapons/reload3.wav"}},
    {"v_9mmhandgun",{"weapons/pl_gun3.wav","items/9mmclip1.wav","items/9mmclip2.wav"}},
    {"v_9mmar",{"weapons/hks1.wav","weapons/hks2.wav","weapons/hks3.wav","weapons/glauncher.wav","weapons/explode3.wav","weapons/explode4.wav","weapons/explode5.wav","items/cliprelease1.wav","items/clipinsert1.wav"}},
    {"v_357",{"weapons/357_shot1.wav","weapons/357_shot2.wav","weapons/357_reload1.wav"}},
    {"v_rpg",{"weapons/rocketfire1.wav","weapons/rocket1.wav","weapons/explode3.wav","weapons/explode4.wav","weapons/explode5.wav"}},
    {"v_grenade",{"weapons/grenade_hit1.wav","weapons/grenade_hit2.wav","weapons/grenade_hit3.wav","weapons/explode3.wav","weapons/explode4.wav","weapons/explode5.wav"}},
    {"v_satchel",{"weapons/explode3.wav","weapons/explode4.wav","weapons/explode5.wav"}},
    {"v_tripmine",{"weapons/mine_deploy.wav","weapons/mine_charge.wav","weapons/mine_activate.wav","weapons/explode3.wav","weapons/explode4.wav","weapons/explode5.wav"}},
    {"v_crossbow",{"weapons/xbow_fire1.wav","weapons/xbow_reload1.wav","weapons/xbow_hit1.wav","weapons/xbow_hitbod1.wav","weapons/xbow_hitbod2.wav"}},
    {"v_crowbar",{"weapons/cbar_miss1.wav","weapons/cbar_hit1.wav","weapons/cbar_hit2.wav","weapons/cbar_hitbod1.wav","weapons/cbar_hitbod2.wav","weapons/cbar_hitbod3.wav"}},
    {"v_gauss",{"weapons/gauss2.wav","weapons/electro4.wav","weapons/electro5.wav","weapons/electro6.wav","ambience/pulsemachine.wav"}},
    {"v_egon",{"weapons/egon_windup2.wav","weapons/egon_run3.wav","weapons/egon_off1.wav"}},
};
static const model_t *weapon_model;
static int weapon_set,weapon_next,weapon_wait;
static void weapon_reset(void){weapon_model=NULL;weapon_set=-1;weapon_next=weapon_wait=0;}
static void prefetch_weapon(void)
{
    extern int HLP_SoundResident(const char *);
    extern int HLP_ZoneCanWarm(size_t);
    int HLP_SoundReady(const char *);
    const model_t *held=clgame.viewent.model;
    if(held!=weapon_model){
        weapon_model=held;weapon_set=-1;weapon_next=weapon_wait=0;
        for(unsigned i=0;held&&i<sizeof weapon_sounds/sizeof weapon_sounds[0];i++)
            if(Q_stristr(held->name,weapon_sounds[i].model)){weapon_set=(int)i;break;}
    }
    if(weapon_set<0||weapon_next>=9)return;
    const char *name=weapon_sounds[weapon_set].sounds[weapon_next];
    if(!name){weapon_next=9;return;}
    if(HLP_SoundResident(name)||weapon_wait>120){weapon_next++;weapon_wait=0;return;}
    if(!weapon_wait&&!hlp_vfs_prefetch_idle())return;
    weapon_wait++;
#ifdef HLP_GPU_RENDERER
    if(!HLP_ZoneCanWarm(65536)){weapon_next=9;return;}
#endif
    int ready=HLP_SoundReady(name); /* also asks for it */
    if(!ready)return;
    if(ready>0)S_LoadSound(S_GetSfxByHandle(S_RegisterSound(name)));
    weapon_next++;weapon_wait=0;
}
void HLP_PrefetchServerSound(const char *sample,int flags,int index)
{
    if(cls.state!=ca_active||!HLP_PrefetchEnabled()||
       (flags&(SND_STOP|SND_CHANGE_VOL|SND_CHANGE_PITCH)))return;
    if(flags&SND_SENTENCE){
        extern void HLP_PrefetchSentence(int);
        if(!(flags&SND_SEQUENCE))HLP_PrefetchSentence(index);
    }else HLP_PrefetchSoundName(sample);
}
