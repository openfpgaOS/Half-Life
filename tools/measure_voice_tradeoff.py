#!/usr/bin/env python3
"""Measure audio-voice CPU tradeoffs; the simulator does not model SDRAM contention."""
import argparse
import concurrent.futures
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

from measure_frame_window import window
from simulate_game import ROOT, scripted_data


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    for name in ('elf','qsim','out'):
        parser.add_argument('--'+name,type=Path,required=True)
    parser.add_argument('--jobs',type=int,default=4)
    args=parser.parse_args()
    args.elf=args.elf.resolve();args.qsim=args.qsim.resolve();args.out=args.out.resolve()
    args.out.mkdir(parents=True,exist_ok=False)
    elf=args.out/'halflife.elf';shutil.copy2(args.elf,elf)
    scenes={
        'reception': ('src/halflife/tests/gameplay/reception.cfg',120,40,None),
        'combat': (None,280,60,'src/halflife/tests/gameplay/combat.input'),
    }
    def run(item):
        name,voices=item;script,frames,prefix,control=scenes[name]
        folder=args.out/f'{name}-{voices}';folder.mkdir()
        command=f'-pocket-report 20 +host_framerate 0.1 +gl_pocket_profile 0 +s_pocket_voices {voices} '
        data=ROOT/'build/game-data'
        if script:
            data=scripted_data(data,folder/'data',ROOT/script)
            command+='+exec pocket-chapter.cfg'
        else:
            command+='+sv_cheats 1 +map c1a0 +wait 40 +impulse 101 +wait 10 +weapon_9mmhandgun'
        for label,n in [('full',frames),('prefix',prefix)]:
            nv=folder/(label+'-nv');nv.mkdir()
            cmd=[str(args.qsim),str(elf),'--app',str(ROOT/'src/halflife/tests/engine.app'),
                 '--data-dir',str(data),'--nv-dir',str(nv),'--out',str(folder/label),
                 '--args',command,'--clock-quantum','20000','--mem','strict','--seed-mem','197',
                 '--gpu-sched','lazy','--frames',str(n),'--max-insns','15000000000',
                 '--profile','--quiet']
            if control:cmd+=['--input-script',str(ROOT/control)]
            with (folder/(label+'.log')).open('w') as log:
                subprocess.run(cmd,stdout=log,stderr=subprocess.STDOUT,check=True,timeout=300)
            summary=json.loads((folder/label/'summary.json').read_text())
            assert summary['frames']==n and summary['stop_reason']=='frame limit'
            assert not summary['memory_coherency']['hazards'] and not summary['hardware_audio']['errors']
        result=window(folder)
        full=json.loads((folder/'full/summary.json').read_text())
        result={k:result[k] for k in ('elf_sha256','frames','mean_cycles','median_cycles')}
        result.update(scene=name,voices=voices,hardware_audio=full['hardware_audio'],
                      audio_pcm_fnv64=full['audio_pcm_fnv64'])
        (folder/'result.json').write_text(json.dumps(result,indent=2)+'\n')
        print(name,voices,round(result['mean_cycles']),flush=True)
        return result
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        results=list(pool.map(run,[(scene,voices) for scene in scenes for voices in (8,12,16)]))
    proof=dict(passed=True,elf_sha256=sha(elf),qsim_sha256=sha(args.qsim),results=results,
        physical_pocket_verified=False,
        limitations=['CPU model only; real mixer/GPU/SDRAM contention and audible output require device tests.',
                     'Voice allocation changes audio path and timing; PCM hashes need not match.'])
    (args.out/'verification.json').write_text(json.dumps(proof,indent=2)+'\n')


if __name__=='__main__':main()
