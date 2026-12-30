/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "common.h"
#include "sound.h"
#include "hw_audio.h"
#include "of_audio.h"
#include "of_file.h"
#include "of_timer.h"
#include "../platform/platform.h"
#include <stdint.h>

/* Xash mixes at 22.05 kHz. The SDK stream voice resamples to the device's
 * 48 kHz in hardware. Submit the painted ring directly; keep the portable
 * resampler only for runtimes without the stream services. */
static uint64_t submitted;
static unsigned capacity;
static unsigned peak;
static uint64_t silent_begin,silent_end;
static int silent_valid;
static qboolean active, native_stream;
static int16_t output[512 * 2];
/* Match the engine's default 120 ms mix-ahead. A 42 ms device queue drained
 * between software-rendering passes even though more mixed audio was ready. */
#define HAS_AUDIO_SERVICE(field) (OF_SVC && OF_SVC->count > \
    (offsetof(struct of_services_table, field) - offsetof(struct of_services_table, video_init)) / sizeof(void *) \
    && OF_SVC->field)
_Static_assert(SOUND_DMA_SPEED == 22050 && OF_AUDIO_RATE == 48000, "resampler rates changed");

static unsigned queued_frames(unsigned free_frames)
{
    /* The SDK reserves one ring slot while active to distinguish full from
     * empty; an inactive voice reports the entire capacity. */
    return free_frames < capacity - 1 ? capacity - 1 - free_frames : 0;
}

/* After a contiguous full ring of silence, every physical sample is already
 * zero. Ordinary mixing invalidates this proof before changing the ring. */
void HLP_AudioClearSilence(int begin,int end)
{
    const unsigned frames = (unsigned)snd.samples / 2;
    if (!(silent_valid && begin >= 0 && silent_end == (unsigned)begin &&
          silent_end - silent_begin >= frames)) {
        int position = begin;
        while (position < end) {
            unsigned offset = (unsigned)position & (frames - 1);
            unsigned count = (unsigned)end - (unsigned)position;
            if (count > frames - offset) count = frames - offset;
            memset((unsigned char *)snd.buffer + offset * 4, 0, count * 4);
            position += (int)count;
        }
    }
    if(begin<0||end<begin){silent_valid=0;return;}
    if(!silent_valid||silent_end!=(unsigned)begin)silent_begin=(unsigned)begin;
    silent_end=(unsigned)end;silent_valid=1;
}
void HLP_AudioMarkMixed(void){silent_valid=0;}

/* peak = max(peak, |sample|) over the block, exactly as before. For a 16-bit
 * sample s and 0 <= p <= 32768, |s| > p exactly when (unsigned)(s + p) > 2p,
 * so the usual no-change case is one add and one untaken branch per sample.
 * Four independent loads per iteration also avoid load-use stalls. */
static unsigned peak_update(unsigned p,int sample)
{
    unsigned magnitude=sample<0?(unsigned)-sample:(unsigned)sample;
    return magnitude>p?magnitude:p;
}
static void track_peak(const int16_t *samples,unsigned count)
{
    unsigned p=peak,range=2u*p,i=0;
    _Pragma("GCC unroll 2") /* fewer taken loop branches */
    for(;i+4<=count&&p<32768;i+=4){
        int a=samples[i],b=samples[i+1],c=samples[i+2],d=samples[i+3];
        if((unsigned)(a+(int)p)>range||(unsigned)(b+(int)p)>range||
           (unsigned)(c+(int)p)>range||(unsigned)(d+(int)p)>range){
            p=peak_update(peak_update(peak_update(peak_update(p,a),b),c),d);
            range=2u*p;
        }
    }
    for(;i<count&&p<32768;i++)p=peak_update(p,samples[i]);
    peak=p;
}

/* Software sounds (speech or effects that did not get a hardware voice,
 * voice overflow, music) are painted from the frame loop. With frames longer
 * than the fixed 120 ms mix-ahead the stream voice ran dry every frame:
 * ramped silence, then resume, so a fallback sentence came out in fragments.
 * Paint and queue 1.5x the longest recent gap between paints, never less
 * than the engine's setting, bounded below the 8192-frame paint ring. */
unsigned HLP_AudioMicroseconds(void){return of_time_us();}
static float mix_ahead = 0.12f;
static unsigned last_paint;
static double paint_gap;
static int paint_started;
float HLP_AudioMixAhead(float base)
{
    unsigned now = of_time_us();
    double gap = paint_started ? (unsigned)(now - last_paint) * 1e-6 : 0;
    last_paint = now; paint_started = 1;
    if (gap > 1.0) gap = 0; /* loads and pauses are not frame pacing */
    paint_gap = gap > paint_gap ? gap : paint_gap * 0.98;
    float ahead = (float)(paint_gap * 1.5);
    if (!(base > 0)) base = 0.12f;
    if (ahead < base) ahead = base;
    if (ahead > 0.33f) ahead = 0.33f;
    mix_ahead = ahead;
    return ahead;
}

static void submit_painted(void)
{
    if (!active || !snd.initialized) return;
    int available = of_audio_free();
    if (available < 0 || (unsigned)available > capacity) return;
    unsigned queued = queued_frames((unsigned)available);
    const unsigned target = (unsigned)((native_stream ? SOUND_DMA_SPEED : OF_AUDIO_RATE) * mix_ahead);
    while (queued < target && available > 0) {
        unsigned room = target - queued;
        if (room > 512) room = 512;
        if (room > (unsigned)available) room = (unsigned)available;
        unsigned count;
        const int16_t *samples;
        if (native_stream) {
            uint64_t painted = (unsigned)snd.paintedtime;
            if (submitted >= painted) break;
            unsigned offset = (unsigned)submitted & (snd.samples / 2 - 1);
            count = snd.samples / 2 - offset;
            if (count > room) count = room;
            if (count > painted - submitted) count = (unsigned)(painted - submitted);
            samples = (const int16_t *)snd.buffer + offset * 2;
        } else {
            count = hlp_audio_resample_22050((const int16_t *)snd.buffer, snd.samples / 2,
                submitted, (unsigned)snd.paintedtime, output, room);
            samples = output;
        }
        if (!count) break;
        int written = native_stream ? of_audio_stream_write(samples, (int)count) :
            of_audio_write(samples, (int)count);
        if (written <= 0 || written > (int)count) break;
        if(peak<32768&&!(native_stream&&silent_valid&&submitted>=silent_begin&&
                        submitted+(unsigned)written<=silent_end))
            track_peak(samples,(unsigned)written*2);
        submitted += (unsigned)written;
        queued += (unsigned)written;
        available -= written;
        if (written < (int)count) break;
    }
}

void SNDDMA_Submit(void)
{
    extern void HLP_ProfileAudio(int);
    HLP_ProfileAudio(1);
    submit_painted();
    HLP_ProfileAudio(0);
}

qboolean SNDDMA_Init(void)
{
    HLP_HWAudioInit();
    of_audio_init();
    int room = of_audio_free();
    if (room <= 1) return false;
    capacity = room;
    native_stream = HAS_AUDIO_SERVICE(audio_stream_open) && HAS_AUDIO_SERVICE(audio_stream_write) &&
        HAS_AUDIO_SERVICE(audio_stream_close) && of_audio_stream_open(SOUND_DMA_SPEED) == 0;
    if (!native_stream) of_audio_init();
    submitted = 0;
    peak = 0;
    silent_valid=0;
    snd.format.speed = SOUND_DMA_SPEED;
    snd.format.channels = 2;
    snd.format.width = 2;
    snd.samples = 16384;
    snd.buffer = Mem_Calloc(sndpool, snd.samples * 2);
    snd.samplepos = 0;
    snd.backend_name = native_stream ? "Pocket hardware resampling" : "Pocket 48 kHz stereo";
    snd.initialized = true;
    active = true;
    of_file_set_idle_hook(SNDDMA_Submit);
    Con_Printf("HLP_AUDIO: %d Hz engine -> %d Hz stereo device (%s resampling)\n",
        SOUND_DMA_SPEED, OF_AUDIO_RATE, native_stream ? "hardware" : "software");
    return true;
}
void SNDDMA_BeginPainting(void)
{
    if (!snd.initialized) return;
    int room = of_audio_free();
    if (room < 0 || (unsigned)room > capacity) return;
    unsigned queued = queued_frames((unsigned)room);
    uint64_t consumed = submitted > queued ? submitted - queued : 0;
    uint64_t source = native_stream ? consumed : consumed * SOUND_DMA_SPEED / OF_AUDIO_RATE;
    snd.samplepos = ((unsigned)source & (snd.samples / 2 - 1)) * 2;
}
void SNDDMA_Activate(qboolean enabled)
{
    active = enabled;
    HLP_HWAudioActivate(enabled);
}
void SNDDMA_Shutdown(void)
{
    if (snd.initialized)
        Con_Printf("HLP_AUDIO_STOP frames=%llu peak=%u\n", (unsigned long long)submitted, peak);
    of_file_set_idle_hook(NULL);
    HLP_HWAudioShutdown();
    if (native_stream) of_audio_stream_close();
    else of_audio_init();
    active = false;
    native_stream = false;
    snd.initialized = false;
    if (snd.buffer) Mem_Free(snd.buffer);
    snd.buffer = NULL;
}
