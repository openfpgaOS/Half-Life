#!/usr/bin/env python3
"""Run chapter transitions with async assets enabled and disabled from startup."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import re
from simulate_game import ROOT,Runner,digest,require,scripted_data


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out',type=Path,required=True)
    parser.add_argument('--elf',type=Path,default=ROOT/'build/halflife-gpu.elf')
    parser.add_argument('--qsim',type=Path,default=ROOT/'build/optimization-next-20261019/qsim-indexed/qsim')
    args=parser.parse_args();out=args.out.resolve();out.mkdir(parents=True,exist_ok=False)
    script=ROOT/'src/halflife/tests/gameplay/chapter.cfg'
    data=scripted_data(ROOT/'build/game-data',out/'data',script)
    expected={'c2a2','c2a2a','c2a2b1','c2a2b2','c2a2c','c2a2d','c2a2e','c2a2f','c2a2g','c2a2h'}
    def run(enabled):
        folder=out/('enabled' if enabled else 'disabled');folder.mkdir()
        runner=Runner(ROOT/'build/game-data',args.qsim,folder,1,args.elf,'gpu')
        states,console=runner.run('chapter',f'-pocket-report 8 -pocket-frames 700 -pocket-async-assets {enabled} +exec pocket-chapter.cfg',
                                  data=data,nv=folder/'nv',quantum=200000,cap=100000000000)
        require({s['map'] for s in states}==expected,'chapter map sequence differs')
        require(states[-1]['map']=='c2a2h','chapter did not finish')
        require(not re.search(r'Unknown command "(?:cl_pocket_async_assets|-?pocket-async-assets)"',console),
                'startup control was not recognized')
        warm=re.search(r'HLP_ASYNC_ASSETS complete=(\d+) hits=(\d+) copied=(\d+) pressure=(\d+)',console)
        require(warm is not None,'async cache statistics missing')
        require((int(warm[1])>0)==bool(enabled),'startup async setting did not take effect')
        return dict(enabled=bool(enabled),elf_sha256=runner.elf_hash,final_state=states[-1],
                    cache=dict(zip(('complete','hits','copied','pressure'),map(int,warm.groups()))),runs=runner.results)
    with ThreadPoolExecutor(max_workers=2) as pool:runs=list(pool.map(run,(1,0)))
    a,b=(r['final_state'] for r in runs)
    for key in ('map','origin','health','weapons','weapon','clip'):require(a[key]==b[key],f'final {key} differs')
    report=dict(passed=True,elf_sha256=digest(args.elf),qsim_sha256=digest(args.qsim),runs=runs,
                physical_pocket_verified=False,
                source_sha256={str(p.relative_to(ROOT)):digest(p) for p in (Path(__file__).resolve(),ROOT/'tools/simulate_game.py',script)},
                input_sha256={str(p.relative_to(out)):digest(p) for p in out.rglob('*') if p.is_file() and p.suffix in ('.json','.log','.csv')})
    (out/'verification.json').write_text(json.dumps(report,indent=2)+'\n')
    print('Async startup controls: both ten-map chapter transitions and final inventory/position passed')


if __name__=='__main__':main()
