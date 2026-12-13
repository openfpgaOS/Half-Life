#!/usr/bin/env python3
"""Bind an experimental Makefile FPGA build to its matching RTL test receipts."""
import argparse
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--project', type=Path, required=True)
    parser.add_argument('--rtl', action='append', required=True, metavar='NAME=RECEIPT')
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    project = args.project.resolve()
    experiment = json.loads((project / 'experimental.json').read_text())
    sources = json.loads((project / 'source-receipt.json').read_text())
    assert experiment['assembly_met'] and experiment['memory_init_met']
    assert 'Fitter Status : Successful' in experiment['fit_summary']
    assert sha(project / 'source-receipt.json') == experiment['source_receipt_sha256']
    assert sha(project / 'qualification.json') == experiment['qualification_sha256']
    assert sha(project / experiment['artifact']) == experiment['bitstream_sha256']
    for name, expected in sources['source_sha256'].items():
        assert sha(project / name) == expected, name
    tests = {}
    part = 'src/fpga/targets/pocket/pocket_geometry_fetch.vh'
    if not (project/part).is_file():part = part[:-1]
    indexed_fetch=sources.get('geometry_fetch',False) and "32'h65000002" in (project/part).read_text()
    kernel = sources.get('kernel')
    for item in args.rtl:
        name, path = item.split('=', 1)
        assert Path(name).name == name and name not in tests
        path = Path(path).resolve()
        receipt = json.loads(path.read_text())
        assert receipt['passed'], name
        for source, expected in receipt['source_sha256'].items():
            assert sha(source) == expected, source
            if '/src/fpga/' in source:
                relative = 'src/fpga/' + source.split('/src/fpga/', 1)[1]
                if relative in sources['source_sha256']:
                    assert sources['source_sha256'][relative] == expected, relative
        tests[name] = dict(passed=True, receipt=str(path.relative_to(ROOT)), sha256=sha(path))
    if sources.get('geometry_fetch'):
        assert {'geometry-fetch-rtl', 'gpu-fetch-rtl'} <= tests.keys()
        for name in ('geometry-fetch-rtl', 'gpu-fetch-rtl'):
            receipt = json.loads((ROOT / tests[name]['receipt']).read_text())
            assert receipt['source_sha256'][str(project / part)] == sources['source_sha256'][part]
        if indexed_fetch:
            receipt=json.loads((ROOT/tests['geometry-fetch-rtl']['receipt']).read_text())
            assert receipt.get('indexed_lists',0)>=1000
            log=(ROOT/tests['gpu-fetch-rtl']['receipt']).parent/'run.log'
            assert '_fetch_2' in log.read_text() and 'failed=0' in log.read_text()
    pins = {}
    if kernel:
        # One pinned source: the receipt must come from the current pin.
        pin = ROOT / 'src/halflife/vendor/core-pin.json'
        assert sources['pin_sha256'] == sha(pin), 'core pin changed since staging'
        pins['src/halflife/vendor/core-pin.json'] = sha(pin)
        patch = json.loads(pin.read_text()).get('patch')
        if patch:
            assert sha(ROOT / patch['path']) == patch['sha256'] == sources['core_patch_sha256']
            pins[patch['path']] = patch['sha256']
    for path, original in () if kernel else ((ROOT / 'Makefile', ROOT.parent / 'openfpgaSDK/Makefile'),
                           (ROOT / 'src/sdk/sdk.mk', ROOT.parent / 'openfpgaSDK/src/sdk/sdk.mk'),
                           (project / 'Makefile', ROOT.parent / 'openfpgaCore/Makefile'),
                           (project / 'src/fpga/targets/pocket/Makefile',
                            ROOT.parent / 'openfpgaCore/src/fpga/targets/pocket/Makefile')):
        assert sha(path) == sha(original), path
        pins[str(path.relative_to(ROOT))] = sha(path)
    result = dict(build_completed=True, cpu_gpu_clock_mhz=experiment['cpu_gpu_clock_mhz'],
        indexed_fetch=indexed_fetch,
        cpu_gpu_fmax_mhz=experiment['cpu_gpu_fmax_mhz'],
        timing_target_mhz=experiment['timing_target_mhz'],
        same_clock_fmax_target_met=experiment['same_clock_fmax_target_met'],
        timing_closed_at_100mhz=experiment['timing_met'],
        worst_setup_slack_ns=experiment['worst_slack_ns'],
        worst_hold_slack_ns=experiment['worst_hold_slack_ns'],
        artifact=str((project / experiment['artifact']).relative_to(ROOT)),
        bitstream_sha256=experiment['bitstream_sha256'],
        experiment_receipt_sha256=sha(project / 'experimental.json'),
        qualification_sha256=sha(project / 'qualification.json'),
        source_receipt_sha256=sha(project / 'source-receipt.json'),
        makefiles_unchanged=pins, rtl_tests=tests,
        os_sha256=sha(project / ('runtime/pocket/os.bin' if kernel else 'src/firmware/os/bld/pocket/os.bin')),
        loader_sha256=sha(project / ('runtime/pocket/loader.bin' if kernel else 'src/fpga/targets/pocket/chip32/loader.bin')),
        kernel_api_version=kernel['api_version'] if kernel else None,
        physical_pocket_verified=False, physical_fps=None)
    for name, key in (('os.bin', 'os_sha256'), ('loader.bin', 'loader_sha256')):
        # Pinned cores pair with the pinned SDK kernel, not the current runtime.
        expected = kernel['files'][name] if kernel else sha(ROOT / 'runtime/pocket' / name)
        assert result[key] == expected, name
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(result, indent=2) + '\n')
    print(f"Verified FPGA build: {args.out}; Fmax {result['cpu_gpu_fmax_mhz']} MHz")


if __name__ == '__main__':
    main()
