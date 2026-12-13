#!/usr/bin/env python3
"""Bind the six-area performance update to its exact executable and evidence."""
import csv
import hashlib
import json
from pathlib import Path
from measure_cpu_workloads import states
from measure_fragment_sweep import measure
from measure_frame_window import window

ROOT=Path(__file__).resolve().parents[1]
RUN=ROOT/'build/remaining-20261020'
BASE=ROOT/'build/radical-20261019/qualified-measurements'
CASES=('reception','lobby','xen','combat','industrial','intro','grilles',
       'tram_e','save_late','save_reuse','reception_turn')
def sha(path):return hashlib.sha256(Path(path).read_bytes()).hexdigest()

def main():
    inputs={}
    elf=sha(ROOT/'build/halflife-gpu.elf');baseline=sha(RUN/'baseline.elf')
    def read(path):
        inputs[str(path.relative_to(ROOT))]=sha(path)
        return json.loads(path.read_text())
    def replay(path,expected):
        recorded=read(path/'window.json');actual=window(path)
        assert actual['elf_sha256']==recorded['elf_sha256']==expected
        assert actual['mean_cycles']==recorded['mean_cycles']
        assert actual['prefix_exact'] and actual['exclusive_sum_equals_frame_cycles']
        inputs.update(actual['inputs'])
        summary=read(path/'full/summary.json')
        assert summary['stop_reason']=='frame limit'
        assert not summary['hardware_audio']['errors']
        assert not summary['memory_coherency']['hazards']
        assert not summary['memory_coherency']['hazards_worst_case']
        assert not summary['gpu_sync']['ring_overflows']
        assert not any(summary['fast_textures'][k] for k in
            ('unsafe_switches','unsafe_uploads','unsafe_flushes'))
        console=path/'full/console.log'
        assert not any(t in console.read_text() for t in
            ('Host Error:','Xash Error:','HLP_ERROR','HLP_SAVE_ERROR'))
        frames=list(csv.DictReader((path/'full/frames.csv').open()))
        return actual,summary,states(console),frames
    comparisons=[]
    for case in CASES:
        a,sa,ga,fa=replay(BASE/'hardware'/case,baseline)
        b,sb,gb,fb=replay(RUN/'final-measurements/hardware'/case,elf)
        assert a['argv']==b['argv'] and a['frames']==b['frames'] and len(fa)==len(fb),case
        assert ga and ga==gb,case
        comparisons.append(dict(case=case,steady_frames=b['frames'],
            mean_cycles=b['mean_cycles'],baseline_mean_cycles=a['mean_cycles'],
            cpu_cycle_change_percent=100*(b['mean_cycles']/a['mean_cycles']-1),
            game_states_exact=True,
            frame_differences={k:sum(x[k]!=y[k] for x,y in zip(fa,fb)) for k in
                ('hash_px','hash_z','gpu_pixels','gpu_cmd_words')},
            streamed_audio_equal=sa['audio_pcm_fnv64']==sb['audio_pcm_fnv64'],
            hardware_audio=sb['hardware_audio'],baseline_hardware_audio=sa['hardware_audio'],
            storage=b['storage'],baseline_storage=a['storage']))
    assert all(c['cpu_cycle_change_percent']<0 for c in comparisons)
    gameplay=[]
    for profile in ('indexed','wide'):
        directory=RUN/('final-'+profile);receipt=read(directory/'verification.json')
        assert receipt['passed'] and receipt['elf_sha256']==elf
        assert receipt['map_sweep']['attempted']>=90 and not receipt['map_sweep']['failures']
        offload=measure(directory);assert offload['passed']
        if profile=='indexed':
            assert offload['indexed_fetch_verified'] and offload['geometry_fetch_verified']
        peak=0
        for run in receipt['runs']:
            summary=read(directory/run['name']/'summary.json')
            assert not summary['hardware_audio']['errors']
            assert summary['heap_reserved_peak']<=summary['heap_size']
            peak=max(peak,summary['heap_reserved_peak'])
        gameplay.append(dict(profile=profile,runs=len(receipt['runs']),
            frames=offload['frames'],map_sweep=receipt['map_sweep'],
            peak_reserved_heap=peak,zero_cpu_raster_fallback=True))
    textures=read(RUN/'final-frame-textures/verification.json')
    speech=read(RUN/'final-speech/verification.json')
    visual=read(RUN/'final-frame-review/verification.json')
    review=read(RUN/'final-frame-review/review.json')
    for report in (textures,speech,visual):
        assert report['passed'] and report['elf_sha256']==elf
    assert speech['game_states_exact'] and review['accepted']
    assert review['verification_sha256']==sha(RUN/'final-frame-review/verification.json')
    native=RUN/'native-tests.log';log=native.read_text();inputs[str(native.relative_to(ROOT))]=sha(native)
    assert 'Ran 49 tests' in log and '\nOK\n' in log
    for token in ('Entity deltas: 30000','Box rejection: 400000',
        'Sentence ranges: 1764','World lists:','Effect bounds:','Visual pose:',
        'Hardware audio:','GPU skin packets:'):
        assert token in log,token
    sdk={}
    for name in ('Makefile','src/sdk/sdk.mk'):
        assert (ROOT/name).read_bytes()==(ROOT.parent/'openfpgaSDK'/name).read_bytes()
        sdk[name]=sha(ROOT/name)
    files=[ROOT/'README.md',ROOT/'dist/halflife/Cores/thinkelastic.halflife/core.json']
    for directory in ('src/halflife/platform','src/halflife/xash','src/halflife/renderer/gpu','src/halflife','tools','src/halflife/tests'):
        files.extend(p for p in (ROOT/directory).rglob('*') if p.is_file() and '__pycache__' not in p.parts
            and not p.is_relative_to(ROOT / 'src/halflife/vendor'))
    report=dict(passed=True,version='0.4.18-dev',elf_sha256=elf,baseline_elf_sha256=baseline,
        qsim_sha256=sha(ROOT/'build/optimization-next-20261019/qsim-indexed/qsim'),
        source_sha256={str(p.relative_to(ROOT)):sha(p) for p in files},
        input_sha256=inputs,sdk_makefiles_unchanged=sdk,comparisons=comparisons,
        gameplay=gameplay,speech=speech,visual_review=review,
        physical_pocket_verified=False,hardware_fps=None,
        limitations=['CPU model excludes physical GPU/SD/SDRAM/kernel timing.',
            'Distant visual poses and fixed-point effect batches can change pixels.',
            'Hardware speech uses device cursors and interpolation; incompatible or uncached phrases use software.',
            'Collision/gameplay comparisons are not a complete campaign playthrough.',
            'Existing experimental 100 MHz FPGA and its timing limitations are unchanged.'])
    output=ROOT/'build/perf-remaining';output.mkdir(exist_ok=True)
    (output/'verification.json').write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps({c['case']:round(c['cpu_cycle_change_percent'],2) for c in comparisons},indent=2))
if __name__=='__main__':main()
