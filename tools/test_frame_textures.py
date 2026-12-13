#!/usr/bin/env python3
"""Test texture banks across real GL frame acquisition with authored fixtures."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess

from build_engine_fixture import build_fixture

ROOT = Path(__file__).resolve().parents[1]


def digest(path):
    with Path(path).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def run(elf, qsim, data, output, schedule, expect_failure):
    output.mkdir(parents=True, exist_ok=True)
    nv = output / "nv"
    nv.mkdir(exist_ok=True)
    command = [str(qsim.resolve()), str(elf.resolve()), "--app", str(ROOT / "src/halflife/tests/engine.app"),
               "--data-dir", str(data), "--nv-dir", str(nv), "--out", str(output),
               "--args", "-pocket-frame-texture-test", "--clock-quantum", "5000",
               "--mem", "strict", "--seed-mem", "197", "--gpu-sched", schedule,
               "--frames", "50", "--max-insns", "1000000000", "--ppm-every", "1", "--quiet"]
    result = subprocess.run(command, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    (output / "runner.log").write_text(result.stdout)
    if result.returncode:
        raise ValueError("Simulator failed: " + str(output))
    summary = json.loads((output / "summary.json").read_text())
    console = (output / "console.log").read_text()
    rows = [dict((k, int(v, 16) if k in ("left", "right", "outside") else int(v))
                 for k, v in re.findall(r"(\w+)=([0-9a-f]+)", line))
            for line in console.splitlines() if "HLP_FRAME_TEXTURE frame=" in line]
    failures = [row["frame"] for row in rows if not row["passed"]]
    expected = [1, 3, 5, 7] if expect_failure else []
    if ([row["frame"] for row in rows] != list(range(16)) or failures != expected or
            f"HLP_FRAME_TEXTURE_RESULT frames=16 failures={len(expected)}" not in console or
            summary["stop_reason"] != f"guest exit({int(expect_failure)})" or
            summary["elf_sha256"] != digest(elf) or summary["mem_mode"] != "strict" or
            summary["memory_coherency"]["hazards"] or summary["gpu_sync"]["ring_overflows"] or
            any(summary["fast_textures"][k] for k in ("unsafe_switches", "unsafe_uploads", "unsafe_flushes"))):
        raise ValueError("Frame texture regression failed: " + str(output))
    if not summary["fast_textures"]["upload_bytes"] or not summary["fast_textures"]["read_bytes"]:
        raise ValueError("Fast texture bank was not exercised: " + str(output))
    return dict(name=output.name, command=command, elf_sha256=digest(elf),
                summary_sha256=digest(output / "summary.json"),
                console_sha256=digest(output / "console.log"),
                expected_failures=expected, frames=rows, cache_hazards=0,
                unsafe_texture_operations=0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--elf", type=Path, default=ROOT / "build/halflife-gpu.elf")
    parser.add_argument("--qsim", type=Path, default=ROOT / "build/qsim-offset-fast/qsim")
    parser.add_argument("--baseline", type=Path, help="optional executable with test hook and old acquisition order")
    parser.add_argument("--out", type=Path, default=ROOT / "build/frame-texture-tests")
    args = parser.parse_args()
    output = args.out.resolve()
    output.mkdir(parents=True, exist_ok=True)
    receipt = output / "verification.json"
    receipt.write_text(json.dumps(dict(passed=False, status="running")) + "\n")
    data = build_fixture()
    elf = output / "halflife.elf"
    shutil.copy2(args.elf, elf)
    runs = [run(elf, args.qsim, data, output / schedule, schedule, False) for schedule in ("eager", "lazy")]
    if args.baseline:
        baseline = output / "baseline.elf"
        shutil.copy2(args.baseline, baseline)
        runs += [run(baseline, args.qsim, data, output / ("baseline-" + schedule), schedule, True)
                 for schedule in ("eager", "lazy")]
    proof = dict(passed=True, elf_sha256=digest(elf), qsim_sha256=digest(args.qsim), runs=runs,
                 source_sha256={p: digest(ROOT / p) for p in
                     ("src/halflife/renderer/gpu/of_gl1.c", "src/halflife/renderer/gpu/of_emit_q2.c",
                      "src/halflife/renderer/gpu/pocket_frame_texture_test.inc", "tools/test_frame_textures.py")},
                 fixtures={name: digest(data / name) for name in ("hlvalve.pak", "extras.pak")},
                 checks=["real GL quad submission after deferred frame acquisition",
                         "fast-memory and dynamic SDRAM textures, with and without alpha holes",
                         "alternating byte-uniform and RGB565 colour clears over consecutive flips",
                         "uncached readback of texture, transparent-hole and background pixels",
                         "eager and lazy GPU scheduling; no memory ordering hazards"],
                 limitations=["Authored graphics fixture; not a gameplay or physical Pocket performance test"])
    receipt.write_text(json.dumps(proof, indent=2) + "\n")
    print(f"Frame texture checks passed: {len(runs)} runs, 16 frames each; {receipt}")


if __name__ == "__main__":
    main()
