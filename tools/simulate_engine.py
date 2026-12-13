#!/usr/bin/env python3
"""Boot the real engine/modules with authored fixtures; this is not gameplay."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess

from build_engine_fixture import build_fixture
from check_elf import check_elf

ROOT = Path(__file__).resolve().parents[1]


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qsim", type=Path, default=ROOT / "build/qsim/qsim")
    args = parser.parse_args()
    elf = ROOT / "build/halflife.elf"
    info = check_elf(elf)
    data = build_fixture()
    out = ROOT / "build/engine-simulation"
    if out.exists():
        shutil.rmtree(out)
    out.mkdir()
    command = [str(args.qsim.resolve()), str(elf), "--app", str(ROOT / "src/halflife/tests/engine.app"),
               "--data-dir", str(data), "--out", str(out), "--args", "-pocket-frames 8 +play pocket/test.wav",
               "--max-insns", "1000000000", "--ppm-every", "1", "--mem", "strict", "--seed-mem", "39", "--quiet"]
    result = subprocess.run(command, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    (out / "runner.log").write_text(result.stdout)
    if result.returncode:
        raise SystemExit("Engine boot failed; inspect build/engine-simulation")
    summary = json.loads((out / "summary.json").read_text())
    console = (out / "console.log").read_text()
    required = ["HLP_MODULE: " + name for name in ("filesystem_stdio", "server", "ref_soft", "menu", "client")]
    required += ["HLP_ENGINE_EXIT code=0 frames=8", "HLP_STORAGE: checkpoint committed"]
    audio = re.search(r"HLP_AUDIO_STOP frames=(\d+) peak=(\d+)", console)
    if (any(marker not in console for marker in required) or "HLP_ERROR" in console or "HLP_SAVE_ERROR" in console or
            not audio or not 0 < int(audio[2]) <= 32768 or int(audio[1]) < 2048 or
            summary.get("status") != "exit" or summary.get("stop_reason") != "guest exit(0)" or
            summary.get("elf_sha256") != digest(elf) or summary.get("mem_mode") != "strict" or
            summary.get("memory_coherency", {}).get("hazards") != 0):
        raise SystemExit("Engine checks failed; inspect build/engine-simulation")
    with (out / "frames.csv").open() as stream:
        frames = list(csv.DictReader(stream))
    pictures = sorted((out / "ppm").glob("*.ppm"))
    if len(frames) != 8 or len(pictures) != 8:
        raise SystemExit("Expected eight real software-renderer presentations")
    prefix = b"P6\n320 240\n255\n"
    for path in pictures:
        pixels = path.read_bytes()
        if not pixels.startswith(prefix) or len(pixels) != len(prefix) + 320 * 240 * 3:
            raise SystemExit("Invalid rendered frame")
    pixels = pictures[-1].read_bytes()[len(prefix):]
    colors = [pixels[i:i + 3] for i in range(0, len(pixels), 3)]
    # The handheld bitmap font intentionally has a small palette. Check
    # visible title, choices and footer independently instead of requiring
    # the old antialiased desktop font's many colors.
    background = colors[0]
    ink = lambda y0, y1: sum(c != background for c in colors[y0 * 320:y1 * 320])
    if len(set(colors)) < 4 or ink(20, 40) < 50 or ink(60, 170) < 500 or ink(210, 230) < 100:
        raise SystemExit("Menu image lacks expected rendered content")
    receipt = {
        "passed": True, "kind": "engine menu boot with synthetic assets", "playable_half_life": False,
        "elf_sha256": digest(elf), "qsim_sha256": digest(args.qsim), "command": command, "elf": info,
        "build_receipts": {name: digest(ROOT / f"build/{name}/build.json") for name in ("hlsdk", "xash")},
        "fixtures": {name: digest(data / name) for name in ("hlvalve.pak", "extras.pak")},
        "frames": len(frames), "audio_frames": int(audio[1]), "audio_peak": int(audio[2]),
        "checks": ["real client/server/filesystem/menu/renderer loaded", "RGB565 menu frames",
                   "authored WAV decoded, mixed and resampled to nonzero 48 kHz PCM",
                   "configuration checkpoint written through NV slot services", "clean shutdown", "zero coherency hazards"],
        "limitations": ["Synthetic boot fixture has no maps or models; missing-resource warnings are expected",
                        "No gameplay, map transitions, game save/load or physical Pocket test",
                        "Simulator time is not a hardware performance measurement",
                        "Simulator completes file reads synchronously; audio during real SD I/O is untested"],
    }
    (out / "verification.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(f"Synthetic engine boot passed: 8 RGB565 frames, {audio[1]} PCM frames, peak {audio[2]}, NV checkpoint. See game-test for gameplay.")


if __name__ == "__main__":
    main()
