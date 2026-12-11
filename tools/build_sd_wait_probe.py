#!/usr/bin/env python3
"""Observe actual guest DMA waits without modifying its executable or timing.

Instruction delays stress ordering; they do not model a physical SD card.
The older async probe only counted synchronous system calls, which misses
spinning inside an asynchronous consumer. Bind this observer to one ELF.
"""
import argparse
import json
from pathlib import Path
import subprocess
from build_async_probe import ROOT, build, sha


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--elf', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--delay-insns', type=int, default=10000000)
    args = parser.parse_args()
    if not 0 <= args.delay_insns <= 100000000:
        parser.error('delay must be between 0 and 100000000 instructions')
    elf, out = args.elf.resolve(), args.out.resolve()
    symbols = {}
    for line in subprocess.check_output(['riscv64-elf-nm', str(elf)], text=True).splitlines():
        fields = line.split()
        if len(fields) == 3:
            symbols[fields[2]] = int(fields[0], 16)
    wait = [v for k, v in symbols.items() if k == 'prefetch_wait' or k.startswith('prefetch_wait.')]
    assert len(wait) == 1, wait
    load = symbols['hlp_filesystem_FS_LoadFile']
    build(ROOT/'build/optimization-next-20261019/qsim-indexed', out, args.delay_insns)

    def patch(name, before, after):
        p = out/name
        s = p.read_text()
        assert s.count(before) == 1, (name, before)
        p.write_text(s.replace(before, after))

    patch('cpu.c', '#define likely(x)', '''#include "env.h"
/* Observation only: no guest registers, memory, clocks or counters change. */
static void sd_wait_trace(qsim_cpu *cpu, uint32_t pc, uint64_t instructions)
{
    qenv *E=cpu->env.ctx;
    if(pc==WAIT_PC){
        uint64_t left=E->file_async.active && E->file_async.ready_insns>instructions
            ? E->file_async.ready_insns-instructions : 0;
        fprintf(stderr,"HLP_SD_WAIT flip=%llu token=%u remaining_insns=%llu caller=%08x\\n",
            (unsigned long long)E->flips,E->file_async.token,
            (unsigned long long)left,cpu->x[1]);
    }else if(E->flips>=10){
        const char *name=(const char *)qsim_mem_ptr(cpu,cpu->x[10],256);
        fprintf(stderr,"HLP_SD_ASSET flip=%llu name=%.255s\\n",
            (unsigned long long)E->flips,name?name:"?");
    }
}
#define likely(x)'''.replace('WAIT_PC', f'0x{wait[0]:08x}u'))
    before = '#define DISPATCH() do { if (unlikely(--budget < 0)) goto out_budget; goto *tbl[e->h]; } while (0)'
    after = ('#define DISPATCH() do { if (unlikely(--budget < 0)) goto out_budget; '
             f'if(unlikely(e->pc==0x{wait[0]:08x}u || e->pc==0x{load:08x}u) && e->h!=QOP_DECODE) '
             'sd_wait_trace(cpu,e->pc,cpu->instret+(uint64_t)(budget0-budget)); '
             'goto *tbl[e->h]; } while (0)')
    patch('cpu_exec.h', before, after)
    # Service hooks must see progress inside a polling loop, even when it
    # performs no MMIO/CSR access. Otherwise the delay lasts a whole CPU batch.
    patch('cpu_exec.h', 'op_HOOK: {\n    cpu->pc = e->pc;',
          'op_HOOK: {\n    SYNC_LIVE();')
    with (out/'wait-build.log').open('w') as log:
        subprocess.run(['make', '-C', str(out), '-j4'], stdout=log, stderr=subprocess.STDOUT, check=True)
    report = json.loads((out/'verification.json').read_text())
    report.update(elf_sha256=sha(elf), qsim_sha256=sha(out/'qsim'),
                  wait_pc=wait[0], load_pc=load, wait_builder_sha256=sha(Path(__file__)))
    report['source_sha256'] = {name: sha(out/name) for name in report['source_sha256']}
    (out/'verification.json').write_text(json.dumps(report, indent=2)+'\n')
    print(json.dumps(dict(elf_sha256=report['elf_sha256'], wait_pc=wait[0],
                         delay_instructions=args.delay_insns)))


if __name__ == '__main__':
    main()
