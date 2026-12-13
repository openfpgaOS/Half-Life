#!/usr/bin/env python3
"""Copy the local openfpgaSDK into the standard game-port layout.

  (default)  import: copy the SDK files and record the import
  --verify   check runtime/pocket against the active runtime receipt
  --record   record an SDK whose files are already in place (nothing is copied,
             dist/ is never touched): src/halflife/vendor/reference.json and
             src/halflife/.sdk-imported
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
BASE_PINS = {
    "os30.rbf_r": "80f46823357f99139e0a31e831510c2de5357a8c2afd2de41c38be3d42f3561e",
    "os.bin": "054abd4b3d2c57d55b4ecec23f2fcaa3703206db3df14ebe7793c22941d34ef7",
    "loader.bin": "fc1f8d37eb0fb322006b4428f0b59d2801c9b74978bd3f24103f5f9bbfca3c99",
}


# The release runtime is the unmodified SDK set, described by SDK_RUNTIME. A
# Half-Life FPGA publish (tools/record_sdk_publish.py, the fragment-core flow)
# writes FPGA_PUBLISH and then takes precedence, as it replaces runtime/pocket.
SDK_RUNTIME = "src/halflife/vendor/sdk-runtime.json"
FPGA_PUBLISH = "src/halflife/vendor/sdk-publish.json"


def _hex_pins(pins, what):
    if not isinstance(pins, dict) or set(pins) != set(BASE_PINS) or any(
            not isinstance(v, str) or len(v) != 64 or any(c not in "0123456789abcdef" for c in v)
            for v in pins.values()):
        raise ValueError("Invalid " + what)
    return dict(pins)


def sdk_runtime_pins(receipt):
    """Validate an SDK runtime receipt (SDK_RUNTIME) and return its pins."""
    if receipt.get("kind") != "openfpgaSDK runtime":
        raise ValueError("Invalid SDK runtime receipt")
    pins = _hex_pins(receipt.get("runtime"), "SDK runtime receipt")
    core = receipt.get("core", {})
    if not receipt.get("sdk", {}).get("commit") or not core.get("commit") or \
            not core.get("timing", {}).get("all_checks_pass"):
        raise ValueError("SDK runtime receipt does not record a timing-clean core")
    return pins


def receipt_pins(receipt):
    """Pins of either receipt kind, as packaged in Verification/sdk-runtime.json."""
    return published_pins(receipt) if "fpga_qualification" in receipt else sdk_runtime_pins(receipt)


def runtime_receipt(root=ROOT):
    """Path of the receipt that describes runtime/pocket, or None."""
    for name in (FPGA_PUBLISH, SDK_RUNTIME):
        if (Path(root) / name).exists():
            return Path(root) / name
    return None


def published_pins(published):
    """Validate the runtime hashes and qualification in a Make publish receipt."""
    pins = _hex_pins(published.get("runtime"), "SDK runtime publish receipt")
    qualification = published.get("fpga_qualification", {})
    if (not all(qualification.get(k) for k in ("passed", "timing_met", "assembly_met", "memory_init_met"))
            or qualification.get("bitstream_sha256") != pins["os30.rbf_r"]):
        raise ValueError("Published SDK FPGA is not qualified")
    return pins


def runtime_pins(root=ROOT):
    """The runtime/pocket hashes of the active receipt (BASE_PINS without one)."""
    receipt = runtime_receipt(root)
    if receipt is None:
        return dict(BASE_PINS)
    return receipt_pins(json.loads(receipt.read_text()))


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


# What the port takes unchanged from the SDK (CLAUDE.md "SDK-owned"); --record
# compares exactly these tracked files with the SDK commit.
SDK_OWNED = ("Makefile", "GETTING_STARTED.md", "CLAUDE.md", "AGENTS.md", "LICENSE", "REUSE.toml",
             "src/sdk", "src/apps", "src/tools", "scripts", "runtime", "tools/qsim", "tools/docker",
             "tools/oci.sh", "tools/sdk-container.sh", "tools/check_release_packaging.py",
             "tools/slotscan_prep.py")


def sdk_versions(files):
    """(SDK release, API) versions from an SDK tree's release notes and of_version.h."""
    import re
    notes = re.search(r"v(\d+\.\d+\.\d+)", files.get("RELEASE_NOTES.md", b"").decode().split("\n", 1)[0])
    header = files["src/sdk/include/of_version.h"].decode()
    api = ".".join(re.search(r"#define OF_API_VERSION_" + part + r"\s+(\d+)", header)[1]
                   for part in ("MAJOR", "MINOR", "PATCH"))
    return (notes[1] if notes else None), api


def record(source):
    """Record an SDK whose files are already in place; copy nothing."""
    import io
    import tarfile
    commit = subprocess.check_output(["git", "-C", str(source), "rev-parse", "HEAD"], text=True).strip()
    dirty = subprocess.check_output(["git", "-C", str(source), "status", "--porcelain", "-uno"], text=True).splitlines()
    if dirty:
        raise ValueError("SDK source has uncommitted changes to tracked files: " + "; ".join(dirty))
    archive = subprocess.run(["git", "-C", str(source), "archive", commit, *SDK_OWNED, "RELEASE_NOTES.md"],
                             check=True, capture_output=True).stdout
    files, links = {}, {}
    with tarfile.open(fileobj=io.BytesIO(archive)) as tar:
        for member in tar.getmembers():
            if member.isfile():
                files[member.name] = tar.extractfile(member).read()
            elif member.issym():
                links[member.name] = member.linkname
    sdk_version, api_version = sdk_versions(files)
    files.pop("RELEASE_NOTES.md", None)
    problems = [name for name, data in files.items()
                if not (ROOT / name).is_file() or (ROOT / name).read_bytes() != data]
    problems += [name for name, target in links.items()
                 if not (ROOT / name).is_symlink() or str((ROOT / name).readlink()) != target]
    if problems:
        raise ValueError(f"{len(problems)} SDK-owned files differ from {commit[:7]}: " + ", ".join(sorted(problems)[:10]))
    receipt_path = runtime_receipt()
    receipt = {"reference": os.path.relpath(source, ROOT),
               "commit": commit, "sdk_version": sdk_version, "api_version": api_version, "dirty": dirty,
               "build_system": "SDK-owned paths taken unchanged from openfpgaSDK (CLAUDE.md)",
               "sdk_owned": list(SDK_OWNED),
               "files": {name: hashlib.sha256(files[name]).hexdigest() for name in sorted(files)},
               "symlinks": dict(sorted(links.items())),
               "runtime": runtime_pins(),
               "runtime_receipt": str(receipt_path.relative_to(ROOT)) if receipt_path else None,
               "qualification": "SDK provenance; Half-Life hardware performance requires device testing"}
    (ROOT / "src/halflife/vendor/reference.json").write_text(json.dumps(receipt, indent=2) + "\n")
    (ROOT / "src/halflife/.sdk-imported").write_text(commit + "\n")
    print(f"Recorded SDK {sdk_version} (API {api_version}) at {commit[:7]}: {len(files)} files, {len(links)} links")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--source", type=Path, default=ROOT.parent / "openfpgaSDK")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--verify", action="store_true")
    mode.add_argument("--record", action="store_true")
    args = parser.parse_args()
    if args.verify:
        verify_runtime()
        print("SDK runtime matches its published manifest")
        return
    if args.record:
        record(args.source.resolve())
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
