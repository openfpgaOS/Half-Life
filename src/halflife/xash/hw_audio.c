/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "common.h"
#include "client.h"
#include "sound.h"
#include "of_caps.h"
#include "of_mixer.h"
#include "of_cache.h"
#include "hw_audio.h"
#include <stdint.h>
#include <string.h>

static CVAR_DEFINE_AUTO(s_pocket_hardware, "1", FCVAR_ARCHIVE,
    "FPGA sound effects (1: dry hardware, 0: original software room effects)");
static CVAR_DEFINE_AUTO(s_pocket_voices, "31", FCVAR_ARCHIVE,
    "Hardware effect limit, 1-31 (at most 16 on kernels without cached samples)");
static CVAR_DEFINE_AUTO(s_pocket_speech, "1", FCVAR_ARCHIVE,
    "Offload compatible mono sentences without CPU word-boundary handoffs");

extern void *hlp_zone_pool_malloc(size_t size, const char *pool);
extern void hlp_zone_free(void *memory);
#define HLP_HW_ALLOC(size) hlp_zone_pool_malloc((size), "SoundLib Pool")
#define HLP_HW_FREE(ptr) hlp_zone_free(ptr)
/* Publish once, then give the SDK the uncached alias. Repeated triggers must
 * not flush the entire immutable sample again. The owned copy is never
 * changed while any voice can read it. */
static const uint8_t *hlp_hw_publish(int16_t *pcm, size_t size)
{
    of_cache_flush_range(pcm, size);
    /* The flush's trailing fence does not wait for d_axi writebacks to reach
     * SDRAM (kernel hal/cache.c), and the voice is armed microseconds later.
     * Re-read each flushed line through the cached alias, as the renderer's
     * OFQ2_CacheClean does: the refill drains pending writebacks first. */
    volatile const uint32_t *line = (const uint32_t *)((uintptr_t)pcm & ~(uintptr_t)63);
    const uint8_t *end = (const uint8_t *)pcm + size;
    uint32_t sink = 0;
    for (; (const uint8_t *)line < end; line += 16) sink ^= *line;
    __asm__ volatile("" :: "r"(sink));
    return (const uint8_t *)of_uncached(pcm);
}
#include "pocket_hw_audio.inc"

void HLP_HWAudioReasons(unsigned out[4])
{ for(unsigned i=0;i<4;i++)out[i]=hlp_hw_reasons[i]; }

/* The channels S_MixNormalChannelsToRoombuffer passes over without painting
 * because of pause, menu or console state (its first checks, verbatim). */
static int hlp_soft_skipped(const channel_t *ch, int sp, int ingame)
{
    if(cl.background) return 0;
    if(cls.key_dest == key_console && FBitSet(ch->flags, FL_CHAN_LOCAL_SOUND)) return 0;
    if((cls.key_dest == key_menu || cl.paused) && !FBitSet(ch->flags, FL_CHAN_LOCAL_SOUND) && sp) return 1;
    return cls.key_dest != key_menu && !ingame && !FBitSet(ch->flags, FL_CHAN_STATIC_SOUND);
}

/* Inaudible software channels the mixer would visit, from the last
 * HLP_HWAudioStreamSilent call that returned 2 (same paint). */
static short hlp_silent_list[MAX_CHANNELS];
static int hlp_silent_count;

/* 0: the software mixer has to paint. 1: every sound is on hardware.
 * 2: the software channels left are all paused or below the mixer's
 * audibility threshold and already loaded, so it would paint only silence;
 * HLP_HWAudioSilentChannels then does the rest of what it would do. */
int HLP_HWAudioStreamSilent(void)
{
    if(!HLP_HWAudioDry()) return 0;
    for(int i = 0; i < snd.max_raw_channels; ++i)
        if(snd.raw_channels[i]) return 0;
    int result = 1, sp = -1, ingame = 0, count = 0;
    for(int i = HLP_HWAudioNext(0); i < MAX_CHANNELS; i = HLP_HWAudioNext(i + 1)) {
        const channel_t *ch = &snd.channels[i];
        if(!ch->sfx || hlp_hw_channels[i].choice == 1) continue; /* HLP_HWAudioOwns */
        if(cl.background && cls.key_dest == key_console) return 0;
        if(sp < 0) { sp = Host_IsSinglePlayerGame(); ingame = CL_IsInGame(); }
        result = 2;
        if(hlp_soft_skipped(ch, sp, ingame)) continue;
        if(!ch->sfx->cache || ch->leftvol >= 8 || ch->rightvol >= 8) return 0;
        /* Inaudible loops are left alone; the others keep a grace timer. */
        if(!FBitSet(ch->sfx->cache->flags, SOUND_LOOPED) || !FBitSet(ch->flags, FL_CHAN_USE_LOOP))
            hlp_silent_list[count++] = (short)i;
    }
    hlp_silent_count = count;
    return result;
}

/* For a stream that HLP_HWAudioStreamSilent called silent (2): what one mixer
 * pass does to inaudible channels: start their grace period, or free them
 * once it expired. Returns how many grace periods it started; without one,
 * another pass in the same paint (same host.realtime) changes nothing. */
int HLP_HWAudioSilentChannels(void)
{
    int started = 0;
    for(int k = 0; k < hlp_silent_count; ++k) {
        channel_t *ch = &snd.channels[hlp_silent_list[k]];
        if(!ch->sfx) continue; /* freed by an earlier pass */
        if(ch->inauduble_free_time == 0.0f) {
            ch->inauduble_free_time = host.realtime + MAX_CHANNEL_INAUDIBLE_TIME;
            ++started;
        }
        else if(host.realtime > ch->inauduble_free_time)
            S_FreeChannel(ch);
    }
    return started;
}

void HLP_HWAudioStats(unsigned *voices, unsigned *software)
{
    *voices = hlp_hw_live;
    *software = 0;
    for(int i = 0; i < snd.total_channels; ++i) {
        channel_t *ch = &snd.channels[i];
        if(ch->sfx && !HLP_HWAudioOwns(ch) && (ch->leftvol >= 8 || ch->rightvol >= 8)) ++*software;
    }
    for(int i = 0; i < snd.max_raw_channels; ++i) {
        rawchan_t *ch = snd.raw_channels[i];
        if(ch && (ch->leftvol || ch->rightvol)) ++*software;
    }
}

void HLP_HWAudioInit(void)
{
    Cvar_RegisterVariable(&s_pocket_hardware);
    Cvar_RegisterVariable(&s_pocket_voices);
    Cvar_RegisterVariable(&s_pocket_speech);
    hlp_hw_capable = hlp_hw_services_available();
    hlp_hw_active = true;
    if(hlp_hw_capable) of_mixer_init(OF_MIXER_MAX_VOICES, OF_MIXER_OUTPUT_RATE);
    Con_Printf("HLP_HW_AUDIO available=%d mode=%s limit=%.0f slots=31 cache=%u\n",
        hlp_hw_capable, HLP_HWAudioDry() ? "hardware-dry" : "software-room",
        s_pocket_voices.value, HLP_HW_CACHE_BYTES);
}

void HLP_HWAudioShutdown(void)
{
    Con_Printf("HLP_HW_AUDIO_STOP starts=%u ended=%u updates=%u peak=%u fallback=%u cache_hits=%u bytes=%zu\n",
        hlp_hw_starts, hlp_hw_ended, hlp_hw_updates, hlp_hw_peak,
        hlp_hw_fallbacks, hlp_hw_cache_hits, hlp_hw_bytes);
    Con_Printf("HLP_HW_SPEECH starts=%u compound=%u\n",hlp_hw_speech_starts,hlp_hw_compound_starts);
    HLP_HWAudioReset();
    HLP_HWAudioReclaim();
    hlp_hw_capable = hlp_hw_active = false;
}
