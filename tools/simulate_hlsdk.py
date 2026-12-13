#!/usr/bin/env python3
"""Validate actual RV32 client/server ABI execution, without claiming gameplay."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess

from check_elf import check_elf

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qsim", type=Path, default=ROOT / "build/qsim/qsim")
    args = parser.parse_args()
    simulator = args.qsim.resolve()
    elf = ROOT / "build/halflife-hlsdk-test.elf"
    info = check_elf(elf)
    elf_hash = hashlib.sha256(elf.read_bytes()).hexdigest()
    build = json.loads((ROOT / "build/hlsdk/build.json").read_text())
    out = ROOT / "build/hlsdk-simulation"
    out.mkdir(parents=True, exist_ok=True)
    receipt = out / "verification.json"
    receipt.unlink(missing_ok=True)
    command = [str(simulator), str(elf), "--out", str(out), "--app", str(ROOT / "src/halflife/tests/hlsdk.app"),
               "--max-insns", "100000000", "--mem", "strict", "--seed-mem", "39", "--echo", "--quiet"]
    result = subprocess.run(command, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    (out / "runner.log").write_text(result.stdout)
    print(result.stdout, end="")
    if result.returncode:
        raise SystemExit("HLSDK simulator failed; inspect build/hlsdk-simulation")
    summary = json.loads((out / "summary.json").read_text())
    console = (out / "console.log").read_text()
    match = re.search(r"^HLP_HLSDK_OK server_exports=(\d+) client_exports=(\d+) entities=7 events=20 hulls=3$",
                      console, re.MULTILINE)
    expected = tuple(build["modules"][m]["function_exports"] for m in ("server", "client"))
    if (not match or tuple(map(int, match.groups())) != expected or
            summary.get("elf_sha256") != elf_hash or summary.get("status") != "exit" or
            summary.get("stop_reason") != "guest exit(0)" or summary.get("mem_mode") != "strict" or
            summary.get("memory_coherency", {}).get("hazards") != 0):
        raise SystemExit("HLSDK ABI checks failed; inspect build/hlsdk-simulation")
    verification = {
        "passed": True, "kind": "static Half-Life game-module ABI test", "playable": False,
        "elf_sha256": elf_hash, "qsim_sha256": hashlib.sha256(simulator.read_bytes()).hexdigest(),
        "hlsdk_commit": build["hlsdk_commit"], "freevgui_commit": build["freevgui_commit"],
        "build_receipt_sha256": hashlib.sha256((ROOT / "build/hlsdk/build.json").read_bytes()).hexdigest(),
        "command": command, "elf": info,
        "checks": ["all static function exports resolve", "client/server movement symbols are isolated",
                   "server ABI version negotiation", "client initialization and 20 event registrations",
                   "three matching client/server collision hulls", "seven real entity constructors"],
        "limitations": ["Engine callbacks are test fixtures", "No Xash3D engine or rendering",
                        "No commercial assets", "No physical Pocket test or performance result"],
    }
    receipt.write_text(json.dumps(verification, indent=2) + "\n")
    print("RV32 Half-Life client/server ABI checks passed; this is not a gameplay test")


if __name__ == "__main__":
    main()
