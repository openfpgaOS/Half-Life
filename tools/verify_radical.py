#!/usr/bin/env python3
"""Qualify distant mesh detail and GPU skinning, without asserting pixel equality.

Geometry reduction intentionally changes silhouettes/lighting. Record each
capture's difference separately; simulation, audio and memory ownership must
still match. CPU estimates never stand in for Pocket frame-rate measurements.
"""
import csv
import hashlib
import json
from pathlib import Path

from measure_cpu_workloads import states
from measure_fragment_sweep import measure
from measure_frame_window import window

ROOT = Path(__file__).resolve().parents[1]
RUN = ROOT / 'build/radical-20261019'
OLD = ROOT / 'build/lobby-heavy-20261019'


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
        assert actual['elf_sha256'] == recorded['elf_sha256'] == expected
        assert actual['mean_cycles'] == recorded['mean_cycles']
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
    for case in ('lobby', 'intro', 'tram_e', 'combat', 'industrial', 'xen',
                 'grilles', 'save_late', 'save_reuse', 'reception', 'reception_turn'):
        before = OLD / ('final-reception' if case.startswith('reception') else 'final-measurements') / 'hardware' / case
        after = RUN / 'qualified-measurements/hardware' / case
        a, sa, ga, fa = replay(before, baseline_hash)
        b, sb, gb, fb = replay(after, elf_hash)
        assert a['argv'] == b['argv'] and a['frames'] == b['frames'], case
        assert ga and ga == gb and len(fa) == len(fb), case
        assert sa['audio_pcm_fnv64'] == sb['audio_pcm_fnv64'], case
        assert sa['hardware_audio'] == sb['hardware_audio'], case
        differences = {key: sum(x[key] != y[key] for x, y in zip(fa, fb))
                       for key in ('hash_px', 'hash_z', 'gpu_pixels', 'gpu_cmd_words')}
        pictures = []
        for picture in sorted((after / 'full/ppm').glob('*.ppm')):
            reference = before / 'full/ppm' / picture.name
            x, y = reference.read_bytes(), picture.read_bytes()
            assert x.startswith(b'P6\n320 240\n255\n') and y.startswith(b'P6\n320 240\n255\n')
            assert len(x) == len(y) == 15 + 320*240*3
            changed = sum(x[i:i+3] != y[i:i+3] for i in range(15, len(x), 3))
            pictures.append(dict(name=picture.name, changed_pixels=changed,
                                 sha256=sha(picture), baseline_sha256=sha(reference)))
        assert pictures
        comparisons.append(dict(case=case, frames=len(fb), steady_frames=b['frames'],
            mean_cycles=b['mean_cycles'], baseline_mean_cycles=a['mean_cycles'],
            cpu_cycle_change_percent=100 * (b['mean_cycles'] / a['mean_cycles'] - 1),
            game_state_exact=True, streamed_pcm_exact=True, hardware_audio_exact=True,
            frame_differences=differences, captures=pictures, storage=b['storage'],
            baseline_storage=a['storage']))

    gameplay = []
    for name in ('indexed', 'wide'):
        directory = RUN / ('qualified-' + name)
        result = read(directory / 'verification.json')
        assert result['passed'] and result['elf_sha256'] == elf_hash
        assert result['map_sweep']['attempted'] >= 90 and not result['map_sweep']['failures']
        offload = measure(directory)
        assert offload['passed']
        if name == 'indexed':
            assert result['qsim_sha256'] == sha(qsim)
            assert offload['indexed_fetch_verified'] and offload['geometry_fetch_verified']
        skin_vertices = lod_draws = 0
        for run in result['runs']:
            import re
            summary = read(directory / run['name'] / 'summary.json')
            assert not summary['hardware_audio']['errors']
            assert summary['heap_reserved_peak'] <= summary['heap_size']
            log = (directory / run['name'] / 'console.log').read_text()
            for match in re.finditer(r'HLP_SKIN_STATS gpu_vertices=(\d+)', log):
                skin_vertices += int(match[1])
            for match in re.finditer(r'HLP_STUDIO_LOD_DRAWS full=\d+ medium=(\d+) far=(\d+)', log):
                lod_draws += int(match[1]) + int(match[2])
        assert lod_draws > 0
        assert (skin_vertices > 0) == (name == 'indexed')
        gameplay.append(dict(profile=name, runs=len(result['runs']), frames=offload['frames'],
            map_sweep=result['map_sweep'], zero_cpu_raster_fallback=True,
            gpu_skinned_vertices=skin_vertices, reduced_model_draws=lod_draws))
    textures = read(RUN / 'qualified-frame-textures/verification.json')
    assert textures['passed'] and textures['elf_sha256'] == elf_hash
    rtl = read(RUN / 'skin-rtl/verification.json')
    assert rtl['passed']
    assert rtl['source_sha256'][str(ROOT / 'src/halflife/tests/gpu_triangles_rtl.cpp')] == sha(ROOT / 'src/halflife/tests/gpu_triangles_rtl.cpp')
    native = (RUN / 'native-tests.log').read_text()
    assert '\nOK\n' in native and 'GPU skin packets:' in native and 'mesh LOD:' in native
    inputs[str((RUN / 'native-tests.log').relative_to(ROOT))] = sha(RUN / 'native-tests.log')
    sdk = {}
    for name in ('Makefile', 'src/sdk/sdk.mk'):
        assert (ROOT / name).read_bytes() == (ROOT.parent / 'openfpgaSDK' / name).read_bytes()
        sdk[name] = sha(ROOT / name)
    files = [ROOT / 'README.md', ROOT / 'dist/halflife/Cores/thinkelastic.halflife/core.json']
    for directory in ('src/halflife/platform', 'src/halflife/xash', 'src/halflife/renderer/gpu', 'src/halflife', 'tools', 'src/halflife/tests'):
        files += [p for p in (ROOT / directory).rglob('*') if p.is_file() and '__pycache__' not in p.parts
            and not p.is_relative_to(ROOT / 'src/halflife/vendor')]
    report = dict(passed=True, version='0.4.17-dev', elf_sha256=elf_hash,
        baseline_elf_sha256=baseline_hash, qsim_sha256=sha(qsim),
        source_sha256={str(p.relative_to(ROOT)): sha(p) for p in files}, input_sha256=inputs,
        sdk_makefiles_unchanged=sdk, comparisons=comparisons, gameplay=gameplay,
        physical_pocket_verified=False, hardware_fps=None,
        limitations=['CPU model excludes real GPU, SD, kernel and shared-memory timing.',
            'Distant LOD and fixed-point bone transforms intentionally change rendered pixels.',
            'Replay equality is not a complete campaign playthrough.',
            'The existing experimental 100 MHz FPGA is unchanged and does not close static timing.'])
    out = ROOT / 'build/perf-radical'
    out.mkdir(exist_ok=True)
    (out / 'verification.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({r['case']: round(r['cpu_cycle_change_percent'], 2) for r in comparisons}, indent=2))


if __name__ == '__main__':
    main()
