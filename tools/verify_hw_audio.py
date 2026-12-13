#!/usr/bin/env python3
"""Bind the audio-offload release to its actual tests, sources and game ELF."""
import argparse
import hashlib
import json
from pathlib import Path
from measure_fragment_sweep import measure

ROOT = Path(__file__).resolve().parents[1]


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--run-dir', type=Path, default=ROOT / 'build/audio-offload-20261019')
    parser.add_argument('--out', type=Path, default=ROOT / 'build/perf-hw-audio')
    args = parser.parse_args()
    run, out = args.run_dir.resolve(), args.out.resolve()
    elf_hash = sha(ROOT / 'build/halflife-gpu.elf')
    inputs = {}

    def checked(name, same_elf=True):
        path = run / name
        result = json.loads(path.read_text())
        assert result['passed'], name
        if same_elf:
            assert result['elf_sha256'] == elf_hash, name
        for source, expected in result.get('source_sha256', {}).items():
            assert sha(ROOT / source) == expected, source
        inputs[str(path.relative_to(ROOT))] = sha(path)
        return result

    measurements = checked('final-measurements/verification.json')
    audio_load = checked('final-audio-load/verification.json')
    frames = checked('final-frame-textures/verification.json')
    rtl = checked('rtl/verification.json', False)
    assert '177 passed, 0 failed' in (run / 'rtl/run.log').read_text()
    assert sha(run / 'rtl/run.log') == rtl['test_log_sha256']
    assert sha(run / 'rtl/throughput.csv') == rtl['throughput_sha256']
    assert sha(ROOT / 'build/halflife-wide-core-v3/src/fpga/common/os30/audio_mixer.v') == sha(
        ROOT / 'build/halflife-offset100-s2/src/fpga/common/os30/audio_mixer.v')
    compatibility = checked('fallback-compatibility.json', False)
    for case in compatibility['runs']:
        assert case['after_elf'] == elf_hash
        for source, expected in case['inputs'].items():
            assert sha(ROOT / source) == expected, source
    visual = []
    for name in ('audio-load-frames', 'normal-audio-frames'):
        record = checked(name + '/verification.json')
        review = json.loads((run / name / 'review.json').read_text())
        assert review['accepted'] and review['inspection_sha256'] == sha(run / name / 'verification.json')
        for frame in record['frames']:
            for image, expected in frame['captures'].items():
                assert sha(Path(image)) == expected
        inputs[str((run / name / 'review.json').relative_to(ROOT))] = sha(run / name / 'review.json')
        visual.append(dict(name=name, frames=record['frames'], review=review))
    gameplay = []
    for profile in ('wide', 'offset'):
        name = 'final-' + profile
        result = checked(name + '/verification.json')
        raster = measure(run / name)
        assert raster['passed']
        starts = ends = nonzero = 0
        maximum = 0
        for entry in result['runs']:
            path = run / name / entry['name'] / 'summary.json'
            assert sha(path) == entry['summary_sha256']
            summary = json.loads(path.read_text())
            audio = summary['hardware_audio']
            assert not audio['errors']
            starts += audio['starts']; ends += audio['ends']; nonzero += audio['nonzero']
            maximum = max(maximum, audio['max_active'])
        assert starts and ends and nonzero and maximum <= 8
        gameplay.append(dict(profile=profile, runs=len(result['runs']), frames=raster['frames'],
            map_sweep=result['map_sweep'], zero_cpu_raster_fallback=True,
            audio_starts=starts, audio_ends=ends, nonzero_samples=nonzero, peak_effect_voices=maximum))
    host_log = run / 'release-host-tests.log'
    host = host_log.read_text()
    assert 'Hardware audio:' in host and '51 starts' in host and 'Ran 37 tests' in host and '\nOK\n' in host
    inputs[str(host_log.relative_to(ROOT))] = sha(host_log)
    sdk = {}
    for name in ('Makefile', 'src/sdk/sdk.mk'):
        path = ROOT / name
        assert path.read_bytes() == (ROOT.parent / 'openfpgaSDK' / name).read_bytes()
        sdk[name] = sha(path)
    sources = [ROOT / name for name in (
        'tools/build_xash.py', 'tools/build_qsim.py', 'tools/qsim_mixer.c', 'tools/qsim_mixer.h',
        'tools/simulate_game.py', 'tools/measure_audio_offload.py', 'tools/check_audio_frames.py',
        'tools/test_hw_audio_rtl.py', 'tools/verify_hw_audio.py', 'tools/package_engine.py',
        'src/halflife/tests/hw_audio_test.c', 'src/halflife/tests/qsim_mixer_test.c', 'src/halflife/tests/xash_audio_test.c',
        'src/halflife/tests/xash_performance_test.c', 'src/halflife/validation.mk',
        'dist/halflife/Cores/thinkelastic.halflife/core.json', 'README.md')]
    sources += [p for p in (ROOT / 'src/halflife/xash').iterdir() if p.is_file()]
    report = dict(passed=True, version='0.4.13-dev', kind='hardware-audio-effects', elf_sha256=elf_hash,
        source_sha256={str(p.relative_to(ROOT)): sha(p) for p in sources}, input_sha256=inputs,
        sdk_makefiles_unchanged=sdk, default_mode='hardware-dry', default_effect_voices=8,
        stream_voice=31, sample_cache_payload_bytes=1048576,
        native_tests='ASan/UBSan adapter, stream, observer, allocator, storage and existing regression suite',
        rtl_checks=177, gameplay=gameplay, comparisons=measurements['comparisons'],
        increased_audio_clock_comparisons=audio_load['comparisons'],
        software_fallback=compatibility, rendered_differences=visual,
        physical_pocket_verified=False, hardware_fps=None,
        limitations=[
            'CPU-cycle model excludes full kernel/MMIO cost, shared SDRAM arbitration, GPU waits and real SD latency.',
            'The larger audio quantum is a synthetic workload, not a board frame-time measurement.',
            'Hardware mode bypasses room reverb and underwater filtering; multiword speech/stereo/overflow remain streamed.',
            'Native-rate linear interpolation and mouth cursor timing differ from the old CPU mixer.',
            'The retained 100 MHz experimental FPGA is unchanged and is not timing-closed at 100 MHz.',
            'No physical listening test or full campaign playthrough has been performed for this build.'])
    out.mkdir(parents=True, exist_ok=True)
    (out / 'verification.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(dict(passed=True, elf_sha256=elf_hash, gameplay=gameplay), indent=2))


if __name__ == '__main__':
    main()
