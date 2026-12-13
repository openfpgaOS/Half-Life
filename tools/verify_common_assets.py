#!/usr/bin/env python3
"""Qualify common-effect lookahead against the frozen 0.4.24 build."""
import json
from pathlib import Path
import verify_render_work as checks
import verify_async_assets as async_checks
from measure_frame_window import window
from test_local_snapshot_demo import validate as validate_demo

ROOT=checks.ROOT
RUN=ROOT/'build/common-assets-20261021'
PREVIOUS=ROOT/'build/async-assets-20261021'
BASE=PREVIOUS/'final-measurements'


def main():
    elf=checks.sha(ROOT/'build/halflife-gpu.elf')
    assert elf==checks.sha(RUN/'candidate.elf')
    probes={kind:async_checks.audit_probe(name,delay) for kind,name,delay in (
        ('normal','qsim-observer',0),('delayed','qsim-delay',250000))}
    observations={}
    total_before=total_after=0
    for case in async_checks.IO_CASES:
        before=async_checks.io_events(PREVIOUS/'final-candidate-io',case)
        outcomes={}
        for kind,folder in (('normal','final-candidate-io'),('delayed','delayed-candidate')):
            directory=RUN/folder
            receipt=json.loads((directory/'verification.json').read_text())
            assert receipt['passed'] and receipt['elf_sha256']==elf
            assert receipt['qsim_sha256']==probes[kind]['qsim_sha256']
            equality={part:async_checks.compare_replay(
                BASE/'hardware'/case/part,directory/'hardware'/case/part) for part in ('full','prefix')}
            observed=async_checks.io_events(directory,case)
            assert observed['counts']['sync']==dict(calls=0,bytes=0),(kind,case,observed)
            if kind=='normal':
                a=window(directory/'hardware'/case)
                b=window(RUN/'final-measurements/hardware'/case)
                assert a['argv']==b['argv'] and a['mean_cycles']==b['mean_cycles']
            else:
                assert all(e['instructions']>=250000 for e in observed['completed'])
            outcomes[kind]=dict(observed=observed,equality=equality)
        assert outcomes['normal']['observed']['events']==outcomes['delayed']['observed']['events']
        total_before+=before['counts']['sync']['calls']
        total_after+=outcomes['normal']['observed']['counts']['sync']['calls']
        observations[case]=dict(baseline=before,**outcomes)
    assert total_before==4 and total_after==0
    disabled=RUN/'disabled-control'
    control=json.loads((disabled/'verification.json').read_text())
    assert control['passed'] and control['elf_sha256']==elf and control['qsim_sha256']==probes['normal']['qsim_sha256']
    controls={}
    for case in ('intro','combat'):
        old=PREVIOUS/'disabled-control'
        controls[case]={part:async_checks.compare_replay(old/'hardware'/case/part,disabled/'hardware'/case/part)
                        for part in ('full','prefix')}
        controls[case]['io']=async_checks.io_events(disabled,case)
        assert controls[case]['io']['counts']==async_checks.io_events(old,case)['counts']
    extra={}
    for name in ('final-startup','final-demo'):
        directory=RUN/name
        receipt=json.loads((directory/'verification.json').read_text())
        assert receipt['passed'] and receipt['elf_sha256']==elf
        for path,digest in receipt['source_sha256'].items():assert checks.sha(ROOT/path)==digest
        for path,digest in receipt['input_sha256'].items():assert checks.sha(directory/path)==digest
        extra[name]=receipt
    assert extra['final-demo']['checks']==validate_demo((RUN/'final-demo/roundtrip/console.log').read_text())
    checks.RUN=RUN;checks.BASE=BASE;checks.VERSION='0.4.25-dev'
    checks.OUTPUT=ROOT/'build/perf-common-assets'
    checks.PERFORMANCE_ACCEPTANCE=dict(target_reduction_percent=0,targets=[],maximum_regression_percent=1.5)
    checks.NATIVE_TOKENS+=('Common asset warming: nine ranges, reused 32 KiB archive page',
                          'Common asset ranges: PACK/WAD offsets',
                          'Common asset queue: once per level',
                          'Speculative buffers: reclaim before malloc/realloc mapping growth')
    checks.main()
    path=checks.OUTPUT/'verification.json';report=json.loads(path.read_text())
    report.update(io_observations=observations,async_probes=probes,disabled_control=controls,
                  startup_chapters=extra['final-startup'],demo_roundtrip=extra['final-demo'],
                  synchronous_gameplay_reads=dict(baseline=total_before,candidate=total_after,cases=list(observations)),
                  bounds=dict(raw_asset_bytes=262144,common_asset_bytes=32768,common_ranges=9,
                              common_data_buffer_added_bytes=0,archive_pages_during_common_lookahead=2,
                              archive_pages_otherwise=3,archive_cache_bytes=98304,
                              copy_bytes_per_frame=16384,simultaneous_dma=1))
    for p in (ROOT/'src/halflife/fs').rglob('*'):
        if p.is_file():report['source_sha256'][str(p.relative_to(ROOT))]=checks.sha(p)
    for folder in ('final-candidate-io','delayed-candidate','disabled-control','final-startup','final-demo'):
        for p in (RUN/folder).rglob('*'):
            if p.is_file() and p.suffix in ('.json','.csv','.log'):
                report['input_sha256'][str(p.relative_to(ROOT))]=checks.sha(p)
    report['limitations']+=['Zero synchronous gameplay reads is established only for the four recorded replay windows.',
        'Common preloads reuse an archive page; the remaining general archive cache has two pages until consumption/reset.',
        'Unexpected demand reads, unfinished transfers, level loading and saves can still block.']
    path.write_text(json.dumps(report,indent=2)+'\n')
    (RUN/'verification.json').write_text(path.read_text())
    print('Four replay windows: 4 -> 0 synchronous reads; exact graphics, state and PCM, including delayed DMA.')


if __name__=='__main__':main()
