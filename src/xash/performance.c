/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "common.h"
#include "of_timer.h"
#include "../fs/vfs.h"

/* Wall time for whole engine stages, including any GPU/SD waits inside them.
 * Deterministic qsim tests disable gl_pocket_profile: its timer advances on
 * reads and cannot serve as evidence of physical device performance. */
static int active;
static uint32_t previous, window_start, frames, stage_us[4], io_us, io_start;
static uint32_t io_frame,io_peak,io_dma;
static uint64_t background_bytes;
static unsigned audio_depth;
static uint32_t audio_start, stage_audio;
static uint64_t read_bytes, write_bytes;
static uint32_t save_us, save_start;
static unsigned phase,render_depth[2];
static uint32_t render_us[2],render_start[2],render_audio[2];
static char lines[5][80];
unsigned hlp_server_ticks;	/* server physics ticks run (sv_main.c) */
static unsigned ticks_start;

/* Split DRAW into world surfaces, complete studio model work (including
 * poses), and the remainder. Nested model draws and sound updates count
 * once. GPU/SD stalls remain inside these wall-clock measurements. */
void HLP_ProfileRender(unsigned kind,int begin)
{
    if(!active||phase!=2||kind>=2)return;
    if(begin){
        if(!render_depth[kind]++){
            render_start[kind]=of_time_us();render_audio[kind]=stage_audio;
        }
    }else if(render_depth[kind]&&!--render_depth[kind]){
        uint32_t elapsed=of_time_us()-render_start[kind];
        uint32_t audio=stage_audio-render_audio[kind];
        render_us[kind]+=elapsed-(audio<elapsed?audio:elapsed);
    }
}

/* S_ExtraUpdate also mixes sound inside rendering. Attribute nested audio
 * calls once, then subtract that time from their enclosing engine stage. */
void HLP_ProfileAudio(int begin)
{
    if (!active) return;
    if (begin) {
        if (!audio_depth++) audio_start = of_time_us();
    } else if (audio_depth && !--audio_depth) {
        stage_audio += of_time_us() - audio_start;
    }
}

static void observe_io(int begin, int kind, size_t bytes)
{
    if (!active) return;
    if(kind==HLP_IO_BACKGROUND){if(!begin)background_bytes+=bytes;return;}
    if (begin) io_start = of_time_us();
    else {
        uint32_t elapsed=of_time_us()-io_start;
        io_us+=elapsed;io_frame+=elapsed;
        if(kind==HLP_IO_DMA_WAIT)io_dma+=elapsed;
        if (kind==HLP_IO_WRITE) write_bytes += bytes;
        else read_bytes += bytes;
    }
}

/* Includes compression and I/O; SAVE overlaps SD and the enclosing SIM stage. */
void HLP_ProfileSave(int begin)
{
    if (!active) return;
    if (begin) save_start = of_time_us();
    else save_us += of_time_us() - save_start;
}

/* The main loop already visits these phase boundaries even with the
 * readout disabled. Never call the video service from an interrupt. */
#ifdef HLP_GPU_RENDERER
void (*hlp_poll_flip)(void);
#endif
void HLP_ProfileMark(unsigned stage)
{
#ifdef HLP_GPU_RENDERER
    if (hlp_poll_flip) hlp_poll_flip();
#endif
    if (!stage) {
        static convar_t *profile;
        if (!profile) profile = Cvar_FindVar("gl_pocket_profile");
        active = profile && profile->value != 0;
        audio_depth = stage_audio = 0;
        io_frame=0;
        render_depth[0]=render_depth[1]=0;
        if (!active) {
            window_start = frames = io_us = save_us = 0;
            read_bytes = write_bytes = 0;
            io_peak=io_dma=0;background_bytes=0;
            memset(stage_us, 0, sizeof stage_us);
            memset(render_us,0,sizeof render_us);
            return;
        }
        hlp_vfs_set_io_observer(observe_io);
    }
    if (!active) return;
    uint32_t now = of_time_us();
    if (!window_start) {
        window_start = now;
    }
    if (stage >= 1 && stage <= 4) {
        uint32_t elapsed = now - previous;
        uint32_t audio = stage_audio < elapsed ? stage_audio : elapsed;
        if (stage < 4) {
            stage_us[stage - 1] += elapsed - audio;
            stage_us[3] += audio;
        } else stage_us[3] += elapsed;
        stage_audio = 0;
    }
    previous = now;
    phase=stage;
}

void HLP_ProfileEnd(void)
{
    if (!active) return;
    if(io_frame>io_peak)io_peak=io_frame;
    ++frames;
    if (previous - window_start < 500000u) return;
    extern void HLP_HWAudioStats(unsigned *, unsigned *);
    extern void HLP_HWAudioReasons(unsigned *);
    unsigned hw_voices, sw_voices;
    HLP_HWAudioStats(&hw_voices, &sw_voices);
    static convar_t *detail;
    static unsigned old_reasons[4];
    unsigned reasons[4];
    if(!detail)detail=Cvar_FindVar("gl_pocket_profile");
    HLP_HWAudioReasons(reasons);
    if(detail&&detail->value>=2)
        snprintf(lines[4],sizeof lines[4],"AUDIO R/L/C/D %u/%u/%u/%u",
            reasons[0]-old_reasons[0],reasons[1]-old_reasons[1],
            reasons[2]-old_reasons[2],reasons[3]-old_reasons[3]);
    else lines[4][0]=0;
    memcpy(old_reasons,reasons,sizeof reasons);
    unsigned ticks10=(hlp_server_ticks-ticks_start)*10u/frames;ticks_start=hlp_server_ticks;
    snprintf(lines[0], sizeof lines[0], "SIM %u CL %u DRAW %u SND %ums A%u/%u T%u.%u",
        stage_us[0]/frames/1000, stage_us[1]/frames/1000,
        stage_us[2]/frames/1000, stage_us[3]/frames/1000, hw_voices, sw_voices,ticks10/10,ticks10%10);
    snprintf(lines[1], sizeof lines[1], "SD %ums R %uK W %uK SAVE %ums",
        io_us/frames/1000, (unsigned)(read_bytes/frames/1024),
        (unsigned)(write_bytes/frames/1024), save_us/frames/1000);
    snprintf(lines[3],sizeof lines[3],"SD MAX %ums DMA %ums BG %uK",
        io_peak/1000,io_dma/frames/1000,(unsigned)(background_bytes/frames/1024));
    uint32_t classified=render_us[0]+render_us[1];
    uint32_t rest=stage_us[2]>classified?stage_us[2]-classified:0;
    snprintf(lines[2],sizeof lines[2],"WORLD %u MODEL %u REST %ums",
        render_us[0]/frames/1000,render_us[1]/frames/1000,rest/frames/1000);
    frames = io_us = save_us = 0;
    io_peak=io_dma=0;background_bytes=0;
    memset(stage_us, 0, sizeof stage_us);
    memset(render_us,0,sizeof render_us);
    window_start = previous;
    read_bytes = write_bytes = 0;
}

const char *HLP_ProfileLine(unsigned i)
{ return active && i < 5 && lines[i][0] ? lines[i] : NULL; }
