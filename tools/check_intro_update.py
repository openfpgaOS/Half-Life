#!/usr/bin/env python3
"""Compare a fixed-step intro update, retaining proof of texture ordering."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import statistics


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def read_run(directory):
    summary = json.loads((directory / "summary.json").read_text())
    rows = list(csv.DictReader((directory / "frames.csv").open()))
    assert summary["stop_reason"] == "frame limit" and len(rows) == 300
    assert summary["memory_coherency"]["hazards"] == 0
    assert summary["memory_coherency"]["hazards_worst_case"] == 0
    assert summary["gpu_sync"]["ring_overflows"] == 0
    states = [json.loads(line[10:]) for line in (directory / "console.log").read_text().splitlines()
              if line.startswith("HLP_STATE ")]
    assert states
    samples = rows[40:]
    return {
        "elf_sha256": summary["elf_sha256"], "frames": len(samples),
        "mean_cycles": statistics.mean(int(r["est_cycles"]) for r in samples),
        "median_cycles": statistics.median(int(r["est_cycles"]) for r in samples),
        "mean_instructions": statistics.mean(int(r["insns"]) for r in samples),
        "engine_frames": [r["host_framecount"] for r in samples],
        "states": states, "fast_textures": summary["fast_textures"],
        "captures": {p.name: digest(p) for p in sorted((directory / "ppm").glob("*.ppm"))},
        "inputs": {name: digest(directory / name) for name in ("summary.json", "frames.csv", "console.log")}}


def compare(before, after, qsim, output):
    old, new = read_run(before), read_run(after)
    assert old["engine_frames"] == new["engine_frames"]
    assert old["states"] == new["states"], "game-state mismatch"
    assert old["captures"] == new["captures"] and len(new["captures"]) == 3, "image mismatch"
    assert all(new["fast_textures"][k] == 0 for k in ("unsafe_uploads", "unsafe_flushes", "unsafe_switches"))
    result = {
        "passed": True, "elf_sha256": new["elf_sha256"], "qsim_sha256": digest(qsim),
        "kind": "Fixed 0.1-second intro steps; first 40 of 300 frames excluded from CPU costs",
        "before": old, "after": new, "game_states_exact": True, "captures_exact": True,
        "mean_cpu_cycle_reduction_percent": 100 * (1 - new["mean_cycles"] / old["mean_cycles"]),
        "hardware_fps": None, "physical_pocket_verified": False,
        "texture_fault_on_pocket_verified_fixed": False,
        "limitations": ["CPU cost model excludes physical SDRAM/GPU/SD timing",
                        "Pending-command checks detect unsafe upload/flush ordering; not a timed GPU pipeline",
                        "Matching simulator images do not prove the hardware flashing has stopped"]}
    output.write_text(json.dumps(result, indent=2) + "\n")
    print(f"Identical states and 3 captures; zero unsafe texture operations; "
          f"modeled CPU work reduced {result['mean_cpu_cycle_reduction_percent']:.2f}%")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--before", type=Path, required=True)
    parser.add_argument("--after", type=Path, required=True)
    parser.add_argument("--qsim", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    compare(args.before, args.after, args.qsim, args.output)
