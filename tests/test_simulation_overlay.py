"""The one-step server tick must account time exactly like the tick loop it replaces."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import simulation_overlay


class SimulationOverlayTests(unittest.TestCase):
    def test_big_tick_accounts_time_like_separate_ticks(self):
        code = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
''' + simulation_overlay.BIG_TICK_PLAN + r'''
int main(void)
{
    unsigned seed = 12345;
    for (int cap = 0; cap <= 5; cap++) {
        double fps = 1.0 / (double)(25.0f - 0.01f);
        double a_res = 0, a_now = 1.0, b_res = 0, b_now = 1.0;
        for (int frame = 0; frame < 200000; frame++) {
            seed = seed * 1664525u + 1013904223u;
            double dt = 0.004 + (seed >> 8) % 250 * 0.001;
            a_res += dt; b_res += dt;
            int a_ticks = 0;
            while (a_res >= fps) {          /* the engine loop, body removed */
                if (cap >= 1 && a_ticks >= cap) { a_res = fmod(a_res, fps); break; }
                a_res -= fps; a_now += fps; a_ticks++;
            }
            int b_ticks = HLP_BigTickPlan(fps, cap, &b_res, &b_now);
            assert(a_ticks == b_ticks && a_res == b_res && a_now == b_now);
            assert(cap < 1 || b_ticks <= cap);
        }
    }
    puts("ok");
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            (out / 'test.c').write_text(code)
            subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-O2', str(out / 'test.c'),
                            '-lm', '-o', str(out / 'test')], check=True)
            subprocess.run([out / 'test'], check=True)

    def test_every_trade_off_is_a_registered_variable(self):
        text = (ROOT / 'tools/simulation_overlay.py').read_text()
        for name in ('sv_pocket_bigtick', 'sv_pocket_movesplit', 'cl_pocket_nopredict', 'cl_pocket_idealpitch'):
            self.assertIn(f'Cvar_RegisterVariable( &{name} );', text)
        self.assertNotIn('Cvar_Get(', text)


if __name__ == '__main__':
    unittest.main()
