#!/usr/bin/env python3
"""Profile steady Pocket workloads against recorded exact-prefix controls.

CPU model estimates are not hardware FPS. Every candidate uses private NV
files and a frozen ELF. Controls must use the same observer and workloads.
"""
import argparse,concurrent.futures,csv,hashlib,json,shutil,subprocess
from pathlib import Path
from measure_frame_window import window
from simulate_game import scripted_data

ROOT=Path(__file__).resolve().parents[1]
CASES={
 'lobby':dict(nv='build/perf-lobby/pocket-nv-original',command='+load save000',frames=120,prefix=40),
 'intro':dict(command='+map c0a0',frames=300,prefix=40),
 'tram_e':dict(command='+map c0a0e',frames=180,prefix=40),
 'combat':dict(command='+sv_cheats 1 +map c1a0 +wait 40 +impulse 101 +wait 10 +weapon_9mmhandgun',
               controls='src/halflife/tests/gameplay/combat.input',frames=280,prefix=60),
 'industrial':dict(command='+map c2a5e',frames=120,prefix=40),
 'xen':dict(command='+map c4a3',frames=120,prefix=40),
 'grilles':dict(script='build/perf-lobby/grilles2.cfg',frames=140,prefix=60),
 'reception':dict(script='src/halflife/tests/gameplay/reception.cfg',frames=120,prefix=40),
 'reception_turn':dict(script='src/halflife/tests/gameplay/reception_turn.cfg',frames=220,prefix=40),
 'grunts':dict(script='src/halflife/tests/gameplay/grunts.cfg',frames=300,prefix=80),
}
# Fogged views for the material shader (GL fog returns on OS30_SHADER cores).
CASES.update({
 'underwater':dict(script='src/halflife/tests/gameplay/underwater.cfg',frames=120,prefix=40),
 'xen_water':dict(script='src/halflife/tests/gameplay/xen_water.cfg',frames=120,prefix=40),
 # Screen fades (env_fade): tint, fade out to black, grey and coloured modulate; and one under fog.
 'fade':dict(script='src/halflife/tests/gameplay/fade.cfg',frames=420,prefix=40),
 'fade_water':dict(script='src/halflife/tests/gameplay/fade_water.cfg',frames=160,prefix=40),
})
STEADY_CASES=list(CASES)
CASES.update({
 'save_late':dict(nv='build/perf-lobby/pocket-nv-original',script='src/halflife/tests/gameplay/save_late.cfg',frames=120,prefix=40),
 'save_reuse':dict(nv='build/perf-lobby/pocket-nv-original',script='src/halflife/tests/gameplay/save_reuse.cfg',frames=180,prefix=40),
})
def sha(p):return hashlib.sha256(Path(p).read_bytes()).hexdigest()
def rows(p):return list(csv.DictReader(p.open()))
def states(p):return [json.loads(s[10:]) for s in p.read_text().splitlines() if s.startswith('HLP_STATE ')]
# Fallbacks draw the same pixels, so memory pressure must be checked apart:
# the last HLP_MEM line may not show more failures, nor fewer GPU rigs or LOD
# bytes, than the control's (a starved level pool once cost c2a5e its LODs).
MEMORY_AT_MOST=('failures','map_failures','rig_refused','world_exhausted','topo_refused')
MEMORY_AT_LEAST=('rigs','lod_bytes')
def memory(p):
 lines=[s for s in p.read_text().splitlines() if s.startswith('HLP_MEM ')]
 if not lines:return {}
 fields=dict(t.split('=',1) for t in lines[-1].split()[1:] if '=' in t)
 return {k:int(fields[k]) for k in MEMORY_AT_MOST+MEMORY_AT_LEAST if k in fields}
def memory_regressions(new,old):
 bad=[k for k in MEMORY_AT_MOST if k in old and new.get(k,1<<62)>old[k]]
 bad+=[k for k in MEMORY_AT_LEAST if k in old and new.get(k,-1)<old[k]]
 return bad
def run(args,name,elf):
 cfg=CASES[name];folder=args.out/name;folder.mkdir()
 data=ROOT/'build/game-data'
 if cfg.get('script'):data=scripted_data(data,folder/'data',ROOT/cfg['script'])
 commands=[]
 for label,n in [('full',cfg['frames']),('prefix',cfg['prefix'])]:
  result=folder/label;result.mkdir();nv=folder/(label+'-nv')
  if cfg.get('nv'):shutil.copytree(ROOT/cfg['nv'],nv)
  else:nv.mkdir()
  command='-pocket-report 20 +host_framerate 0.1 +gl_pocket_profile 0 '+args.extra+cfg.get('command','+exec pocket-chapter.cfg')
  cmd=[str(args.qsim),str(elf),'--app',str(ROOT/'src/halflife/tests/engine.app'),'--data-dir',str(data),'--nv-dir',str(nv),
   '--out',str(result),'--args',command,'--clock-quantum','20000','--mem','strict','--seed-mem','197',
   '--gpu-sched','lazy','--frames',str(n),'--max-insns','15000000000','--ppm-every',str(args.ppm_every),'--profile','--quiet']
  if cfg.get('controls'):cmd+=['--input-script',str(ROOT/cfg['controls'])]
  commands.append(cmd)
  with (result/'runner.log').open('w') as log:subprocess.run(cmd,stdout=log,stderr=subprocess.STDOUT,check=True,timeout=300)
  s=json.loads((result/'summary.json').read_text())
  assert s['frames']==n and s['stop_reason']=='frame limit'
  assert all(s['fast_textures'][k]==0 for k in ('unsafe_switches','unsafe_uploads','unsafe_flushes'))
  c=(result/'console.log').read_text()
  assert not any(t in c for t in ('Host Error:','Xash Error:','HLP_ERROR','HLP_SAVE_ERROR'))
 w=window(folder);w.update(case=name,qsim_sha256=sha(args.qsim),commands=commands)
 steady=rows(folder/'full/frames.csv')[w['prefix_frames']:]
 w.update({'mean_'+k:sum(int(r[k]) for r in steady)/len(steady) for k in ('gpu_cmd_words','gpu_pixels','insns')})
 (folder/'window.json').write_text(json.dumps(w,indent=2)+'\n')
 if args.record_only:
  print(name,'recorded',round(w['mean_cycles']),'modeled cycles/frame',flush=True)
  return dict(passed=True,case=name,elf_sha256=w['elf_sha256'],qsim_sha256=w['qsim_sha256'],
              source_sha256=args.source_sha256,input_sha256=args.input_sha256)
 control=args.baseline/name;old=json.loads((control/'window.json').read_text())
 assert old['qsim_sha256']==w['qsim_sha256'] and old['argv']==w['argv']
 assert old['frames']==w['frames'] and old['prefix_frames']==w['prefix_frames']
 exact_states=states(folder/'full/console.log')==states(control/'full/console.log')
 pictures=[]
 for p in sorted((folder/'full/ppm').glob('*.ppm')):
  q=control/'full/ppm'/p.name
  pictures.append(dict(name=p.name,exact=p.read_bytes()==q.read_bytes(),sha256=sha(p),baseline_sha256=sha(q)))
 a,b=rows(folder/'full/frames.csv'),rows(control/'full/frames.csv')
 hashes={k:sum(x[k]!=y[k] for x,y in zip(a,b)) for k in ('hash_px','hash_z','gpu_pixels','gpu_cmd_words')}
 assert len(a)==len(b)
 new_summary=json.loads((folder/'full/summary.json').read_text())
 old_summary=json.loads((control/'full/summary.json').read_text())
 audio_exact=new_summary.get('audio_pcm_fnv64')==old_summary.get('audio_pcm_fnv64')
 new_memory,old_memory=memory(folder/'full/console.log'),memory(control/'full/console.log')
 memory_bad=memory_regressions(new_memory,old_memory)
 compared=('hash_px','hash_z','gpu_pixels') if args.allow_command_changes else tuple(hashes)
 result=dict(passed=exact_states and bool(pictures) and all(p['exact'] for p in pictures) and not memory_bad and
  not any(hashes[k] for k in compared) and audio_exact,case=name,frames=w['frames'],
  audio_pcm_exact=audio_exact if 'audio_pcm_fnv64' in new_summary else None,
  async_file_requests=new_summary.get('async_file_requests'),
  command_changes_allowed=args.allow_command_changes,
  mean_cycles=w['mean_cycles'],baseline_mean_cycles=old['mean_cycles'],
  cpu_cycle_change_percent=100*(w['mean_cycles']/old['mean_cycles']-1),
  game_states_exact=exact_states,captures=pictures,frame_counter_differences=hashes,
  memory=new_memory,baseline_memory=old_memory,memory_regressions=memory_bad,
  elf_sha256=w['elf_sha256'],baseline_elf_sha256=old['elf_sha256'],qsim_sha256=w['qsim_sha256'],
  storage=w['storage'],baseline_storage=old['storage'],memory_hazards=0,
  worst_frame_cycles=max(int(r['est_cycles']) for r in a[w['prefix_frames']:]),
  baseline_worst_frame_cycles=max(int(r['est_cycles']) for r in b[w['prefix_frames']:]),
  source_sha256=args.source_sha256,input_sha256=args.input_sha256)
 (folder/'comparison.json').write_text(json.dumps(result,indent=2)+'\n')
 print(name,f'{result["cpu_cycle_change_percent"]:+.2f}%', 'state',exact_states,'captures',all(p['exact'] for p in pictures),'frame differences',hashes,'memory',memory_bad or 'ok',flush=True)
 return result
def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--elf',type=Path,default=ROOT/'build/halflife-gpu.elf')
 p.add_argument('--qsim',type=Path,default=ROOT/'build/bottleneck-audit/qsim-resources/qsim')
 p.add_argument('--baseline',type=Path,default=ROOT/'build/bottleneck-audit/resources');p.add_argument('--out',type=Path,required=True)
 p.add_argument('--cases',nargs='+',choices=list(CASES),default=STEADY_CASES);p.add_argument('--jobs',type=int,default=2)
 p.add_argument('--record-only',action='store_true',help='record frozen controls without comparing a prior run')
 p.add_argument('--ppm-every',type=int,default=40,help='capture interval (frames)')
 p.add_argument('--extra',default='',help='console arguments put in front of each case (e.g. "+gl_pocket_shader 0 ")')
 p.add_argument('--allow-command-changes',action='store_true',help='allow command batching changes; every pixel/depth hash and pixel count must still match')
 args=p.parse_args();args.out=args.out.resolve();args.qsim=args.qsim.resolve();args.baseline=args.baseline.resolve()
 sources=[ROOT/'tools/build_xash.py',ROOT/'tools/measure_cpu_workloads.py']
 for directory in ('src/halflife/renderer/gpu','src/halflife/xash','src/halflife/fs','src/halflife/platform'):
  sources.extend(sorted((ROOT/directory).iterdir()))
 args.source_sha256={str(p.relative_to(ROOT)):sha(p) for p in sources if p.is_file()}
 inputs=[ROOT/'src/halflife/tests/engine.app',ROOT/'build/game-data/hlvalve.pak',ROOT/'build/game-data/extras.pak']
 for name in args.cases:
  cfg=CASES[name]
  inputs.extend(ROOT/cfg[k] for k in ('controls','script') if cfg.get(k))
  if cfg.get('nv'):inputs.extend(p for p in (ROOT/cfg['nv']).rglob('*') if p.is_file())
 args.input_sha256={str(p.relative_to(ROOT)):sha(p) for p in inputs}
 args.out.mkdir(parents=True,exist_ok=False);elf=args.out/'halflife.elf';shutil.copy2(args.elf,elf)
 with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:results=list(pool.map(lambda n:run(args,n,elf),args.cases))
 proof=dict(passed=all(r['passed'] for r in results),elf_sha256=sha(elf),qsim_sha256=sha(args.qsim),runs=results,
  record_only=args.record_only,
  physical_pocket_verified=False,hardware_fps=None,limitations=['CPU latency estimates; no physical GPU, SD or shared-memory timing.',
   'Fixed game steps and synthetic audio clock. Game-state samples, captures and every frame pixel hash are checked against controls.'])
 (args.out/'verification.json').write_text(json.dumps(proof,indent=2)+'\n')
 if not proof['passed']:raise SystemExit('Candidate changed sampled state, frames or GPU workload; inspect comparison.json')
if __name__=='__main__':main()
