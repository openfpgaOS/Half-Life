import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT=Path(__file__).resolve().parents[3]


class CRCCombineTest(unittest.TestCase):
    def test_split_crc_against_miniz(self):
        source=r'''
#include <assert.h>
#include <stdint.h>
#include "crc_combine.h"
#include "miniz.h"
static uint32_t state=197;
static uint32_t rnd(void){state=state*1664525u+1013904223u;return state;}
int main(void){
 unsigned char data[16384];
 for(unsigned i=0;i<sizeof data;i++)data[i]=(unsigned char)rnd();
 for(unsigned i=0;i<5000;i++){
  unsigned n=rnd()%(sizeof(data)+1),split=n?rnd()%(n+1):0;
  uint32_t a=mz_crc32(0,data,split),b=mz_crc32(0,data+split,n-split);
  assert(hlp_crc_combine(a,b,n-split)==mz_crc32(0,data,n));
  unsigned prefix=rnd()%100;
  uint32_t c=mz_crc32(0,data,prefix);
  uint32_t whole=mz_crc32(c,data,n);
  assert(hlp_crc_combine(c,mz_crc32(0,data,n),n)==whole);
 }
 return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp);(p/'test.c').write_text(source)
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror',
                '-DMINIZ_NO_ARCHIVE_APIS=1','-DMINIZ_NO_ZLIB_COMPATIBLE_NAMES=1',
                '-I'+str(ROOT/'src/halflife/fs'),'-I'+str(ROOT/'src/halflife/vendor/xash3d/3rdparty/miniz'),
                str(p/'test.c'),str(ROOT/'src/halflife/vendor/xash3d/3rdparty/miniz/miniz.c'),'-lm','-o',str(p/'test')],check=True)
            subprocess.run([str(p/'test')],check=True)


if __name__=='__main__':unittest.main()
