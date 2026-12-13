#!/usr/bin/env python3
"""Run the cross-compiled diagnostic under the reference SDK's RISC-V simulator."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import subprocess

from check_elf import check_elf
from pack_assets import build_pak

ROOT = Path(__file__).resolve().parents[1]


def check_frame(path):
    """Independent fixed-pixel oracle for the diagnostic's RGB565 color bars."""
    raw = Path(path).read_bytes()
    header = b"P6\n320 240\n255\n"
    if not raw.startswith(header) or len(raw) != len(header) + 320 * 240 * 3:
        raise ValueError("unexpected screenshot dimensions or format")
    pixels = raw[len(header):]
    colors = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 255),
              (255, 255, 0), (255, 0, 255), (0, 255, 255), (0, 0, 0)]
    for i, expected in enumerate(colors):
        position = (140 * 320 + 25 + i * 35) * 3
        if tuple(pixels[position:position + 3]) != expected:
            raise ValueError(f"wrong RGB565 color in bar {i}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qsim", type=Path, default=Path("../openfpgaSDK/tools/qsim/qsim"))
    args = parser.parse_args()
    simulator = args.qsim.resolve()
    if not simulator.is_file():
        raise SystemExit(f"qsim is unavailable: {simulator}")
    elf = ROOT / "build/halflife-platform.elf"
    elf_info = check_elf(elf)
    source = ROOT / "build/probe"
    source.mkdir(parents=True, exist_ok=True)
    (source / "probe.txt").write_text("Half-Life Pocket file-service probe\n")
    archive = ROOT / "build/hlprobe.pak"
    build_pak(source, archive)
    out = ROOT / "build/simulation"
    out.mkdir(parents=True, exist_ok=True)
    command = [str(simulator), str(elf), "--out", str(out), "--app", str(ROOT / "src/halflife/tests/platform.app"),
               "--args", "--frames 8 --file-test", "--file", f"hlprobe.pak={archive}",
               "--max-insns", "50000000", "--ppm-every", "1", "--mem", "strict",
               "--seed-mem", "39", "--echo", "--quiet"]
    result = subprocess.run(command, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    (out / "runner.log").write_text(result.stdout)
    print(result.stdout)
    summary = json.loads((out / "summary.json").read_text())
    console = (out / "console.log").read_text()
    with (out / "frames.csv").open() as stream:
        frames = list(csv.DictReader(stream))
    expected = ["HLP_SELFTEST:", "HLP_FILETEST:", "HLP_DIAGNOSTIC_OK frames=8"]
    # hlp_platform_init presents the boot splash before the diagnostic's
    # eight frames (src/halflife/platform/pocket.c): nine presented frames.
    if result.returncode or any(marker not in console for marker in expected) or "HLP_ERROR" in console or len(frames) != 9:
        raise SystemExit("Pocket diagnostic failed; inspect build/simulation")
    # The progress indicator must visibly change over successive frames.
    if len({frame["hash_px"] for frame in frames[1:]}) < 2:
        raise SystemExit("Simulator did not observe changing framebuffer contents")
    if summary.get("status") != "exit" or summary.get("stop_reason") != "guest exit(0)":
        raise SystemExit("Diagnostic did not exit successfully")
    if summary.get("memory_coherency", {}).get("hazards") != 0:
        raise SystemExit("Simulator reported a memory coherency failure")
    screenshots = sorted((out / "ppm").glob("*.ppm"))
    if len(screenshots) != 9:
        raise SystemExit("Expected the splash and eight captured frames")
    for path in screenshots[1:]:
        check_frame(path)
    receipt = {
        "passed": True, "kind": "platform diagnostic only", "command": command,
        "elf_sha256": hashlib.sha256(elf.read_bytes()).hexdigest(),
        "qsim_sha256": hashlib.sha256(simulator.read_bytes()).hexdigest(),
        "elf": elf_info, "frames": len(frames), "simulator_status": summary.get("status"),
        "limitations": ["Half-Life engine and game code are not integrated",
                        "No commercial assets used", "No physical Pocket test", "No performance claim"],
    }
    (out / "verification.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print("RV32 platform diagnostic passed: 8 frames, PCM writes, input self-test, PACK read")


if __name__ == "__main__":
    main()
