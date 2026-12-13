#!/usr/bin/env python3
"""Compare software-room, software-dry and hardware-dry on the same game ELF.

These are CPU-model workloads, not Pocket FPS. The original room mix, dry CPU
mix and hardware interpolation are intentionally different audio signals.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import csv
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
from measure_cpu_workloads import CASES, STEADY_CASES, states
from measure_frame_window import window
from simulate_game import scripted_data

ROOT = Path(__file__).resolve().parents[1]
MODES = {'software': '+s_pocket_hardware 0', 'dry': '+s_pocket_hardware 0 +room_off 1',
         'hardware': '+s_pocket_hardware 1'}


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(args, variant, name, elf):
    cfg = CASES[name]
    folder = args.out / variant / name
    folder.mkdir(parents=True)
    data = ROOT / 'build/game-data'
    if cfg.get('script'):
        data = scripted_data(data, folder / 'data', ROOT / cfg['script'])
    commands = []
    for label, frames in (('full', cfg['frames']), ('prefix', cfg['prefix'])):
        result, nv = folder / label, folder / (label + '-nv')
        result.mkdir()
        if cfg.get('nv'):
            shutil.copytree(ROOT / cfg['nv'], nv)
        else:
            nv.mkdir()
        command = ('-pocket-report 20 +host_framerate 0.1 +gl_pocket_profile 0 ' + MODES[variant] + ' ' + args.extra_args +
                   ' ' + cfg.get('command', '+exec pocket-chapter.cfg'))
        cmd = [str(args.qsim), str(elf), '--app', str(ROOT / 'src/halflife/tests/engine.app'),
               '--data-dir', str(data), '--nv-dir', str(nv), '--out', str(result), '--args', command,
               '--clock-quantum', str(args.clock_quantum), '--mem', 'strict', '--seed-mem', '197',
               '--gpu-sched', 'lazy', '--frames', str(frames), '--max-insns', '15000000000',
               '--ppm-every', '40', '--profile', '--quiet']
        if cfg.get('controls'):
            cmd += ['--input-script', str(ROOT / cfg['controls'])]
        commands.append(cmd)
        with (result / 'runner.log').open('w') as log:
            subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=400)
        summary = json.loads((result / 'summary.json').read_text())
        assert summary['frames'] == frames and summary['stop_reason'] == 'frame limit'
        assert summary['hardware_audio']['errors'] == 0
        assert all(summary['fast_textures'][k] == 0 for k in
                   ('unsafe_switches', 'unsafe_uploads', 'unsafe_flushes'))
        if variant != 'hardware':
            assert not summary['hardware_audio']['starts']
        console = (result / 'console.log').read_text()
        assert not any(t in console for t in ('Host Error:', 'Xash Error:', 'HLP_ERROR', 'HLP_SAVE_ERROR'))
    measured = window(folder)
    full = json.loads((folder / 'full/summary.json').read_text())
    measured.update(variant=variant, case=name, commands=commands, hardware_audio=full['hardware_audio'])
    (folder / 'window.json').write_text(json.dumps(measured, indent=2) + '\n')
    print(variant, name, round(measured['mean_cycles']), 'modeled cycles/frame',
          'hardware starts', full['hardware_audio']['starts'], flush=True)
    return measured


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--elf', type=Path, default=ROOT / 'build/halflife-gpu.elf')
    parser.add_argument('--qsim', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--cases', nargs='+', choices=list(CASES), default=STEADY_CASES)
    parser.add_argument('--variants', nargs='+', choices=list(MODES), default=list(MODES))
    parser.add_argument('--jobs', type=int, default=3)
    parser.add_argument('--extra-args', default='', help='additional engine arguments, recorded verbatim')
    parser.add_argument('--clock-quantum', type=int, default=20000,
                        help='synthetic audio/time tick; this does not measure device FPS')
    args = parser.parse_args()
    args.out, args.qsim = args.out.resolve(), args.qsim.resolve()
    args.out.mkdir(parents=True, exist_ok=False)
    elf = args.out / 'halflife.elf'
    shutil.copyfile(args.elf, elf)
    files = [ROOT / 'tools/build_xash.py', ROOT / 'tools/measure_audio_offload.py',
             ROOT / 'tools/build_qsim.py', ROOT / 'tools/qsim_mixer.c', ROOT / 'tools/qsim_mixer.h']
    files += sorted((ROOT / 'src/halflife/xash').glob('*.[ch]')) + sorted((ROOT / 'src/halflife/xash').glob('*.inc'))
    sources = {str(p.relative_to(ROOT)): sha(p) for p in files}
    tasks = [(variant, name) for variant in args.variants for name in args.cases]
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        runs = list(pool.map(lambda task: run(args, *task, elf), tasks))
    comparisons = []
    for name in args.cases:
        selected = {r['variant']: r for r in runs if r['case'] == name}
        for before in ('software', 'dry'):
            if before not in selected or 'hardware' not in selected:
                continue
            a, b = (args.out / v / name for v in (before, 'hardware'))
            fa, fb = (list(csv.DictReader((p / 'full/frames.csv').open())) for p in (a, b))
            assert len(fa) == len(fb)
            exact_states = states(a / 'full/console.log') == states(b / 'full/console.log')
            differences = {k: sum(x[k] != y[k] for x, y in zip(fa, fb))
                           for k in ('hash_px', 'hash_z', 'gpu_pixels', 'gpu_cmd_words')}
            comparisons.append(dict(case=name, before=before, game_states_exact=exact_states,
                frame_differences=differences, measured_frames=selected[before]['frames'],
                cpu_cycle_change_percent=100*(selected['hardware']['mean_cycles']/selected[before]['mean_cycles']-1)))
    report = dict(passed=all(r['game_states_exact'] for r in comparisons),
        elf_sha256=sha(elf), qsim_sha256=sha(args.qsim), source_sha256=sources,
        runs=runs, comparisons=comparisons, physical_pocket_verified=False, hardware_fps=None,
        limitations=['Resource-adjusted CPU model; full SDK service costs, real GPU/SD/SDRAM latency are not timed.',
                     'Dry audio intentionally bypasses room effects; hardware resampling uses linear interpolation.',
                     'Hardware mouth animation follows device cursors instead of software lookahead.'])
    (args.out / 'verification.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(comparisons, indent=2))
    if not report['passed']:
        raise SystemExit('Inspect game state differences before qualifying the build')


if __name__ == '__main__':
    main()
