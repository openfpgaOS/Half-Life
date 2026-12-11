#!/usr/bin/env python3
"""Observe stage boundaries without guest timer reads or guest code changes.

The observer runs in a private qsim copy. Qualification requires its frame
cycles, pixels, depth, commands, state and PCM to match the uninstrumented run.
These are modeled CPU cycles, never physical Pocket timings.
"""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]

FIELDS = '''
    uint32_t hlp_mark_pc,hlp_audio_pc,hlp_physics_pc,hlp_physics_return;
    unsigned hlp_phase,hlp_valid,hlp_audio_depth;
    uint64_t hlp_previous,hlp_audio_start,hlp_audio_elapsed;
    uint64_t hlp_stage[4],hlp_stage_count[4];
    uint64_t hlp_physics_start,hlp_physics_cycles,hlp_physics_count;
'''

OBSERVER = r'''
/* Host-side observation only: never write a guest register or model counter. */
static inline void hlp_observe(qsim_cpu *c,uint32_t pc,uint32_t arg,uint64_t now)
{
    if(pc==c->hlp_physics_return&&c->hlp_physics_return){
        c->hlp_physics_cycles+=now-c->hlp_physics_start;
        c->hlp_physics_count++;c->hlp_physics_return=0;
    }
    if(pc==c->hlp_physics_pc&&c->hlp_physics_pc&&!c->hlp_physics_return){
        c->hlp_physics_start=now;c->hlp_physics_return=c->x[1];
    }
    if(pc==c->hlp_mark_pc&&c->hlp_mark_pc){
        if(arg==0){
            c->hlp_valid=1;c->hlp_phase=0;c->hlp_previous=now;
            c->hlp_audio_depth=0;c->hlp_audio_elapsed=0;
        }else if(c->hlp_valid&&arg>=1&&arg<=4&&c->hlp_phase==arg-1){
            uint64_t elapsed=now-c->hlp_previous;
            uint64_t audio=c->hlp_audio_elapsed;
            if(audio>elapsed)audio=elapsed;
            c->hlp_stage[arg-1]+=elapsed-(arg<4?audio:0);
            if(arg<4)c->hlp_stage[3]+=audio;
            c->hlp_stage_count[arg-1]++;
            c->hlp_phase=arg;c->hlp_previous=now;c->hlp_audio_elapsed=0;
        }
    }
    if(pc==c->hlp_audio_pc&&c->hlp_audio_pc&&c->hlp_valid&&c->hlp_phase<4){
        if(arg){if(!c->hlp_audio_depth++)c->hlp_audio_start=now;}
        else if(c->hlp_audio_depth&&!--c->hlp_audio_depth)
            c->hlp_audio_elapsed+=now-c->hlp_audio_start;
    }
}
'''


def replace(text, before, after):
    assert text.count(before) == 1, before
    return text.replace(before, after)


def build_observer(source, output):
    output.mkdir(parents=True, exist_ok=True)
    for path in source.iterdir():
        if path.is_file() and (path.suffix in ('.c', '.h') or path.name == 'Makefile'):
            shutil.copy2(path, output / path.name)
    path = output / 'cpu.h'
    path.write_text(replace(path.read_text(), '    int profiling;', FIELDS+'    int profiling;'))
    path = output / 'cpu.c'
    marker = 'static const uint8_t op_class_tab'
    path.write_text(replace(path.read_text(), marker, OBSERVER+'\n'+marker))
    path = output / 'cpu_exec.h'
    marker = '        size_t _i = (size_t)(e - arena); \\\n'
    path.write_text(replace(path.read_text(), marker,
        '        hlp_observe(cpu,e->pc,x[10],m->cyc); \\\n'+marker))
    path = output / 'main.c'
    marker = '            if (s->type != 2 || !is_softfloat(s->name)) continue;'
    init = '''            if(s->type==2){
                if(!strcmp(s->name,"HLP_ProfileMark"))E.cpu->hlp_mark_pc=s->addr;
                if(!strcmp(s->name,"HLP_ProfileAudio"))E.cpu->hlp_audio_pc=s->addr;
                if(!strcmp(s->name,"SV_Physics"))E.cpu->hlp_physics_pc=s->addr;
            }
'''
    text = replace(path.read_text(), marker, init+marker)
    marker = '    if (E.cpu->model) {\n        qsim_model *m = E.cpu->model;'
    report = r'''
    fprintf(js, ",\n  \"hlp_stages\": {\"cycles\":[%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 "],"
                "\"counts\":[%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 "],"
                "\"physics_cycles\":%" PRIu64 ",\"physics_count\":%" PRIu64 "}",
            E.cpu->hlp_stage[0],E.cpu->hlp_stage[1],E.cpu->hlp_stage[2],E.cpu->hlp_stage[3],
            E.cpu->hlp_stage_count[0],E.cpu->hlp_stage_count[1],E.cpu->hlp_stage_count[2],E.cpu->hlp_stage_count[3],
            E.cpu->hlp_physics_cycles,E.cpu->hlp_physics_count);
'''
    path.write_text(replace(text, marker, report+marker))
    with (output / 'build.log').open('w') as log:
        subprocess.run(['make', '-j4'], cwd=output, stdout=log, stderr=subprocess.STDOUT, check=True)
    return output / 'qsim'


def compare(original, observed):
    from measure_cpu_workloads import states
    recorded = [json.loads((p/'window.json').read_text()) for p in (original,observed)]
    elf = [hashlib.sha256((p.parents[1]/'halflife.elf').read_bytes()).hexdigest()
           for p in (original,observed)]
    assert elf[0] == elf[1] == recorded[0]['elf_sha256'] == recorded[1]['elf_sha256']
    assert recorded[0]['argv'] == recorded[1]['argv']
    for kind in ('full', 'prefix'):
        a, b = original/kind, observed/kind
        # Includes every modeled cycle/cache/branch count as well as pixels.
        assert list(csv.DictReader((a/'frames.csv').open())) == list(csv.DictReader((b/'frames.csv').open()))
        assert states(a/'console.log') == states(b/'console.log')
        sa, sb = [json.loads((p/'summary.json').read_text()) for p in (a, b)]
        assert sa['audio_pcm_fnv64'] == sb['audio_pcm_fnv64']
    full, prefix = [json.loads((observed/k/'summary.json').read_text())['hlp_stages']
                    for k in ('full', 'prefix')]
    counts = [a-b for a, b in zip(full['counts'], prefix['counts'])]
    assert min(counts)>0 and len(set(counts))==1, counts
    return dict(cycles_per_frame={n:(a-b)/counts[i] for i, (n, a, b) in enumerate(
        zip(('SIM','CL','DRAW','SND'), full['cycles'], prefix['cycles']))},
        physics_cycles_per_frame=(full['physics_cycles']-prefix['physics_cycles'])/counts[0],
        physics_ticks=full['physics_count']-prefix['physics_count'], stage_samples=counts,
        observer_does_not_change_replay=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=ROOT/'build/optimization-next-20261019/qsim-indexed')
    parser.add_argument('--baseline', type=Path, required=True, help='Original measurement directory')
    parser.add_argument('--candidate', type=Path, required=True, help='Candidate measurement directory')
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--cases', nargs='+', default=['reception','lobby','industrial','combat'])
    parser.add_argument('--jobs', type=int, default=4)
    args = parser.parse_args()
    out = args.out.resolve();qsim = build_observer(args.source.resolve(), out/'qsim')
    measured = {}
    for name, directory in (('baseline', args.baseline.resolve()), ('candidate', args.candidate.resolve())):
        dest = out/name
        subprocess.run([sys.executable, str(ROOT/'tools/measure_audio_offload.py'),
            '--elf', str(directory/'halflife.elf'), '--qsim', str(qsim), '--out', str(dest),
            '--variants', 'hardware', '--cases', *args.cases, '--jobs', str(args.jobs)], check=True)
        measured[name] = {case:compare(directory/'hardware'/case, dest/'hardware'/case) for case in args.cases}
    report = dict(passed=True, physical_timings=False, measurements=measured,
        qsim_sha256=hashlib.sha256(qsim.read_bytes()).hexdigest(),
        baseline_elf_sha256=hashlib.sha256((args.baseline/'halflife.elf').read_bytes()).hexdigest(),
        candidate_elf_sha256=hashlib.sha256((args.candidate/'halflife.elf').read_bytes()).hexdigest(),
        source_sha256={p.name:hashlib.sha256(p.read_bytes()).hexdigest()
                       for p in (out/'qsim').iterdir() if p.suffix in ('.c','.h')})
    (out/'verification.json').write_text(json.dumps(report, indent=2)+'\n')
    print(json.dumps({c: {s: round(100*(measured['candidate'][c]['cycles_per_frame'][s]/
               measured['baseline'][c]['cycles_per_frame'][s]-1), 2) for s in ('SIM','CL','DRAW','SND')}
               for c in args.cases}, indent=2))


if __name__ == '__main__':
    main()
