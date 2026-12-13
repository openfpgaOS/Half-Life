#!/usr/bin/env python3
"""Compare the actual patched mixing kernels with upstream under ASan/UBSan."""
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def kernels(path, prefix):
    text = path.read_text()
    return text[text.index("#define S_MakeMixMono("):text.index("static void S_MixAudio(")].replace("S_", prefix)


def main():
    original = ROOT / "src/halflife/vendor/xash3d/engine/client/sound/s_mix.c"
    modified = ROOT / "build/xash/overlay/engine/client/sound/s_mix.c"
    out = ROOT / "build/mixer-test.c"
    stub = """#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <assert.h>
#include <math.h>
typedef unsigned uint;
typedef struct { int left, right; } portable_samplepair_t;
"""
    tests = []
    for channels, label in ((1, "Mono"), (2, "Stereo")):
        for bits in (8, 16):
            for lerp in (False, True):
                name = f"Mix{label}{'Lerp' if lerp else 'Pitch'}{bits}"
                # A monotone source bounds any sub-sample phase rounding to
                # one source quantum. Exact binary rates must match exactly
                # for nearest sampling. Buffers end at the required lookahead
                # so ASan also catches a source-boundary overread.
                tests.append(f"""
    for (unsigned r = 0; r < sizeof(rates)/sizeof(*rates); ++r)
    for (unsigned f = 0; f < sizeof(offsets)/sizeof(*offsets); ++f) {{
        double rate = rates[r], fraction = offsets[f];
        unsigned count = 1024;
        unsigned needed = (unsigned)ceil(fraction + rate * count) + {int(lerp)};
        int{bits}_t *data = malloc(needed * {channels} * sizeof(*data));
        assert(data);
        for (unsigned i = 0; i < needed * {channels}; ++i)
            data[i] = {('i / 128 - 60' if bits == 8 else 'i * 3 - 16000')};
        portable_samplepair_t a[1024] = {{0}}, b[1024] = {{0}};
        const int volume[2] = {{255, 173}};
        original_{name}(a, volume, data, fraction, rate, count);
        pocket_{name}(b, volume, data, fraction, rate, count);
        for (unsigned i = 0; i < count; ++i) {{
            assert(abs(a[i].left - b[i].left) <= {255 if bits == 8 else 8});
            assert(abs(a[i].right - b[i].right) <= {173 if bits == 8 else 8});
            if (!{int(lerp)} && r < 4 && f < 3)
                assert(a[i].left == b[i].left && a[i].right == b[i].right);
        }}
        free(data);
    }}""")
    main_text = """int main(void) {
    const double rates[] = {0.25, 0.5, 1.0, 2.0, 0.9, 1.1, 1.3, 2.55};
    const double offsets[] = {0.0, 0.25, 0.5, 0.999999, 0.000001};
""" + "\n".join(tests) + '\nputs("Pocket mixer: 320 source-boundary/precision cases passed");\n}\n'
    out.write_text(stub + kernels(original, "original_") + kernels(modified, "pocket_") + main_text)
    executable = ROOT / "build/mixer-test"
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-O1", "-g", "-fsanitize=address,undefined",
                    "-fno-omit-frame-pointer", str(out), "-lm", "-o", str(executable)], check=True)
    subprocess.run([str(executable)], env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"}, check=True)


if __name__ == "__main__":
    main()
