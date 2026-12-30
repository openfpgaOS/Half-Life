/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Autonomous native-rate effects and compatible sentences, with the original
 * stream for unsupported sources and voice/cache overflow. No ISR owns engine
 * objects. Every sample handed to the mixer has an independent pinned copy;
 * channel replacement stops the generation-tagged handle before unpinning.
 * The retained mixer cancels stopped passes and drains/discards outstanding
 * sample reads before rearming a voice (audio_mixer.v cur_cancel).
 */
#define HLP_HW_CACHE_BYTES (1024u * 1024u)
#define HLP_HW_CACHE_SLOTS 64
#define HLP_HW_ALIGNMENT 64u
#define HLP_HW_SERVICE(field) (OF_SVC_HAS_FIELD(field) && OF_SVC->field)

static int hlp_hw_services_available(void)
{
    const struct of_capabilities *caps = of_get_caps();
    return caps && caps->magic == OF_CAPS_MAGIC && caps->version >= 2 &&
        (caps->hw_features & OF_HW_MIXER_HW) && caps->mixer_voices >= 32 &&
        caps->mixer_rate == 48000 && HLP_HW_SERVICE(mixer_init) &&
        HLP_HW_SERVICE(mixer_alloc_for_group_h) && HLP_HW_SERVICE(mixer_stop_h) &&
        HLP_HW_SERVICE(mixer_handle_active) && HLP_HW_SERVICE(mixer_get_position_h) &&
        HLP_HW_SERVICE(mixer_set_position_h) && HLP_HW_SERVICE(mixer_set_loop_h) &&
        HLP_HW_SERVICE(mixer_set_voice_raw_h) && HLP_HW_SERVICE(cache_flush_range);
}

/* The mixer has 1,979 clocks for each 48 kHz sample and visits its voices in
 * turn. Voices with the read-ahead cache for immutable samples need 990 to
 * 1,463 clocks for all 31 (22 kHz effects, memory answering after 32 to 200
 * clocks). Without it every voice waits for a memory read each time: 16 of
 * them already take 2,034 clocks when the memory answers after 96. */
static unsigned hlp_hw_voice_limit(void)
{
    const unsigned limit = s_pocket_voices.value >= 1 && s_pocket_voices.value <= 31 ?
        (unsigned)s_pocket_voices.value : 8;
    return limit > 16 && !HLP_HW_SERVICE(mixer_alloc_immutable_for_group_h) ? 16 : limit;
}

typedef struct {
    const wavdata_t *key;
    void *allocation;
    const uint8_t *pcm;
    unsigned samples, refs, age;
} hlp_hw_sample;
typedef struct {
    unsigned first, count, current;
    struct { wavdata_t *wave; unsigned offset, start, end; } word[CVOXWORDMAX];
} hlp_hw_sentence;
typedef struct {
    of_mixer_handle_t handle;
    hlp_hw_sample *sample;
    sfx_t *sfx;
    unsigned choice; /* 0 undecided, 1 hardware/virtual loop, 2 software for this issue */
    unsigned rate, limit, loop;
    int last_position, left, right;
    hlp_hw_sentence *sentence;
} hlp_hw_channel;
static hlp_hw_sample hlp_hw_samples[HLP_HW_CACHE_SLOTS];
static hlp_hw_channel hlp_hw_channels[MAX_CHANNELS];
/* Slots that may have an engine sound or a hardware voice needing cleanup. */
static uint32_t hlp_hw_used[(MAX_CHANNELS + 31) / 32];
/* Re-read the mask at each step: a sound callback can change a later channel.
 * Visiting in increasing index order preserves priority when voices run out. */
int HLP_HWAudioNext(int start)
{
    int limit = snd.total_channels < MAX_CHANNELS ? snd.total_channels : MAX_CHANNELS;
    if(start >= limit) return MAX_CHANNELS;
    /* Extended sound clients can edit the shared channel array themselves. */
    if(clgame.dllFuncs.pfnGetSoundInterface) return start;
    unsigned group = (unsigned)start >> 5;
    unsigned bits = hlp_hw_used[group] & (~0u << (start & 31));
    while(!bits) {
        if((int)(++group * 32) >= limit) return MAX_CHANNELS;
        bits = hlp_hw_used[group];
    }
    int index = (int)(group * 32 + __builtin_ctz(bits));
    return index < limit ? index : MAX_CHANNELS;
}

static size_t hlp_hw_bytes;
static unsigned hlp_hw_age, hlp_hw_cache_hits, hlp_hw_starts, hlp_hw_ended;
static unsigned hlp_hw_updates, hlp_hw_peak, hlp_hw_fallbacks, hlp_hw_live, hlp_hw_software;
/* Transition counts, not per-update channel counts: unsupported rate/format,
 * voice limit, sample/sentence cache, and mixer allocation respectively. */
static unsigned hlp_hw_reasons[4];
static unsigned hlp_hw_slots;
static unsigned hlp_hw_speech_starts,hlp_hw_compound_starts;
static qboolean hlp_hw_capable, hlp_hw_active;

static int hlp_hw_index(const channel_t *ch)
{
    /* uintptr arithmetic also rejects unrelated engine-extension channels. */
    uintptr_t offset = (uintptr_t)ch - (uintptr_t)snd.channels;
    if(offset % sizeof(*ch) || offset / sizeof(*ch) >= MAX_CHANNELS) return -1;
    return (int)(offset / sizeof(*ch));
}

static void hlp_hw_drop(hlp_hw_sample *sample)
{
    if(!sample->allocation || sample->refs) return;
    hlp_hw_bytes -= (size_t)sample->samples * sizeof(int16_t);
    HLP_HW_FREE(sample->allocation);
    memset(sample, 0, sizeof(*sample));
}

void HLP_HWAudioReclaim(void)
{
    for(unsigned i = 0; i < HLP_HW_CACHE_SLOTS; ++i) hlp_hw_drop(&hlp_hw_samples[i]);
}

void HLP_HWAudioForget(const wavdata_t *wave)
{
    if(!wave) return;
    for(unsigned i = 0; i < HLP_HW_CACHE_SLOTS; ++i) {
        hlp_hw_sample *sample = &hlp_hw_samples[i];
        if(sample->key != wave) continue;
        /* The copy stays valid even if an external sound owner frees its
         * original. Do not mistake a recycled wavdata address for this PCM. */
        sample->key = NULL;
        hlp_hw_drop(sample);
    }
}

static int hlp_hw_wave_valid(const wavdata_t *wave)
{
    return wave && wave->type == WF_PCMDATA && wave->channels == 1 &&
        (wave->width == 1 || wave->width == 2) && wave->samples &&
        wave->samples <= HLP_HW_CACHE_BYTES / sizeof(int16_t) &&
        (size_t)wave->samples * wave->width <= wave->size;
}
static hlp_hw_sample *hlp_hw_reserve(unsigned samples,int16_t **out)
{
    if(!samples||samples>HLP_HW_CACHE_BYTES/sizeof(int16_t))return NULL;
    size_t bytes=(size_t)samples*sizeof(int16_t);
    hlp_hw_sample *slot;
    for(;;) {
        slot = NULL;
        hlp_hw_sample *oldest = NULL;
        for(unsigned i = 0; i < HLP_HW_CACHE_SLOTS; ++i) {
            hlp_hw_sample *sample = &hlp_hw_samples[i];
            if(!sample->allocation) slot = sample;
            else if(!sample->refs && (!oldest ||
                    (unsigned)(hlp_hw_age - sample->age) > (unsigned)(hlp_hw_age - oldest->age)))
                oldest = sample;
        }
        if(slot && hlp_hw_bytes + bytes <= HLP_HW_CACHE_BYTES) break;
        if(!oldest) return NULL; /* every remaining byte is in flight */
        hlp_hw_drop(oldest);
    }
    /* Keep both ends on private cache lines. Allocator metadata and a
     * neighbouring allocation may be changed after publication; neither
     * may dirty a line that the autonomous mixer is still reading. */
    size_t padded = (bytes + HLP_HW_ALIGNMENT - 1) & ~(size_t)(HLP_HW_ALIGNMENT - 1);
    void *allocation = HLP_HW_ALLOC(padded + HLP_HW_ALIGNMENT - 1);
    if(!allocation) return NULL;
    int16_t *pcm = (int16_t *)(((uintptr_t)allocation + HLP_HW_ALIGNMENT - 1) &
                              ~(uintptr_t)(HLP_HW_ALIGNMENT - 1));
    slot->allocation=allocation;slot->samples=samples;
    slot->age=++hlp_hw_age;hlp_hw_bytes+=bytes;*out=pcm;
    return slot;
}
static void hlp_hw_copy(int16_t *pcm,const wavdata_t *wave,unsigned start,unsigned count)
{
    if(wave->width == 2) memcpy(pcm, wave->buffer+start*2, count*sizeof(int16_t));
    else {
        const int8_t *src = (const int8_t *)wave->buffer+start;
        for(unsigned i = 0; i < count; ++i) pcm[i] = (int16_t)src[i] * 256;
    }
}
static hlp_hw_sample *hlp_hw_cache(const wavdata_t *wave)
{
    if(!hlp_hw_wave_valid(wave))return NULL;
    for(unsigned i=0;i<HLP_HW_CACHE_SLOTS;i++){
        hlp_hw_sample *sample=&hlp_hw_samples[i];
        if(sample->allocation&&sample->key==wave){
            sample->age=++hlp_hw_age;++hlp_hw_cache_hits;return sample;
        }
    }
    int16_t *pcm;
    hlp_hw_sample *slot=hlp_hw_reserve(wave->samples,&pcm);
    if(!slot)return NULL;
    hlp_hw_copy(pcm,wave,0,wave->samples);
    slot->pcm = hlp_hw_publish(pcm, wave->samples*sizeof(int16_t));
    slot->key = wave;
    return slot;
}

static void hlp_hw_release(hlp_hw_channel *voice)
{
    if(voice->handle) {
        of_mixer_stop_h(voice->handle);
        --hlp_hw_slots;
    }
    if(voice->sample) {
        --voice->sample->refs;
        if(!voice->sample->key) hlp_hw_drop(voice->sample);
    }
    if(voice->sentence)HLP_HW_FREE(voice->sentence);
    memset(voice, 0, sizeof(*voice));
}

#include "pocket_hw_sentence.inc"

void HLP_HWAudioSetSound(channel_t *ch, sfx_t *sfx)
{
    ch->sfx = sfx;
    if(!sfx) return;
    hlp_sound_news = 1;
    int i = hlp_hw_index(ch);
    if(i >= 0) hlp_hw_used[i >> 5] |= 1u << (i & 31);
}

void HLP_HWAudioStop(channel_t *ch)
{
    int i = hlp_hw_index(ch);
    if(i >= 0) hlp_hw_release(&hlp_hw_channels[i]);
}

void HLP_HWAudioReset(void)
{
    for(unsigned i = 0; i < MAX_CHANNELS; ++i) hlp_hw_release(&hlp_hw_channels[i]);
    hlp_hw_live = hlp_hw_software = 0;
}

int HLP_HWAudioOwns(const channel_t *ch)
{
    int i = hlp_hw_index(ch);
    return i >= 0 && hlp_hw_channels[i].choice == 1;
}

int HLP_HWAudioDry(void)
{
    return hlp_hw_capable && s_pocket_hardware.value != 0;
}

static void hlp_hw_parameters(hlp_hw_channel *voice, unsigned rate, int left, int right)
{
    if(rate == voice->rate && left == voice->left && right == voice->right) return;
    of_mixer_set_voice_raw_h(voice->handle, rate, left, right);
    voice->rate = rate; voice->left = left; voice->right = right;
}

void HLP_HWAudioActivate(qboolean active)
{
    hlp_hw_active = active;
    if(!active) for(unsigned i = 0; i < MAX_CHANNELS; ++i) {
        hlp_hw_channel *voice = &hlp_hw_channels[i];
        if(voice->handle) hlp_hw_parameters(voice, 0, 0, 0);
    }
}

static int hlp_hw_paused(const channel_t *ch, int single, int ingame)
{
    if(!hlp_hw_active || (cl.background && cls.key_dest == key_console)) return 1;
    if(cl.background) return 0;
    if(cls.key_dest == key_console && FBitSet(ch->flags, FL_CHAN_LOCAL_SOUND)) return 0;
    if((cls.key_dest == key_menu || cl.paused) &&
       !FBitSet(ch->flags, FL_CHAN_LOCAL_SOUND) && single) return 1;
    return cls.key_dest != key_menu && !ingame && !FBitSet(ch->flags, FL_CHAN_STATIC_SOUND);
}

/* The last places are taken. Voices behind channel i may have ended since the
 * last update; this one would have come to them later. */
static int hlp_hw_collect(int i, unsigned limit)
{
    while(hlp_hw_slots >= limit && (i = HLP_HWAudioNext(i + 1)) < MAX_CHANNELS) {
        hlp_hw_channel *voice = &hlp_hw_channels[i];
        channel_t *ch = &snd.channels[i];
        if(!voice->handle || !ch->sfx || voice->sfx != ch->sfx || of_mixer_handle_active(voice->handle)) continue;
        ++hlp_hw_ended;
        if(voice->sentence)hlp_hw_sentence_cursor(ch,voice,voice->limit);
        S_FreeChannel(ch);
    }
    return hlp_hw_slots < limit;
}

static void hlp_hw_mouth(channel_t *ch, const wavdata_t *wave, int previous, int current)
{
    if(ch->entchannel != CHAN_VOICE && ch->entchannel != CHAN_STREAM) return;
    cl_entity_t *ent = CL_GetEntityByIndex(ch->entnum);
    if(!ent) return;
    int count = current - previous;
    if(count < 0 && FBitSet(wave->flags, SOUND_LOOPED))
        count += wave->samples - wave->loop_start;
    /* Limit delayed updates to the engine's normal mouth analysis window. */
    count = bound(0, count, PAINTBUFFER_SIZE);
    if(!count) return;
    if(wave->width == 1) SND_MoveMouth8(&ent->mouth, previous, wave, count,
        FBitSet(ch->flags, FL_CHAN_USE_LOOP));
    else SND_MoveMouth16(&ent->mouth, previous, wave, count,
        FBitSet(ch->flags, FL_CHAN_USE_LOOP));
}

void HLP_HWAudioUpdate(void)
{
    extern void hlp_vfs_prefetch_tick(void);
    hlp_vfs_prefetch_tick();
    hlp_hw_live = hlp_hw_software = 0;
    if(!hlp_hw_capable) return;
    int enabled = HLP_HWAudioDry();
    int single = Host_IsSinglePlayerGame(), ingame = CL_IsInGame();
    float pitch_scale = (sys_timescale.value + 1.0f) * 0.5f;
    float gain = S_GetMasterVolume();
    if(!(gain >= 0 && gain <= 1)) gain = gain > 1 ? 1 : 0;
    unsigned voice_limit = hlp_hw_voice_limit();
    for(int i = HLP_HWAudioNext(0); i < MAX_CHANNELS; i = HLP_HWAudioNext(i + 1)) {
        channel_t *ch = &snd.channels[i];
        hlp_hw_channel *voice = &hlp_hw_channels[i];
        if(!ch->sfx) {
            hlp_hw_release(voice);
            hlp_hw_used[i >> 5] &= ~(1u << (i & 31));
            continue;
        }
        if(voice->sfx && voice->sfx != ch->sfx) hlp_hw_release(voice);
        /* Never migrate already painted software sound into a live voice:
         * queued samples would play twice. */
        if(voice->choice == 2) { ++hlp_hw_software; continue; }
        if(voice->handle) {
            if(!of_mixer_handle_active(voice->handle)) {
                ++hlp_hw_ended;
                if(voice->sentence)hlp_hw_sentence_cursor(ch,voice,voice->limit);
                S_FreeChannel(ch);
                continue;
            }
            int position = of_mixer_get_position_h(voice->handle);
            if(position >= 0 && (unsigned)position < voice->limit) {
                if(voice->sentence)hlp_hw_sentence_cursor(ch,voice,position);
                else {
                    if(ch->sfx->cache) hlp_hw_mouth(ch, ch->sfx->cache, voice->last_position, position);
                    ch->sample = position;
                }
                voice->last_position = position;
            }
        }
        if(!enabled || (ch->words && (!s_pocket_speech.value||!hlp_hw_sentence_valid(ch)))) {
            if(enabled)hlp_hw_reasons[2]++;
            hlp_hw_release(voice);
            voice->choice = 2;
            ++hlp_hw_software;
            continue;
        }
        int paused = hlp_hw_paused(ch, single, ingame);
        int inaudible = ch->leftvol < 8 && ch->rightvol < 8;
        if(paused || inaudible) {
            if(voice->handle) {
                if(inaudible && !paused && voice->loop) {
                    /* A distant ambient loop must not permanently occupy
                     * a scarce slot (or keep reading SDRAM at rate zero).
                     * Its current cursor was saved above. Keep ownership
                     * virtual so the CPU does not paint it; resume from
                     * that cursor when it becomes audible again. */
                    hlp_hw_release(voice);
                    voice->sfx = ch->sfx;
                    voice->choice = 1;
                    continue;
                }
                hlp_hw_parameters(voice, 0, 0, 0);
                ++hlp_hw_live;
                if(inaudible && !paused && !voice->loop) {
                    if(ch->inauduble_free_time == 0.0f)
                        ch->inauduble_free_time = host.realtime + MAX_CHANNEL_INAUDIBLE_TIME;
                    else if(host.realtime > ch->inauduble_free_time) S_FreeChannel(ch);
                }
            }
            continue;
        }
        ch->inauduble_free_time = 0.0f;
        unsigned reason=0;
        wavdata_t *wave = ch->sfx->cache ? ch->sfx->cache : S_LoadSound(ch->sfx);
        float hz = wave ? (float)wave->rate * VOX_ModifyPitch(ch,ch->basePitch * 0.01f) * pitch_scale : 0;
        unsigned rate = hz > 0 && hz <= 96000 ? (unsigned)(hz * (65536.0f / 48000.0f)) : 0;
        if(!rate) goto software;
        int left = (int)(bound(0, ch->leftvol, 255) * gain);
        int right = (int)(bound(0, ch->rightvol, 255) * gain);
        if(voice->handle) {
            hlp_hw_parameters(voice, rate, left, right);
            ++hlp_hw_live;
            continue;
        }
        unsigned limit = wave->samples;
        if(ch->forced_end > 0 && ch->forced_end < limit) limit = (unsigned)ch->forced_end;
        int loop = FBitSet(wave->flags, SOUND_LOOPED) && FBitSet(ch->flags, FL_CHAN_USE_LOOP);
        if(!limit || (loop && (wave->loop_start >= limit || ch->forced_end))) goto software;
        double initial = ch->sample;
        /* Saved software loops have an unbounded source cursor. Restore the
         * same phase, including saves made by older port versions. */
        if(loop && initial >= limit)
            initial = wave->loop_start + fmod(initial - wave->loop_start, limit - wave->loop_start);
        if(!(initial >= 0 && initial < limit)) goto software;
        if(hlp_hw_slots >= voice_limit && !hlp_hw_collect(i, voice_limit)){reason=1;goto software;}
        hlp_hw_sample *sample;
        if(ch->words&&ch->words[ch->word_index+1].sfx){
            sample=hlp_hw_sentence_build(ch,voice);
            if(!sample){reason=2;goto software;}
            limit=sample->samples;initial=0;loop=0;
        }else sample = hlp_hw_cache(wave);
        if(!sample){reason=2;goto software;}
        ++sample->refs;
        voice->sample=sample;
        /* Priority is equal for every effect: the SDK refuses allocation at
         * 31 voices instead of stealing an audible sound. Overflow is mixed
         * into reserved stream voice 31; generation handles guard reuse. */
        of_mixer_handle_t handle = of_mixer_alloc_immutable_for_group_h(OF_MIXER_GROUP_AUX,
            sample->pcm, limit, 0, 0, 0);
        if(!handle){reason=3;goto software;}
        ++hlp_hw_slots;
        voice->handle = handle;
        voice->sfx = ch->sfx;
        voice->choice = 1;
        voice->limit = limit;
        voice->loop = loop;
        voice->last_position = (int)initial;
        if(!voice->sentence)ch->sample = initial;
        /* Allocate with rate and volume zero. Install the restored cursor
         * and loop before arming, so a short sound cannot race setup.
         * The mixer drops a voice when its position is written and only a
         * later control write starts it again: without one the voice stays
         * silent and never ends. Setting the loop mode writes control, so
         * it must come last, also for a sound that does not loop. */
        if(voice->last_position) of_mixer_set_position_h(handle, voice->last_position);
        if(loop) of_mixer_set_loop_h(handle, wave->loop_start, limit);
        else if(voice->last_position) of_mixer_set_loop_h(handle, -1, 0);
        voice->left = voice->right = -1;
        hlp_hw_parameters(voice, rate, left, right);
        ++hlp_hw_starts;
        if(ch->words)++hlp_hw_speech_starts;
        if(voice->sentence)++hlp_hw_compound_starts;
        ++hlp_hw_live;
        continue;
software:
        hlp_hw_reasons[reason]++;
        hlp_hw_release(voice);
        voice->choice = 2;
        ++hlp_hw_fallbacks;
        ++hlp_hw_software;
    }
    if(hlp_hw_live > hlp_hw_peak) hlp_hw_peak = hlp_hw_live;
    ++hlp_hw_updates;
}
