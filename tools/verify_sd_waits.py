#!/usr/bin/env python3
"""Qualify nonblocking late sound starts, including actual guest wait loops."""
import json
from pathlib import Path
import re
import verify_render_work as checks
from verify_async_assets import compare_replay, io_events, IO_CASES
from measure_cpu_workloads import CASES
from test_local_snapshot_demo import validate as validate_demo

ROOT=checks.ROOT
WORK=ROOT/'build/sd-waits-20261021'
RUN=WORK/'final'
BASE=ROOT/'build/common-assets-20261021/final-measurements'


def audit_probe(directory,elf,delay):
    report=json.loads((directory/'verification.json').read_text())
    assert report['passed'] and report['elf_sha256']==elf
    assert report['delay_instructions']==delay and not report['physical_timings']
    assert report['qsim_sha256']==checks.sha(directory/'qsim')
    assert report['builder_sha256']==checks.sha(ROOT/'tools/build_async_probe.py')
    assert report['wait_builder_sha256']==checks.sha(ROOT/'tools/build_sd_wait_probe.py')
    for name,digest in report['source_sha256'].items():assert checks.sha(directory/name)==digest
    for name,digest in report['upstream_sha256'].items():
        assert checks.sha(ROOT/report['source_directory']/name)==digest
    assert 'op_HOOK: {\n    SYNC_LIVE();' in (directory/'cpu_exec.h').read_text()
    return report


def wait_events(folder,case):
    text=(folder/'hardware'/case/'full/runner.log').read_text()
    events=[]
    for flip,token,left,caller in re.findall(
        r'HLP_SD_WAIT flip=(\d+) token=(\d+) remaining_insns=(\d+) caller=([0-9a-f]+)',text):
        if CASES[case]['prefix']<=int(flip)<CASES[case]['frames']:
            events.append(dict(flip=int(flip),token=int(token),unfinished_instructions=int(left),caller=caller))
    return dict(entries=events,unfinished_waits=sum(e['unfinished_instructions']>0 for e in events))


def main():
    elf=checks.sha(ROOT/'build/halflife-gpu.elf')
    assert elf==checks.sha(RUN/'candidate.elf')
    baseline=checks.sha(WORK/'baseline.elf')
    probes={
        'before':audit_probe(WORK/'probe-before-live',baseline,2000000),
        'delayed':audit_probe(RUN/'probe-delayed',elf,2000000),
        'long':audit_probe(RUN/'probe-long',elf,10000000),
    }
    observations={};before_count=after_count=0
    for case in IO_CASES:
        before=wait_events(WORK/'before-live',case)
        before_count+=before['unfinished_waits']
        outcomes={}
        for kind in ('delayed','long'):
            folder=RUN/kind
            receipt=json.loads((folder/'verification.json').read_text())
            assert receipt['passed'] and receipt['elf_sha256']==elf
            assert receipt['qsim_sha256']==probes[kind]['qsim_sha256']
            waits=wait_events(folder,case)
            io=io_events(folder,case)
            assert not waits['unfinished_waits'],(kind,case,waits)
            assert io['counts']['sync']==dict(calls=0,bytes=0),(kind,case,io)
            comparisons={part:compare_replay(BASE/'hardware'/case/part,
                folder/'hardware'/case/part,exact=False) for part in ('full','prefix')}
            # Deferral changes PCM/mouth timing, never the number of draw commands.
            assert all(not c['frame_differences']['gpu_cmd_words'] for c in comparisons.values())
            outcomes[kind]=dict(waits=waits,io=io,replay_comparisons=comparisons)
            if kind=='delayed':after_count+=waits['unfinished_waits']
        observations[case]=dict(before=before,**outcomes)
    assert before_count==16 and after_count==0,(before_count,after_count)
    controls={}
    for case in ('intro','combat'):
        controls[case]={part:compare_replay(RUN/'disabled-before/hardware'/case/part,
            RUN/'disabled-after/hardware'/case/part) for part in ('full','prefix')}
    extras={}
    for name in ('final-startup','final-demo'):
        folder=RUN/name;receipt=json.loads((folder/'verification.json').read_text())
        assert receipt['passed'] and receipt['elf_sha256']==elf
        for path,digest in receipt['source_sha256'].items():assert checks.sha(ROOT/path)==digest
        for path,digest in receipt['input_sha256'].items():assert checks.sha(folder/path)==digest
        extras[name]=receipt
    assert extras['final-demo']['checks']==validate_demo((RUN/'final-demo/roundtrip/console.log').read_text())
    checks.RUN=RUN;checks.BASE=BASE;checks.VERSION='0.4.26-dev'
    checks.OUTPUT=ROOT/'build/perf-sd-waits'
    # Accept at most 2% CPU-model overhead for keeping SD waits out of frames.
    # Graphics remain exact even in combat; only sound scheduling may differ.
    checks.PERFORMANCE_ACCEPTANCE=dict(target_reduction_percent=0,targets=[],maximum_regression_percent=2.0)
    checks.AUDIO_TIMING_CASES={'combat':0}
    checks.NATIVE_TOKENS+=('SD scheduling: retry busy once per tick',
                          'Deferred audio: nonblocking first sample',
                          'Common asset warming: nine ranges')
    checks.main()
    path=checks.OUTPUT/'verification.json';report=json.loads(path.read_text())
    report.update(wait_observations=observations,probes=probes,
                  unfinished_gameplay_waits=dict(baseline=before_count,candidate=after_count),
                  disabled_control=controls,startup_chapters=extras['final-startup'],
                  demo_roundtrip=extras['final-demo'],
                  bounds=dict(deferred_sound_starts=16,deferred_word_boundaries=16,fallback_after_frame_retries=60,
                              copy_bytes_per_frame=16384,raw_asset_bytes=262144,simultaneous_dma=1))
    for p in (ROOT/'src/halflife/fs').rglob('*'):
        if p.is_file():report['source_sha256'][str(p.relative_to(ROOT))]=checks.sha(p)
    for name in ('delayed','long','disabled-before','disabled-after','final-startup','final-demo'):
        for p in (RUN/name).rglob('*'):
            if p.is_file() and p.suffix in ('.json','.csv','.log'):
                report['input_sha256'][str(p.relative_to(ROOT))]=checks.sha(p)
    report['limitations']+=[
        'Wait reduction is measured only in four recorded gameplay windows with synthetic instruction delays.',
        'Uncached audio begins later; mouth animation follows playback. PCM/hardware audio timing can differ.',
        'Immediate-read replays require exact graphics; combat audio timing may change while awaiting a multi-chunk sentence word.',
        'Unexpected required assets, restored audio, full queues, errors, loads and saves can still block.',
        'Deferred starts fall back to the original loader after 60 unsuccessful frame retries; this is not a wall-time bound.']
    path.write_text(json.dumps(report,indent=2)+'\n')
    (RUN/'verification.json').write_text(path.read_text())
    print('Four delayed gameplay windows: 16 -> 0 unfinished DMA waits; 0 synchronous read calls.')


if __name__=='__main__':main()
