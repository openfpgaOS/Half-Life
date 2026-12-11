#!/usr/bin/env python3
"""Model Pocket CRAM0 ownership across async reads and nonvolatile files.

The OS returns CRAM0 to the bridge when its last NV descriptor closes,
including read-only descriptors. Async completion and successful reads into
SDRAM restore CPU access. File services bypass guest MMIO while they own the
chip; guest loads/stores must fault if the bridge owns it.
"""
import argparse
import json
from pathlib import Path
import subprocess


def patch_cram_ownership(directory):
    def patch(name, before, after):
        path = directory / name
        source = path.read_text()
        if source.count(before) != 1:
            raise ValueError(f'Review CRAM ownership hook: {name}: {before}')
        path.write_text(source.replace(before, after))

    patch('env.h', '    uint8_t  *cram0;',
          '    unsigned cram_cpu, cram_nv_holds;\n    uint8_t  *cram0;')
    patch('env.c', '    f->kind = FDK_NV;',
          '    E->cram_nv_holds++; E->cram_cpu=1;\n    f->kind = FDK_NV;')
    patch('env.c', '    if (f->kind == FDK_NV && f->dirty) E->slots[f->slot].size = f->size;',
          '''    if (f->kind == FDK_NV) {
        if(f->dirty) E->slots[f->slot].size=f->size;
        if(E->cram_nv_holds) E->cram_nv_holds--;
        if(!E->cram_nv_holds) E->cram_cpu=0;
    }''')
    patch('env.c', '        E->fds[fd].in_use = 0;           /* no close side effects */',
          '        sys_close(E,fd); /* read-only NV close also releases CRAM0 */')
    patch('env.c', '    env_wrote(E, buf, n);\n    f->offset += n;',
          '    E->cram_cpu=1; /* completed read into CPU memory */\n    env_wrote(E, buf, n);\n    f->offset += n;')
    patch('env.c', '    memcpy(E->slots[f->slot].mem + f->offset, src, n);',
          '    E->cram_cpu=1; /* nested NV write reasserts CPU ownership */\n    memcpy(E->slots[f->slot].mem + f->offset, src, n);')
    for statement in ('        uint32_t v = 0;',
                      '        memcpy(E->cram0 + (addr - ENV_CRAM0_BASE), &val, size);'):
        patch('env.c', '    if (addr - ENV_CRAM0_BASE < ENV_CRAM0_SIZE) {\n' + statement,
              '''    if (addr - ENV_CRAM0_BASE < ENV_CRAM0_SIZE) {
        if(!E->cram_cpu || E->file_async.active){
            fprintf(stderr,"HLP_CRAM_FAULT pc=%08x addr=%08x flip=%llu pending=%d\\n",
                cpu->pc,addr,(unsigned long long)E->flips,E->file_async.active);
            return 1;
        }
''' + statement)
    patch('pocket_async_file.c', '    E->file_async.active=0;E->file_async.result=result;',
          '    E->cram_cpu=1;\n    E->file_async.active=0;E->file_async.result=result;')
    patch('pocket_async_file.c', '    E->file_async.slot=slot;E->file_async.offset=a[1];E->file_async.dest=a[2];',
          '    E->cram_cpu=0;\n    E->file_async.slot=slot;E->file_async.offset=a[1];E->file_async.dest=a[2];')


def main():
    from build_async_probe import ROOT, build, sha
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=ROOT/'build/optimization-next-20261019/qsim-indexed')
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--delay-insns', type=int, default=0)
    args = parser.parse_args()
    if not 0 <= args.delay_insns <= 10000000:
        parser.error('delay must be between 0 and 10000000 instructions')
    out = args.out.resolve()
    build(args.source.resolve(), out, args.delay_insns)
    patch_cram_ownership(out)
    cpu = out/'cpu_exec.h'
    source = cpu.read_text()
    before = 'op_HOOK: {\n    cpu->pc = e->pc;'
    assert source.count(before) == 1
    cpu.write_text(source.replace(before, 'op_HOOK: {\n    SYNC_LIVE();'))
    with (out/'ownership-build.log').open('w') as log:
        subprocess.run(['make', '-C', str(out), '-j4'], stdout=log, stderr=subprocess.STDOUT, check=True)
    report = json.loads((out/'verification.json').read_text())
    report.update(cram_ownership=True, qsim_sha256=sha(out/'qsim'),
                  ownership_builder_sha256=sha(Path(__file__)))
    report['source_sha256'] = {name: sha(out/name) for name in report['source_sha256']}
    (out/'verification.json').write_text(json.dumps(report, indent=2)+'\n')
    print('Pocket CRAM0 ownership model built:', out/'qsim')


if __name__ == '__main__':
    main()
