#!/usr/bin/env python3
"""Bind the six-area optimization release to measured controls and regressions."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import re
from measure_cpu_workloads import CASES, STEADY_CASES, states
from measure_fragment_sweep import measure

ROOT = Path(__file__).resolve().parents[1]


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def rows(path):
    with path.open() as stream:
        return list(csv.DictReader(stream))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--run-dir', type=Path, default=ROOT / 'build/optimization-all-20261019')
    parser.add_argument('--out', type=Path, default=ROOT / 'build/perf-all-optimizations')
    args = parser.parse_args()
    run, inputs = args.run_dir.resolve(), {}
    elf_hash = sha(ROOT / 'build/halflife-gpu.elf')

    def read(path):
        inputs[str(path.relative_to(ROOT))] = sha(path)
        return json.loads(path.read_text())

    def checked(name, same_elf=True):
        result = read(run / name / 'verification.json')
        assert result['passed'], name
        if same_elf:
            assert result['elf_sha256'] == elf_hash, name
        for source, expected in result.get('source_sha256', {}).items():
            assert sha(ROOT / source) == expected, source
        return result

    candidate = checked('final-measurements')
    checked('final-frame-textures')
    compatibility = checked('final-checkpoint-compat')
    assert compatibility['game_state_exact'] and compatibility['audio_pcm_exact']
    for source, expected in compatibility['nv_sha256'].items():
        assert sha(Path(compatibility['input_checkpoint']) / source) == expected
    baseline = read(run / 'control-fetch/verification.json')
    assert baseline['elf_sha256'] == sha(run / 'baseline.elf')
    assert baseline['qsim_sha256'] == candidate['qsim_sha256']

    def workload(folder, name):
        path = run / folder / 'hardware' / name
        result = read(path / 'window.json')
        assert result['prefix_exact'] and result['exclusive_sum_equals_frame_cycles']
        for source, expected in result['inputs'].items():
            assert sha(source) == expected, source
        summary = read(path / 'full/summary.json')
        assert not summary['memory_coherency']['hazards']
        assert not summary['gpu_sync']['ring_overflows']
        assert not summary['hardware_audio']['errors']
        assert not any(summary['fast_textures'][k] for k in ('unsafe_switches', 'unsafe_uploads', 'unsafe_flushes'))
        return result, rows(path / 'full/frames.csv'), states(path / 'full/console.log')

    comparisons, fetch_controls = [], []
    for name in CASES:
        folder = 'control-fetch' if name in STEADY_CASES else 'control-save'
        old, a, sa = workload(folder, name)
        new, b, sb = workload('final-measurements', name)
        assert old['elf_sha256'] == baseline['elf_sha256'] and new['elf_sha256'] == elf_hash
        assert len(a) == len(b) and sa and sa == sb, name
        assert old['argv'] == new['argv'] and old['frames'] == new['frames']
        start = new['prefix_frames']
        words = [sum(int(f['gpu_cmd_words']) for f in frames[start:]) for frames in (a, b)]
        comparisons.append(dict(case=name, frames=new['frames'], game_states_exact=True,
            baseline_mean_cycles=old['mean_cycles'], mean_cycles=new['mean_cycles'],
            cpu_cycle_change_percent=100*(new['mean_cycles']/old['mean_cycles']-1),
            cpu_command_word_change_percent=100*(words[1]/words[0]-1),
            baseline_storage=old['storage'], storage=new['storage'],
            top_cpu_functions=new['exclusive_profile'][:12]))
        if name not in STEADY_CASES:
            continue
        inline, a, sa = workload('fetch-inline-control', name)
        fetched, b, sb = workload('fetch-enabled-control', name)
        assert inline['elf_sha256'] == fetched['elf_sha256'] == elf_hash
        assert sa and sa == sb and len(a) == len(b)
        assert all(x['hash_z'] == y['hash_z'] for x, y in zip(a, b))
        start = fetched['prefix_frames']
        assert all(all(x[k] == y[k] for k in ('hash_px', 'hash_z', 'gpu_pixels'))
                   for x, y in zip(a[start:], b[start:])), name
        fetch_controls.append(dict(case=name, steady_frames=fetched['frames'],
                                   steady_rgb_depth_pixels_exact=True, full_depth_exact=True))

    visual = []
    for name in ('final-frame-review', 'fetch-frame-review'):
        evidence = checked(name)
        review = read(run / name / 'review.json')
        assert review['accepted'] and review['inspection_sha256'] == sha(run / name / 'verification.json')
        assert evidence['tool_sha256'] == sha(ROOT / 'tools/check_optimization_frames.py')
        for source, expected in evidence['measurements_sha256'].items():
            assert sha(source) == expected
        for entry in evidence['frames']:
            for source, expected in entry['captures'].items():
                assert sha(source) == expected
        visual.append(dict(name=name, review=review, frames=evidence['frames']))

    gameplay = []
    for profile in ('wide', 'fetch'):
        name = 'final-' + profile
        result = checked(name)
        raster = measure(run / name)
        assert raster['passed'] and result['map_sweep']['attempted'] >= 90
        if profile == 'fetch':
            assert raster['geometry_fetch_verified']
        for entry in result['runs']:
            summary = read(run / name / entry['name'] / 'summary.json')
            assert not summary['hardware_audio']['errors']
            assert summary['hardware_audio']['max_active'] <= 8
            assert summary['heap_reserved_peak'] <= summary['heap_size']
        gameplay.append(dict(profile=profile, runs=len(result['runs']), frames=raster['frames'],
            map_sweep=result['map_sweep'], zero_cpu_raster_fallback=True,
            geometry_fetch_verified=raster['geometry_fetch_verified']))
    for name in ('rtl-fetch-final', 'rtl-gpu-fetch'):
        checked(name, False)
    fpga = read(ROOT / 'build/halflife-fetch100-verification.json')
    assert fpga['build_completed']
    for test in fpga['rtl_tests'].values():
        assert sha(ROOT / test['receipt']) == test['sha256']
    log = run / 'host-tests-3.log'
    native = log.read_text()
    assert '\nOK\n' in native and re.search(r'Ran (\d+) tests', native)
    assert 'Water queries:' in native and 'Entity search:' in native
    inputs[str(log.relative_to(ROOT))] = sha(log)
    sdk = {}
    for name in ('Makefile', 'src/sdk/sdk.mk'):
        assert (ROOT / name).read_bytes() == (ROOT.parent / 'openfpgaSDK' / name).read_bytes()
        sdk[name] = sha(ROOT / name)
    files = [ROOT / 'README.md', ROOT / 'dist/halflife/Cores/thinkelastic.halflife/core.json']
    for directory in ('src/halflife/platform', 'src/halflife/xash', 'src/halflife/fs', 'src/halflife/renderer/gpu', 'src/halflife', 'tools', 'src/halflife/tests'):
        files += [p for p in (ROOT / directory).rglob('*') if p.is_file() and '__pycache__' not in p.parts and not p.is_relative_to(ROOT / 'src/halflife/vendor')]
    report = dict(passed=True, version='0.4.14-dev', elf_sha256=elf_hash,
        baseline_elf_sha256=baseline['elf_sha256'], qsim_sha256=candidate['qsim_sha256'],
        source_sha256={str(p.relative_to(ROOT)): sha(p) for p in files}, input_sha256=inputs,
        sdk_makefiles_unchanged=sdk, comparisons=comparisons, fetch_controls=fetch_controls,
        visual_review=visual, checkpoint_compatibility=compatibility, gameplay=gameplay,
        fpga_build=fpga, native_python_tests=int(re.search(r'Ran (\d+) tests', native)[1]),
        physical_pocket_verified=False, hardware_fps=None,
        limitations=[
            'Resource-adjusted CPU model; real GPU, SD, kernel and shared-memory latency are not timed.',
            'Visual float math can change isolated pixels/depth; loading notifications differ after preloading.',
            'Sampled game state and persisted checkpoint state match; this is not a full campaign playthrough.',
            'The 100 MHz FPGA is experimental: 88.78 MHz worst-case Fmax, -1.264 ns setup slack.',
            'CPU simulation, AI, posing/skinning, visibility and narrow-phase collision remain.'])
    args.out.mkdir(parents=True, exist_ok=True)
    (args.out / 'verification.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(dict(passed=True, elf_sha256=elf_hash, gameplay=gameplay,
        cpu_changes={r['case']:round(r['cpu_cycle_change_percent'],2) for r in comparisons}), indent=2))


if __name__ == '__main__':
    main()
