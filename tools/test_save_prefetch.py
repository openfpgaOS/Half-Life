#!/usr/bin/env python3
"""Reproduce the post-save CRAM trap and exercise the fix with real game data.

All NV writes go to private copies. The delayed model stresses ordering, not
physical SD timing; this test makes no claim about Pocket FPS.
"""
import argparse
import concurrent.futures
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

from simulate_game import ROOT, checkpoint, scripted_data


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(out, name, qsim, elf, script, nv=None, frames=240, expect_fault=False, expected_map='c1a0a'):
    folder = out/name
    folder.mkdir()
    data = ROOT/'build/game-data'
    if script:
        cfg = folder/'commands.cfg'
        cfg.write_text(script)
        data = scripted_data(data, folder/'data', cfg)
    if nv:
        shutil.copytree(nv, folder/'nv')
    else:
        (folder/'nv').mkdir()
    command = [str(qsim), str(elf), '--app', str(ROOT/'src/halflife/tests/engine.app'),
               '--data-dir', str(data), '--nv-dir', str(folder/'nv'), '--out', str(folder/'run'),
               '--args', '-pocket-report 20 +host_framerate 0.1 +gl_pocket_profile 0 +exec pocket-chapter.cfg',
               '--clock-quantum', '20000', '--mem', 'strict', '--seed-mem', '197',
               '--gpu-sched', 'lazy', '--frames', str(frames), '--max-insns', '15000000000', '--quiet']
    with (folder/'runner.log').open('w') as log:
        process = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, timeout=300)
    summary = json.loads((folder/'run/summary.json').read_text())
    log = (folder/'runner.log').read_text()
    console = (folder/'run/console.log').read_text()
    report = dict(name=name, elf_sha256=sha(elf), qsim_sha256=sha(qsim), command=command,
                  summary_sha256=sha(folder/'run/summary.json'), runner_sha256=sha(folder/'runner.log'),
                  frames=summary['frames'], stop_reason=summary['stop_reason'])
    if expect_fault:
        assert process.returncode != 0 and 'load access fault cause=5' in summary['stop_reason']
        assert 'in memcpy (ra in hlp_vfs_prefetch_tick)' in log
        report['trap'] = next(line for line in log.splitlines() if line.startswith('HLP_CRAM_FAULT '))
        report['expected_fault_reproduced'] = True
    else:
        assert process.returncode == 0 and summary['stop_reason'] == 'frame limit' and summary['frames'] == frames
        assert not summary['memory_coherency']['hazards'] and not summary['gpu_sync']['ring_overflows']
        assert not summary['hardware_audio']['errors']
        assert not any(summary['fast_textures'][k] for k in ('unsafe_switches', 'unsafe_uploads', 'unsafe_flushes'))
        assert not any(t in log+console for t in ('HLP_CRAM_FAULT', 'HLP_SAVE_ERROR', 'HLP_ERROR', 'Host Error:', 'Xash Error:'))
        states = [json.loads(line[10:]) for line in console.splitlines() if line.startswith('HLP_STATE ')]
        assert states and all(s['map'] and s['health'] > 0 for s in states)
        if expected_map:
            assert all(s['map'] == expected_map for s in states)
        report.update(checkpoint=checkpoint(folder/'nv'),
                      commits=console.count('HLP_STORAGE: checkpoint committed'),
                      async_reads=summary['async_file_requests'], game_states=states)
    (folder/'verification.json').write_text(json.dumps(report, indent=2)+'\n')
    print(name, report['stop_reason'], report['frames'], flush=True)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('baseline', 'candidate', 'qsim', 'delayed-qsim', 'user-nv', 'out'):
        parser.add_argument('--'+name, type=Path, required=True)
    args = parser.parse_args()
    for name, value in vars(args).items():
        setattr(args, name, value.resolve())
    args.out.mkdir(parents=True, exist_ok=False)
    elf = args.out/'candidate.elf'
    shutil.copy2(args.candidate, elf)
    user_checkpoint = checkpoint(args.user_nv)
    user_hashes = {p.name: sha(p) for p in args.user_nv.iterdir() if p.is_file()}
    frequent = 'map c1a0a\n'+('wait 1\nsave audit\n'*80)+'wait 1000\n'
    reproduced = run(args.out, 'baseline', args.qsim, args.baseline, frequent, expect_fault=True)

    def test_model(item):
        name, qsim = item
        records = []
        fresh = run(args.out, name+'-saves', qsim, elf, frequent)
        assert fresh['commits'] >= 10 and '/valve/save/audit.sav' in fresh['checkpoint']['files']
        records.append(fresh)
        restored = run(args.out, name+'-user-save', qsim, elf,
                       'load autosave\n'+('wait 1\nsave audit\n'*40)+
                       'wait 40\nload audit\nwait 40\nsave audit\nwait 1000\n', args.user_nv, expected_map=None)
        assert restored['commits'] >= 10 and restored['checkpoint']['generation'] > user_checkpoint['generation']
        assert '/valve/save/save000.sav' in restored['checkpoint']['files']
        records.append(restored)
        restarted = run(args.out, name+'-restart', qsim, elf,
                        'load audit\nwait 1000\n', args.out/(name+'-user-save')/'nv', frames=120,
                        expected_map=restored['game_states'][-1]['map'])
        records.append(restarted)
        return records

    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        groups = list(pool.map(test_model, [('immediate', args.qsim), ('delayed', args.delayed_qsim)]))
    assert user_hashes == {p.name: sha(p) for p in args.user_nv.iterdir() if p.is_file()}
    sources = ['src/halflife/fs/vfs.c', 'src/halflife/fs/archive_prefetch.inc', 'src/halflife/tests/vfs_test.c',
               'tools/test_save_prefetch.py', 'tools/build_qsim.py', 'tools/qsim_cram_ownership.py']
    proof = dict(passed=True, elf_sha256=sha(elf), baseline_elf_sha256=sha(args.baseline),
                 baseline_reproduction=reproduced, runs=sum(groups, []), user_checkpoint=user_checkpoint,
                 user_saves_unchanged=True, input_saves=user_hashes, physical_pocket_verified=False,
                 source_sha256={name: sha(ROOT/name) for name in sources},
                 limitations=['Functional CRAM ownership and delayed-transfer ordering; no physical SD timing or device FPS.'])
    (args.out/'verification.json').write_text(json.dumps(proof, indent=2)+'\n')


if __name__ == '__main__':
    main()
