#!/usr/bin/env python3
"""Bind performance, save and gameplay checks to the candidate ELF."""
import argparse
import hashlib
import json
from pathlib import Path

ROOT=Path(__file__).resolve().parents[1]


def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--work',type=Path,required=True)
    parser.add_argument('--out',type=Path,required=True)
    args=parser.parse_args();work=args.work.resolve();args.out.mkdir(parents=True,exist_ok=True)
    elf=sha(work/'final.elf');assert sha(ROOT/'build/halflife-gpu.elf')==elf
    baseline='c02a47a29c35148d688c178980ae9cc3ebfc69321ed022deb49d718699ed7669'
    comparisons={}
    for name in ('final-comparison','save-comparison'):
        path=work/name/'verification.json';report=json.loads(path.read_text())
        assert report['passed'] and report['elf_sha256']==elf
        comparisons[name]={'sha256':sha(path),'cases':[]}
        for r in report['runs']:
            assert r['passed'] and r['elf_sha256']==elf and r['baseline_elf_sha256']==baseline
            assert r['game_states_exact'] and r['audio_pcm_exact']
            assert not any(r['frame_counter_differences'].values())
            comparisons[name]['cases'].append({'name':r['case'],'cpu_cycle_change_percent':r['cpu_cycle_change_percent']})
    save_path=work/'save-regression/verification.json';save=json.loads(save_path.read_text())
    assert save['passed'] and save['elf_sha256']==elf and save['user_saves_unchanged']
    assert save['baseline_reproduction']['expected_fault_reproduced']
    assert sum(x['commits'] for x in save['runs'])>=100
    compat_path=work/'save-compat/verification.json';compat=json.loads(compat_path.read_text())
    assert compat['passed'] and compat['elf_sha256']==elf and compat['baseline_elf_sha256']==baseline
    assert compat['game_state_exact'] and compat['pixels_depth_exact'] and compat['audio_pcm_exact']
    demo_path=work/'demo/verification.json';demo=json.loads(demo_path.read_text())
    assert demo['passed'] and demo['elf_sha256']==elf
    startup_path=work/'startup/verification.json';startup=json.loads(startup_path.read_text())
    assert startup['passed'] and startup['elf_sha256']==elf
    sweeps={}
    for mode in ('wide','indexed'):
        path=work/f'gameplay-{mode}'/'verification.json';report=json.loads(path.read_text())
        assert report['passed'] and report['elf_sha256']==elf
        assert report['map_sweep']['full_packed_campaign'] and report['map_sweep']['attempted']>=103
        assert not report['map_sweep']['failures']
        sweeps[mode]={'sha256':sha(path),'maps':report['map_sweep']['attempted']}
    native=work/'native-final.log';text=native.read_text()
    assert 'Ran 70 tests' in text and '\nOK\n' in text
    diag=work/'detail-final/summary.json';d=json.loads(diag.read_text())
    assert d['elf_sha256']==elf and d['frames']==100 and not d['memory_coherency']['hazards']
    chapter_profiles={}
    for mode in (1,2):
        path=work/f'chapter-profile-{mode}-v2/run/summary.json';r=json.loads(path.read_text())
        assert r['elf_sha256']==elf and r['stop_reason']=='guest exit(0)' and not r['memory_coherency']['hazards']
        chapter_profiles[str(mode)]=sha(path)
    assert (ROOT/'Makefile').read_bytes()==(ROOT.parent/'openfpgaSDK/Makefile').read_bytes()
    assert (ROOT/'src/sdk/sdk.mk').read_bytes()==(ROOT.parent/'openfpgaSDK/src/sdk/sdk.mk').read_bytes()
    sources=['src/halflife/fs/vfs.c','src/halflife/fs/archive_prefetch.inc','src/halflife/fs/store.inc','src/halflife/fs/crc_combine.h',
             'src/halflife/renderer/gpu/of_gl1.c','src/halflife/renderer/gpu/pocket_gl_world.inc',
             'src/halflife/renderer/gpu/pocket_gl_performance.inc','src/halflife/renderer/gpu/pocket_frame_histogram.h',
             'src/halflife/renderer/gpu/pocket_studio_skin.inc','src/halflife/xash/performance.c','src/halflife/xash/video.c',
             'src/halflife/xash/hw_audio.c','src/halflife/xash/pocket_hw_audio.inc','tools/build_xash.py','tools/specialize_hull.py',
             'tools/measure_voice_tradeoff.py','tools/verify_review_optimizations.py','src/halflife/tests/test_crc_combine.py',
             'src/halflife/tests/test_frame_histogram.py','src/halflife/tests/test_trace_bounds.py','src/halflife/tests/vfs_test.c']
    proof=dict(passed=True,version='0.4.28-dev',elf_sha256=elf,baseline_elf_sha256=baseline,
        comparisons=comparisons,save_regression_sha256=sha(save_path),save_commits=sum(x['commits'] for x in save['runs']),
        save_compat_sha256=sha(compat_path),demo_sha256=sha(demo_path),startup_sha256=sha(startup_path),
        map_sweeps=sweeps,native_tests=70,native_log_sha256=sha(native),detail_simulator_sha256=sha(diag),
        chapter_profile_sha256=chapter_profiles,
        voice_experiment_sha256=sha(work/'voices/verification.json'),sdk_makefiles_unchanged=True,
        source_sha256={p:sha(ROOT/p) for p in sources},physical_pocket_verified=False,physical_fps=None,
        limitations=['Modeled CPU cycles are not Pocket frame times; real GPU and SDRAM contention is not modeled.',
                     'The 100 MHz FPGA still lacks timing closure. Voice-limit experiments require device testing.',
                     'SD demand misses, saves and level transitions can still block.'])
    output=args.out/'verification.json';output.write_text(json.dumps(proof,indent=2)+'\n')
    print('Review qualification passed:',output,'ELF',elf)


if __name__=='__main__':main()
