#!/usr/bin/env python3
"""Reproducible rendering CPU-cost comparison; not a Pocket FPS benchmark."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import statistics
import subprocess

ROOT = Path(__file__).resolve().parents[1]

def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def run(args, elf, label, level, options):
    out = args.out / level / label
    out.mkdir(parents=True, exist_ok=True)
    command = [str(args.qsim.resolve()), str(elf.resolve()), "--app", str(ROOT / "src/halflife/tests/engine.app"),
               "--data-dir", str(args.data_dir.resolve()), "--out", str(out.resolve()),
               "--args", f"-pocket-active-frames 40 -pocket-frames 200 -pocket-report 20 +host_framerate 0.025 {options} +map {level}",
               "--profile", "--clock-quantum", "5000", "--mem", "strict", "--seed-mem", "197",
               "--gpu-sched", "lazy", "--max-insns", "15000000000", "--quiet", "--ppm-every", "20"]
    with (out / "runner.log").open("w") as log:
        subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=300)
    summary = json.loads((out / "summary.json").read_text())
    console = (out / "console.log").read_text()
    assert summary["stop_reason"] == "guest exit(0)" and "HLP_ENGINE_EXIT code=0" in console
    assert not any(message in console for message in ("Host Error:", "Xash Error:", "HLP_ERROR", "HLP_SAVE_ERROR"))
    assert summary["memory_coherency"]["hazards"] == summary["memory_coherency"]["hazards_worst_case"] == summary["gpu_sync"]["ring_overflows"] == 0
    assert "unhandled linux syscall" not in (out / "runner.log").read_text()
    states = [json.loads(s[10:]) for s in console.splitlines() if s.startswith("HLP_STATE ")]
    assert states and states[-1]["active_frame"] >= 40, f"{level}/{label}: gameplay stopped before the measurement completed"
    rows = list(csv.DictReader((out / "frames.csv").open()))
    # GPU initialization can present extra settling frames. Match engine
    # frame numbers, and force the same simulation step despite differing
    # driver timer-read counts in qsim's synthetic clock.
    steady = [r for r in rows if states[0]["frame"] + 9 <= int(r["host_framecount"]) < states[-1]["frame"] - 1]
    assert len(steady) >= 20
    result = dict(elf_sha256=summary["elf_sha256"], frames=len(steady), states=states, command=command,
                  memory_hazards=0, frame_hashes=[r["hash_px"] for r in rows],
                  median_instructions=statistics.median(int(r["insns"]) for r in steady),
                  median_estimated_cycles=statistics.median(int(r["est_cycles"]) for r in steady),
                  median_gpu_pixels=statistics.median(int(r["gpu_pixels"]) for r in steady),
                  median_gpu_words=statistics.median(int(r["gpu_cmd_words"]) for r in steady))
    print(level, label, result["median_instructions"], result["median_estimated_cycles"], flush=True)
    return result

def compare_pixels(a, b):
    header = b"P6\n320 240\n255\n"
    a, b = a.read_bytes(), b.read_bytes()
    assert a.startswith(header) and b.startswith(header) and len(a) == len(b)
    a, b = a[len(header):], b[len(header):]
    return dict(different_pixels=sum(a[i:i+3] != b[i:i+3] for i in range(0,len(a),3)),
                mean_absolute_channel_error=sum(abs(x-y) for x,y in zip(a,b))/len(a),
                maximum_channel_error=max(abs(x-y) for x,y in zip(a,b)))

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--elf", type=Path, default=ROOT / "build/halflife.elf")
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--renderer", choices=("soft", "gpu"), default="soft")
    parser.add_argument("--qsim", type=Path, default=ROOT / "build/qsim/qsim")
    parser.add_argument("--data-dir", type=Path, default=ROOT / "build/game-data")
    parser.add_argument("--out", type=Path, default=ROOT / "build/renderer-benchmark")
    parser.add_argument("--maps", nargs="+", default=["c1a0", "c1a3a", "c2a5e", "c4a3"])
    args = parser.parse_args()
    result = dict(passed=False, kind=__doc__, elf_sha256=sha(args.elf), qsim_sha256=sha(args.qsim),
                  hardware_fps=None, maps={}, limitations=["OS25 CPU timing model, OS30 target",
                    "GPU execution latency and CPU/GPU SDRAM contention are not timed",
                    "Fixed 25 ms game step, short stationary scenes; no measured hardware FPS"])
    result["renderer"] = args.renderer
    result["game_step_seconds"] = 0.025
    args.out.mkdir(parents=True, exist_ok=True)
    receipt_path = args.out / "verification.json"
    receipt_path.write_text(json.dumps(result, indent=2)+"\n")
    for level in args.maps:
        variants = {"cpu": (args.elf, "+sw_pocket_gpu 0"), "gpu_q16": (args.elf, "+sw_pocket_gpu 2"),
                    "gpu_q29": (args.elf, "+sw_pocket_gpu 1"),
                    "no_vertex_cache": (args.elf, "+sw_pocket_gpu 2 +sw_pocket_vertices 0")}
        if args.baseline: variants = {"baseline": (args.baseline, ""), **variants}
        if args.renderer == "gpu":
            # Wall-clock instrumentation is for the Pocket. qsim advances its
            # synthetic timer on reads, so keep it out of CPU-cost comparisons.
            variants = {"native": (args.elf, "+gl_pocket_gpu 1 +gl_pocket_profile 0"),
                        "cpu_geometry": (args.elf, "+gl_pocket_gpu 1 +gl_pocket_profile 0 +ofgl_geometry 0")}
            if args.baseline: variants = {"baseline": (args.baseline, "+sw_pocket_gpu 2 +gl_pocket_profile 0"), **variants}
        records = {name: run(args, elf, name, level, options) for name,(elf,options) in variants.items()}
        if args.renderer == "gpu":
            reference = records.get("baseline", records["cpu_geometry"])
            for name, record in records.items():
                assert record["states"] == reference["states"], f"{level}/{name}: gameplay workload differs"
                assert record["median_gpu_pixels"] > 0, f"{name}: GPU was not exercised"
            result["maps"][level] = dict(runs=records,
                geometry_pixel_comparison=compare_pixels(args.out / level / "native/ppm/frame_00040.ppm",
                    args.out / level / "cpu_geometry/ppm/frame_00040.ppm"),
                estimated_cpu_cycle_reduction=1-records["native"]["median_estimated_cycles"]/reference["median_estimated_cycles"],
                geometry_cpu_cycle_reduction=1-records["native"]["median_estimated_cycles"]/records["cpu_geometry"]["median_estimated_cycles"])
            receipt_path.write_text(json.dumps(result, indent=2)+"\n")
            continue
        assert records["gpu_q16"]["states"] == records["cpu"]["states"], "GPU changed game state"
        assert records["gpu_q16"]["frame_hashes"] == records["no_vertex_cache"]["frame_hashes"], "vertex cache changed pixels"
        comparisons = {}
        for name in ("gpu_q16", "gpu_q29"):
            assert records[name]["median_gpu_pixels"] > 0, "GPU path was not exercised"
            comparisons[name] = compare_pixels(args.out / level / "cpu/ppm/frame_00040.ppm",
                                               args.out / level / name / "ppm/frame_00040.ppm")
        baseline = records.get("baseline", records["cpu"])
        reduction = 1 - records["gpu_q16"]["median_estimated_cycles"] / baseline["median_estimated_cycles"]
        result["maps"][level] = dict(runs=records, pixel_comparison=comparisons, estimated_cpu_cycle_reduction=reduction)
        receipt_path.write_text(json.dumps(result, indent=2)+"\n")
    assert sha(args.elf) == result["elf_sha256"], "ELF changed during benchmark"
    result["passed"] = True
    receipt_path.write_text(json.dumps(result, indent=2)+"\n")

if __name__ == "__main__":
    main()
