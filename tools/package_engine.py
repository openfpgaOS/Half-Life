#!/usr/bin/env python3
"""Package the simulator-tested game and corresponding source, without Valve assets."""
import argparse
import hashlib
import io
import json
from pathlib import Path
import zipfile

from bootstrap import PINS, runtime_receipt
from build_extras import build_extras
from build_hlsdk import repository_info
from check_elf import check_elf
from package import add_file, CORE, COMMON

ROOT = Path(__file__).resolve().parents[1]


def encoded(value):
    return (json.dumps(value, indent=2) + "\n").encode()


HOME = str(Path.home()).encode()


def portable(data):
    """Record build and test paths relative to the repository (sibling
    checkouts as ../name), so a release names no local directories."""
    for before, after in ((str(ROOT) + "/", ""), (str(ROOT), "."),
                          (str(ROOT.parent) + "/", "../"), (str(Path.home()), "~")):
        data = data.replace(before.encode(), after.encode())
    return data


def check_portable(files, where=""):
    local = [name for name, data in files.items() if HOME in data]
    if local:
        raise ValueError(f"local paths in {where or 'package'}: {', '.join(sorted(local))}")


def source_archive(xash="xash"):
    files = {}
    directories = ["src", "scripts", "tools", "dist", "LICENSES", "runtime", "src/halflife/vendor/hlsdk", "src/halflife/vendor/dlmalloc"]
    directories += ["src/halflife/vendor/xash3d/" + d for d in ("engine", "common", "public", "ref", "filesystem", "pm_shared",
                    "3rdparty/library_suffix", "3rdparty/mainui", "3rdparty/miniz", "3rdparty/MultiEmulator",
                    "3rdparty/bzip2", "3rdparty/mpg123", "3rdparty/extras")]
    for directory in directories:
        for p in (ROOT / directory).rglob("*"):
            if directory == "src" and p.is_relative_to(ROOT / "src/halflife/vendor"):
                continue  # vendor checkouts: only the parts listed above
            if p.is_file() and not p.is_symlink() and not any(part in {".git", "__pycache__"} for part in p.parts):
                files[p.relative_to(ROOT).as_posix()] = p.read_bytes()
    for name in ("Makefile", "README.md", "NOTICE", "src/halflife/vendor/reference.json"):
        files[name] = (ROOT / name).read_bytes()
    files["src/halflife/vendor/sdk-runtime.json"] = (ROOT / "src/halflife/vendor/sdk-runtime.json").read_bytes()
    for p in (ROOT / "src/halflife/vendor/xash3d").iterdir():
        if p.is_file() and p.name != ".git":
            files[p.relative_to(ROOT).as_posix()] = p.read_bytes()
    for name in ("hlsdk", "hlsdk/freevgui", "xash3d"):
        files[f"src/halflife/vendor/{name}/.pocket-source.json"] = encoded(repository_info(ROOT / "src/halflife/vendor" / name))
    for name in ("hlsdk", xash):
        files[f"BuildEvidence/{name}.json"] = portable((ROOT / f"build/{name}/build.json").read_bytes())
    check_portable(files, "source archive")
    data = io.BytesIO()
    with zipfile.ZipFile(data, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, contents in sorted(files.items()):
            add_file(archive, name, contents)
    return data.getvalue()


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--renderer",choices=("soft","gpu"),default="soft")
    parser.add_argument("--receipt",type=Path)
    args=parser.parse_args()
    gpu=args.renderer=="gpu"
    xash="xash-gpu" if gpu else "xash"
    simulator="qsim-gpu" if gpu else "qsim"
    elf = ROOT / ("build/halflife-gpu.elf" if gpu else "build/halflife.elf")
    check_elf(elf)
    receipt_path=args.receipt or ROOT / ("build/gpu-gameplay/verification.json" if gpu else "build/gameplay-simulation/verification.json")
    receipt = json.loads(receipt_path.read_text())
    sweep = receipt.get("map_sweep", {})
    if (not receipt.get("passed") or receipt.get("elf_sha256") != hashlib.sha256(elf.read_bytes()).hexdigest()
            or len(receipt.get("checks",[]))<10
            or not sweep.get("full_packed_campaign") or sweep.get("failures") or sweep.get("attempted", 0) < 90):
        raise ValueError("run make -C src/halflife gpu-sweep (or game-sweep) for this exact ELF before packaging")
    simulator_path=ROOT / f"build/{simulator}/qsim"
    if receipt.get("qsim_sha256") != hashlib.sha256(simulator_path.read_bytes()).hexdigest():
        raise ValueError("gameplay verification used a different GPU simulator/profile; rerun the matching sweep")
    shipped_core = None
    if gpu:
        # The plain GPU package runs on the SDK runtime's os30: the gameplay
        # model and the RTL tests must be of exactly that core and profile.
        shipped = json.loads((ROOT / "src/halflife/vendor/sdk-runtime.json").read_text())["core"]
        model = json.loads((ROOT / f"build/{simulator}/source-receipt.json").read_text())
        shipped_core = Path(model.get("core_project") or "/nonexistent")
        staged = shipped_core / "hlp-profile.json"
        staged = json.loads(staged.read_text()) if staged.is_file() else {}
        if staged.get("commit") != shipped["commit"] or staged.get("profile") != shipped["profile"]:
            raise ValueError(f"build/{simulator} does not model the SDK runtime's os30; run make -C src/halflife gpu-qualify")
    files = {p.relative_to(ROOT / "dist/halflife").as_posix(): p.read_bytes()
             for p in (ROOT / "dist/halflife").rglob("*") if p.is_file()}
    instance = json.loads(files["Assets/halflife/thinkelastic.halflife/halflife.json"])
    bindings = {slot["id"]: slot["filename"] for slot in instance["instance"]["data_slots"]}
    files[f"{COMMON}/halflife.elf"] = elf.read_bytes()
    build_extras(ROOT / "build/extras.pak")
    files[f"{COMMON}/extras.pak"] = (ROOT / "build/extras.pak").read_bytes()
    if hashlib.sha256(files[f"{COMMON}/extras.pak"]).hexdigest() != receipt["assets"]["extras.pak"]:
        raise ValueError("engine UI assets differ from the gameplay-tested assets")
    for name, expected in PINS.items():
        contents = (ROOT / "runtime/pocket" / name).read_bytes()
        if hashlib.sha256(contents).hexdigest() != expected:
            raise ValueError(f"runtime hash mismatch: {name}")
        files[f"{COMMON if name == 'os.bin' else CORE}/{name}"] = contents
    if runtime_receipt() is not None:
        files["Verification/sdk-runtime.json"] = runtime_receipt().read_bytes()
    for p in (ROOT / "LICENSES").iterdir():
        if p.is_file(): files[f"LICENSES/{p.name}"] = p.read_bytes()
    files["NOTICE"] = (ROOT / "NOTICE").read_bytes()
    files["Source/halflife-engine-source.zip"] = source_archive(xash)
    files["Verification/gameplay.json"] = encoded(receipt)
    boot_checks = ROOT / "build/boot-console-tests/verification.json"
    if boot_checks.exists():
        boot = json.loads(boot_checks.read_text())
        runs = [run for run in boot.get("runs", []) if run["elf_sha256"] == receipt["elf_sha256"]]
        if boot.get("passed") and len(runs) == 3:
            for run in runs:
                summary = boot_checks.parent / run["name"] / "summary.json"
                if hashlib.sha256(summary.read_bytes()).hexdigest() != run["summary_sha256"]:
                    raise ValueError("boot-console test output changed: " + run["name"])
            files["Verification/boot-console.json"] = encoded(boot)
    reports=("gpu-benchmark","gpu-triangle-rtl","gpu-geometry-rtl","gpu-fog-benchmark","gpu-regression") if gpu else ("renderer-benchmark", "gpu-rtl")
    for name in reports:
        path = ROOT / "build" / name / "verification.json"
        if path.exists():
            report = json.loads(path.read_text())
            if gpu and name.endswith("-rtl"):
                if not report.get("passed") or any(not Path(p).is_file() or hashlib.sha256(Path(p).read_bytes()).hexdigest()!=h
                    for p,h in report.get("source_sha256",{}).items()):
                    raise ValueError("rerun the native triangle and geometry RTL tests before packaging")
                if shipped_core is not None and str(shipped_core / "hlp-profile.json") not in report["source_sha256"]:
                    raise ValueError(f"{name} did not test the SDK runtime's os30 profile; run make -C src/halflife gpu-rtl")
            if report.get("passed") and (name.endswith("-rtl") or report.get("elf_sha256") == receipt["elf_sha256"]):
                files[f"Verification/{name}.json"] = encoded(report)
        elif gpu and name.endswith("-rtl"):
            raise ValueError(f"missing {name} verification")
    for module in (xash, "hlsdk"):
        files[f"Verification/{module}-build.json"] = (ROOT / f"build/{module}/build.json").read_bytes()
        files[f"Verification/{module}-pocket.patch"] = (ROOT / f"build/{module}/pocket.patch").read_bytes()
    files["Verification/qsim-source.json"] = (ROOT / f"build/{simulator}/source-receipt.json").read_bytes()
    performance = ROOT / "build/game-profile/verification.json"
    if performance.exists():
        report = json.loads(performance.read_text())
        if report.get("elf_sha256") == receipt["elf_sha256"]:
            files["Verification/cpu-cost-model.json"] = encoded(report)
    files["README.txt"] = (
        "HALF-LIFE FOR ANALOGUE POCKET\n\n"
        "Xash3D FWGS and hlsdk-portable on openfpgaOS. The os30 GPU draws the world,\n"
        "models and effects; sound effects play on the hardware mixer.\n"
        "Preview release: every campaign map loads and plays in the simulator's\n"
        "gameplay tests (Verification/gameplay.json); Pocket performance is still\n"
        "being measured.\n\n"
        "This archive contains NO Valve game data. You need your own Half-Life.\n\n"
        "INSTALLING\n"
        "1. Extract Cores, Assets and Platforms onto the root of the SD card.\n"
        "2. Convert your valve folder into one archive with the source tools:\n"
        "     make -C src/halflife prepare-data VALVE=/path/to/Half-Life/valve\n"
        "   (or python3 tools/prepare_valve.py /path/to/valve hlvalve.pak)\n"
        "3. Copy hlvalve.pak to Assets/halflife/common/.\n\n"
        "CONTROLS\n"
        "D-pad walk/turn; A fire; B use; X jump; Y crouch; Start menu.\n"
        "L1+Left/Right strafe; R1+A/B look up/down; R1+X/Y next/previous weapon.\n"
        "Select+A alternate fire; Select+B last weapon; Select+X flashlight;\n"
        "Select+Y reload; Select+Up/Down look; Select+L/R previous/next weapon;\n"
        "Select+Start quicksave. Quickload is in the menu (Load Game).\n"
        "Docked controller: left stick moves, right stick looks, R2 fire,\n"
        "L2 alternate fire, R3 last weapon, L3 crouch lock.\n"
        "Xbox Wireless Controller through a ChisLink: the same, View is Select and\n"
        "Menu is Start. The first time, hold its pair button.\n\n"
        "SAVES\n"
        "Saves live under Saves/halflife/ in two alternating banks (the ten\n"
        "halflife_*.sav files); do not replace them with desktop .sav files.\n"
        "Quit from the game's menu to finish saving; sleep is not supported.\n\n"
        "Source/ holds the corresponding engine source; LICENSES/ and NOTICE\n"
        "cover the licenses. Half-Life is a trademark of Valve Corporation; this\n"
        "port is not affiliated with or endorsed by Valve.\n"
    ).encode()
    # Missing game data is an explicit installation requirement; NV payloads are
    # created by the Pocket and are deliberately absent from update archives.
    external = {4, *range(10, 20)}
    for slot, name in bindings.items():
        if slot not in external and f"{COMMON}/{name}" not in files:
            raise ValueError(f"missing boot payload: {name}")
    for name in files:
        if name.startswith("Verification/"):
            files[name] = portable(files[name])
    check_portable(files)
    manifest = {"kind": "half-life-development", "renderer":args.renderer,"gameplay_simulator_verified": True,
                "physical_pocket_verified": False, "hardware_performance_verified": False,
                "user_supplied": ["Assets/halflife/common/hlvalve.pak"],
                "pocket_managed": [f"halflife_{i}.sav" for i in range(10)],
                "files": {name: hashlib.sha256(data).hexdigest() for name, data in sorted(files.items())}}
    files["manifest.json"] = encoded(manifest)
    output = ROOT / ("build/halflife-gpu-pocket.zip" if gpu else "build/halflife-pocket.zip")
    with zipfile.ZipFile(output, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data in sorted(files.items()): add_file(archive, name, data)
    with zipfile.ZipFile(output) as archive:
        if archive.testzip() is not None:
            raise ValueError("package CRC verification failed")
        for name, digest in manifest["files"].items():
            if hashlib.sha256(archive.read(name)).hexdigest() != digest:
                raise ValueError(f"package hash mismatch: {name}")
    print(f"Verified core package: {output} (simulator-tested; physical Pocket untested; Valve assets required)")


if __name__ == "__main__":
    main()
