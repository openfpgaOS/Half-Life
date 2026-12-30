/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the actual engine/voice adapter through the real SDK service ABI.
 * The fake device advances independently between calls, including starvation,
 * end/reuse, paused loops and all 31 available slots. ASan watches both copies
 * and original buffers across pressure, invalidation and level teardown. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include "of_mixer.h"
#include "of_caps.h"

typedef int qboolean;
#define MAX_CHANNELS 320
#define CVOXWORDMAX 64
#define PAINTBUFFER_SIZE 1024
#define WF_PCMDATA 1
#define SOUND_LOOPED 1
#define FL_CHAN_USE_LOOP 1
#define FL_CHAN_LOCAL_SOUND 2
#define FL_CHAN_STATIC_SOUND 4
#define FL_CHAN_SENTENCE_FINISHED 8
#define CHAN_VOICE 2
#define CHAN_STREAM 5
#define MAX_CHANNEL_INAUDIBLE_TIME 0.1f
#define FBitSet(v,b) ((v) & (b))
#define bound(lo,v,hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
enum { key_game, key_menu, key_console };
typedef struct wavdata_s {
    size_t size;
    unsigned loop_start, samples, type, flags;
    unsigned short rate;
    unsigned char width, channels;
    unsigned char buffer[];
} wavdata_t;
typedef struct { wavdata_t *cache; } sfx_t;
typedef struct {
    sfx_t *sfx;
    uint16_t volume,pitch;
    uint8_t timecompress,start,end,flags;
} voxword_t;
typedef struct channel_s {
    sfx_t *sfx;
    unsigned flags;
    int entchannel, entnum, leftvol, rightvol, basePitch;
    float inauduble_free_time;
    double sample, forced_end;
    unsigned char word_index;
    wavdata_t *data;
    voxword_t *words;
} channel_t;
typedef struct { int mouth; } cl_entity_t;
static channel_t channels[MAX_CHANNELS];
static struct { channel_t *channels; int total_channels; } snd = {channels, MAX_CHANNELS};
static struct { int background, paused; } cl;
static struct { int key_dest; } cls;
static struct { struct { int pfnGetSoundInterface; } dllFuncs; } clgame;
static struct { float realtime; } host;
static struct { float value; } sys_timescale = {1}, s_pocket_hardware = {1};
static struct { float value; } s_pocket_voices = {31};
static struct { float value; } s_pocket_speech = {1};
static unsigned loads,word_frees,prefetch_ticks;
static float master = 1;
static int single = 1, ingame = 1, allocations, fail_alloc, freed_channels, mouth_samples;
static cl_entity_t entity;
static int Host_IsSinglePlayerGame(void) { return single; }
static int CL_IsInGame(void) { return ingame; }
static float S_GetMasterVolume(void) { return master; }
static wavdata_t *S_LoadSound(sfx_t *sfx) { ++loads;return sfx->cache; }
void hlp_vfs_prefetch_tick(void){prefetch_ticks++;}
int HLP_VOXRange(const voxword_t *word,wavdata_t *w,unsigned *start,unsigned *end)
{
    *start=(unsigned)roundf(word->start*0.01f*w->samples);
    *end=(unsigned)roundf(word->end*0.01f*w->samples);
    return *end>*start&&*end<=w->samples;
}
static float VOX_ModifyPitch(channel_t *ch,float pitch)
{return ch->words?pitch+(ch->words[ch->word_index].pitch-100)*0.01f:pitch;}
static void VOX_LoadWord(channel_t *ch)
{
    ch->data=S_LoadSound(ch->words[ch->word_index].sfx);
    unsigned start,end;
    assert(ch->data&&HLP_VOXRange(ch->words+ch->word_index,ch->data,&start,&end));
    ch->sample=start;ch->forced_end=end;
}
static void VOX_FreeWord(channel_t *ch)
{ch->data=NULL;ch->sample=ch->forced_end=0;word_frees++;}
static cl_entity_t *CL_GetEntityByIndex(int i) { (void)i; return &entity; }
static void SND_MoveMouth8(int *m, int position, const wavdata_t *w, int n, int loop)
{ (void)m; (void)position; (void)w; (void)loop; mouth_samples += n; }
#define SND_MoveMouth16 SND_MoveMouth8
void S_FreeChannel(channel_t *ch);
int hlp_sound_news; /* s_main.c */
#include "../xash/hw_audio.h"

static void *allocate(size_t size)
{
    if(fail_alloc) return NULL;
    void *p = malloc(size);
    if(p) allocations++;
    return p;
}
static void release(void *p) { if(p) { --allocations; free(p); } }
#define HLP_HW_ALLOC allocate
#define HLP_HW_FREE release
static const uint8_t *hlp_hw_publish(int16_t *p, size_t n) { (void)n; return (uint8_t *)p; }
#include "../xash/pocket_hw_audio.inc"

void S_FreeChannel(channel_t *ch)
{
    HLP_HWAudioStop(ch);
    if(ch->words)VOX_FreeWord(ch);
    memset(ch, 0, sizeof(*ch));
    freed_channels++;
}
static struct of_services_table services;
const struct of_services_table *_of_svc_ptr = &services;
static struct of_capabilities capabilities;
const struct of_capabilities *_of_caps_ptr = &capabilities;
static void mixer_init(int n, int hz) { (void)n; (void)hz; }
static void flush_range(void *p, uint32_t n) { (void)p; (void)n; }
static struct device_voice {
    of_mixer_handle_t handle;
    const int16_t *pcm;
    unsigned length, rate, loop_start, loop_end, left, right;
    uint64_t phase;
    int active, looping, stalled;
} device[32];
static unsigned sequence, device_starts, device_stops, device_changes;

static struct device_voice *lookup(of_mixer_handle_t handle)
{
    unsigned i = handle & 255u;
    return i < 31 && handle && device[i].handle == handle ? &device[i] : NULL;
}
static of_mixer_handle_t play(int group, const uint8_t *p, uint32_t n,
    uint32_t rate, int priority, int volume)
{
    assert(group == OF_MIXER_GROUP_AUX && !priority && !rate && !volume);
    assert(p && n > 0 && n < (1u << 22));
    assert(!((uintptr_t)p & (HLP_HW_ALIGNMENT - 1)));
    for(int i = 30; i >= 0; --i) if(!device[i].active) {
        of_mixer_handle_t handle = ((uint64_t)++sequence << 8) | i;
        device[i] = (struct device_voice){.handle=handle, .pcm=(const int16_t *)p,
            .length=n, .loop_end=n, .active=1};
        device_starts++;
        return handle;
    }
    return 0;
}
static void stop(of_mixer_handle_t h)
{
    struct device_voice *v = lookup(h);
    if(v) v->active = 0;
    device_stops++;
}
static int active(of_mixer_handle_t h) { struct device_voice *v=lookup(h); return v && v->active; }
static int position(of_mixer_handle_t h)
{ struct device_voice *v=lookup(h); return v ? (int)(v->phase >> 16) : -1; }
/* As in the mixer: a position write stops the voice, silently and without
 * an end, until the next control write. Setting the loop mode writes it. */
static void set_position(of_mixer_handle_t h, int p)
{ struct device_voice *v=lookup(h); if(v) { assert(!v->rate && (unsigned)p < v->length); v->phase=(uint64_t)p<<16; v->stalled=1; } }
static void set_loop(of_mixer_handle_t h, int a, int b)
{
    struct device_voice *v=lookup(h);
    if(!v) return;
    v->stalled=0;
    if(a<0) { v->looping=0; return; }
    assert(!v->rate && b>a && (unsigned)b<=v->length); v->loop_start=a; v->loop_end=b; v->looping=1;
}
static void set_voice(of_mixer_handle_t h, uint32_t rate, int l, int r)
{
    struct device_voice *v=lookup(h);
    if(v) { assert(!rate||!v->stalled); assert(l>=0&&l<=255&&r>=0&&r<=255); v->rate=rate; v->left=l; v->right=r; }
    device_changes++;
}
static void advance(unsigned frames)
{
    for(int i=0;i<31;i++) {
        struct device_voice *v=&device[i];
        if(!v->active) continue;
        /* Read the owned allocation, not the engine's potentially freed WAV. */
        if(v->rate) { volatile int sample=v->pcm[v->phase>>16]; (void)sample; }
        v->phase += (uint64_t)frames * v->rate;
        uint64_t limit=(uint64_t)(v->looping?v->loop_end:v->length)<<16;
        if(v->phase>=limit) {
            if(v->looping) v->phase=((uint64_t)v->loop_start<<16)+
                (v->phase-limit)%((uint64_t)(v->loop_end-v->loop_start)<<16);
            else { v->phase=limit; v->active=0; }
        }
    }
}
static wavdata_t *wave(unsigned samples, unsigned width, unsigned rate, unsigned nchan)
{
    size_t bytes=(size_t)samples*width*nchan;
    wavdata_t *w=calloc(1,sizeof(*w)+bytes);
    assert(w);
    w->type=WF_PCMDATA;w->width=width;w->rate=rate;w->channels=nchan;
    w->samples=samples;w->size=bytes;
    for(size_t i=0;i<bytes;i++)w->buffer[i]=(unsigned char)(i*31);
    return w;
}
static void issue(int n,sfx_t *sfx)
{
    S_FreeChannel(&channels[n]);
    channels[n]=(channel_t){.leftvol=255,.rightvol=173,.basePitch=100};
    HLP_HWAudioSetSound(&channels[n], sfx);
}
static void reset(void)
{
    HLP_HWAudioReset();HLP_HWAudioReclaim();
    memset(channels,0,sizeof(channels));memset(device,0,sizeof(device));
    cl.background=cl.paused=0;cls.key_dest=key_game;
    hlp_hw_capable=hlp_hw_active=true;s_pocket_hardware.value=1;
    s_pocket_voices.value=31;
    s_pocket_speech.value=1;
    sys_timescale.value=master=1;single=ingame=1;fail_alloc=0;
    assert(!allocations&&!hlp_hw_bytes);
}
static void dispose(wavdata_t *w) { HLP_HWAudioForget(w);free(w); }

int main(void)
{
    /* Skip a sparse word, never visit a marked slot past the live limit,
     * and enumerate every slot for clients that can edit the array directly. */
    HLP_HWAudioSetSound(&channels[35], (sfx_t *)&channels[0]);
    assert(HLP_HWAudioNext(0) == 35);
    snd.total_channels = 34;
    assert(HLP_HWAudioNext(0) == MAX_CHANNELS);
    clgame.dllFuncs.pfnGetSoundInterface = 1;
    assert(HLP_HWAudioNext(3) == 3);
    clgame.dllFuncs.pfnGetSoundInterface = 0;
    snd.total_channels = MAX_CHANNELS;
    HLP_HWAudioSetSound(&channels[35], NULL);

    services.count=(sizeof(services)-offsetof(struct of_services_table,video_init))/sizeof(void *);
    services.mixer_alloc_for_group_h=play;services.mixer_stop_h=stop;
    services.mixer_handle_active=active;services.mixer_get_position_h=position;
    services.mixer_set_loop_h=set_loop;services.mixer_set_position_h=set_position;
    services.mixer_set_voice_raw_h=set_voice;
    services.mixer_alloc_immutable_for_group_h=play;
    services.mixer_init=mixer_init;services.cache_flush_range=flush_range;
    capabilities.magic=OF_CAPS_MAGIC;capabilities.version=4;
    capabilities.hw_features=OF_HW_MIXER_HW;capabilities.mixer_voices=32;capabilities.mixer_rate=48000;
    assert(hlp_hw_services_available());
    capabilities.hw_features=OF_HW_MIXER;assert(!hlp_hw_services_available());
    capabilities.hw_features=OF_HW_MIXER_HW;capabilities.version=1;assert(!hlp_hw_services_available());
    capabilities.version=4;services.count=40;assert(!hlp_hw_services_available());
    services.count=(sizeof(services)-offsetof(struct of_services_table,video_init))/sizeof(void *);
    services.mixer_set_voice_raw_h=NULL;assert(!hlp_hw_services_available());services.mixer_set_voice_raw_h=set_voice;
    reset();
    sfx_t sfx={wave(4000,1,11025,1)};
    issue(0,&sfx);HLP_HWAudioUpdate();
    assert(HLP_HWAudioOwns(&channels[0])&&hlp_hw_live==1&&device_starts==1);
    hlp_hw_channel *ch=&hlp_hw_channels[0];
    struct device_voice *v=lookup(ch->handle);
    for(unsigned i=0;i<sfx.cache->samples;i++)assert(v->pcm[i]==(int8_t)sfx.cache->buffer[i]*256);
    assert(v->rate==15052&&v->left==255&&v->right==173);
    advance(4800);HLP_HWAudioUpdate();
    assert(channels[0].sample==1102);
    unsigned changes=device_changes;HLP_HWAudioUpdate();assert(changes==device_changes);
    channels[0].basePitch=150;master=0.5f;HLP_HWAudioUpdate();
    assert(v->rate==22579&&v->left==127&&v->right==86);
    advance(20000);HLP_HWAudioUpdate();assert(!channels[0].sfx&&!v->active);
    issue(0,&sfx);HLP_HWAudioUpdate();assert(hlp_hw_cache_hits&&hlp_hw_bytes==8000);
    dispose(sfx.cache);advance(100);HLP_HWAudioStop(&channels[0]);assert(!allocations);

    reset();sfx.cache=wave(1000,2,22050,1);sfx.cache->flags=SOUND_LOOPED;sfx.cache->loop_start=200;
    issue(0,&sfx);channels[0].flags=FL_CHAN_USE_LOOP;channels[0].sample=8100;
    HLP_HWAudioUpdate();v=lookup(hlp_hw_channels[0].handle);
    assert(!memcmp(v->pcm,sfx.cache->buffer,2000)&&position(v->handle)==900);
    advance(4800);HLP_HWAudioUpdate();assert(channels[0].sample>=200&&channels[0].sample<1000);
    uint64_t phase=v->phase;cl.paused=1;HLP_HWAudioUpdate();advance(48000);
    assert(v->phase==phase&&!v->rate&&!v->left);
    cl.paused=0;HLP_HWAudioUpdate();assert(v->rate&&v->left);
    HLP_HWAudioActivate(false);phase=v->phase;advance(1000);assert(v->phase==phase);
    HLP_HWAudioActivate(true);HLP_HWAudioUpdate();assert(v->rate);
    cls.key_dest=key_menu;HLP_HWAudioUpdate();assert(!v->rate);
    channels[0].flags|=FL_CHAN_LOCAL_SOUND;HLP_HWAudioUpdate();assert(v->rate);
    cls.key_dest=key_game;channels[0].leftvol=channels[0].rightvol=0;
    int stopped_at=position(v->handle);HLP_HWAudioUpdate();
    assert(!v->active&&!hlp_hw_slots&&HLP_HWAudioOwns(&channels[0]));
    advance(4800);HLP_HWAudioUpdate();assert(channels[0].sample==stopped_at);
    channels[0].leftvol=255;HLP_HWAudioUpdate();v=lookup(hlp_hw_channels[0].handle);
    assert(v&&v->active&&position(v->handle)==stopped_at);
    HLP_HWAudioReclaim();assert(allocations==1); /* active DMA must stay pinned */
    HLP_HWAudioReset();HLP_HWAudioReclaim();dispose(sfx.cache);assert(!allocations);

    reset();sfx.cache=wave(10000,2,22050,1);
    for(int i=0;i<32;i++)issue(i,&sfx);
    HLP_HWAudioUpdate();assert(hlp_hw_live==31&&hlp_hw_software==1&&!device[31].active);
    assert(hlp_hw_channels[31].choice==2&&hlp_hw_samples[63].refs==31);
    S_FreeChannel(&channels[0]);HLP_HWAudioUpdate();assert(hlp_hw_channels[31].choice==2);
    issue(32,&sfx);HLP_HWAudioUpdate();assert(hlp_hw_live==31);
    /* A stale generation must never stop its replacement. */
    of_mixer_handle_t stale=hlp_hw_channels[1].handle;
    stop(stale);of_mixer_handle_t replacement=play(OF_MIXER_GROUP_AUX,(uint8_t *)device[stale&255].pcm,100,0,0,0);
    assert((replacement&255)==(stale&255));
    HLP_HWAudioUpdate();assert(!channels[1].sfx&&active(replacement));stop(replacement);
    HLP_HWAudioReset();dispose(sfx.cache);HLP_HWAudioReclaim();assert(!allocations);

    reset();sfx.cache=wave(2000,1,11025,1);
    voxword_t unsupported[2]={{.sfx=&sfx,.pitch=100,.volume=100,.end=100,.timecompress=20},{0}};
    issue(0,&sfx);channels[0].words=unsupported;
    issue(1,&sfx);fail_alloc=1;HLP_HWAudioUpdate();
    assert(hlp_hw_channels[0].choice==2&&hlp_hw_channels[1].choice==2&&!hlp_hw_live);
    fail_alloc=0;HLP_HWAudioUpdate();assert(!hlp_hw_live); /* sticky fallback */
    issue(2,&sfx);HLP_HWAudioUpdate();assert(hlp_hw_live==1);
    /* Recycled source addresses cannot alias an existing pinned conversion. */
    hlp_hw_sample *old=hlp_hw_channels[2].sample;
    HLP_HWAudioForget(sfx.cache);sfx.cache->buffer[0]=127;
    issue(3,&sfx);HLP_HWAudioUpdate();
    assert(hlp_hw_channels[3].sample!=old&&((const int16_t *)hlp_hw_channels[3].sample->pcm)[0]==32512);
    assert(((const int16_t *)old->pcm)[0]==0);S_FreeChannel(&channels[2]);
    s_pocket_hardware.value=0;HLP_HWAudioUpdate();assert(!hlp_hw_live&&!HLP_HWAudioDry());
    HLP_HWAudioReset();dispose(sfx.cache);HLP_HWAudioReclaim();

    reset();sfx_t large[3];
    for(int i=0;i<3;i++){large[i].cache=wave(200000,1,11025,1);issue(i,&large[i]);}
    HLP_HWAudioUpdate();assert(hlp_hw_live==2&&hlp_hw_channels[2].choice==2&&hlp_hw_bytes==800000);
    HLP_HWAudioReclaim();assert(hlp_hw_bytes==800000);
    HLP_HWAudioReset();for(int i=0;i<3;i++)dispose(large[i].cache);HLP_HWAudioReclaim();
    assert(!allocations);

    reset();sfx.cache=wave(2000,2,22050,1);s_pocket_voices.value=8;
    unsigned limit_fallbacks=hlp_hw_reasons[1];
    for(int i=0;i<10;i++)issue(i,&sfx);
    HLP_HWAudioUpdate();assert(hlp_hw_live==8&&hlp_hw_software==2);
    assert(hlp_hw_reasons[1]==limit_fallbacks+2);
    /* A new low-index channel cannot exceed the budget before high-index
     * voices are visited in this pass. */
    S_FreeChannel(&channels[0]);issue(12,&sfx);HLP_HWAudioUpdate();
    issue(0,&sfx);HLP_HWAudioUpdate();assert(hlp_hw_live==8&&hlp_hw_slots==8&&hlp_hw_channels[0].choice==2);
    HLP_HWAudioReset();dispose(sfx.cache);HLP_HWAudioReclaim();

    /* A kernel without cached samples plays 16 voices at most. */
    reset();sfx.cache=wave(2000,2,22050,1);
    assert(hlp_hw_voice_limit()==31);
    services.mixer_alloc_immutable_for_group_h=NULL;
    assert(hlp_hw_voice_limit()==16);
    for(int i=0;i<20;i++)issue(i,&sfx);
    HLP_HWAudioUpdate();assert(hlp_hw_live==16&&hlp_hw_software==4);
    s_pocket_voices.value=12;assert(hlp_hw_voice_limit()==12);
    services.mixer_alloc_immutable_for_group_h=play;
    s_pocket_voices.value=99;assert(hlp_hw_voice_limit()==8);
    HLP_HWAudioReset();dispose(sfx.cache);HLP_HWAudioReclaim();

    /* With an update every 15 ms several voices may have ended since the last
     * one. A sound in front of them must not find their places taken, and one
     * that still plays keeps its own. */
    reset();sfx.cache=wave(2000,2,22050,1);
    sfx_t brief={wave(100,2,22050,1)};
    s_pocket_voices.value=8;
    for(int i=0;i<8;i++)issue(20+i,i==3||i==6?&brief:&sfx);
    HLP_HWAudioUpdate();assert(hlp_hw_live==8&&hlp_hw_slots==8&&!hlp_hw_software);
    advance(1000);assert(!lookup(hlp_hw_channels[23].handle)->active&&!lookup(hlp_hw_channels[26].handle)->active);
    unsigned ended=hlp_hw_ended;
    hlp_sound_news=0;issue(2,&sfx);assert(hlp_sound_news==1);
    HLP_HWAudioUpdate();
    assert(HLP_HWAudioOwns(&channels[2])&&!channels[23].sfx&&!channels[26].sfx);
    assert(hlp_hw_ended==ended+2&&hlp_hw_slots==7&&hlp_hw_live==7&&!hlp_hw_software);
    for(int i=0;i<8;i++)if(i!=3&&i!=6)assert(HLP_HWAudioOwns(&channels[20+i]));
    /* Only as many are taken in as are needed, all others in their turn. */
    issue(23,&brief);HLP_HWAudioUpdate();assert(hlp_hw_slots==8);
    issue(1,&sfx);HLP_HWAudioUpdate();assert(hlp_hw_channels[1].choice==2&&hlp_hw_live==8); /* none has ended */
    HLP_HWAudioReset();dispose(sfx.cache);dispose(brief.cache);HLP_HWAudioReclaim();
    hlp_sound_news=0;HLP_HWAudioSetSound(&channels[2],NULL);assert(!hlp_sound_news);

    reset();sfx.cache=wave(100,2,22050,2);issue(0,&sfx);HLP_HWAudioUpdate();
    assert(!hlp_hw_live&&hlp_hw_channels[0].choice==2);dispose(sfx.cache);
    reset();sfx.cache=wave(2000,2,22050,1);issue(0,&sfx);channels[0].forced_end=500;channels[0].sample=123;
    HLP_HWAudioUpdate();v=lookup(hlp_hw_channels[0].handle);assert(v->length==500&&position(v->handle)==123);
    advance(1000);HLP_HWAudioUpdate();assert(!channels[0].sfx);dispose(sfx.cache);reset();

    /* A whole spoken line is one word in many retail sentences. Honor
     * its trimmed start/end and pitch without painting a software stream. */
    sfx.cache=wave(1000,1,11025,1);
    voxword_t sentence[4]={{.sfx=&sfx,.pitch=120,.volume=75,.start=10,.end=80},{0}};
    issue(0,&sfx);channels[0].words=sentence;VOX_LoadWord(channels);
    HLP_HWAudioUpdate();v=lookup(hlp_hw_channels[0].handle);
    assert(v&&v->length==800&&position(v->handle)==100&&v->rate==18063);
    assert(hlp_hw_speech_starts&&!hlp_hw_channels[0].sentence);
    advance(5000);HLP_HWAudioUpdate();assert(!channels[0].sfx);dispose(sfx.cache);reset();

    /* Three cached words play continuously even if the game does not run at
     * the first two word boundaries. No source loads happen at allocation. */
    sfx_t words[3]={{wave(1000,1,11025,1)},{wave(800,2,11025,1)},{wave(1200,1,11025,1)}};
    for(unsigned j=0;j<3;j++)sentence[j]=(voxword_t){.sfx=words+j,.pitch=100,.volume=100,.start=10,.end=80};
    sentence[3]=(voxword_t){0};
    issue(0,words);channels[0].words=sentence;VOX_LoadWord(channels);
    channels[0].sample=150; /* restored partway through the first word */
    unsigned before_loads=loads,before_frees=word_frees;
    HLP_HWAudioUpdate();v=lookup(hlp_hw_channels[0].handle);
    assert(v&&v->length==650+560+840&&position(v->handle)==0&&loads==before_loads);
    assert(HLP_HWAudioPins(words[1].cache)&&HLP_HWAudioPins(words[2].cache));
    for(unsigned n=0;n<650;n++)assert(v->pcm[n]==(int8_t)words[0].cache->buffer[150+n]*256);
    assert(!memcmp(v->pcm+650,words[1].cache->buffer+80*2,560*2));
    for(unsigned n=0;n<840;n++)assert(v->pcm[1210+n]==(int8_t)words[2].cache->buffer[120+n]*256);
    advance(5700);HLP_HWAudioUpdate();
    assert(channels[0].word_index==2&&channels[0].sfx==words+2&&word_frees==before_frees+2);
    assert(channels[0].sample==120+position(v->handle)-1210&&!HLP_HWAudioPins(words[2].cache));
    phase=v->phase;cl.paused=1;HLP_HWAudioUpdate();advance(48000);assert(phase==v->phase);
    cl.paused=0;HLP_HWAudioUpdate();advance(5000);HLP_HWAudioUpdate();
    assert(!channels[0].sfx&&!hlp_hw_bytes&&!allocations);
    /* A late call can consume the entire sentence, including cleanup. */
    issue(0,words);channels[0].words=sentence;VOX_LoadWord(channels);
    before_frees=word_frees;HLP_HWAudioUpdate();advance(48000);HLP_HWAudioUpdate();
    assert(!channels[0].sfx&&word_frees==before_frees+3&&!allocations);
    /* Different rate/volume/pitch, compression, missing cache and pressure
     * stay on software without starting a partial hardware sentence. */
    for(unsigned invalid=0;invalid<6;invalid++){
        issue(0,words);channels[0].words=sentence;VOX_LoadWord(channels);
        wavdata_t *saved=words[1].cache;
        if(invalid==0)saved->rate=22050;
        if(invalid==1)sentence[1].volume=50;
        if(invalid==2)sentence[1].pitch=110;
        if(invalid==3)sentence[1].timecompress=10;
        if(invalid==4)words[1].cache=NULL;
        if(invalid==5)fail_alloc=1;
        HLP_HWAudioUpdate();
        assert(!hlp_hw_live&&hlp_hw_channels[0].choice==2&&!allocations&&!hlp_hw_bytes);
        words[1].cache=saved;saved->rate=11025;sentence[1].volume=sentence[1].pitch=100;
        sentence[1].timecompress=0;fail_alloc=0;
    }
    issue(0,words);channels[0].words=sentence;VOX_LoadWord(channels);HLP_HWAudioUpdate();
    assert(HLP_HWAudioOwns(channels));advance(2000);HLP_HWAudioUpdate();
    s_pocket_speech.value=0;HLP_HWAudioUpdate();
    assert(!HLP_HWAudioOwns(channels)&&channels[0].sample>100&&!allocations);
    reset();for(unsigned j=0;j<3;j++)dispose(words[j].cache);
    assert(!allocations);
    assert(prefetch_ticks);
    printf("Hardware audio: PCM conversion, pitch, loops, pause, pressure, generations, overflow, speech ranges, continuous sentences and fallback passed (%u starts)\n",device_starts);
}
