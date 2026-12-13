"""Compare the actual upstream and Pocket delta comparators on numeric fields."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
from build_xash import configure


def function(text, name):
    match = re.search(r"static (?:inline __attribute__\(\(always_inline\)\) )?(?:int|qboolean)\s+" + name + r"\([^\n]+\)\n\{.*?\n\}", text, re.S)
    assert match, name
    return match.group()


class DeltaShortcutTests(unittest.TestCase):
    def test_numeric_encoding_equivalence(self):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            configure(ROOT / "src/halflife/vendor/xash3d", out / "port", "gpu")
            original = (ROOT / "src/halflife/vendor/xash3d/engine/common/net_encode.c").read_text()
            patched = (out / "port/overlay/engine/common/net_encode.c").read_text()
            definitions = "\n".join(line for line in original.splitlines() if line.startswith("#define DT_"))
            code = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "network_math.h"
typedef int qboolean;
typedef unsigned char byte;
#define true 1
#define false 0
#define BIT(n) (1u<<(n))
#define Assert assert
#define Q_strcmp strcmp
#define Q_equal(a,b) ((a)>=(b)-0.001f&&(a)<=(b)+0.001f)
#define Q_rint(x) ((x)<0.0f?(int)((x)-0.5f):(int)((x)+0.5f))
typedef struct {int offset,size,flags,bits,bInactive;float multiplier;} delta_t;
'''
            code += definitions + "\n" + function(original, "Delta_ClampIntegerField")
            code += function(original, "Delta_CompareField").replace("Delta_CompareField", "reference")
            code += "\n" + function(patched, "Delta_CompareFieldEncoded")
            code += "\n" + function(patched, "Delta_CompareField").replace("Delta_CompareField(", "optimized(", 1)
            code += r'''
static uint32_t seed=197;
static uint32_t rnd(void){seed=seed*1664525u+1013904223u;return seed;}
int main(void){
    int types[]={DT_BYTE,DT_SHORT,DT_INTEGER,DT_FLOAT,DT_ANGLE,DT_TIMEWINDOW_8,DT_TIMEWINDOW_BIG,DT_STRING};
    for(int type=0;type<8;type++)for(int i=0;i<25000;i++){
        union {uint32_t u[4];int32_t s[4];float f[4];char c[16];} a={0},b={0};
        delta_t d={.size=type==0?1:type==1?2:type==7?16:4,.flags=types[type],
            .bits=1+((rnd()>>16)%32),.bInactive=i%17==0,.multiplier=i%3==0?1.0f:i%3==1?0.5f:8.0f};
        a.s[0]=(int)(rnd()%100000)-50000;b.s[0]=(int)(rnd()%100000)-50000;
        if(type>=3&&type<7){a.f[0]=(int)(rnd()%20000)*0.0625f;b.f[0]=a.f[0]+(int)(rnd()%5)-2;}
        if(type==7){strcpy(a.c,"delta field");strcpy(b.c,i&1?"delta field":"delta other");}
        if((type==3 || type==4) && i%13==0){a.u[0]=rnd();b.u[0]=rnd();}
        if((type==3 || type==4) && i%19==0){
            a.u[0]=i%3==0 ? 0u : i%3==1 ? 0x7f800000u : 0x7fc00001u;
            b.u[0]=i%3==0 ? 0x80000000u : i%3==1 ? 0xff800000u : 0x7fc00002u;
        }
        if(i%2==0)b=a;
        // The low bit of this generator alternates. Test both signs for each pair.
        assert(reference(&d,&a,&b)==optimized(&d,&a,&b));
        d.flags |= DT_SIGNED;
        assert(reference(&d,&a,&b)==optimized(&d,&a,&b));
    }
    return 0;
}
'''
            (out / "test.c").write_text(code)
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-O2", "-fno-strict-aliasing",
                            "-fsanitize=address,undefined", "-I"+str(ROOT/"src/halflife/platform"),
                            str(out / "test.c"), "-lm", "-o", str(out / "test")], check=True)
            subprocess.run([str(out / "test")], env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0"), check=True)


if __name__ == "__main__":
    unittest.main()
