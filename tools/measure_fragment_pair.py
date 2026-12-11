#!/usr/bin/env python3
"""Verify and measure matched qsim runs with fragment offload disabled/enabled.

This consumes existing full qsim outputs; it never represents CPU cost as FPS.
The argv, input hashes, exact sample frames and pixel differences are retained.
"""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import statistics

from benchmark_renderer import compare_pixels


def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--control",type=Path,required=True)
    parser.add_argument("--enabled",type=Path,required=True)
    parser.add_argument("--first",type=int,required=True)
    parser.add_argument("--last",type=int,required=True)
    parser.add_argument("--out",type=Path,required=True)
    args=parser.parse_args()
    result={"passed":False,"hardware_fps":None,"runs":{},"pixel_comparison":{},
        "limitations":["OS25 CPU cost model for an OS30 target; GPU latency and memory contention are not modeled",
            "RGB565 arithmetic and perspective approximation differ from the CPU rasterizer",
            "Stationary scene, not a complete campaign or a physical Pocket test"]}
    args.out.parent.mkdir(parents=True,exist_ok=True)
    args.out.write_text(json.dumps(result,indent=2)+"\n")
    states=[];summaries=[]
    for label,path,value in (("control",args.control,"0"),("enabled",args.enabled,"1")):
        s=json.loads((path/"summary.json").read_text());summaries.append(s)
        c=(path/"console.log").read_text();argv=s["argv"]
        assert argv[argv.index("+gl_pocket_fragment")+1]==value
        assert "Unknown command \"gl_pocket_fragment\"" not in c
        assert s["stop_reason"]=="guest exit(0)" and "HLP_ENGINE_EXIT code=0" in c
        assert s["memory_coherency"]["hazards"]==s["memory_coherency"]["hazards_worst_case"]==s["gpu_sync"]["ring_overflows"]==0
        assert not any(t in c for t in ("Host Error:","Xash Error:","HLP_ERROR"))
        states.append([json.loads(l[10:]) for l in c.splitlines() if l.startswith("HLP_STATE ")])
        rows=[r for r in csv.DictReader((path/"frames.csv").open()) if args.first<=int(r["host_framecount"])<=args.last]
        assert len(rows)==args.last-args.first+1
        result["runs"][label]={"elf_sha256":s["elf_sha256"],"argv":argv,"frames":len(rows),
            "engine_frames":[args.first,args.last],"median_estimated_cycles":statistics.median(int(r["est_cycles"]) for r in rows),
            "median_instructions":statistics.median(int(r["insns"]) for r in rows),
            "stats":[l for l in c.splitlines() if "_STATS " in l],
            "files":{str(path/n):sha(path/n) for n in ("summary.json","console.log","frames.csv")}}
    assert states[0]==states[1] and states[0],"gameplay workloads differ"
    assert summaries[0]["elf_sha256"]==summaries[1]["elf_sha256"]
    assert summaries[0]["virtual_clock"]==summaries[1]["virtual_clock"]
    for p in sorted((args.enabled/"ppm").glob("*.ppm")):
        ref=args.control/"ppm"/p.name
        if ref.exists():
            result["pixel_comparison"][p.name]=compare_pixels(ref,p)
    result["estimated_cpu_cycle_reduction"]=1-result["runs"]["enabled"]["median_estimated_cycles"]/result["runs"]["control"]["median_estimated_cycles"]
    result.update(passed=True,matched_game_states=states[0],elf_sha256=summaries[0]["elf_sha256"])
    args.out.write_text(json.dumps(result,indent=2)+"\n")
    print(f"Matched CPU-cost reduction: {result['estimated_cpu_cycle_reduction']:.2%}; no hardware FPS measured")


if __name__=="__main__":main()
