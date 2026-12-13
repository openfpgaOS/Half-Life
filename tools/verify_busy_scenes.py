#!/usr/bin/env python3
"""Bind the busy-scene release to exact replay, ownership and gameplay checks."""
import csv
import hashlib
import json
from pathlib import Path

from measure_cpu_workloads import states
from measure_fragment_sweep import measure
from measure_frame_window import window

ROOT = Path(__file__).resolve().parents[1]
RUN = ROOT / 'build/lobby-heavy-20261019'
BASE = ROOT / 'build/optimization-next-20261019/final-measurements/hardware'


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    inputs = {}
    elf_hash = sha(ROOT / 'build/halflife-gpu.elf')
    baseline_hash = sha(RUN / 'baseline.elf')
    qsim = ROOT / 'build/optimization-next-20261019/qsim-indexed/qsim'

    def read(path):
        inputs[str(path.relative_to(ROOT))] = sha(path)
        return json.loads(path.read_text())

    def replay(directory, expected):
        recorded = read(directory / 'window.json')
        actual = window(directory)
        assert recorded['elf_sha256'] == actual['elf_sha256'] == expected
        assert recorded['mean_cycles'] == actual['mean_cycles']
        assert actual['prefix_exact'] and actual['exclusive_sum_equals_frame_cycles']
        inputs.update(actual['inputs'])
        summary = read(directory / 'full/summary.json')
        assert summary['stop_reason'] == 'frame limit'
        assert not summary['hardware_audio']['errors']
        assert not summary['memory_coherency']['hazards']
        assert not summary['memory_coherency']['hazards_worst_case']
        assert not summary['gpu_sync']['ring_overflows']
        assert not any(summary['fast_textures'][k] for k in
                       ('unsafe_switches', 'unsafe_uploads', 'unsafe_flushes'))
        console = directory / 'full/console.log'
        assert not any(t in console.read_text() for t in
                       ('HLP_ERROR', 'HLP_SAVE_ERROR', 'Host Error:', 'Xash Error:'))
        frames = list(csv.DictReader((directory / 'full/frames.csv').open()))
        return actual, summary, states(console), frames

    comparisons = []
    paths = [(case, BASE / case, RUN / 'final-measurements/hardware' / case)
             for case in ('lobby', 'intro', 'tram_e', 'combat', 'industrial', 'xen',
                          'grilles', 'save_late', 'save_reuse')]
    paths += [(case, RUN / 'reception-baseline/hardware' / case,
               RUN / 'final-reception/hardware' / case)
              for case in ('reception', 'reception_turn')]
    paths += [('current_pocket_save', RUN / 'baseline-current-save', RUN / 'final-current-save')]
    for case, before, after in paths:
        a, sa, ga, fa = replay(before, baseline_hash)
        b, sb, gb, fb = replay(after, elf_hash)
        assert a['argv'] == b['argv'] and a['frames'] == b['frames'], case
        assert ga and ga == gb and len(fa) == len(fb), case
        assert sa['audio_pcm_fnv64'] == sb['audio_pcm_fnv64'], case
        differences = {key: sum(x[key] != y[key] for x, y in zip(fa, fb))
                       for key in ('hash_px', 'hash_z', 'gpu_pixels', 'gpu_cmd_words')}
        assert not any(differences[key] for key in ('hash_px', 'hash_z', 'gpu_pixels')), (case, differences)
        start = b['prefix_frames']
        comparisons.append(dict(case=case, frames=len(fb), steady_frames=b['frames'],
            mean_cycles=b['mean_cycles'], baseline_mean_cycles=a['mean_cycles'],
            cpu_cycle_change_percent=100 * (b['mean_cycles'] / a['mean_cycles'] - 1),
            worst_frame_cycles=max(int(r['est_cycles']) for r in fb[start:]),
            baseline_worst_frame_cycles=max(int(r['est_cycles']) for r in fa[start:]),
            rgb_depth_exact=True, gpu_pixel_work_exact=True, game_state_exact=True, streamed_pcm_exact=True,
            frame_differences=differences, storage=b['storage'], baseline_storage=a['storage'],
            top_cpu_functions=b['exclusive_profile'][:15]))

    gameplay = []
    for name in ('indexed', 'wide'):
        directory = RUN / ('final-' + name)
        result = read(directory / 'verification.json')
        assert result['passed'] and result['elf_sha256'] == elf_hash
        assert result['map_sweep']['attempted'] >= 90 and not result['map_sweep']['failures']
        offload = measure(directory)
        assert offload['passed']
        if name == 'indexed':
            assert result['qsim_sha256'] == sha(qsim)
            assert offload['indexed_fetch_verified'] and offload['geometry_fetch_verified']
        for run in result['runs']:
            summary = read(directory / run['name'] / 'summary.json')
            assert not summary['hardware_audio']['errors']
            assert summary['heap_reserved_peak'] <= summary['heap_size']
        gameplay.append(dict(profile=name, runs=len(result['runs']), frames=offload['frames'],
            map_sweep=result['map_sweep'], zero_cpu_raster_fallback=True))
    textures = read(RUN / 'final-frame-textures/verification.json')
    assert textures['passed'] and textures['elf_sha256'] == elf_hash
    native = (RUN / 'final-host-tests.log').read_text()
    assert '\nOK\n' in native and 'Dense studio packets:' in native and 'Think times:' in native
    assert 'nested models/audio' in native
    inputs[str((RUN / 'final-host-tests.log').relative_to(ROOT))] = sha(RUN / 'final-host-tests.log')
    sdk = {}
    for name in ('Makefile', 'src/sdk/sdk.mk'):
        assert (ROOT / name).read_bytes() == (ROOT.parent / 'openfpgaSDK' / name).read_bytes()
        sdk[name] = sha(ROOT / name)
    files = [ROOT / 'README.md', ROOT / 'dist/halflife/Cores/thinkelastic.halflife/core.json']
    for directory in ('src/halflife/platform', 'src/halflife/xash', 'src/halflife/renderer/gpu', 'src/halflife', 'tools', 'src/halflife/tests'):
        files += [p for p in (ROOT / directory).rglob('*') if p.is_file() and '__pycache__' not in p.parts and not p.is_relative_to(ROOT / 'src/halflife/vendor')]
    report = dict(passed=True, version='0.4.16-dev', elf_sha256=elf_hash,
        baseline_elf_sha256=baseline_hash, qsim_sha256=sha(qsim),
        source_sha256={str(p.relative_to(ROOT)): sha(p) for p in files}, input_sha256=inputs,
        sdk_makefiles_unchanged=sdk, comparisons=comparisons, gameplay=gameplay,
        current_pocket_checkpoint_sha256={p.name: sha(p) for p in (RUN / 'pocket-nv').iterdir()},
        physical_pocket_verified=False, hardware_fps=None,
        limitations=['CPU model excludes real GPU, SD, kernel and shared-memory timing.',
            'Replay equality is not a complete campaign playthrough.',
            'The existing experimental 100 MHz FPGA is unchanged and does not close static timing.'])
    out = ROOT / 'build/perf-busy-scenes'
    out.mkdir(exist_ok=True)
    (out / 'verification.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({r['case']: round(r['cpu_cycle_change_percent'], 2) for r in comparisons}, indent=2))
    print('Exact RGB, depth, GPU pixel work, sampled game state and streamed PCM in all 12 comparisons.')


if __name__ == '__main__':
    main()
