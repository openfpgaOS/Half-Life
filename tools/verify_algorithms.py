#!/usr/bin/env python3
"""Bind the four algorithm replacements to exact replay and SIM evidence."""
import json
import verify_render_work as checks
from measure_simulation_stages import compare
from test_local_snapshot_demo import validate as validate_demo


def main():
    checks.RUN = checks.ROOT/'build/algorithms-20261021'
    checks.BASE = checks.ROOT/'build/simulation-20261020/final-measurements'
    checks.VERSION = '0.4.23-dev'
    checks.OUTPUT = checks.ROOT/'build/perf-algorithms'
    checks.PERFORMANCE_ACCEPTANCE = dict(
        target_reduction_percent=2.0, targets=['lobby','reception','industrial'],
        maximum_regression_percent=0.5)
    checks.NATIVE_TOKENS += (
        'Spatial BVH: 20000 exact ordered mutable queries',
        'Physics schedule: 20000 exact live deadline selections',
        'Scheduled physics: 10000 exact upstream callback sequences',
        'Generated stores: 10000 exact lvalue/RHS evaluations',
        'Algorithm bounds: oversized pools',
        'Local snapshots: 300000 exact wire quantization comparisons',
        'Local snapshots: 20000 exact merges',
        'World clusters: 20000 exact moving-view/PVS traversal comparisons')
    stages = checks.RUN/'final-stages'
    observed = json.loads((stages/'verification.json').read_text())
    assert observed['passed'] and not observed['physical_timings']
    assert observed['baseline_elf_sha256'] == checks.sha(checks.RUN/'baseline.elf')
    assert observed['candidate_elf_sha256'] == checks.sha(checks.ROOT/'build/halflife-gpu.elf')
    assert observed['qsim_sha256'] == checks.sha(stages/'qsim/qsim')
    for name, digest in observed['source_sha256'].items():
        assert checks.sha(stages/'qsim'/name) == digest
    changes = {}
    for variant, source in (('baseline',checks.BASE),
                            ('candidate',checks.RUN/'final-measurements')):
        for case, result in observed['measurements'][variant].items():
            assert result == compare(source/'hardware'/case,stages/variant/'hardware'/case)
            if variant == 'candidate':
                baseline = observed['measurements']['baseline'][case]
                assert result['physics_ticks'] == baseline['physics_ticks']
                changes[case] = 100*(result['cycles_per_frame']['SIM']/
                                    baseline['cycles_per_frame']['SIM']-1)
                assert changes[case] <= -1.0, (case,changes[case])
    demos = checks.RUN/'final-demo'
    demo = json.loads((demos/'verification.json').read_text())
    assert demo['passed'] and not demo['physical_pocket_verified']
    assert demo['elf_sha256'] == checks.sha(checks.ROOT/'build/halflife-gpu.elf')
    assert demo['qsim_sha256'] == checks.sha(checks.ROOT/'build/optimization-next-20261019/qsim-indexed/qsim')
    for name, digest in demo['source_sha256'].items():
        assert checks.sha(checks.ROOT/name) == digest
    for name, digest in demo['input_sha256'].items():
        assert checks.sha(demos/name) == digest
    assert demo['checks'] == validate_demo((demos/'roundtrip/console.log').read_text())
    summary = json.loads((demos/'roundtrip/summary.json').read_text())
    assert summary['elf_sha256'] == demo['elf_sha256'] and summary['stop_reason'] == 'guest exit(0)'
    assert not summary['memory_coherency']['hazards'] and not summary['memory_coherency']['hazards_worst_case']
    assert not summary['hardware_audio']['errors']
    checks.main()
    path = checks.OUTPUT/'verification.json'
    report = json.loads(path.read_text())
    report['simulation_stages'] = observed
    report['simulation_cycle_change_percent'] = changes
    report['demo_roundtrip'] = demo
    report['algorithms'] = {
        'spatial': 'Ordered actor/grounded bitsets; refitted BVH for general boxes, original scan on overflow.',
        'schedule': 'Ordered minimum-deadline tree with live store barriers and original physics callbacks.',
        'snapshot': 'Immutable loopback entity patches with exact original wire quantization; demo/network fallback.',
        'visibility': 'Compiled PVS traversal with exact-view event replay and original traversal on overflow.',
        'memory': 'Optional CPU metadata borrows existing CPU-arena holes without growing mappings or using renderer/save arenas.'}
    for p in stages.rglob('*'):
        if p.is_file() and p.suffix in ('.json','.csv','.log'):
            report['input_sha256'][str(p.relative_to(checks.ROOT))] = checks.sha(p)
    for p in [demos/'verification.json', *(demos/name for name in demo['input_sha256'])]:
        report['input_sha256'][str(p.relative_to(checks.ROOT))] = checks.sha(p)
    path.write_text(json.dumps(report,indent=2)+'\n')
    print('SIM cycle changes:',json.dumps(changes,indent=2))


if __name__ == '__main__':
    main()
