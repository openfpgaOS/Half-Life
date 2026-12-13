#!/usr/bin/env python3
"""Compare the bounded half-sample mixer with unmodified upstream code."""
from pathlib import Path
import os,subprocess
ROOT=Path(__file__).resolve().parents[1]
folder=ROOT/'src/halflife/vendor/xash3d/engine/client/sound'
main=(folder/'s_main.c').read_text();mix=(folder/'s_mix.c').read_text()
reference=main[main.index('static int S_AdjustLoopedSamplePosition('):main.index('float S_GetMasterVolume(')]
reference+=mix[mix.index('#define S_MakeMixMono( '):mix.index('static int VOX_MixChannelToBuffer(')]
(ROOT/'build/sound-mix-reference.inc').write_text(reference)
subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-Ibuild',
                '-fsanitize=address,undefined','-fno-omit-frame-pointer',
                'src/halflife/tests/sound_mix_test.c','-lm','-o','build/sound-mix-tests'],cwd=ROOT,check=True)
subprocess.run([str(ROOT/'build/sound-mix-tests')],env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'},check=True)
