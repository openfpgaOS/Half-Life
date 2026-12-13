#!/usr/bin/env python3
"""Stage the Half-Life FPGA core from one pinned openfpgaCore source.

src/halflife/vendor/core-pin.json names everything a fit consumes:
  * an openfpgaCore commit, exported with `git archive` (read-only),
  * optionally a profile patch ("patch" entry) for a commit that predates a
    needed core change; none since openfpgaCore 0.9.7, whose standard os30
    (`make build VARIANT=os30`) is the Half-Life profile,
  * the generated inputs git does not track, by SHA-256: the os30 CPU netlist
    and the boot ROM (firmware.mif) from the core working tree, and
  * the published SDK kernel (runtime os.bin + loader.bin, read from the
    pinned SDK commit) the boot ROM was linked with; firmware.mif is the BRAM
    half of that one link.
There is no pinned archive, working-tree RTL copy or text patching step, and
no firmware is built: the staged core embeds the pinned MIF untouched and is
packaged with the pinned os.bin. Nothing is written to sibling repositories.
"""
from pathlib import Path
import argparse
import hashlib
import io
import json
import shutil
import subprocess
import tarfile

ROOT = Path(__file__).resolve().parents[1]
PIN = ROOT / "src/halflife/vendor/core-pin.json"
TARGET = "src/fpga/targets/pocket"
# Order-only prerequisites of the core Makefile's CPU rule. git archive omits
# submodule contents; the netlist is staged, so sbt never runs.
SUBMODULE_MARKERS = ("src/fpga/vendor/vexriscv/VexiiRiscv/build.sbt",
                     "src/fpga/vendor/vexriscv/VexiiRiscv/ext/SpinalHDL/build.sbt")


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def load_pin(path=PIN):
    return json.loads(Path(path).read_text())


def _resolve(base, value):
    path = Path(value)
    return path if path.is_absolute() else (base / path).resolve()


def checked_copy(source, destination, expected, what):
    if not source.is_file():
        raise ValueError(f"{what} missing: {source}")
    if sha(source) != expected:
        raise ValueError(f"{what} differs from the pin ({source}); never mix links")
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, destination)


def export_commit(core, commit, output):
    full = subprocess.run(["git", "-C", str(core), "rev-parse", "--verify", commit + "^{commit}"],
                          check=True, capture_output=True, text=True).stdout.strip()
    data = subprocess.run(["git", "-C", str(core), "archive", "--format=tar", full],
                          check=True, capture_output=True).stdout
    with tarfile.open(fileobj=io.BytesIO(data)) as archive:
        for member in archive.getmembers():
            path = Path(member.name)
            if path.is_absolute() or ".." in path.parts:
                raise ValueError("Unexpected archive member: " + member.name)
        archive.extractall(output, filter="data")
    return full


def stage_project(output, pin_path=PIN, core=None, sdk=None):
    """Export the pinned core, apply the profile patch and add pinned inputs."""
    pin = load_pin(pin_path)
    output = Path(output)
    if output.exists():
        raise ValueError("Use a new output directory; an existing build is never overwritten")
    core = Path(core) if core else _resolve(ROOT, pin["core"]["repository"])
    sdk = Path(sdk) if sdk else _resolve(ROOT, pin["kernel"]["repository"])
    output.mkdir(parents=True)
    commit = export_commit(core, pin["core"]["commit"], output)
    patch = pin.get("patch")
    if patch:
        patch_path = ROOT / patch["path"]
        if sha(patch_path) != patch["sha256"]:
            raise ValueError("Half-Life core patch differs from its pin")
        subprocess.run(["patch", "-p1", "--batch", "--forward", "--no-backup-if-mismatch",
                        "-d", str(output), "-i", str(patch_path)],
                       check=True, capture_output=True, text=True)
    for name, digest in pin["core"]["generated"].items():
        checked_copy(core / name, output / name, digest, "Generated core input " + name)
    for name in SUBMODULE_MARKERS:
        marker = output / name
        if not marker.exists():
            marker.parent.mkdir(parents=True, exist_ok=True)
            source = core / name
            marker.write_bytes(source.read_bytes() if source.is_file() else b"")
    runtime = output / "runtime/pocket"
    kernel_commit = pin["kernel"]["commit"]
    for name, digest in pin["kernel"]["files"].items():
        # From the pinned SDK commit, not its working tree: the SDK moves on
        # while a release keeps the kernel it was qualified with.
        blob = subprocess.run(["git", "-C", str(sdk), "show", f"{kernel_commit}:runtime/pocket/{name}"],
                              capture_output=True)
        if blob.returncode or hashlib.sha256(blob.stdout).hexdigest() != digest:
            raise ValueError(f"SDK kernel {name} at {kernel_commit[:12]} differs from the pin; never mix links")
        runtime.mkdir(parents=True, exist_ok=True)
        (runtime / name).write_bytes(blob.stdout)
    profile = pin["profile"]
    receipt = {"status": "staged; requires fresh RTL, fit and timing qualification",
               "build_system": "openfpgaCore make build " + " ".join(profile["make"]),
               "core_commit": commit, "core_patch_sha256": patch["sha256"] if patch else None,
               "pin_sha256": sha(pin_path), "profile": profile,
               "quartus_output_dir": f"{TARGET}/bld/{profile['job']}/output_files",
               "cpu_gpu_clock_mhz": profile["cpu_gpu_clock_mhz"],
               # Feature flags read by the package/deploy verifiers.
               "wide_geometry": True, "polygon_offset": True, "geometry_fetch": True,
               "trim_unused": True, "blend_registers": False,
               "kernel": {"source": pin["kernel"]["repository"], "commit": pin["kernel"]["commit"],
                          "api_version": pin["kernel"]["api_version"],
                          "mixer_mixdown": pin["kernel"]["mixer_mixdown"],
                          "files": dict(pin["kernel"]["files"])},
               "cpu_source": "pinned generated os30 CPU netlist (configs/os30.cfg)",
               "source_sha256": {}}
    for path in sorted(output.rglob("*")):
        if path.is_file() and not path.is_symlink():
            receipt["source_sha256"][str(path.relative_to(output))] = sha(path)
    (output / "source-receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")
    return output / TARGET


def verify_project(project, pin_path=PIN):
    """Refuse a staged project whose inputs drifted from the pin or receipt."""
    project = Path(project)
    receipt = json.loads((project / "source-receipt.json").read_text())
    if receipt.get("pin_sha256") != sha(pin_path):
        raise ValueError("src/halflife/vendor/core-pin.json changed; stage a new CORE_BUILD")
    for name, digest in receipt["source_sha256"].items():
        if sha(project / name) != digest:
            raise ValueError("Staged input changed: " + name)
    return receipt


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--pin", type=Path, default=PIN)
    parser.add_argument("--core", type=Path, help="openfpgaCore checkout (default: pin repository)")
    parser.add_argument("--sdk", type=Path, help="openfpgaSDK checkout (default: pin repository)")
    parser.add_argument("--verify", action="store_true", help="check an existing staged project")
    args = parser.parse_args()
    if args.verify:
        verify_project(args.out.resolve(), args.pin)
        print("Staged core matches its pin and receipt")
    else:
        print(stage_project(args.out.resolve(), args.pin, args.core, args.sdk))
