#!/usr/bin/env python3
"""Test the exact retained Pocket mixer, then measure its sample-cycle budget."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

import core_profile

ROOT = Path(__file__).resolve().parents[1]


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--core', type=Path, required=True, help='staged core project (os30 sources)')
    parser.add_argument('--tests', type=Path, help='core test bench directory (default: the project\'s own)')
    parser.add_argument('--out', type=Path, default=ROOT / 'build/audio-offload-20261019/rtl')
    args = parser.parse_args()
    core, out = args.core.resolve(), args.out.resolve()
    # The mixer test bench must come from the same tree as the mixer: the /4
    # mix-down (API 0.9.1) changed both together.
    tests = (args.tests or (core / 'src/fpga/test' if (core / 'src/fpga/test').is_dir()
                            else ROOT.parent / 'openfpgaCore/src/fpga/test')).resolve()
    out.mkdir(parents=True, exist_ok=True)
    inputs = [tests / 'tb_audio_mixer.v', tests / 'tb_audio_mixer_main.cpp',
              core / 'src/fpga/common/os30/audio_mixer.v', core / 'src/fpga/common/sync_fifo.v',
              tests.parent / 'targets/mister/mister_audio_output.v']
    # The RTL itself must be the one recorded for the staged bitstream.
    if (core / 'source-receipt.json').is_file():
        receipt = json.loads((core / 'source-receipt.json').read_text())
        pins = receipt.get('source_sha256', receipt.get('files', {}))
        for path in inputs[2:4]:
            name = str(path.relative_to(core))
            assert pins[name] == sha(path), name
    for path in inputs:
        shutil.copyfile(path, out / path.name)
    sources = [out / p.name for p in inputs]
    # Pinned cores: build the mixer exactly as the Half-Life profile does
    # (its macros select e.g. the compact mixer, an include under targets/pocket).
    macros = []
    if core_profile.is_pinned(core):
        macros, _ = core_profile.macros(core)
        compact = core / 'src/fpga/targets/pocket/os30_audio_mixer_compact.vh'
        if compact.is_file():
            inputs.append(compact)
            shutil.copyfile(compact, out / compact.name)
    command = ['verilator', '--cc', '--exe', '--build', '-j', '4', '-Wno-fatal',
               '--top-module', 'tb_audio_mixer', '--Mdir', str(out / 'obj'), '-I' + str(out),
               *('-D' + m for m in macros), *(str(p) for p in sources)]
    with (out / 'build.log').open('w') as log:
        subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True)
    binary = out / 'obj/Vtb_audio_mixer'
    run = subprocess.run([str(binary)], capture_output=True, text=True)
    (out / 'run.log').write_text(run.stdout + run.stderr)
    run.check_returncode()
    perf = subprocess.run([str(binary), '--throughput'], capture_output=True, text=True, check=True)
    (out / 'throughput.csv').write_text(perf.stdout)
    rows = list(csv.DictReader(perf.stdout.splitlines()))
    (out / 'verification.json').write_text(json.dumps(dict(passed=True,
        source_sha256={str(p): sha(p) for p in inputs}, build_command=command,
        test_log_sha256=sha(out / 'run.log'), throughput_sha256=sha(out / 'throughput.csv'),
        samples=rows, physical_pocket_verified=False,
        limitations=['Fixed SDRAM delay sweep, not the full system arbiter or physical Pocket timing.']), indent=2) + '\n')
    print(run.stdout[-1600:])
    print(perf.stdout)


if __name__ == '__main__':
    main()
