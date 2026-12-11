#!/usr/bin/env python3
"""Bind simulation fast paths and observed CPU stages to the shipping ELF."""
import json
import verify_render_work as checks
from measure_simulation_stages import compare


def main():
    checks.RUN = checks.ROOT/'build/simulation-20261020'
    checks.BASE = checks.ROOT/'build/geometry-20261020/final-measurements'
    checks.VERSION = '0.4.22-dev'
    checks.OUTPUT = checks.ROOT/'build/perf-simulation-work'
    checks.PERFORMANCE_ACCEPTANCE = dict(
        target_reduction_percent=1.0, targets=['lobby','reception'],
        maximum_regression_percent=0.5)
    checks.NATIVE_TOKENS += ('Visibility leaves: 150000 exact queries',
        'Physics iteration: 20000 exact callback sequences',
        'Entity clipping: 100000 exact traces and callback/error sequences',
        'Water queries: live moving/rotating entities')
    stages = checks.RUN/'final-stages'
    path = stages/'verification.json'
    observed = json.loads(path.read_text())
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
            if variant=='candidate':
                baseline = observed['measurements']['baseline'][case]
                assert result['physics_ticks'] == baseline['physics_ticks']
                changes[case] = 100*(result['cycles_per_frame']['SIM']/
                                    baseline['cycles_per_frame']['SIM']-1)
                assert changes[case] <= -1.0, (case,changes[case])
    checks.main()
    path = checks.OUTPUT/'verification.json'
    report = json.loads(path.read_text())
    report['simulation_stages'] = observed
    report['simulation_cycle_change_percent'] = changes
    for p in stages.rglob('*'):
        if p.is_file() and p.suffix in ('.json','.csv','.log'):
            report['input_sha256'][str(p.relative_to(checks.ROOT))] = checks.sha(p)
    path.write_text(json.dumps(report,indent=2)+'\n')
    print('SIM cycle changes:',json.dumps(changes,indent=2))


if __name__ == '__main__':
    main()
