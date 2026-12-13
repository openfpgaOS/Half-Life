#!/usr/bin/env python3
"""Bind the indexed-model and CPU optimization release to its comparisons."""
import csv
import hashlib
import json
from pathlib import Path
import re
from measure_cpu_workloads import CASES,STEADY_CASES,states
from measure_fragment_sweep import measure

ROOT=Path(__file__).resolve().parents[1]
RUN=ROOT/'build/optimization-next-20261019'
OUT=ROOT/'build/perf-next-optimizations'
def sha(p):return hashlib.sha256(Path(p).read_bytes()).hexdigest()

def main():
    inputs={};elf_hash=sha(ROOT/'build/halflife-gpu.elf')
    def read(p):
        p=Path(p);inputs[str(p.relative_to(ROOT))]=sha(p)
        return json.loads(p.read_text())
    def checked(name,same_elf=True):
        result=read(RUN/name/'verification.json');assert result['passed'],name
        if same_elf:assert result['elf_sha256']==elf_hash,name
        for source,expected in result.get('source_sha256',{}).items():
            assert sha(ROOT/source)==expected,source
        return result
    current=checked('final-measurements')
    baseline=read(RUN/'baseline-indexed/verification.json')
    assert baseline['passed'] and baseline['elf_sha256']==sha(RUN/'baseline.elf')
    assert baseline['qsim_sha256']==current['qsim_sha256']
    checked('inline-control');checked('final-frame-textures')
    checkpoint=checked('final-checkpoint-compat')
    assert checkpoint['game_state_exact'] and checkpoint['audio_pcm_exact']
    # The new boot probe draws one additional triangle into private memory.
    # Presented images/depth stay exact. The startup probe is on frame 3,
    # before the saved game becomes active, and draws six private pixels.
    assert checkpoint['render_differences']==[dict(frame=3,fields=['gpu_pixels'])]
    for source,expected in checkpoint['nv_sha256'].items():
        assert sha(Path(checkpoint['input_checkpoint'])/source)==expected
    def workload(folder,name):
        p=RUN/folder/'hardware'/name;window=read(p/'window.json')
        assert window['prefix_exact'] and window['exclusive_sum_equals_frame_cycles']
        for source,expected in window['inputs'].items():assert sha(source)==expected,source
        summary=read(p/'full/summary.json')
        assert not summary['memory_coherency']['hazards'] and not summary['gpu_sync']['ring_overflows']
        assert not summary['hardware_audio']['errors']
        assert not any(summary['fast_textures'][k] for k in ('unsafe_switches','unsafe_uploads','unsafe_flushes'))
        return window,list(csv.DictReader((p/'full/frames.csv').open())),states(p/'full/console.log'),summary
    comparisons=[];controls=[]
    for name in CASES:
        a,fa,sa,aa=workload('baseline-indexed',name)
        b,fb,sb,ab=workload('final-measurements',name)
        assert sa and sa==sb and len(fa)==len(fb),name
        assert a['argv']==b['argv'] and a['frames']==b['frames']
        assert all(x['hash_px']==y['hash_px'] and x['hash_z']==y['hash_z'] for x,y in zip(fa,fb)),name
        assert [(i,int(y['gpu_pixels'])-int(x['gpu_pixels'])) for i,(x,y) in enumerate(zip(fa,fb))
                if x['gpu_pixels']!=y['gpu_pixels']]==[(3,6)],name
        assert aa['audio_pcm_fnv64']==ab['audio_pcm_fnv64'],name
        start=b['prefix_frames']
        words=[sum(int(f['gpu_cmd_words']) for f in rows[start:]) for rows in (fa,fb)]
        comparisons.append(dict(case=name,frames=b['frames'],game_states_exact=True,
            rgb_depth_exact=True,streamed_pcm_exact=True,baseline_mean_cycles=a['mean_cycles'],mean_cycles=b['mean_cycles'],
            cpu_cycle_change_percent=100*(b['mean_cycles']/a['mean_cycles']-1),
            cpu_command_word_change_percent=100*(words[1]/words[0]-1),
            baseline_storage=a['storage'],storage=b['storage'],top_cpu_functions=b['exclusive_profile'][:12]))
        if name not in STEADY_CASES:continue
        c,fc,sc,ac=workload('inline-control',name)
        assert c['elf_sha256']==b['elf_sha256']==elf_hash and sc==sb
        assert all(all(x[k]==y[k] for k in ('hash_px','hash_z','gpu_pixels')) for x,y in zip(fc,fb)),name
        assert ac['audio_pcm_fnv64']==ab['audio_pcm_fnv64'],name
        controls.append(dict(case=name,frames=len(fb),rgb_depth_pixels_pcm_exact=True,
            indexed_cpu_change_percent=100*(b['mean_cycles']/c['mean_cycles']-1),
            indexed_fetch=ab['indexed_fetch']))
    gameplay=[]
    for profile in ('indexed','wide'):
        name='final-'+profile;result=checked(name);raster=measure(RUN/name)
        assert raster['passed'] and result['map_sweep']['attempted']>=90
        if profile=='indexed':assert raster['indexed_fetch_verified'] and raster['geometry_fetch_verified']
        for entry in result['runs']:
            summary=read(RUN/name/entry['name']/'summary.json')
            assert not summary['hardware_audio']['errors'] and summary['hardware_audio']['max_active']<=8
            assert summary['heap_reserved_peak']<=summary['heap_size']
        gameplay.append(dict(profile=profile,runs=len(result['runs']),frames=raster['frames'],
            map_sweep=result['map_sweep'],zero_cpu_raster_fallback=True,indexed_fetch_verified=raster['indexed_fetch_verified']))
    fpga=read(ROOT/'build/halflife-indexed100-verification.json')
    assert fpga['build_completed'] and fpga['indexed_fetch']
    for test in fpga['rtl_tests'].values():
        assert sha(ROOT/test['receipt'])==test['sha256']
        rtl=read(ROOT/test['receipt']);assert rtl['passed']
        for source,expected in rtl['source_sha256'].items():assert sha(source)==expected,source
    native=(RUN/'host-tests.log').read_text()
    assert '\nOK\n' in native and 'Model packets:' in native and 'Pusher candidates:' in native
    assert 'Server bones:' in native and 'Dry audio:' in native
    deploy=(RUN/'deploy-tests.log').read_text();assert '\nOK\n' in deploy
    for name in ('host-tests.log','deploy-tests.log'):inputs[str((RUN/name).relative_to(ROOT))]=sha(RUN/name)
    sdk={}
    for name in ('Makefile','src/sdk/sdk.mk'):
        assert (ROOT/name).read_bytes()==(ROOT.parent/'openfpgaSDK'/name).read_bytes();sdk[name]=sha(ROOT/name)
    files=[ROOT/'README.md',ROOT/'dist/halflife/Cores/thinkelastic.halflife/core.json']
    for folder in ('src/halflife/platform','src/halflife/xash','src/halflife/fs','src/halflife/renderer/gpu','src/halflife','tools','src/halflife/tests'):
        files += [p for p in (ROOT/folder).rglob('*') if p.is_file() and '__pycache__' not in p.parts
            and not p.is_relative_to(ROOT / 'src/halflife/vendor')]
    report=dict(passed=True,version='0.4.15-dev',elf_sha256=elf_hash,
        baseline_elf_sha256=baseline['elf_sha256'],qsim_sha256=current['qsim_sha256'],
        source_sha256={str(p.relative_to(ROOT)):sha(p) for p in files},input_sha256=inputs,
        sdk_makefiles_unchanged=sdk,comparisons=comparisons,indexed_controls=controls,
        checkpoint_compatibility=checkpoint,checkpoint_images_exact=True,gameplay=gameplay,
        fpga_build=fpga,native_python_tests=int(re.search(r'Ran (\d+) tests',native)[1]),
        deployment_tests=int(re.search(r'Ran (\d+) tests',deploy)[1]),
        physical_pocket_verified=False,hardware_fps=None,
        limitations=['CPU model: real GPU, SD, kernel and SDRAM contention are not timed.',
            '100 MHz FPGA remains experimental; see its actual timing report.',
            'Sampled gameplay and checkpoints match; this is not a complete campaign playthrough.',
            'Simulation, AI, animation/skinning, visibility and narrow-phase collision still use the CPU.'])
    OUT.mkdir(parents=True,exist_ok=True);(OUT/'verification.json').write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps(dict(passed=True,elf_sha256=elf_hash,gameplay=gameplay,
        cpu_changes={r['case']:round(r['cpu_cycle_change_percent'],2) for r in comparisons}),indent=2))

if __name__=='__main__':main()
