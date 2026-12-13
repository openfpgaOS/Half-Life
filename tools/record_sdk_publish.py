#!/usr/bin/env python3
"""Verify and record the matched output of openfpgaCore's `make sdk DEST=...`."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import zlib

from bootstrap import ROOT, BASE_PINS, verify_runtime


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def record_pinned(core, qualification, sources):
    """Publish a timing-qualified pinned-core build with its pinned SDK kernel.

    The FPGA image, its SOF and the kernel/loader it was staged with replace the
    runtime/pocket set together; no firmware is rebuilt or mixed in."""
    kernel = sources['kernel']
    target = core / 'src/fpga/targets/pocket'
    reports = core / sources['quartus_output_dir']
    publish = {'os30.rbf_r': core / 'os30.rbf_r', 'ap_core.sof': reports / 'ap_core.sof',
               'os.bin': core / 'runtime/pocket/os.bin', 'loader.bin': core / 'runtime/pocket/loader.bin'}
    if sha(publish['os30.rbf_r']) != qualification['bitstream_sha256']:
        raise ValueError('Bitstream differs from the qualified FPGA')
    for name in ('os.bin', 'loader.bin'):
        if sha(publish[name]) != kernel['files'][name]:
            raise ValueError('Staged SDK kernel differs from its pin: ' + name)
    hardware = re.search(r"HW_CONTRACT_REV\s*=\s*32'd(\d+)",
                         (core / 'src/fpga/common/os30/axi_periph_slave.v').read_text())
    software = re.search(r'#define\s+OS_EXPECTED_HW_CONTRACT\s+(\d+)u',
                         (core / 'src/firmware/os/hal/regs.h').read_text())
    if not hardware or not software or hardware[1] != software[1]:
        raise ValueError('FPGA and kernel hardware-contract revisions differ')
    runtime = ROOT / 'runtime/pocket'
    for name, source in publish.items():
        (runtime / name).write_bytes(source.read_bytes())
    manifest = ROOT / 'runtime/MANIFEST'
    lines = [l for l in manifest.read_text().splitlines()
             if not any(l.endswith('./pocket/' + n) for n in publish)]
    lines += [f"{hashlib.md5((runtime / n).read_bytes()).hexdigest()}  ./pocket/{n}" for n in sorted(publish)]
    manifest.write_text('\n'.join(lines) + '\n')
    pins = {name: sha(runtime / name) for name in BASE_PINS}
    files = {str(p.relative_to(ROOT)): sha(p) for p in sorted((ROOT / 'src/sdk').rglob('*'))
             if p.is_file() and not p.is_symlink() and p.name != '.imported'}
    receipt = {'build_system': sources['build_system'],
               'core_project': str(core.relative_to(ROOT)) if core.is_relative_to(ROOT) else str(core),
               'core_source_receipt_sha256': qualification['source_receipt_sha256'],
               'core_commit': sources['core_commit'], 'core_patch_sha256': sources['core_patch_sha256'],
               'core_pin_sha256': sources['pin_sha256'],
               'cpu_source': sources.get('cpu_source'),
               'firmware_mif_sha256': sha(target / 'firmware.mif'),
               'kernel': kernel, 'hardware_contract': int(hardware[1]),
               'runtime': pins, 'fpga_qualification': qualification,
               'sdk_files': files, 'physical_pocket_verified': False}
    (ROOT / 'src/halflife/vendor/sdk-publish.json').write_text(json.dumps(receipt, indent=2) + '\n')
    verify_runtime()
    print(json.dumps({'runtime': pins, 'firmware_mif_sha256': receipt['firmware_mif_sha256']}, indent=2))


def record(core):
    qualification = json.loads((core / 'qualification.json').read_text())
    sources = json.loads((core / 'source-receipt.json').read_text())
    if sources.get('kernel'):
        if not all(qualification.get(k) for k in ('passed', 'timing_met', 'assembly_met', 'memory_init_met')):
            raise ValueError('Build and qualify the core before publishing it')
        if sha(core / 'source-receipt.json') != qualification['source_receipt_sha256']:
            raise ValueError('Core source receipt differs from qualification')
        for name, expected in sources['source_sha256'].items():
            if sha(core / name) != expected:
                raise ValueError('Core input changed since qualification: ' + name)
        return record_pinned(core, qualification, sources)
    if not all(qualification.get(k) for k in ('passed', 'timing_met', 'assembly_met', 'memory_init_met')):
        raise ValueError('Build and qualify the core before publishing its SDK')
    if sha(core / 'source-receipt.json') != qualification['source_receipt_sha256']:
        raise ValueError('Core source receipt differs from qualification')
    for name, expected in sources['source_sha256'].items():
        if sha(core / name) != expected:
            raise ValueError('Core input changed since qualification: ' + name)
    target = core / 'src/fpga/targets/pocket'
    firmware = core / 'src/firmware/os/bld/pocket'
    hardware = re.search(r"HW_CONTRACT_REV\s*=\s*32'd(\d+)",
                         (core / 'src/fpga/common/axi_periph_slave.v').read_text())
    software = re.search(r'#define\s+OS_EXPECTED_HW_CONTRACT\s+(\d+)u',
                         (core / 'src/firmware/os/hal/regs.h').read_text())
    if not hardware or not software or hardware[1] != software[1]:
        raise ValueError('FPGA and firmware hardware-contract revisions differ')
    os_image = (firmware / 'os.bin').read_bytes()
    if (os_image[-32:-28] != b'OABI' or os_image[-24:-20] != b'OSE2' or
            os_image[-8:-4] != b'OFC1' or
            zlib.crc32(os_image[:-8]) != int.from_bytes(os_image[-4:], 'little')):
        raise ValueError('Fresh OS image has invalid boot metadata or CRC')
    boot_abi = int.from_bytes(os_image[-28:-24], 'little')
    expected = {'os30.rbf_r': core / 'os30.rbf_r', 'os.bin': firmware / 'os.bin',
                'loader.bin': target / 'chip32/loader.bin'}
    pins = {name: sha(ROOT / 'runtime/pocket' / name) for name in BASE_PINS}
    for name, source in expected.items():
        if pins[name] != sha(source):
            raise ValueError('SDK publish did not export the freshly built ' + name)
    if pins['os30.rbf_r'] != qualification['bitstream_sha256']:
        raise ValueError('Published bitstream differs from qualified FPGA')
    for name in ('sdk.mk', 'app.ld', 'of_init.c', 'of_cxxabi.cpp'):
        if sha(ROOT / 'src/sdk' / name) != sha(core / 'src/firmware/api' / name):
            raise ValueError('SDK API was not published from the core: ' + name)
    for source in (core / 'src/firmware/api').rglob('*.h'):
        name = source.relative_to(core / 'src/firmware/api')
        if sha(ROOT / 'src/sdk/include' / name) != sha(source):
            raise ValueError('SDK header differs from core: ' + str(name))
    files = {str(p.relative_to(ROOT)): sha(p) for p in sorted((ROOT / 'src/sdk').rglob('*'))
             if p.is_file() and not p.is_symlink() and p.name != '.imported'}
    makefiles = {str(p.relative_to(ROOT)): sha(p) for p in (ROOT / 'src/halflife/fpga').glob('*')
                 if p.name == 'Makefile' or p.suffix == '.mk'}
    receipt = {'build_system': 'openfpgaCore make sdk TARGET=pocket VARIANT=os30',
               'core_project': str(core.relative_to(ROOT)),
               'core_source_receipt_sha256': qualification['source_receipt_sha256'],
               'core_makefile_sha256': sha(core / 'Makefile'),
               'pocket_makefile_sha256': sha(target / 'Makefile'),
               'firmware_makefile_sha256': sha(core / 'src/firmware/os/Makefile'),
               'application_makefiles': makefiles,
               'cpu_source': sources.get('cpu_source'),
               'firmware_mif_sha256': sha(target / 'firmware.mif'),
               'firmware_elf_sha256': sha(firmware / 'firmware.elf'),
               'boot_abi': f'0x{boot_abi:08x}',
               'hardware_contract': int(hardware[1]),
               'runtime': pins, 'fpga_qualification': qualification,
               'sdk_files': files, 'physical_pocket_verified': False}
    (ROOT / 'src/halflife/vendor/sdk-publish.json').write_text(json.dumps(receipt, indent=2) + '\n')
    (ROOT / 'src/halflife/vendor/reference.json').write_text(json.dumps({
        'reference': str(core), 'build_system': receipt['build_system'],
        'files': files, 'runtime': pins,
        'qualification': 'Fresh Makefile build; physical Pocket testing still required'}, indent=2) + '\n')
    (ROOT / 'src/halflife/.sdk-imported').write_text('make-sdk:' + receipt['core_source_receipt_sha256'] + '\n')
    verify_runtime()
    print(json.dumps({'runtime': pins, 'firmware_mif_sha256': receipt['firmware_mif_sha256']}, indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--core', type=Path, required=True)
    record(parser.parse_args().core.resolve())
