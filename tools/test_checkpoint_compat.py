#!/usr/bin/env python3
"""Load a newly written checkpoint with both the previous and current game."""
import argparse,csv,hashlib,json,shutil,subprocess
from pathlib import Path
from measure_cpu_workloads import states
ROOT=Path(__file__).resolve().parents[1]
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def main():
    p=argparse.ArgumentParser(description=__doc__)
    for name in ('baseline','candidate','qsim','nv','out'):p.add_argument('--'+name,type=Path,required=True)
    p.add_argument('--allow-render-changes',action='store_true',
        help='require exact saved game state and streamed PCM; record renderer changes for separate visual review')
    args=p.parse_args();args.out=args.out.resolve();args.out.mkdir(parents=True,exist_ok=False)
    records=[]
    for name,source in (('baseline',args.baseline),('candidate',args.candidate)):
        folder=args.out/name;folder.mkdir();elf=folder/'halflife.elf';shutil.copy2(source,elf)
        shutil.copytree(args.nv,folder/'nv')
        cmd=[str(args.qsim.resolve()),str(elf),'--app',str(ROOT/'src/halflife/tests/engine.app'),
            '--data-dir',str(ROOT/'build/game-data'),'--nv-dir',str(folder/'nv'),'--out',str(folder/'run'),
            '--args','-pocket-report 20 +host_framerate 0.1 +gl_pocket_profile 0 +load audit',
            '--clock-quantum','20000','--mem','strict','--seed-mem','197','--gpu-sched','lazy',
            '--frames','80','--max-insns','15000000000','--ppm-every','40','--quiet']
        with (folder/'runner.log').open('w') as log:subprocess.run(cmd,stdout=log,stderr=subprocess.STDOUT,check=True,timeout=300)
        summary=json.loads((folder/'run/summary.json').read_text());console=folder/'run/console.log'
        assert summary['frames']==80 and summary['stop_reason']=='frame limit'
        assert not summary['memory_coherency']['hazards'] and not summary['gpu_sync']['ring_overflows']
        assert not any(summary['fast_textures'][k] for k in ('unsafe_switches','unsafe_uploads','unsafe_flushes'))
        assert not any(t in console.read_text() for t in ('HLP_ERROR','HLP_SAVE_ERROR','Host Error:','Xash Error:'))
        game=states(console);assert game and all(r['map']=='c1a0' for r in game)
        frames=list(csv.DictReader((folder/'run/frames.csv').open()))
        records.append(dict(elf_sha256=sha(elf),summary=summary,states=game,frames=frames,command=cmd))
    a,b=records
    assert a['states']==b['states'] and a['summary']['audio_pcm_fnv64']==b['summary']['audio_pcm_fnv64']
    assert len(a['frames'])==len(b['frames'])
    differences=[dict(frame=i,fields=[k for k in ('hash_px','hash_z','gpu_pixels') if x[k]!=y[k]])
                 for i,(x,y) in enumerate(zip(a['frames'],b['frames']))
                 if any(x[k]!=y[k] for k in ('hash_px','hash_z','gpu_pixels'))]
    assert not differences or args.allow_render_changes
    proof=dict(passed=True,elf_sha256=b['elf_sha256'],baseline_elf_sha256=a['elf_sha256'],
        qsim_sha256=sha(args.qsim),frames=80,game_state_exact=True,pixels_depth_exact=not differences,audio_pcm_exact=True,
        renderer_changes_allowed=args.allow_render_changes,render_differences=differences,
        source_sha256={str(Path(__file__).resolve()):sha(Path(__file__))},
        nv_sha256={f.name:sha(f) for f in args.nv.iterdir() if f.is_file()},
        input_checkpoint=str(args.nv.resolve()),commands=[r['command'] for r in records],
        physical_pocket_verified=False)
    (args.out/'verification.json').write_text(json.dumps(proof,indent=2)+'\n')
    print('Previous and current game load the new checkpoint: 80 frames, exact state and streamed PCM; '
          + ('exact RGB/depth' if not differences else f'{len(differences)} frames have recorded renderer changes'))
if __name__=='__main__':main()
