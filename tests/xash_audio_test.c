/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include "common.h"
#include "sound.h"
#include "of_services.h"
/* File registration is the only file service used by this backend. Avoid
 * importing RISC-V ECALL assembler in the host test; audio uses the real SDK. */
#define OF_FILE_H
static void (*idle_hook)(void);
static void of_file_set_idle_hook(void (*hook)(void)) { idle_hook = hook; }
void HLP_ProfileAudio(int begin) { (void)begin; }
void HLP_HWAudioInit(void) {}
void HLP_HWAudioShutdown(void) {}
void HLP_HWAudioActivate(qboolean enabled) { (void)enabled; }
#include "../src/xash/audio.c"

test_sound_globals snd;
static struct of_services_table services;
const struct of_services_table *_of_svc_ptr = &services;
static unsigned stored, consumed_samples, calls, short_write, stream_rate;
static int opened, fail_open;
static int16_t recorded[100000 * 2];

static void audio_init(void) { stored = consumed_samples = 0; opened = 0; }
static int audio_free(void) { return 131072 - opened - (stored - consumed_samples); }
static int stream_open(int rate) {
    stream_rate = rate;
    if (fail_open) return -1;
    opened = 1;
    return 0;
}
static void stream_close(void) { opened = 0; }
static int write_samples(const int16_t *p, int count) {
    ++calls;
    opened = 1;
    if (short_write && (unsigned)count > short_write) count = short_write;
    assert(stored + count <= 100000);
    memcpy(recorded + stored * 2, p, count * 4);
    stored += count;
    return count;
}

static void initialize(void) {
    memset(&services, 0, sizeof services);
    services.count = (sizeof services - offsetof(struct of_services_table, video_init)) / sizeof(void *);
    services.audio_init = audio_init;
    services.audio_get_free = audio_free;
    services.audio_write = write_samples;
    services.audio_stream_open = stream_open;
    services.audio_stream_write = write_samples;
    services.audio_stream_close = stream_close;
    calls = short_write = stream_rate = fail_open = 0;
}
static void paint(unsigned begin, unsigned end) {
    assert(end - begin <= 8192);
    int16_t *p = snd.buffer;
    for (unsigned i = begin; i < end; ++i) {
        p[(i & 8191) * 2] = (int16_t)(i * 37);
        p[(i & 8191) * 2 + 1] = (int16_t)(0xffffu - i * 53);
    }
    snd.paintedtime = end;
}

int main(void) {
    /* Exact peak accounting includes -32768 and can stop once saturated. */
    for(unsigned i=0;i<=32768;i++){
        int16_t samples[2]={(int16_t)(i>32767?32767:i),(int16_t)-(int)i};
        peak=0;track_peak(samples,2);assert(peak==i);
    }
    /* The four-sample range check must equal max(peak, |sample|) for any
     * starting peak, block length, quiet or loud block. */
    {
        uint32_t seed=1;
        for(int round=0;round<200000;round++){
            int16_t block[67];
            unsigned n=(unsigned)round%67u,start,want;
            seed=seed*1664525u+1013904223u;
            start=(round&3)==0?0:seed%32769u;
            want=start;
            for(unsigned i=0;i<n;i++){
                seed=seed*1664525u+1013904223u;
                int v=(int)(int16_t)(seed>>16);
                if(round&1)v/=(int)(1+(seed&1023));
                block[i]=(int16_t)v;
                unsigned m=v<0?(unsigned)-v:(unsigned)v;
                if(m>want)want=m;
            }
            peak=start;track_peak(block,n);assert(peak==want);
        }
    }
    initialize();
    assert(SNDDMA_Init());
    /* A silent span can wrap. Check both sides, then invalidate the full-ring
     * proof with ordinary mixing and verify the newly dirtied samples. */
    const unsigned frames = (unsigned)snd.samples / 2;
    int16_t *ring = (int16_t *)snd.buffer;
    memset(ring, 0x5a, frames * 4);
    HLP_AudioClearSilence((int)frames - 2, (int)frames + 3);
    for (unsigned i = 0; i < frames; ++i)
        for (unsigned ch = 0; ch < 2; ++ch)
            assert(ring[2*i+ch] == (i < 3 || i >= frames - 2 ? 0 : 0x5a5a));
    HLP_AudioClearSilence((int)frames + 3, 2*(int)frames);
    HLP_AudioClearSilence(2*(int)frames, 3*(int)frames);
    for (unsigned i = 0; i < 2*frames; ++i) assert(ring[i] == 0);
    HLP_AudioMarkMixed();
    ring[0] = 1234;
    HLP_AudioClearSilence(3*(int)frames, 3*(int)frames + 1);
    assert(!ring[0]);
    HLP_AudioMarkMixed();
    snd.paintedtime=200;HLP_AudioClearSilence(0,200);
    short_write=37;SNDDMA_Submit();assert(stored==37&&peak==0);
    short_write=0;HLP_AudioMarkMixed();paint(200,400);SNDDMA_Submit();
    assert(stored==400);
    unsigned expected_peak=0;
    for(unsigned i=0;i<stored*2;i++){
        int value=recorded[i];if(value<0)value=-value;
        if((unsigned)value>expected_peak)expected_peak=value;
    }
    assert(peak==expected_peak&&peak>0);
    consumed_samples=stored;
    memset((int16_t *)snd.buffer+800,0,200*4);snd.paintedtime=600;
    HLP_AudioClearSilence(400,500);HLP_AudioClearSilence(500,600);
    assert(silent_begin==400&&silent_end==600);
    SNDDMA_Submit();assert(stored==600&&peak==expected_peak);
    HLP_AudioClearSilence(-1,0);assert(!silent_valid);
    SNDDMA_Shutdown();

    initialize();
    assert(SNDDMA_Init() && stream_rate == 22050 && snd.format.speed == 22050 && idle_hook);
    paint(0, 200);
    short_write = 37;
    SNDDMA_Submit();
    assert(stored == 37);
    short_write = 0;
    SNDDMA_Submit();
    assert(stored == 200); /* includes the last painted sample; no lookahead */
    unsigned old_calls = calls;
    SNDDMA_Submit();
    assert(calls == old_calls);
    consumed_samples = stored;
    SNDDMA_BeginPainting();
    assert(snd.samplepos == 400);
    for (unsigned i = 200; i < 80000; i += 2000) {
        paint(i, i + 2000);
        SNDDMA_Submit();
        assert(stored == i + 2000);
        consumed_samples = stored;
        SNDDMA_BeginPainting();
        assert(snd.samplepos == (int)((stored & 8191) * 2));
    }
    for (unsigned i = 0; i < stored; ++i) {
        assert(recorded[i * 2] == (int16_t)(i * 37));
        assert(recorded[i * 2 + 1] == (int16_t)(0xffffu - i * 53));
    }
    unsigned painted = stored;
    paint(painted, painted + 8000);
    SNDDMA_Submit();
    assert(stored == painted + 2646); /* exactly 120 ms at the SOURCE rate */
    SNDDMA_Activate(false);
    consumed_samples += 100;
    old_calls = calls;
    SNDDMA_Submit();
    assert(calls == old_calls);
    SNDDMA_Activate(true);
    SNDDMA_Submit();
    assert(stored == painted + 2746);
    SNDDMA_Shutdown();
    assert(!opened && !idle_hook && !snd.buffer);

    /* Missing service, truncated old table and failed open retain software
     * resampling. A partial write must resume from the exact phase. */
    for (unsigned mode = 0; mode < 3; ++mode) {
        initialize();
        if (mode == 0) services.audio_stream_write = NULL;
        if (mode == 1) services.count = 59;
        if (mode == 2) fail_open = 1;
        assert(SNDDMA_Init());
        paint(0, 200);
        short_write = 19;
        SNDDMA_Submit();
        assert(stored == 19);
        short_write = 0;
        SNDDMA_Submit();
        int16_t expected[512 * 2];
        unsigned count = hlp_audio_resample_22050(snd.buffer, 8192, 0, 200, expected, 512);
        assert(stored == count && !memcmp(recorded, expected, count * 4));
        consumed_samples = stored;
        SNDDMA_BeginPainting();
        assert(snd.samplepos == (int)(stored * 22050 / 48000 * 2));
        SNDDMA_Shutdown();
        assert(!opened && !idle_hook);
    }
    puts("Xash audio: native stream, ring wraps, partial writes, pause, queue limit and legacy fallback passed");
}
