#!/usr/bin/env python3
"""Exercise real demo headers, recording, playback and return to local gameplay.

The shipping VFS retains demos in session memory only. This test deliberately
uses its normal filesystem and does not enable persistence or alter the ELF.
"""
import argparse
import json
from pathlib import Path
import re

from simulate_game import ROOT, Runner, digest, require, scripted_data


def validate(console):
    for name in ('algorithm', 'algorithm_again'):
        require(f'recording to {name}.dem.' in console, f'{name}: recording did not start')
    recorded = re.findall(r'Recording time: \d+:\d+, frames (\d+)', console)
    require(len(recorded) == 2 and min(map(int, recorded)) >= 10,
            'two nonempty demo recordings were not completed')
    require(console.count('Server was killed due to demo playback start') == 2,
            'both recordings were not played')
    require(not any(s in console for s in (
        'Host Error:', 'Xash Error:', 'HLP_ERROR', 'HLP_SAVE_ERROR',
        "couldn't open algorithm", 'demo protocol outdated', 'demo file corrupted',
        'Invalid local snapshot', 'not a demo file', 'Demo cmd ')),
        'demo recording/playback reported an error')
    for name in ('FIRST', 'SECOND'):
        section = re.split(rf'HLP_DEMO_{name}_BEGIN[^\S\n]*\n', console, maxsplit=1)[1]
        section = re.split(rf'HLP_DEMO_{name}_END[^\S\n]*\n', section, maxsplit=1)[0]
        states = [json.loads(s[len('HLP_STATE '):]) for s in section.splitlines()
                  if s.startswith('HLP_STATE ')]
        require(len(states) >= 2 and all(s['map'] == '' for s in states),
                f'{name}: no client-only demo playback was observed')
    section = re.split(r'HLP_DEMO_RESUME[^\S\n]*\n', console, maxsplit=1)[1]
    states = [json.loads(s[len('HLP_STATE '):]) for s in section.splitlines()
              if s.startswith('HLP_STATE ')]
    require(len(states) >= 2 and all(s['map'] == 'c1a0' for s in states),
            'local gameplay did not resume after demo playback')
    return dict(recordings=2, recorded_frames=list(map(int, recorded)), playbacks=2,
                startup_header_reused=True, local_gameplay_resumed=True,
                cross_process_demo_persistence_tested=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--elf', type=Path, default=ROOT/'build/halflife-gpu.elf')
    parser.add_argument('--qsim', type=Path,
                        default=ROOT/'build/optimization-next-20261019/qsim-indexed/qsim')
    parser.add_argument('--data-dir', type=Path, default=ROOT/'build/game-data')
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    script = out/'demo.cfg'
    script.write_text('''map c1a0
wait 40
record algorithm
wait 40
stop
wait 10
record algorithm_again
wait 40
stop
wait 10
echo HLP_DEMO_FIRST_BEGIN
playdemo algorithm
wait 80
echo HLP_DEMO_FIRST_END
stop
map c1a0
wait 40
echo HLP_DEMO_SECOND_BEGIN
playdemo algorithm_again
wait 80
echo HLP_DEMO_SECOND_END
stop
map c1a0
wait 40
echo HLP_DEMO_RESUME
wait 40
quit
''')
    data = scripted_data(args.data_dir, out/'data', script)
    runner = Runner(args.data_dir, args.qsim, out, 1, args.elf, 'gpu')
    _, console = runner.run('roundtrip',
        '-pocket-frames 600 -pocket-report 5 +exec pocket-chapter.cfg',
        data=data, quantum=20000, nv=out/'nv', cap=40000000000)
    report = dict(passed=True, physical_pocket_verified=False,
        elf_sha256=runner.elf_hash, qsim_sha256=digest(args.qsim),
        checks=validate(console), runs=runner.results,
        source_sha256={str(p.relative_to(ROOT)):digest(p) for p in (
            Path(__file__).resolve(), ROOT/'tools/simulate_game.py')},
        input_sha256={str(p.relative_to(out)):digest(p) for p in (
            script, out/'data/extras.pak', out/'roundtrip/summary.json',
            out/'roundtrip/console.log', out/'roundtrip/frames.csv')})
    (out/'verification.json').write_text(json.dumps(report, indent=2)+'\n')
    print(json.dumps(report['checks'], indent=2))


if __name__ == '__main__':
    main()
