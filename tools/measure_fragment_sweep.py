#!/usr/bin/env python3
"""Verify that a completed gameplay sweep did not use CPU pixel fallbacks."""
import argparse
import hashlib
import json
from pathlib import Path
import re


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def measure(directory):
    path=directory/"verification.json"
    receipt=json.loads(path.read_text())
    sweep=receipt.get("map_sweep",{})
    if not receipt.get("passed") or not sweep.get("full_packed_campaign") or sweep.get("failures"):
        raise ValueError("requires a successful full gameplay/map sweep")
    totals=dict(software_triangles=0,software_pixels=0,cpu_lightmap_pixels=0)
    details=[]
    for run in receipt["runs"]:
        name=Path(run["name"])
        if name.is_absolute() or ".." in name.parts:raise ValueError("unsafe run path")
        console=directory/name/"console.log"
        summary=directory/name/"summary.json"
        for kind,file in (("console",console),("summary",summary)):
            if sha(file)!=run[kind+"_sha256"]:raise ValueError("changed input: "+str(file))
        state=json.loads(summary.read_text())
        if state["elf_sha256"]!=receipt["elf_sha256"]:raise ValueError("mixed executables")
        text=console.read_text()
        if "HLP_GPU_PROBE rgb565=1 geometry=1 fragments=1 alpha=1" not in text:
            raise ValueError("missing successful fragment/alpha probes: "+str(name))
        values={}
        for tag,field,output in (("HLP_GPU_STATS","software_triangles","software_triangles"),
                                 ("HLP_GPU_STATS","software_pixels","software_pixels"),
                                 ("HLP_LIGHTMAP_STATS","composite_pixels","cpu_lightmap_pixels")):
            samples=[int(v) for v in re.findall(tag+r"[^\n]*\b"+field+r"=(\d+)",text)]
            if not samples:raise ValueError("missing rasterization counters: "+str(name))
            values[output]=max(samples)
            totals[output]+=values[output]
        details.append(dict(run=str(name), geometry_fetch_probe=bool(re.search(
            r'HLP_GPU_PROBE[^\n]*\bfetch=1\b', text)), indexed_fetch_probe=bool(re.search(
            r'HLP_GPU_PROBE[^\n]*\bindexed=1\b', text)), **values))
    result=dict(passed=not any(totals.values()),elf_sha256=receipt["elf_sha256"],
                gameplay_receipt_sha256=sha(path),runs=len(details),
                frames=sum(r["frames"] for r in receipt["runs"]),**totals,details=details,
                geometry_fetch_verified=bool(details) and all(r['geometry_fetch_probe'] for r in details),
                indexed_fetch_verified=bool(details) and all(r['indexed_fetch_probe'] for r in details),
                limitations=["Counts instrumented triangle/pixel/lightmap fallback paths; initialization clears are separate",
                             "Gameplay simulation, not physical hardware timing or a full campaign playthrough"])
    (directory/"offload-summary.json").write_text(json.dumps(result,indent=2)+"\n")
    return result


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory",type=Path)
    result=measure(parser.parse_args().directory)
    print(json.dumps({k:v for k,v in result.items() if k!="details"},indent=2))
    if not result["passed"]:raise SystemExit("CPU pixel fallback occurred; inspect offload-summary.json")


if __name__=="__main__":main()
