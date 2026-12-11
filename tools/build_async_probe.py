#!/usr/bin/env python3
"""Build a private qsim SD observer; optional instruction delay is a stress test, not device timing."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

ROOT=Path(__file__).resolve().parents[1]


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def build(source,out,delay):
    out.mkdir(parents=True,exist_ok=False)
    originals={}
    for p in sorted(source.iterdir()):
        if p.is_file() and (p.suffix in ('.c','.h') or p.name=='Makefile'):
            shutil.copyfile(p,out/p.name);originals[p.name]=sha(p)
    def patch(name,before,after):
        p=out/name;s=p.read_text()
        if s.count(before)!=1:raise ValueError(f'Review async probe hook: {name}: {before}')
        p.write_text(s.replace(before,after))
    patch('env.h','int active,slot,result,dispatch,in_callback;',
        'uint64_t start_insns,ready_insns,start_flip; unsigned delayed_polls;\n        int active,slot,result,dispatch,in_callback;')
    patch('pocket_async_file.c','    env_slot *slot=&E->slots[E->file_async.slot];', '''    if(E->cpu->instret_live<E->file_async.ready_insns){
        E->file_async.delayed_polls++;*value=0;return;
    }
    env_slot *slot=&E->slots[E->file_async.slot];''')
    patch('pocket_async_file.c','    E->file_async.active=0;E->file_async.result=result;', '''    fprintf(stderr,"HLP_ASSET_DONE token=%u start_flip=%llu flip=%llu instructions=%llu delayed_polls=%u result=%d\\n",
        E->file_async.token,(unsigned long long)E->file_async.start_flip,(unsigned long long)E->flips,
        (unsigned long long)(E->cpu->instret_live-E->file_async.start_insns),E->file_async.delayed_polls,result);
    E->file_async.active=0;E->file_async.result=result;''')
    patch('pocket_async_file.c','    E->file_async.token++;E->storage_reads++;*value=E->file_async.token;', '''    E->file_async.start_insns=E->cpu->instret_live;
    E->file_async.ready_insns=E->cpu->instret_live+%du;
    E->file_async.start_flip=E->flips;E->file_async.delayed_polls=0;
    fprintf(stderr,"HLP_ASSET_IO async flip=%%llu slot=%%s offset=%%u bytes=%%u\\n",
        (unsigned long long)E->flips,E->slots[slot].name,a[1],a[3]);
    E->file_async.token++;E->storage_reads++;*value=E->file_async.token;'''%delay)
    patch('env.c','    if (f->kind != FDK_NV) { E->storage_reads++; E->storage_read_bytes += n; }','''    if(f->kind != FDK_NV){
        if(E->file_async.active){fatal(E,"synchronous archive read while DMA active");return -5;}
        fprintf(stderr,"HLP_ASSET_IO sync flip=%llu slot=%s offset=%llu bytes=%u\\n",
            (unsigned long long)E->flips,s->name,(unsigned long long)f->offset,n);
    }
    if (f->kind != FDK_NV) { E->storage_reads++; E->storage_read_bytes += n; }''')
    with (out/'build.log').open('w') as log:
        subprocess.run(['make','-C',str(out),'-j4'],stdout=log,stderr=subprocess.STDOUT,check=True)
    files=[p for p in out.iterdir() if p.is_file() and (p.suffix in ('.c','.h') or p.name=='Makefile')]
    report=dict(passed=True,delay_instructions=delay,physical_timings=False,
                qsim_sha256=sha(out/'qsim'),source_directory=str(source.relative_to(ROOT)),
                upstream_sha256=originals,source_sha256={p.name:sha(p) for p in files},
                builder_sha256=sha(Path(__file__).resolve()))
    (out/'verification.json').write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps(dict(delay_instructions=delay,qsim_sha256=report['qsim_sha256'])))


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source',type=Path,default=ROOT/'build/optimization-next-20261019/qsim-indexed')
    parser.add_argument('--out',type=Path,required=True)
    parser.add_argument('--delay-insns',type=int,default=0)
    args=parser.parse_args()
    if not 0<=args.delay_insns<=10000000:parser.error('delay must be between 0 and 10000000 instructions')
    build(args.source.resolve(),args.out.resolve(),args.delay_insns)
