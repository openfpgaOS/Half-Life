"""Exercise the renderer's main-thread handoff with and without early completion."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class EarlyFlipTests(unittest.TestCase):
    def test_handoff(self):
        gpu = Path(__file__).resolve().parents[3] / 'src/halflife/renderer/gpu'
        emit = (gpu / 'of_emit_q2.c').read_text()
        sample = emit[emit.index('int\nOFQ2_FlipReached('):emit.index('void\nOFQ2_NotifyFlipRetired(')]
        program = r'''
#include <stdint.h>
#include <assert.h>
static int ofq2_ready = 1;
static uint32_t completed;
static int reads, calls, next;
#define GPU_FENCE_REACHED (reads++, completed)
static int of_video_acquire_next(int index, uint32_t token)
{
    assert(token && index >= 0 && index < 3);
    calls++;
    return next;
}
''' + sample + r'''
#include "pocket_early_flip.h"
int main(void)
{
    hlp_flip_cache c = {0};
    hlp_try_acquire(&c, -1, 0);
    assert(!calls && !reads);
    completed = 6;
    hlp_try_acquire(&c, 1, 7);
    assert(!calls && reads == 1);
    next = 0;
    assert(hlp_take_buffer(&c, 1, 7) == 0 && calls == 1);
    completed = 9;
    next = 2;
    for(int i=0; i<5; ++i) hlp_try_acquire(&c, 0, 8);
    assert(calls == 2 && reads == 2);
    assert(hlp_take_buffer(&c, 0, 8) == 2 && calls == 2 && !c.fence);
    completed = 1;
    next = 1;
    hlp_try_acquire(&c, 2, UINT32_MAX);
    assert(hlp_take_buffer(&c, 2, UINT32_MAX) == 1 && calls == 3);
    completed = UINT32_MAX;
    hlp_try_acquire(&c, 2, 1);
    assert(!c.fence && calls == 3);
    completed = 3;
    hlp_try_acquire(&c, 2, 2);
    assert(hlp_take_buffer(&c, 2, 3) == -1 && calls == 4);
    next = -1;
    hlp_try_acquire(&c, 1, 3);
    assert(hlp_take_buffer(&c, 1, 3) == -1 && calls == 5);
    next = 0;
    assert(hlp_take_buffer(&c, 1, 4) == 0 && calls == 6);
}
'''
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'flip'
            subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-I', gpu, '-x', 'c', '-', '-o', exe], input=program, text=True, check=True)
            subprocess.run([exe], check=True)
