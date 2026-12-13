#!/usr/bin/env python3
"""Profile a real map with qsim's OS25 cycle model; this is not a device FPS test."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import statistics
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data-dir", type=Path, default=ROOT / "build/game-data")
    parser.add_argument("--qsim", type=Path, default=ROOT / "build/qsim/qsim")
    parser.add_argument("--out", type=Path, default=ROOT / "build/game-profile")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    elf = ROOT / "build/halflife.elf"
    command = [str(args.qsim.resolve()), str(elf), "--app", str(ROOT / "src/halflife/tests/engine.app"),
               "--data-dir", str(args.data_dir.resolve()), "--out", str(args.out.resolve()),
               "--args", "-pocket-active-frames 40 -pocket-report 20 +sw_pocket_gpu 2 +map c1a0", "--profile",
               "--clock-quantum", "5000", "--mem", "strict", "--seed-mem", "197", "--gpu-sched", "lazy",
               "--max-insns", "15000000000", "--quiet"]
    with (args.out / "runner.log").open("w") as log:
        subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=300)
    summary = json.loads((args.out / "summary.json").read_text())
    console = (args.out / "console.log").read_text()
    if summary["stop_reason"] != "guest exit(0)" or "HLP_ENGINE_EXIT code=0" not in console:
        raise ValueError("profile workload failed")
    states = [json.loads(line[10:]) for line in console.splitlines() if line.startswith("HLP_STATE ")]
    with (args.out / "frames.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    # Frame numbers in the CSV are zero-based. Exclude loading, ten warmup
    # frames, and the last presented frame used to enqueue shutdown.
    rows = [r for r in rows if states[0]["frame"] + 9 <= int(r["frame"]) < states[-1]["frame"] - 1]
    if len(rows) < 20:
        raise ValueError("profile has too few active frames")
    result = {"kind": "OS25 cycle model, not measured Pocket frame rate", "elf_sha256": summary["elf_sha256"],
              "qsim_sha256": hashlib.sha256(args.qsim.read_bytes()).hexdigest(), "map": "c1a0",
              "frames_measured": len(rows), "command": command,
              "median_instructions": statistics.median(int(r["insns"]) for r in rows),
              "median_estimated_cycles": statistics.median(int(r["est_cycles"]) for r in rows),
              "hardware_fps": None, "physical_pocket_verified": False,
              "limitations": ["OS25 timing model with an OS30 target", "Virtual clock drives server simulation",
                              "GPU latency and CPU/GPU SDRAM contention are not timed",
                              "SD latency and full kernel service cost are not modeled"]}
    (args.out / "verification.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
