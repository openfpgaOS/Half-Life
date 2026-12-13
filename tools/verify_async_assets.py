#!/usr/bin/env python3
"""Bind cooperative SD lookahead to exact replays, delayed-DMA tests and map sweeps."""
import csv
import json
from pathlib import Path
import re

import verify_render_work as checks
from measure_cpu_workloads import CASES, states
from measure_frame_window import window
from test_local_snapshot_demo import validate as validate_demo

RUN=checks.ROOT/'build/async-assets-20261021'
BASE=checks.ROOT/'build/algorithms-20261021/final-measurements'
IO_CASES=('intro','combat','reception','industrial')


def audit_probe(name,delay):
    directory=RUN/name
    receipt=json.loads((directory/'verification.json').read_text())
    assert receipt['passed'] and receipt['delay_instructions']==delay and not receipt['physical_timings']
    assert receipt['qsim_sha256']==checks.sha(directory/'qsim')
    assert receipt['builder_sha256']==checks.sha(checks.ROOT/'tools/build_async_probe.py')
    for part,digest in receipt['source_sha256'].items():assert checks.sha(directory/part)==digest
    for part,digest in receipt['upstream_sha256'].items():
        assert checks.sha(checks.ROOT/receipt['source_directory']/part)==digest
    return receipt


def compare_replay(reference,observed,exact=True):
    a,b=(json.loads((p/'summary.json').read_text()) for p in (reference,observed))
    assert b['stop_reason']=='frame limit' and b['frames']==a['frames']
    assert not b['hardware_audio']['errors']
    assert not b['memory_coherency']['hazards'] and not b['memory_coherency']['hazards_worst_case']
    assert not any(b['fast_textures'][k] for k in ('unsafe_switches','unsafe_uploads','unsafe_flushes'))
    ga,gb=(states(p/'console.log') for p in (reference,observed))
    assert ga and ga==gb
    fa,fb=(list(csv.DictReader((p/'frames.csv').open())) for p in (reference,observed))
    assert len(fa)==len(fb)
    differences={key:sum(x[key]!=y[key] for x,y in zip(fa,fb))
                 for key in ('hash_px','hash_z','gpu_pixels','gpu_cmd_words')}
    audio=a['audio_pcm_fnv64']==b['audio_pcm_fnv64']
    if exact:assert not any(differences.values()) and audio,(reference,observed,differences,audio)
    return dict(game_states_exact=True,frame_differences=differences,streamed_audio_equal=audio)


def io_events(folder,case):
    events=[]
    text=(folder/'hardware'/case/'full/runner.log').read_text()
    for mode,flip,slot,offset,size in re.findall(
        r'HLP_ASSET_IO (sync|async) flip=(\d+) slot=(\S+) offset=(\d+) bytes=(\d+)',text):
        if slot!='hlvalve.pak' or not CASES[case]['prefix']<=int(flip)<CASES[case]['frames']:continue
        events.append(dict(mode=mode,flip=int(flip),offset=int(offset),bytes=int(size)))
    completed=[]
    for token,start,end,instructions,polls,result in re.findall(
        r'HLP_ASSET_DONE token=(\d+) start_flip=(\d+) flip=(\d+) instructions=(\d+) delayed_polls=(\d+) result=(-?\d+)',text):
        if not CASES[case]['prefix']<=int(start)<CASES[case]['frames']:continue
        assert int(result)==0
        completed.append(dict(token=int(token),start_flip=int(start),end_flip=int(end),
                              instructions=int(instructions),delayed_polls=int(polls)))
    counts={mode:dict(calls=sum(e['mode']==mode for e in events),
                      bytes=sum(e['bytes'] for e in events if e['mode']==mode))
            for mode in ('sync','async')}
    return dict(events=events,completed=completed,counts=counts)


def main():
    checks.RUN=RUN;checks.BASE=BASE;checks.VERSION='0.4.24-dev'
    checks.OUTPUT=checks.ROOT/'build/perf-async-assets'
    # Background bookkeeping/copying costs CPU instructions. The benefit is
    # fewer demand I/O stalls, which the ordinary CPU model does not time.
    checks.PERFORMANCE_ACCEPTANCE=dict(target_reduction_percent=0,targets=[],maximum_regression_percent=1.5)
    checks.NATIVE_TOKENS+=('Async asset warming: protected CRAM ownership',
                           'Async sentence hints: exact playback words',
                           'Speculative buffers: reclaim before malloc/realloc mapping growth')
    probes={'immediate':audit_probe('qsim-observer',0),'delayed':audit_probe('qsim-delay',250000)}
    observations={}
    for variant,source in (('baseline',BASE),('candidate',RUN/'final-measurements')):
        expected=checks.sha(source/'halflife.elf')
        immediate=RUN/f'final-{variant}-io';delayed=RUN/f'delayed-{variant}'
        for directory,probe in ((immediate,'immediate'),(delayed,'delayed')):
            receipt=json.loads((directory/'verification.json').read_text())
            assert receipt['passed'] and receipt['elf_sha256']==expected
            assert receipt['qsim_sha256']==probes[probe]['qsim_sha256']
        observations[variant]={}
        for case in IO_CASES:
            recorded=window(immediate/'hardware'/case)
            original=window(source/'hardware'/case)
            assert recorded['mean_cycles']==original['mean_cycles'] and recorded['argv']==original['argv']
            equality={};stress={}
            for run in ('full','prefix'):
                reference=source/'hardware'/case/run
                equality[run]=compare_replay(reference,immediate/'hardware'/case/run)
                stress[run]=compare_replay(reference,delayed/'hardware'/case/run)
            normal=io_events(immediate,case);slow=io_events(delayed,case)
            assert normal['events']==slow['events'],(variant,case)
            assert all(e['instructions']>=250000 for e in slow['completed'])
            observations[variant][case]=dict(normal=normal,delayed=slow,observer_equality=equality,delayed_equality=stress)
    before=after=0
    for case in IO_CASES:
        a=observations['baseline'][case]['normal']['counts']['sync']['calls']
        b=observations['candidate'][case]['normal']['counts']['sync']['calls']
        assert b<a,(case,a,b)
        before+=a;after+=b
    assert any(e['delayed_polls'] for case in IO_CASES for e in observations['candidate'][case]['delayed']['completed'])
    assert any(e['end_flip']>e['start_flip'] for case in IO_CASES for e in observations['candidate'][case]['delayed']['completed'])
    disabled=RUN/'disabled-control'
    control=json.loads((disabled/'verification.json').read_text())
    assert control['passed'] and control['elf_sha256']==checks.sha(checks.ROOT/'build/halflife-gpu.elf')
    assert control['qsim_sha256']==probes['immediate']['qsim_sha256']
    controls={}
    for case in ('intro','combat'):
        console=(disabled/'hardware'/case/'full/console.log').read_text()
        assert 'Unknown command "cl_pocket_async_assets"' not in console
        controls[case]={run:compare_replay(BASE/'hardware'/case/run,disabled/'hardware'/case/run)
                        for run in ('full','prefix')}
        controls[case]['io']=io_events(disabled,case)
        assert controls[case]['io']['counts']==observations['baseline'][case]['normal']['counts']
    demo_path=RUN/'final-demo'
    demo=json.loads((demo_path/'verification.json').read_text())
    assert demo['passed'] and demo['elf_sha256']==checks.sha(checks.ROOT/'build/halflife-gpu.elf')
    for name,digest in demo['input_sha256'].items():assert checks.sha(demo_path/name)==digest
    for name,digest in demo['source_sha256'].items():assert checks.sha(checks.ROOT/name)==digest
    assert demo['checks']==validate_demo((demo_path/'roundtrip/console.log').read_text())
    startup_path=RUN/'final-startup'
    startup=json.loads((startup_path/'verification.json').read_text())
    assert startup['passed'] and startup['elf_sha256']==checks.sha(checks.ROOT/'build/halflife-gpu.elf')
    for name,digest in startup['source_sha256'].items():assert checks.sha(checks.ROOT/name)==digest
    for name,digest in startup['input_sha256'].items():assert checks.sha(startup_path/name)==digest
    checks.main()
    path=checks.OUTPUT/'verification.json';report=json.loads(path.read_text())
    report.update(async_probes=probes,io_observations=observations,disabled_control=controls,
                  demo_roundtrip=demo,startup_chapters=startup,
                  synchronous_gameplay_reads=dict(baseline=before,candidate=after,cases=list(IO_CASES)),
                  bounds=dict(cpu_cache_bytes=262144,copy_bytes_per_frame=16384,staging_slots=4,simultaneous_dma=1))
    report['limitations']+=['Unexpected required reads and save writes still block.',
        'Decode, model parsing and texture upload retain existing demand consumers.',
        'Delayed completion is a functional instruction-count stress test, not an SD latency or FPS benchmark.']
    for p in (checks.ROOT/'src/halflife/fs').rglob('*'):
        if p.is_file():report['source_sha256'][str(p.relative_to(checks.ROOT))]=checks.sha(p)
    for folder in ('final-baseline-io','final-candidate-io','delayed-baseline','delayed-candidate','disabled-control','final-demo','final-startup','qsim-observer','qsim-delay'):
        for p in (RUN/folder).rglob('*'):
            if p.is_file() and p.suffix in ('.json','.csv','.log'):
                report['input_sha256'][str(p.relative_to(checks.ROOT))]=checks.sha(p)
    path.write_text(json.dumps(report,indent=2)+'\n')
    print(f'Gameplay synchronous reads in four replays: {before} -> {after}; no physical FPS claim')


if __name__=='__main__':main()
