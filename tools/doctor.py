#!/usr/bin/env python3
"""Report build/boot evidence separately from unverified gameplay and hardware."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
from bootstrap import verify_runtime

ROOT = Path(__file__).resolve().parents[1]


def hlsdk_verified():
    try:
        receipt = json.loads((ROOT / "build/hlsdk-simulation/verification.json").read_text())
        elf = ROOT / "build/halflife-hlsdk-test.elf"
        return bool(receipt.get("passed") and
                    receipt.get("elf_sha256") == hashlib.sha256(elf.read_bytes()).hexdigest())
    except (OSError, ValueError):
        return False


def engine_verified():
    try:
        receipt = json.loads((ROOT / "build/engine-simulation/verification.json").read_text())
        return bool(receipt.get("passed") and receipt.get("elf_sha256") ==
                    hashlib.sha256((ROOT / "build/halflife.elf").read_bytes()).hexdigest())
    except (OSError, ValueError):
        return False


def gameplay_verified(data, renderer="gpu"):
    try:
        directory = "gpu-fragment-gameplay" if renderer == "gpu" else "gameplay-simulation"
        elf = ROOT / ("build/halflife-gpu.elf" if renderer == "gpu" else "build/halflife.elf")
        receipt = json.loads((ROOT / "build" / directory / "verification.json").read_text())
        if not receipt.get("passed") or receipt.get("elf_sha256") != hashlib.sha256(elf.read_bytes()).hexdigest():
            return False
        for name, expected in receipt["assets"].items():
            with (data / name).open("rb") as stream:
                if hashlib.file_digest(stream, "sha256").hexdigest() != expected:
                    return False
        return True
    except (OSError, ValueError, KeyError):
        return False


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data-dir", type=Path, default=ROOT / "build/game-data")
    parser.add_argument("--renderer", choices=("gpu", "soft"), default="gpu")
    args = parser.parse_args()
    try:
        verify_runtime()
        runtime_verified = True
    except (OSError, ValueError, KeyError):
        runtime_verified = False
    elf = ROOT / ("build/halflife-gpu.elf" if args.renderer == "gpu" else "build/halflife.elf")
    checks = {
        "renderer": args.renderer,
        "riscv_compiler": shutil.which("riscv64-elf-gcc"),
        "riscv_cxx_compiler": shutil.which("riscv64-elf-g++"),
        "pocket_sdk": (ROOT / "src/sdk/musl/lib/libc.a").is_file(),
        "pocket_runtime": (ROOT / "runtime/pocket/os30.rbf_r").is_file(),
        "matched_runtime_verified": runtime_verified,
        "xash3d_sources": (ROOT / "src/halflife/vendor/xash3d/engine/common/host.c").is_file(),
        "hlsdk_sources": (ROOT / "src/halflife/vendor/hlsdk/dlls/player.cpp").is_file(),
        "hlsdk_static_modules": all((ROOT / f"build/hlsdk/{m}.o").is_file() for m in ("client", "server")),
        "hlsdk_abi_simulator_verified": hlsdk_verified(),
        "valve_assets": (args.data_dir / "hlvalve.pak").is_file(),
        "engine_integrated": elf.is_file(),
        "engine_synthetic_boot_verified": engine_verified(),
        "gameplay_simulator_verified": gameplay_verified(args.data_dir, args.renderer),
        "physical_pocket_verified": False,
        "hardware_performance_verified": False,
    }
    print(json.dumps(checks, indent=2))
    return 0 if checks["gameplay_simulator_verified"] and runtime_verified else 1


if __name__ == "__main__":
    raise SystemExit(main())
