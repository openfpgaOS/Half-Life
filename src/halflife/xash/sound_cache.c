/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "common.h"
#include "sound.h"
#include "hw_audio.h"
#include "../fs/vfs.h"
#include <string.h>
#include "pocket_sound_cache.inc"

static void reclaim_sound_caches(void)
{
    hlp_vfs_prefetch_cancel();
    HLP_SoundCacheClear();
    HLP_HWAudioReclaim();
}

void HLP_SoundCacheInit(void)
{
    extern void hlp_zone_set_sound_reclaimer(void (*)(void));
    HLP_SoundCacheClear();
    hlp_sound_cache_hits=hlp_sound_cache_evictions=0;
    hlp_zone_set_sound_reclaimer(reclaim_sound_caches);
}
void HLP_SoundCacheShutdown(void)
{
    unsigned complete,hits,copied,pressure;
    hlp_vfs_warm_counters(&complete,&hits,&copied,&pressure);
    Con_Printf("HLP_ASYNC_ASSETS complete=%u hits=%u copied=%u pressure=%u\n",complete,hits,copied,pressure);
    hlp_vfs_prefetch_cancel();
    Con_Printf("HLP_SOUND_CACHE hits=%u evictions=%u retained=%zu\n",
        hlp_sound_cache_hits,hlp_sound_cache_evictions,hlp_sound_cache_bytes);
    HLP_SoundCacheClear();
}
