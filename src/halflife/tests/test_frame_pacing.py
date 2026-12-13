# SPDX-License-Identifier: GPL-3.0-or-later
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


class FramePacingTest(unittest.TestCase):
    def test_profile_modes_counters_and_timestamp_matching(self):
        source = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "of_timer.h"
#include "of_video.h"

static struct {float value;} cv, *hlp_profile_cv = &cv;
#define HLP_DETAIL (hlp_profile_cv && hlp_profile_cv->value >= 2)
static of_video_timing_t timing;
static uint32_t now, reads, snapshots, swaps;
unsigned int of_time_us(void) { reads++; return now; }
void of_video_get_timing(of_video_timing_t *t) { snapshots++; *t = timing; }
void of_video_wait_flip(void) { swaps++; now += 100; }

/* Other rows in the production overlay use these renderer counters. */
static unsigned hlp_model_stage_depth, hlp_model_drains, hlp_skin_pool_full;
static unsigned hlp_world_hits, hlp_world_misses, hlp_world_evictions, hlp_world_pressure;
static unsigned hlp_skin_attempts, hlp_skin_reject[5], hlp_skin_vertices, hlp_skin_fallback_vertices;
static unsigned hlp_cpu_triangles, hlp_lit_reclaims, hlp_topology_builds, hlp_topology_bytes;
static unsigned hlp_world_cache_exhausted, hlp_retired_count, hlp_topology_refused;
static unsigned hlp_rig_count, hlp_rig_refused, hlp_model_slots;
unsigned hlp_zone_reclaim_calls, hlp_zone_map_failures;
void hlp_zone_usage(unsigned *used, unsigned *reserved, unsigned arena[8])
{ (void)arena; *used = *reserved = 0; }
size_t hlp_vfs_writable_bytes(void) { return 0; }
unsigned HLP_GL_StudioLODBytes(void) { return 0; }
#define HLP_GPU_WaitTime(x) 0u
#define HLP_GPU_WaitSample() 0u
#define ofgl_supports(x) 1
#define OFQ2_FastUsed() 0u
#include "pocket_gl_performance.inc"

static void sample(int next) {
    hlp_pacing_sample(next);
    hlp_profile_frame();
}

int main(void) {
    _Static_assert(sizeof(hlp_window) == sizeof(hlp_detail_window), "unneeded static storage");
    hlp_profile_swap_wait();
    sample(0);
    assert(swaps == 1 && !snapshots && !reads && !HLP_GL_PerformanceLine(0));

    /* 20 FPS rendered, 10 presented, 60 refreshes/s. Wrap both counters
       and the low timer word during the half-second sample. */
    cv.value = 3;
    now = UINT32_MAX - 250000;
    timing.vblank_count = timing.present_count = UINT32_MAX - 2;
    timing.last_flip_presented_us = now - 88000;
    sample(1);
    for (int i = 0; i < 10; ++i) {
        if (!(i & 1)) {
            timing.present_count++;
            timing.last_presented_idx = 1;
            timing.last_flip_presented_us = now + 12000u;
        }
        timing.vblank_count += 3;
        now += 49900;
        if (i < 4) hlp_window.pace.early++;
        hlp_window.pace.drain += 200;
        hlp_window.pace.acquire += 300;
        hlp_profile_swap_wait();
        sample((i & 1) ? 1 : -1);
    }
    assert(swaps == 11 && snapshots == 11);
    assert(!strcmp(HLP_GL_PerformanceLine(0), "FPS 20.0  FRAME 50ms"));
    assert(!strcmp(HLP_GL_PerformanceLine(3), "PRES 10.0 REP 25/30"));
    assert(!strcmp(HLP_GL_PerformanceLine(4), "OS LAT 12.0ms GAP 100ms N5"));
    assert(!strcmp(HLP_GL_PerformanceLine(5), "Q 200 ACQ 300 SWAP 100us E4"));

    /* Mismatched index, timestamp before submission, future timestamp,
       skipped observations, and no pending flip must never create latency. */
    hlp_frame_pacing *p = &hlp_window.pace;
    hlp_pace_observe(p, now+50, ++timing.present_count, 0, now+10);
    p->pending = 1;
    hlp_pace_observe(p, now+60, ++timing.present_count, 1, now-1);
    p->pending = 1;
    hlp_pace_observe(p, now+70, ++timing.present_count, 1, now+80);
    p->pending = 1;
    timing.present_count += 2;
    hlp_pace_observe(p, now+90, timing.present_count, 1, now+80);
    hlp_pace_observe(p, now+100, ++timing.present_count, 1, now+90);
    assert(!p->samples);

    cv.value = 2;
    sample(1);
    assert(!HLP_GL_PerformanceLine(3));
    hlp_world_hits = 7;
    now += 500000;
    sample(1);
    assert(!strcmp(HLP_GL_PerformanceLine(3), "WORLD H/M/E/P 7/0/0/0"));
    assert(snapshots == 11);

    cv.value = 3;
    timing = (of_video_timing_t){0}; /* optional timing service absent */
    sample(-1);
    now += 500000;
    sample(-1);
    assert(!strcmp(HLP_GL_PerformanceLine(3), "PRES -- REP --"));
    assert(!strcmp(HLP_GL_PerformanceLine(4), "OS LAT -- GAP --"));
    cv.value = 1;
    now += 500000;
    sample(1);
    assert(!strncmp(HLP_GL_PerformanceLine(3), "MODEL WAIT", 10));
    assert(!HLP_GL_PerformanceLine(5) && snapshots == 13);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / 'test.c').write_text(source)
            subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-DOF_PC',
                            '-I' + str(ROOT / 'src/halflife/renderer/gpu'),
                            '-I' + str(ROOT / 'src/sdk/include'), str(path / 'test.c'),
                            '-o', str(path / 'test')], check=True)
            subprocess.run([str(path / 'test')], check=True)


if __name__ == '__main__':
    unittest.main()
