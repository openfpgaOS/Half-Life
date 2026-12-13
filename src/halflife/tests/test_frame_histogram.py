import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


class FrameHistogramTest(unittest.TestCase):
    def test_percentile_wrap_overflow_and_reset(self):
        source = r'''
#include <assert.h>
#include <stdint.h>
#include "pocket_frame_histogram.h"
int main(void) {
    hlp_frame_histogram h={0}; uint32_t p=0,m=0; int overflow=0;
    uint32_t now=UINT32_MAX-2000000;
    assert(!hlp_frame_histogram_tick(&h,now,&p,&m,&overflow));
    for(unsigned i=0;i<99;i++){
        now+=50000;
        assert(!hlp_frame_histogram_tick(&h,now,&p,&m,&overflow));
    }
    now+=50000;assert(hlp_frame_histogram_tick(&h,now,&p,&m,&overflow));
    assert(p==64&&m==50&&!overflow&&!h.count);
    now+=800000;assert(!hlp_frame_histogram_tick(&h,now,&p,&m,&overflow));
    now+=4200000;assert(hlp_frame_histogram_tick(&h,now,&p,&m,&overflow));
    assert(p==496&&m==4200&&overflow);
    hlp_frame_histogram_reset(&h);now+=9000000;
    assert(!hlp_frame_histogram_tick(&h,now,&p,&m,&overflow));
    assert(h.count==0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / 'test.c').write_text(source)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I' + str(ROOT / 'src/halflife/renderer/gpu'), str(path/'test.c'),
                            '-o', str(path/'test')], check=True)
            subprocess.run([str(path/'test')], check=True)


if __name__ == '__main__':
    unittest.main()
