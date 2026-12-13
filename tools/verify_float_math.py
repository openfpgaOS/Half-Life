#!/usr/bin/env python3
"""Bind float-math measurements and regression evidence to the shipping ELF."""
import csv
import hashlib
import json
from pathlib import Path
from measure_cpu_workloads import CASES, states
from measure_fragment_sweep import measure
from measure_frame_window import window

ROOT=Path(__file__).resolve().parents[1]
RUN=ROOT/'build/no-double-20261020'
BASE=ROOT/'build/remaining-20261020/final-measurements'


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def double_cost(folder,profile):
    with (folder/'full/profile.tsv').open() as stream:
        names={r['function'] for r in csv.DictReader(stream,delimiter='\t')
               if r['kind']=='softfloat' and 'df' in r['function'] and 'tf' not in r['function']}
    selected=[r for r in profile['exclusive_profile'] if r['function'] in names]
    return dict(cycles_per_frame=sum(r['self_cycles'] for r in selected)/profile['frames'],
                percent=sum(r['percent'] for r in selected),functions=selected)


def main():
    inputs={}
    elf=sha(ROOT/'build/halflife-gpu.elf')
    baseline=sha(RUN/'baseline.elf')
    assert baseline==sha(BASE/'halflife.elf')

    def read(path):
        inputs[str(path.relative_to(ROOT))]=sha(path)
        return json.loads(path.read_text())

    def replay(folder,expected):
        recorded=read(folder/'window.json')
        actual=window(folder)
        assert actual['elf_sha256']==recorded['elf_sha256']==expected
        assert actual['mean_cycles']==recorded['mean_cycles']
        assert actual['prefix_exact'] and actual['exclusive_sum_equals_frame_cycles']
        inputs.update(actual['inputs'])
        summary=read(folder/'full/summary.json')
        assert summary['stop_reason']=='frame limit'
        assert not summary['hardware_audio']['errors']
        assert not summary['memory_coherency']['hazards']
        assert not summary['memory_coherency']['hazards_worst_case']
        assert not summary['gpu_sync']['ring_overflows']
        assert not any(summary['fast_textures'][k] for k in
                       ('unsafe_switches','unsafe_uploads','unsafe_flushes'))
        console=folder/'full/console.log'
        assert not any(s in console.read_text() for s in
                       ('Host Error:','Xash Error:','HLP_ERROR','HLP_SAVE_ERROR'))
        with (folder/'full/frames.csv').open() as stream:
            frames=list(csv.DictReader(stream))
        return actual,summary,states(console),frames

    comparisons=[]
    for case in CASES:
        before=BASE/'hardware'/case
        after=RUN/'final-measurements/hardware'/case
        a,sa,ga,fa=replay(before,baseline)
        b,sb,gb,fb=replay(after,elf)
        assert a['argv']==b['argv'] and a['frames']==b['frames'] and len(fa)==len(fb),case
        assert ga and ga==gb,case
        differences={k:sum(x[k]!=y[k] for x,y in zip(fa,fb))
                     for k in ('hash_px','hash_z','gpu_pixels','gpu_cmd_words')}
        assert differences['hash_px']==0,(case,differences)
        da,db=double_cost(before,a),double_cost(after,b)
        kernels={r['function']:r['self_cycles'] for r in b['exclusive_profile']
                 if r['function'] in ('__sindf','__cosdf','__tandf','__sin','__cos','__tan','sqrt')}
        assert not kernels,(case,kernels)
        assert db['cycles_per_frame']<da['cycles_per_frame'] and b['mean_cycles']<a['mean_cycles']
        comparisons.append(dict(case=case,steady_frames=b['frames'],
            cpu_cycle_change_percent=100*(b['mean_cycles']/a['mean_cycles']-1),
            mean_cycles=b['mean_cycles'],baseline_mean_cycles=a['mean_cycles'],
            double_before=da,double_after=db,
            double_cycle_reduction_percent=100*(1-db['cycles_per_frame']/da['cycles_per_frame']),
            game_states_exact=True,frame_differences=differences,
            streamed_audio_equal=sa['audio_pcm_fnv64']==sb['audio_pcm_fnv64'],
            zero_double_trig_kernels=True,zero_double_square_root=True,
            hardware_audio=sb['hardware_audio'],storage=b['storage']))

    gameplay=[]
    for profile in ('indexed','wide'):
        directory=RUN/('final-'+profile)
        receipt=read(directory/'verification.json')
        assert receipt['passed'] and receipt['elf_sha256']==elf
        assert receipt['map_sweep']['attempted']>=103 and not receipt['map_sweep']['failures']
        offload=measure(directory)
        assert offload['passed']
        if profile=='indexed':
            assert offload['indexed_fetch_verified'] and offload['geometry_fetch_verified']
        peak=0
        for run in receipt['runs']:
            summary=read(directory/run['name']/'summary.json')
            assert not summary['hardware_audio']['errors']
            assert summary['heap_reserved_peak']<=summary['heap_size']
            peak=max(peak,summary['heap_reserved_peak'])
        gameplay.append(dict(profile=profile,runs=len(receipt['runs']),frames=offload['frames'],
            map_sweep=receipt['map_sweep'],peak_reserved_heap=peak,zero_cpu_raster_fallback=True))
    textures=read(RUN/'final-frame-textures/verification.json')
    speech=read(RUN/'final-speech/verification.json')
    for report in (textures,speech):
        assert report['passed'] and report['elf_sha256']==elf
    assert speech['game_states_exact']
    native=RUN/'native-tests.log'
    inputs[str(native.relative_to(ROOT))]=sha(native)
    log=native.read_text()
    assert 'Ran 49 tests' in log and '\nOK\n' in log and 'FAILED (' not in log
    for token in ('Float math: 4000002','Scalar math: 9000000','Entity deltas: 30000',
                  'Box rejection: 400000','Hardware audio:','GPU skin packets:'):
        assert token in log,token
    target=RUN/'rv32-math'
    target_summary=read(target/'summary.json')
    target_console=(target/'console.log').read_text()
    assert target_summary['stop_reason']=='guest exit(0)'
    assert 'RV32 float math: SDK FPU and original SDK double-libm comparisons passed' in target_console
    assert 'Scalar math: 36864' in target_console and 'Float math: 16386' in target_console
    assert target_summary['elf_sha256']==sha(RUN/'rv32-math-build/app.elf')
    inputs[str((target/'console.log').relative_to(ROOT))]=sha(target/'console.log')
    sdk={}
    for name in ('Makefile','src/sdk/sdk.mk'):
        assert (ROOT/name).read_bytes()==(ROOT.parent/'openfpgaSDK'/name).read_bytes()
        sdk[name]=sha(ROOT/name)
    files=[ROOT/'README.md',ROOT/'dist/halflife/Cores/thinkelastic.halflife/core.json']
    for directory in ('src/halflife/platform','src/halflife/xash','src/halflife/renderer/gpu','src/halflife','tools','src/halflife/tests'):
        files.extend(p for p in (ROOT/directory).rglob('*') if p.is_file() and '__pycache__' not in p.parts
            and not p.is_relative_to(ROOT / 'src/halflife/vendor'))
    report=dict(passed=True,version='0.4.19-dev',elf_sha256=elf,baseline_elf_sha256=baseline,
        qsim_sha256=sha(ROOT/'build/optimization-next-20261019/qsim-indexed/qsim'),
        source_sha256={str(p.relative_to(ROOT)):sha(p) for p in files},
        input_sha256=inputs,sdk_makefiles_unchanged=sdk,comparisons=comparisons,
        gameplay=gameplay,speech=speech,physical_pocket_verified=False,hardware_fps=None,
        limitations=[
            'CPU model excludes physical GPU, SD, SDRAM and kernel timing.',
            'Compensated float trig replaces simulation libm; it is bounded-error, not bit-identical math.',
            'Precise clocks, protocol full-range fallbacks, unusual audio and exceptional libm inputs retain doubles.',
            'Replay state and pixel equality do not establish a complete campaign playthrough.',
            'Existing experimental 100 MHz FPGA and its timing limitations are unchanged.'])
    output=ROOT/'build/perf-float-math'
    output.mkdir(exist_ok=True)
    (output/'verification.json').write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps({c['case']:dict(cpu_percent=round(c['cpu_cycle_change_percent'],2),
          remaining_double_percent=round(c['double_after']['percent'],3)) for c in comparisons},indent=2))


if __name__=='__main__':
    main()
