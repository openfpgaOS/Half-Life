#!/usr/bin/env python3
"""Exhaustively compare the production RTL blend functions with integer division."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess

ROOT=Path(__file__).resolve().parents[1]


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fragment-project",type=Path,help="staged core; uses its targets/pocket/pocket_fragment.vh")
    parser.add_argument("--header",type=Path)
    parser.add_argument("--out",type=Path,default=ROOT/"build/fragment-math-rtl")
    args=parser.parse_args()
    if args.header is None:
        if args.fragment_project is None:
            raise SystemExit("pass --fragment-project (a staged core such as build/sdk-os30-core) or --header")
        args.header=args.fragment_project/"src/fpga/targets/pocket/pocket_fragment.vh"
    header=args.header.resolve()
    text=header.read_text()
    decode=re.search(r"reg hlp_weight_legacy,.*?^end\n",text,re.M|re.S)
    if not decode:raise ValueError("review production weight registers")
    functions=[]
    def extract(name):
        match=re.search(r"^function (?:\[\d+:0\] )?"+name+r";.*?^endfunction\n",text,re.M|re.S)
        if not match:raise ValueError("review production function: "+name)
        functions.append(match[0])
        # Helpers the blend functions call (e.g. hlp_div_mul) come along.
        for helper in sorted(set(re.findall(r"\b(hlp_\w+)\s*\(",match[0]))-{name}):
            if re.search(r"^function (?:\[\d+:0\] )?"+helper+";",text,re.M) and not any(
                    re.search(r"^function (?:\[\d+:0\] )?"+helper+";",f,re.M) for f in functions):
                extract(helper)
    for name in ("hlp_blend_product","hlp_blend_finish"):
        if not any(re.search(r"^function \[\d+:0\] "+name+";",f,re.M) for f in functions):extract(name)
    output=args.out.resolve();output.mkdir(parents=True,exist_ok=True)
    (output/"verification.json").write_text('{"passed":false,"status":"running"}\n')
    source=output/"fragment_math.v"
    source.write_text("""`define INCLUDE_CB_SPLIT_MULT
module fragment_math(input clk,input [5:0] src,dst,input [7:0] alpha,
 input [2:0] mode,input green,output [5:0] color);
wire [2:0] hlp_blend_mode=mode;
wire [6:0] sp_a6=alpha==255?7'd64:{1'b0,alpha[7:2]};
wire [6:0] cb_inv_a6=7'd64-sp_a6;
"""+decode[0]+"\n".join(functions)+"""
wire [15:0] product=hlp_blend_product(src,dst,mode,alpha);
wire [12:0] normalized=hlp_blend_finish(product,green,mode);
assign color=mode==0?product[11:6]:normalized[11:6];
endmodule
""")
    driver=ROOT/"src/halflife/tests/fragment_math_rtl.cpp"
    command=["verilator","--cc","--exe","--build","-j","4","-Wno-fatal",
             "--top-module","fragment_math","--Mdir",str(output/"obj"),
             "-CFLAGS","-O2 -I"+str(ROOT/"src/halflife/renderer/gpu"),str(source),str(driver)]
    # Verilator reuses a generated makefile, which may name an old driver path.
    shutil.rmtree(output/"obj",ignore_errors=True)
    with (output/"build.log").open("w") as log:
        subprocess.run(command,stdout=log,stderr=subprocess.STDOUT,check=True)
    result=subprocess.run([str(output/"obj/Vfragment_math")],capture_output=True,text=True,check=True)
    (output/"run.log").write_text(result.stdout+result.stderr)
    pins={str(p):hashlib.sha256(p.read_bytes()).hexdigest() for p in
          (header,driver,source,ROOT/"src/halflife/renderer/gpu/pocket_fragment.h")}
    (output/"verification.json").write_text(json.dumps(dict(passed=True,source_sha256=pins,
        command=command,result=result.stdout.strip()),indent=2)+"\n")
    print(result.stdout,end="")


if __name__=="__main__":main()
