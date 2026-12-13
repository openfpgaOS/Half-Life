#!/usr/bin/env python3
"""Exercise the ordered SDRAM fan fetch with independent golden packets."""
import argparse
import hashlib
import json
from pathlib import Path
import random
import subprocess

ROOT=Path(__file__).resolve().parents[1]
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--project',type=Path)
    p.add_argument('--out',type=Path,default=ROOT/'build/geometry-fetch-rtl')
    a=p.parse_args();out=a.out.resolve();out.mkdir(parents=True,exist_ok=True)
    (out/'verification.json').write_text('{"passed":false}\n')
    # The fetch unit is part of the pinned openfpgaCore Half-Life profile
    # (targets/pocket/pocket_geometry_fetch.vh); legacy projects kept a .v.
    if not a.project:
        raise SystemExit('pass --project <staged core>; the RTL lives in openfpgaCore')
    project=a.project.resolve()
    rtl=project/'src/fpga/targets/pocket/pocket_geometry_fetch.vh'
    if not rtl.is_file():rtl=rtl.with_suffix('.v')
    receipt=project/'source-receipt.json'
    if receipt.is_file():
        receipt=json.loads(receipt.read_text())
        assert receipt['source_sha256'][str(rtl.relative_to(project))]==sha(rtl)
    rng=random.Random(197);memory=[rng.getrandbits(32) for _ in range(8192)]
    source=[];expected=[]
    for i in range(1000):
        # Include fetch-looking words inside unrelated command payloads.
        if i%3==0:
            payload=[0x5f000002]+[rng.getrandbits(32) for _ in range(i%11)]
            packet=[0x4a000000|len(payload)]+payload
            source+=packet;expected+=packet
        count=3+i%30;cull=i%3
        word=rng.randrange(len(memory)-192)
        source+=[0x5f000002,word*4,count|(cull<<6)]
        expected+=[0x5d000000|count*6]+memory[word:word+count*6]
        for j in range(1,count-1):expected+=[0x5b000001,(j<<5)|((j+1)<<10)|(cull<<15)]
        # Ordered lists, including maximum length and headers that resemble
        # fetch commands: DMA data must pass through without recursion.
        count=1+i%1024
        if i==999:count=1024
        word=rng.randrange(len(memory)-count)
        source+=[0x65000002,word*4,count]
        expected+=memory[word:word+count]
    assert len(source)>4096 and len(expected)>4096
    for name,values in (('source',source),('expected',expected),('memory',memory)):
        (out/(name+'.hex')).write_text(''.join(f'{v:08x}\n' for v in values))
    (out/'sizes.vh').write_text(f'localparam SOURCE={len(source)},EXPECTED={len(expected)};\n')
    tb=ROOT/'src/halflife/tests/geometry_fetch_tb.sv'
    command=['verilator','--binary','--timing','--assert','-Wno-fatal','--top-module','tb',
             '-I'+str(out),'--Mdir',str(out/'obj'),str(tb),str(rtl)]
    with (out/'build.log').open('w') as log:subprocess.run(command,stdout=log,stderr=subprocess.STDOUT,check=True)
    with (out/'run.log').open('w') as log:subprocess.run([str(out/'obj/Vtb')],cwd=out,stdout=log,stderr=subprocess.STDOUT,check=True,timeout=120)
    inputs=[Path(__file__).resolve(),rtl,tb]
    fixtures=[out/n for n in ('source.hex','expected.hex','memory.hex','sizes.vh')]
    report=dict(passed=True,source_sha256={str(f):sha(f) for f in inputs},
                fixture_sha256={f.name:sha(f) for f in fixtures},command=command,
                input_words=len(source),output_words=len(expected),fans=1000,indexed_lists=1000,
                log_sha256=sha(out/'run.log'),physical_pocket_verified=False)
    (out/'verification.json').write_text(json.dumps(report,indent=2)+'\n')
    print((out/'run.log').read_text())

if __name__=='__main__':main()
