#!/usr/bin/env python3
"""Bind rendering changes, replay comparisons and map checks to one Pocket ELF."""
import csv
import hashlib
import json
from pathlib import Path
from measure_cpu_workloads import CASES, states
from measure_frame_window import window
from measure_fragment_sweep import measure

ROOT = Path(__file__).resolve().parents[1]
RUN = ROOT / 'build/render-20261020'
BASE = ROOT / 'build/no-double-20261020/final-measurements'
VERSION = '0.4.20-dev'
OUTPUT = ROOT / 'build/perf-render-work'
NATIVE_TOKENS = ('Studio kernels: 1280000', 'Surface lists: 10000', 'World views:',
                 'GPU skin packets:', 'Dense studio packets:', 'Hardware audio:')
# Target the two measured heavy scenes without trading away other maps.
# Keep small regressions visible: intro is +0.20%, so this is deliberately
# not an assertion that every replay improves. Correctness remains exact.
PERFORMANCE_ACCEPTANCE = dict(target_reduction_percent=2.0,
                              targets=['lobby', 'reception'],
                              maximum_regression_percent=1.0)
# Audio scheduling tests may explicitly permit bounded mouth/PCM timing changes.
# Default remains exact; callers must document the exception in their receipt.
AUDIO_TIMING_CASES = {}


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    inputs = {}
    elf = sha(ROOT / 'build/halflife-gpu.elf')
    baseline = sha(RUN / 'baseline.elf')
    assert baseline == sha(BASE / 'halflife.elf')

    def read(path):
        inputs[str(path.relative_to(ROOT))] = sha(path)
        return json.loads(path.read_text())

    def replay(folder, expected):
        recorded = read(folder / 'window.json')
        actual = window(folder)
        assert actual['elf_sha256'] == recorded['elf_sha256'] == expected
        assert actual['mean_cycles'] == recorded['mean_cycles']
        inputs.update(actual['inputs'])
        summary = read(folder / 'full/summary.json')
        assert summary['stop_reason'] == 'frame limit'
        assert not summary['hardware_audio']['errors']
        for field in ('unsafe_switches', 'unsafe_uploads', 'unsafe_flushes'):
            assert not summary['fast_textures'][field]
        console = folder / 'full/console.log'
        assert not any(t in console.read_text() for t in
                       ('Host Error:', 'Xash Error:', 'HLP_ERROR', 'HLP_SAVE_ERROR'))
        with (folder / 'full/frames.csv').open() as stream:
            frames = list(csv.DictReader(stream))
        return actual, summary, states(console), frames

    comparisons = []
    for case in CASES:
        a, sa, ga, fa = replay(BASE / 'hardware' / case, baseline)
        b, sb, gb, fb = replay(RUN / 'final-measurements/hardware' / case, elf)
        assert a['argv'] == b['argv'] and a['frames'] == b['frames'] and len(fa) == len(fb), case
        assert ga and ga == gb, case
        differences = {k: sum(x[k] != y[k] for x, y in zip(fa, fb))
                       for k in ('hash_px', 'hash_z', 'gpu_pixels', 'gpu_cmd_words')}
        audio_equal=sa['audio_pcm_fnv64'] == sb['audio_pcm_fnv64']
        if case in AUDIO_TIMING_CASES:
            assert not differences['gpu_cmd_words'], (case,differences)
            assert all(differences[k]<=AUDIO_TIMING_CASES[case] for k in ('hash_px','hash_z','gpu_pixels'))
        else:
            assert not any(differences.values()), (case, differences)
            assert audio_equal, case
        change = 100*(b['mean_cycles']/a['mean_cycles']-1)
        assert change <= PERFORMANCE_ACCEPTANCE['maximum_regression_percent'], (case, change)
        if case in PERFORMANCE_ACCEPTANCE['targets']:
            assert change <= -PERFORMANCE_ACCEPTANCE['target_reduction_percent'], (case, change)
        comparisons.append(dict(case=case, steady_frames=b['frames'],
            cpu_cycle_change_percent=change,
            mean_cycles=b['mean_cycles'], baseline_mean_cycles=a['mean_cycles'],
            game_states_exact=True, frame_differences=differences,
            streamed_audio_equal=audio_equal,
            hardware_audio_equal=sa['hardware_audio']['hash']==sb['hardware_audio']['hash'],
            deferred_audio_timing_permitted=case in AUDIO_TIMING_CASES,storage=b['storage']))

    gameplay = []
    for profile in ('indexed', 'wide'):
        directory = RUN / ('final-' + profile)
        receipt = read(directory / 'verification.json')
        assert receipt['passed'] and receipt['elf_sha256'] == elf
        assert receipt['map_sweep']['attempted'] >= 103 and not receipt['map_sweep']['failures']
        offload = measure(directory)
        assert offload['passed']
        if profile == 'indexed':
            assert offload['indexed_fetch_verified'] and offload['geometry_fetch_verified']
        peak = 0
        for run in receipt['runs']:
            summary = read(directory / run['name'] / 'summary.json')
            assert not summary['hardware_audio']['errors']
            assert summary['heap_reserved_peak'] <= summary['heap_size']
            peak = max(peak, summary['heap_reserved_peak'])
        gameplay.append(dict(profile=profile, runs=len(receipt['runs']), frames=offload['frames'],
            map_sweep=receipt['map_sweep'], peak_reserved_heap=peak, zero_cpu_raster_fallback=True))
    textures = read(RUN / 'final-frame-textures/verification.json')
    assert textures['passed'] and textures['elf_sha256'] == elf
    log = RUN / 'native-tests.log'
    inputs[str(log.relative_to(ROOT))] = sha(log)
    native = log.read_text()
    assert '\nOK\n' in native and 'FAILED (' not in native and 'Error ' not in native
    for token in NATIVE_TOKENS:
        assert token in native, token
    sdk = {}
    for name in ('Makefile', 'src/sdk/sdk.mk'):
        assert (ROOT / name).read_bytes() == (ROOT.parent / 'openfpgaSDK' / name).read_bytes()
        sdk[name] = sha(ROOT / name)
    files = [ROOT / 'README.md', ROOT / 'dist/halflife/Cores/thinkelastic.halflife/core.json']
    for directory in ('src/halflife/platform', 'src/halflife/xash', 'src/halflife/renderer/gpu', 'src/halflife', 'tools', 'src/halflife/tests'):
        files.extend(p for p in (ROOT / directory).rglob('*') if p.is_file() and '__pycache__' not in p.parts
            and not p.is_relative_to(ROOT / 'src/halflife/vendor'))
    report = dict(passed=True, version=VERSION, elf_sha256=elf, baseline_elf_sha256=baseline,
        qsim_sha256=sha(ROOT / 'build/optimization-next-20261019/qsim-indexed/qsim'),
        source_sha256={str(p.relative_to(ROOT)): sha(p) for p in files}, input_sha256=inputs,
        sdk_makefiles_unchanged=sdk, performance_acceptance=PERFORMANCE_ACCEPTANCE,
        comparisons=comparisons, gameplay=gameplay,
        physical_pocket_verified=False, hardware_fps=None,
        limitations=['CPU model excludes physical GPU, SD, SDRAM and kernel timing.',
                     'Replay equality does not establish a complete campaign playthrough.',
                     'Existing experimental 100 MHz FPGA and timing limitations are unchanged.'])
    output = OUTPUT
    output.mkdir(exist_ok=True)
    (output / 'verification.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({c['case']: round(c['cpu_cycle_change_percent'], 2) for c in comparisons}, indent=2))


if __name__ == '__main__':
    main()
