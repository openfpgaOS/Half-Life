#!/usr/bin/env python3
"""Check menu presentation and visible boot errors in both Pocket renderers."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data-dir", type=Path, default=ROOT / "build/game-data")
    parser.add_argument("--out", type=Path, default=ROOT / "build/boot-console-tests")
    parser.add_argument("--gpu-qsim", type=Path, default=ROOT / "build/qsim-wide-fast/qsim",
                        help="model of the staged core (tools/build_qsim.py --core) for the GPU executable")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    data = args.data_dir.resolve()
    receipt = {"passed": False, "physical_pocket_verified": False, "runs": [],
               "limitations": ["Simulator does not exercise physical SD I/O or LCD scanout"]}
    try:
        for renderer, binary, simulator in (
                ("soft", "halflife.elf", ROOT / "build/qsim/qsim"),
                ("gpu", "halflife-gpu.elf", args.gpu_qsim.resolve())):
            elf = args.out / binary
            shutil.copy2(ROOT / "build" / binary, elf)
            qsim = simulator
            for failure in (None, "hlvalve.pak", "extras.pak"):
                name = renderer + ("-menu" if failure is None else "-bad-" + failure)
                out = args.out / name
                out.mkdir(exist_ok=True)
                test_data = data
                if failure:
                    test_data = out / "data"
                    test_data.mkdir(exist_ok=True)
                    for filename in ("hlvalve.pak", "extras.pak"):
                        path = test_data / filename
                        if filename == failure:
                            path.write_bytes(b"BAD!" + bytes(8))
                        elif not path.exists():
                            path.symlink_to(data / filename)
                command = [str(qsim), str(elf.resolve()), "--app", str(ROOT / "src/halflife/tests/engine.app"),
                           "--data-dir", str(test_data.resolve()), "--out", str(out.resolve()),
                           "--args", "-pocket-frames 3", "--max-insns", "2000000000",
                           "--mem", "strict", "--seed-mem", "197", "--gpu-sched", "lazy",
                           "--ppm-every", "1", "--quiet"]
                with (out / "runner.log").open("w") as log:
                    result = subprocess.run(command, cwd=ROOT, stdout=log,
                                            stderr=subprocess.STDOUT, timeout=90)
                summary = json.loads((out / "summary.json").read_text())
                console = (out / "console.log").read_text()
                check(summary["elf_sha256"] == digest(elf), name + ": executable mismatch")
                check(summary["memory_coherency"]["hazards"] == 0 and
                      summary["memory_coherency"]["hazards_worst_case"] == 0,
                      name + ": cache hazard")
                if failure:
                    check(summary["stop_reason"] == "guest exit(1)", name + ": expected boot failure")
                    check(summary["video_display_mode"] == 0, name + ": boot error is hidden")
                    check("HLP_ERROR: mount game/extras PACK data slots 4/5" in console and
                          "HLP_ENGINE_START" not in console, name + ": wrong failure stage")
                else:
                    check(result.returncode == 0 and summary["stop_reason"] == "guest exit(0)",
                          name + ": menu boot failed")
                    check(summary["video_display_mode"] == 1, name + ": menu remains hidden by console")
                    stages = ("HLP_BOOT: initializing video", "HLP_BOOT: initializing audio",
                              "HLP_BOOT: mounting game data", "HLP_BOOT: restoring saves",
                              "HLP_ENGINE_START", "HLP_ENGINE_EXIT code=0 frames=3")
                    positions = [console.find(stage) for stage in stages]
                    check(min(positions) >= 0 and positions == sorted(positions),
                          name + ": missing or reordered boot stages")
                    pictures = sorted((out / "ppm").glob("*.ppm"))
                    check(bool(pictures), name + ": no presented menu")
                    pixels = pictures[-1].read_bytes()
                    check(pixels.startswith(b"P6\n320 240\n255\n") and
                          len(pixels) == 15 + 320 * 240 * 3 and
                          len(set(pixels[i:i+3] for i in range(15, len(pixels), 3))) >= 4,
                          name + ": blank or invalid menu")
                receipt["runs"].append({"name": name, "elf_sha256": digest(elf),
                    "qsim_sha256": digest(qsim), "command": command,
                    "display_mode": summary["video_display_mode"], "frames": summary["frames"],
                    "stop_reason": summary["stop_reason"], "summary_sha256": digest(out / "summary.json")})
                print(name + ": passed", flush=True)
        receipt["passed"] = True
    finally:
        (args.out / "verification.json").write_text(json.dumps(receipt, indent=2) + "\n")


if __name__ == "__main__":
    main()
