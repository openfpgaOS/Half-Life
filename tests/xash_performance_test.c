/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include "common.h"
#define OF_PC
#include "../src/xash/performance.c"
static uint32_t clock_us;
static void (*test_io_observer)(int, int, size_t);
static convar_t enabled = {1};
convar_t *Cvar_FindVar(const char *name) { (void)name; return &enabled; }
unsigned int of_time_us(void) { return clock_us; }
void HLP_HWAudioStats(unsigned *hardware, unsigned *software) { *hardware=3;*software=1; }
void HLP_HWAudioReasons(unsigned reasons[4]) { memset(reasons,0,4*sizeof *reasons); }
void hlp_vfs_set_io_observer(void (*observer)(int, int, size_t)) { test_io_observer = observer; }

static void run_frame(void) {
    HLP_ProfileMark(0);
    clock_us += 90000;
    HLP_ProfileSave(1);
    clock_us += 3000; /* CPU compression */
    test_io_observer(1, 1, 0); /* checkpoint write inside input/server stage */
    clock_us += 7000;
    test_io_observer(0, 1, 8192);
    HLP_ProfileSave(0);
    HLP_ProfileMark(1);
    clock_us += 30000;
    HLP_ProfileMark(2);
    HLP_ProfileRender(0,1);
    clock_us += 60000;
    HLP_ProfileRender(0,0);
    clock_us += 20000;
    HLP_ProfileRender(1,1);
    clock_us += 20000;
    HLP_ProfileRender(1,1); /* nested model work is not double-counted */
    HLP_ProfileAudio(1);
    clock_us += 10000;
    HLP_ProfileAudio(1); /* submit nested within S_UpdateChannels */
    clock_us += 5000;
    HLP_ProfileAudio(0);
    test_io_observer(1, HLP_IO_DMA_WAIT, 0);
    clock_us += 5000;
    test_io_observer(0, HLP_IO_DMA_WAIT, 4096);
    test_io_observer(1, HLP_IO_BACKGROUND, 0);
    test_io_observer(0, HLP_IO_BACKGROUND, 16384);
    HLP_ProfileAudio(0);
    HLP_ProfileRender(1,0);
    clock_us += 30000;
    HLP_ProfileRender(1,0);
    HLP_ProfileMark(3);
    HLP_ProfileAudio(1);
    clock_us += 20000;
    HLP_ProfileAudio(0);
    HLP_ProfileMark(4);
    HLP_ProfileEnd();
}
int main(void) {
    clock_us = 1000;
    run_frame(); run_frame();
    assert(!strcmp(HLP_ProfileLine(0), "SIM 100 CL 30 DRAW 130 SND 40ms A3/1 T0.0"));
    assert(!strcmp(HLP_ProfileLine(1), "SD 12ms R 4K W 8K SAVE 10ms"));
    assert(!strcmp(HLP_ProfileLine(2), "WORLD 60 MODEL 50 REST 20ms"));
    assert(!strcmp(HLP_ProfileLine(3), "SD MAX 12ms DMA 5ms BG 16K"));
    assert(!HLP_ProfileLine(4));
    enabled.value = 0;
    HLP_ProfileMark(0);
    assert(!HLP_ProfileLine(0));
    HLP_ProfileAudio(1); HLP_ProfileAudio(0);
    HLP_ProfileRender(0,1);HLP_ProfileRender(0,0);
    test_io_observer(1, 1, 0); clock_us += 1000000;
    test_io_observer(0, 1, 1048576); /* disabled I/O cannot pollute next window */
    enabled.value = 1;
    clock_us = UINT32_MAX - 250000;
    run_frame(); run_frame(); /* timer wrap and profiler re-enable */
    assert(!strcmp(HLP_ProfileLine(0), "SIM 100 CL 30 DRAW 130 SND 40ms A3/1 T0.0"));
    assert(!strcmp(HLP_ProfileLine(1), "SD 12ms R 4K W 8K SAVE 10ms"));
    assert(!strcmp(HLP_ProfileLine(2), "WORLD 60 MODEL 50 REST 20ms"));
    assert(!strcmp(HLP_ProfileLine(3), "SD MAX 12ms DMA 5ms BG 16K"));
    /* A single spike must remain visible even when its average is smaller. */
    clock_us+=1000;HLP_ProfileMark(0);
    test_io_observer(1,HLP_IO_BACKGROUND,0);clock_us+=10000;
    test_io_observer(0,HLP_IO_BACKGROUND,32768);
    HLP_ProfileMark(4);HLP_ProfileEnd();
    HLP_ProfileMark(0);test_io_observer(1,HLP_IO_READ,0);clock_us+=90000;
    test_io_observer(0,HLP_IO_READ,1024);clock_us+=500000;
    HLP_ProfileMark(4);HLP_ProfileEnd();
    assert(!strcmp(HLP_ProfileLine(3), "SD MAX 90ms DMA 0ms BG 16K"));
    enabled.value=2;run_frame();run_frame();
    assert(!strcmp(HLP_ProfileLine(4), "AUDIO R/L/C/D 0/0/0/0"));
    puts("Xash stage timings: nested models/audio, world/remainder, overlapping SD, disable/re-enable and timer wrap passed");
}
