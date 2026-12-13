#!/usr/bin/env python3
"""Exercise real cached speech, pause and software fallback on the Pocket ELF."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
from measure_cpu_workloads import states
from simulate_game import scripted_data

ROOT=Path(__file__).resolve().parents[1]
def sha(p):return hashlib.sha256(Path(p).read_bytes()).hexdigest()
def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--elf',type=Path,default=ROOT/'build/halflife-gpu.elf')
    parser.add_argument('--qsim',type=Path,required=True)
    parser.add_argument('--out',type=Path,required=True)
    args=parser.parse_args();out=args.out.resolve();out.mkdir(parents=True,exist_ok=False)
    elf=out/'halflife.elf';shutil.copyfile(args.elf,elf)
    script=out/'speech.cfg'
    script.write_text('''map c1a0
wait 40
stopsound
play fvox/one
wait 10
play fvox/two
wait 10
play fvox/three
wait 20
stopsound
speak "fvox/one"
wait 60
speak "fvox/one two three"
wait 5
pause
wait 10
pause
wait 80
speak "fvox/one two(v50) three"
wait 80
quit
''')
    data=scripted_data(ROOT/'build/game-data',out/'data',script)
    runs=[]
    for mode in (0,1):
        folder=out/str(mode);folder.mkdir();nv=folder/'nv';nv.mkdir()
        command=[str(args.qsim.resolve()),str(elf),'--app',str(ROOT/'src/halflife/tests/engine.app'),
            '--data-dir',str(data),'--nv-dir',str(nv),'--out',str(folder),
            '--args',f'-pocket-report 20 +host_framerate 0.1 +gl_pocket_profile 0 +s_pocket_speech {mode} +exec pocket-chapter.cfg',
            '--clock-quantum','50000','--mem','strict','--seed-mem','197','--gpu-sched','lazy',
            '--frames','400','--max-insns','15000000000','--quiet']
        with (folder/'runner.log').open('w') as log:
            subprocess.run(command,stdout=log,stderr=subprocess.STDOUT,timeout=400,check=True)
        summary=json.loads((folder/'summary.json').read_text())
        console=(folder/'console.log').read_text()
        assert summary['stop_reason']=='guest exit(0)',summary['stop_reason']
        assert not summary['hardware_audio']['errors']
        assert not summary['memory_coherency']['hazards']
        assert not summary['memory_coherency']['hazards_worst_case']
        assert not summary['gpu_sync']['ring_overflows']
        assert not any(x in console for x in ('Host Error:','Xash Error:','HLP_ERROR','HLP_SAVE_ERROR'))
        found=re.search(r'HLP_HW_SPEECH starts=(\d+) compound=(\d+)',console)
        assert found,console[-2000:]
        starts,compound=map(int,found.groups())
        assert starts>=2 and compound>=1 if mode else starts==compound==0
        runs.append(dict(mode=mode,command=command,starts=starts,compound=compound,
            summary_sha256=sha(folder/'summary.json'),console_sha256=sha(folder/'console.log'),
            hardware_audio=summary['hardware_audio']))
    identical=states(out/'0/console.log')==states(out/'1/console.log')
    assert identical
    report=dict(passed=True,elf_sha256=sha(elf),qsim_sha256=sha(args.qsim),runs=runs,
        game_states_exact=identical,source_sha256={str(Path(__file__).resolve()):sha(__file__)},
        physical_pocket_verified=False,
        limitations=['Synthetic clock; CPU word trimming tested separately against upstream.',
            'Hardware interpolation and cursor-based mouth timing intentionally differ from software lookahead.'])
    (out/'verification.json').write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps(report,indent=2))
if __name__=='__main__':main()
