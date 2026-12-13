#!/usr/bin/env python3
"""Copy the local openfpgaSDK into the standard game-port layout."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
BASE_PINS = {
    "os30.rbf_r": "80f46823357f99139e0a31e831510c2de5357a8c2afd2de41c38be3d42f3561e",
    "os.bin": "054abd4b3d2c57d55b4ecec23f2fcaa3703206db3df14ebe7793c22941d34ef7",
    "loader.bin": "fc1f8d37eb0fb322006b4428f0b59d2801c9b74978bd3f24103f5f9bbfca3c99",
}


def published_pins(published):
    """Validate the runtime hashes and qualification in a Make publish receipt."""
    pins = published["runtime"]
    if set(pins) != set(BASE_PINS) or any(
            not isinstance(v, str) or len(v) != 64 or any(c not in "0123456789abcdef" for c in v)
            for v in pins.values()):
        raise ValueError("Invalid SDK runtime publish receipt")
    qualification = published.get("fpga_qualification", {})
    if (not all(qualification.get(k) for k in ("passed", "timing_met", "assembly_met", "memory_init_met"))
            or qualification.get("bitstream_sha256") != pins["os30.rbf_r"]):
        raise ValueError("Published SDK FPGA is not qualified")
    return pins


def runtime_pins(root=ROOT):
    """Use the matched runtime recorded after the upstream `make sdk` publish."""
    receipt = Path(root) / "src/halflife/vendor/sdk-publish.json"
    if not receipt.exists():
        return dict(BASE_PINS)
    return published_pins(json.loads(receipt.read_text()))


PINS = runtime_pins()


def kernel_pins(root=ROOT):
    """SDK kernel files the pinned FPGA core pairs with (src/halflife/vendor/core-pin.json).

    These are inputs of the next core build, not the port's deployed runtime:
    runtime/pocket keeps the kernel matched to the FPGA image it ships with
    until a build from the pin replaces both together."""
    pin = Path(root) / "src/halflife/vendor/core-pin.json"
    return dict(json.loads(pin.read_text())["kernel"]["files"]) if pin.exists() else {}


KERNEL_PINS = kernel_pins()


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify_runtime(root=ROOT):
    root = Path(root)
    manifest = {}
    for line in (root / "runtime/MANIFEST").read_text().splitlines():
        if line and not line.startswith("#"):
            checksum, name = line.split()
            manifest[name.removeprefix("./")] = checksum
    for name, expected in runtime_pins(root).items():
        path = root / "runtime/pocket" / name
        if digest(path) != expected:
            raise ValueError("SDK runtime hash mismatch: " + name)
        if hashlib.md5(path.read_bytes()).hexdigest() != manifest.get("pocket/" + name):
            raise ValueError("SDK publish manifest mismatch: " + name)


def verify_sdk_kernel(source):
    """The SDK must publish exactly the kernel the core pin pairs with."""
    manifest = {}
    for line in (Path(source) / "runtime/MANIFEST").read_text().splitlines():
        if line and not line.startswith("#"):
            checksum, name = line.split()
            manifest[name.removeprefix("./")] = checksum
    for name, expected in KERNEL_PINS.items():
        path = Path(source) / "runtime/pocket" / name
        if digest(path) != expected:
            raise ValueError("SDK kernel differs from src/halflife/vendor/core-pin.json: " + name)
        if hashlib.md5(path.read_bytes()).hexdigest() != manifest.get("pocket/" + name):
            raise ValueError("SDK publish manifest mismatch: " + name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=ROOT.parent / "openfpgaSDK")
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    if args.verify:
        verify_runtime()
        print("SDK runtime matches its published manifest")
        return
    source = args.source.resolve()
    verify_sdk_kernel(source)
    # The SDK root Makefile is a distributed entry point, not a port-specific
    # wrapper. Copy it along with the examples used by its bare clean target.
    paths = [source / "Makefile"]
    for directory in ("src/sdk", "src/apps", "dist/sdk"):
        paths += list((source / directory).rglob("*"))
    paths += list((source / "scripts").glob("*.sh"))
    # The port's own frame model is src/halflife/tools/qsim (its README.md);
    # the root tools/qsim is the SDK's simulator and is not used by this port.
    for directory in ("src/tools/phdp",):
        paths += [p for p in (source / directory).iterdir()
                  if p.name in ("Makefile", "REUSE.toml") or p.suffix in (".c", ".h", ".md")]
    # runtime/ is not copied: the port's runtime/pocket set (FPGA + kernel +
    # loader) is published together by the FPGA flow, never mixed from the SDK.
    paths += [source / name for name in ("tools/sdk-container.sh", "tools/oci.sh", "tools/docker/Dockerfile.firmware")]
    paths = sorted(p for p in paths if p.is_file() and not p.is_symlink()
                   and "__pycache__" not in p.parts)
    hashes = {}
    for src in paths:
        rel = src.relative_to(source)
        dest = ROOT / rel
        hashes[rel.as_posix()] = digest(src)
        dest.parent.mkdir(parents=True, exist_ok=True)
        if not dest.is_file() or digest(dest) != hashes[rel.as_posix()]:
            shutil.copy2(src, dest)
    commit = subprocess.check_output(["git", "-C", str(source), "rev-parse", "HEAD"], text=True).strip()
    dirty = subprocess.check_output(["git", "-C", str(source), "status", "--porcelain", "-uno"], text=True).splitlines()
    receipt = {"reference": str(source), "commit": commit, "dirty": dirty,
               "files": hashes, "runtime": runtime_pins(), "kernel": KERNEL_PINS,
               "qualification": "SDK provenance; Half-Life hardware performance requires device testing"}
    (ROOT / "src/halflife/vendor/reference.json").write_text(json.dumps(receipt, indent=2) + "\n")
    # src/halflife/vendor/sdk-publish.json records the port's own FPGA publish; keep it.
    (ROOT / "src/halflife/.sdk-imported").write_text(commit + "\n")
    print(f"Copied {len(hashes)} SDK/runtime files from {source}")


if __name__ == "__main__":
    main()
