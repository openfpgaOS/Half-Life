#!/usr/bin/env python3
"""Copy only changed Half-Life files, preserving saves and checking readback."""
import argparse
import getpass
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import tempfile
import zipfile
from bootstrap import PINS, BASE_PINS, receipt_pins
from check_elf import check_elf

ROOT = Path(__file__).resolve().parents[1]
CORE = "Cores/thinkelastic.halflife"
COMMON = "Assets/halflife/common"
GAME_ARCHIVE = f"{COMMON}/hlvalve.pak"
STAGING_NOTES = {"README.txt", "LOCAL-GAME-DATA.txt"}


def is_payload(name):
    return (name.startswith((CORE + "/", "Assets/halflife/")) or
            name == "Platforms/halflife.json") and Path(name).suffix.lower() != ".sav"


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def experimental_runtime(archive, manifest, payloads, runtime):
    """Check an explicitly selected overclock without claiming timing closure."""
    files = manifest["files"]
    qualification = json.loads(archive.read("Verification/fpga-qualification.json"))
    experiment = json.loads(archive.read("Verification/fpga-experiment.json"))
    build = json.loads(archive.read("Verification/fpga-build.json"))
    sources = json.loads(archive.read("Verification/fpga-sources.json"))
    offset = sources.get("polygon_offset", False)
    fetch = sources.get("geometry_fetch", False)
    indexed = build.get("indexed_fetch", False)
    if indexed and not fetch:
        raise ValueError("Indexed GPU fetch requires the geometry-fetch engine")
    if (manifest.get("fpga_polygon_offset", False) != offset or
            manifest.get("fpga_geometry_fetch", False) != fetch or
            manifest.get("fpga_indexed_fetch", False) != indexed):
        raise ValueError("Experimental GPU feature profile differs from its source receipt")
    if offset or fetch:
        model = json.loads(archive.read("Verification/qsim-source.json"))
        offload = json.loads(archive.read("Verification/fragment-offload.json"))
        if (model.get("polygon_offset", False) != offset or
                model.get("geometry_fetch", False) != fetch or not offload.get("passed") or
                model.get("indexed_fetch", False) != indexed or
                (fetch and not offload.get("geometry_fetch_verified")) or
                (indexed and not offload.get("indexed_fetch_verified")) or
                offload.get("elf_sha256") != payloads[f"{COMMON}/halflife.elf"] or
                offload.get("gameplay_receipt_sha256") != files["Verification/gameplay.json"]):
            raise ValueError("Experimental GPU features lack matching gameplay verification")
    if (not manifest.get("fpga_fragment_extension") or not experiment.get("experimental") or
            experiment.get("qualification_sha256") != files["Verification/fpga-qualification.json"] or
            experiment.get("source_receipt_sha256") != files["Verification/fpga-sources.json"] or
            experiment.get("bitstream_sha256") != payloads[f"{CORE}/os30.rbf_r"] or
            any(experiment.get(k) != v for k, v in qualification.items() if k != "limitations") or
            not all(experiment.get(k) for k in ("assembly_met", "memory_init_met")) or
            "Fitter Status : Successful" not in experiment.get("fit_summary", "") or
            manifest.get("cpu_gpu_clock_mhz") != experiment.get("cpu_gpu_clock_mhz")):
        raise ValueError("Experimental FPGA artifact or build evidence mismatch")
    if (not build.get("build_completed") or
            build.get("experiment_receipt_sha256") != files["Verification/fpga-experiment.json"] or
            build.get("qualification_sha256") != files["Verification/fpga-qualification.json"] or
            build.get("source_receipt_sha256") != files["Verification/fpga-sources.json"] or
            build.get("bitstream_sha256") != experiment["bitstream_sha256"] or
            build.get("cpu_gpu_clock_mhz") != experiment["cpu_gpu_clock_mhz"] or
            build.get("timing_closed_at_100mhz") != qualification.get("timing_met")):
        raise ValueError("Experimental FPGA verification does not match this build")
    kernel = sources.get("kernel")
    if kernel:
        # A pinned-core FPGA embeds the boot ROM of the SDK kernel it was
        # staged with; that kernel, not the base package's, must ship with it.
        runtime = dict(runtime, **{name: kernel["files"][name] for name in ("os.bin", "loader.bin")})
    for name, field in (("os.bin", "os_sha256"), ("loader.bin", "loader_sha256")):
        payload = f"{COMMON if name == 'os.bin' else CORE}/{name}"
        if build.get(field) != runtime[name] or payloads[payload] != runtime[name]:
            raise ValueError("Experimental FPGA and SDK firmware are from different builds")
    tests = build.get("rtl_tests", {})
    if not tests:
        raise ValueError("Experimental FPGA has no RTL verification")
    if fetch and not {'gpu-fetch-rtl', 'geometry-fetch-rtl'} <= tests.keys():
        raise ValueError("GPU geometry fetch lacks integrated and standalone RTL verification")
    for name, test in tests.items():
        path = f"Verification/{name}.json"
        if (not test.get("passed") or test.get("sha256") != files.get(path) or
                not json.loads(archive.read(path)).get("passed")):
            raise ValueError("Experimental FPGA RTL verification mismatch: " + name)
    return dict(runtime, **{"os30.rbf_r": experiment["bitstream_sha256"]})


def package_payloads(package, *, experimental=False):
    """Bind a staged tree to its tested package, including a custom FPGA."""
    # Older packages used the original SDK set; a newer package carries the
    # matched Makefile publish receipt, independent of the active local SDK.
    runtime = dict(BASE_PINS)
    published = None
    with zipfile.ZipFile(package) as archive:
        manifest = json.loads(archive.read("manifest.json"))
        files = manifest["files"]
        if set(archive.namelist()) != set(files) | {"manifest.json"}:
            raise ValueError("Package inventory differs from its manifest")
        if "Verification/sdk-runtime.json" in files:
            published = json.loads(archive.read("Verification/sdk-runtime.json"))
            runtime = dict(receipt_pins(published))
        payloads = {}
        for name, expected in files.items():
            path = PurePosixPath(name)
            if path.is_absolute() or ".." in path.parts or path.as_posix() != name:
                raise ValueError("Unsafe package path: " + name)
            with archive.open(name) as stream:
                if hashlib.file_digest(stream, "sha256").hexdigest() != expected:
                    raise ValueError("Package hash mismatch: " + name)
            if path.parts[0] in ("Cores", "Assets", "Platforms"):
                if not is_payload(name):
                    raise ValueError("Unexpected deployment payload: " + name)
                payloads[name] = expected
        gameplay = json.loads(archive.read("Verification/gameplay.json"))
        if not gameplay.get("passed") or gameplay["elf_sha256"] != payloads[f"{COMMON}/halflife.elf"]:
            raise ValueError("Package executable differs from its gameplay verification")
        payloads[f"{COMMON}/hlvalve.pak"] = gameplay["assets"]["hlvalve.pak"]
        if manifest.get("fpga_experimental"):
            if not experimental:
                raise ValueError("Experimental FPGA package requires --experimental")
            runtime = experimental_runtime(archive, manifest, payloads, runtime)
        elif manifest.get("fpga_fragment_extension"):
            qualification = json.loads(archive.read("Verification/fpga-qualification.json"))
            if (not all(qualification.get(k) for k in ("passed", "timing_met", "assembly_met")) or
                    qualification.get("worst_slack_ns", -1) < 0 or
                    qualification["source_receipt_sha256"] != files["Verification/fpga-sources.json"] or
                    qualification["bitstream_sha256"] != payloads[f"{CORE}/os30.rbf_r"]):
                raise ValueError("Fragment FPGA has not passed package qualification")
            runtime["os30.rbf_r"] = qualification["bitstream_sha256"]
            if published and "fpga_qualification" in published and (published["runtime"]["os30.rbf_r"] != qualification["bitstream_sha256"] or
                              published["core_source_receipt_sha256"] != qualification["source_receipt_sha256"]):
                raise ValueError("Fragment FPGA and SDK firmware are from different builds")
    return payloads, runtime


def find_card():
    candidates = set()
    for parent in (Path("/run/media") / getpass.getuser(), Path("/media") / getpass.getuser(),
                   Path("/Volumes"), Path("/mnt")):
        if parent.is_dir():
            candidates.update(p.resolve() for p in parent.iterdir()
                              if (p / "Cores").is_dir() and (p / "Assets").is_dir())
    if len(candidates) != 1:
        raise ValueError("Insert the Pocket SD card or select it with SDCARD=/path/to/card; "
                         f"found {len(candidates)} candidate cards")
    return candidates.pop()


def install(source, card, *, package=None, dry_run=False, verify_game_data=False, experimental=False):
    source, card = Path(source).resolve(), Path(card).resolve()
    if not card.is_dir() or not (card / "Cores").is_dir() or not (card / "Assets").is_dir():
        raise ValueError(f"Not a mounted Pocket SD-card folder: {card}")
    fs = os.statvfs(card)
    if not dry_run and (fs.f_flag & getattr(os, "ST_RDONLY", 1) or not os.access(card, os.W_OK)):
        raise PermissionError(f"SD card is read-only in this session: {card}. No files copied.")
    required = ["Cores/thinkelastic.halflife/core.json", "Cores/thinkelastic.halflife/data.json",
                "Cores/thinkelastic.halflife/input.json", "Cores/thinkelastic.halflife/video.json",
                "Cores/thinkelastic.halflife/audio.json", "Cores/thinkelastic.halflife/os30.rbf_r",
                "Cores/thinkelastic.halflife/loader.bin", "Platforms/halflife.json",
                "Assets/halflife/common/halflife.elf", "Assets/halflife/common/os.bin",
                "Assets/halflife/common/halflife.ini",
                "Assets/halflife/common/hlvalve.pak", "Assets/halflife/common/extras.pak",
                "Assets/halflife/thinkelastic.halflife/halflife.json"]
    for name in required:
        if not (source / name).is_file():
            raise ValueError("Incomplete build; run make -C src/halflife prepare-data and make build: " + name)
    core_dir, common = source / "Cores/thinkelastic.halflife", source / "Assets/halflife/common"
    core = json.loads((core_dir / "core.json").read_text())["core"]
    if core["magic"] != "APF_VER_1" or core["metadata"]["platform_ids"] != ["halflife"]:
        raise ValueError("Incorrect Half-Life core identity")
    check_elf(common / "halflife.elf")
    if experimental and not package:
        raise ValueError("Experimental deployment requires its verified package")
    expected_files, runtime = package_payloads(package, experimental=experimental) if package else (None, PINS)
    for name, expected in runtime.items():
        if digest((common if name == "os.bin" else core_dir) / name) != expected:
            raise ValueError("Runtime hash mismatch: " + name)
    slots = json.loads((core_dir / "data.json").read_text())["data"]["data_slots"]
    slot_ids = {s["id"] for s in slots}
    if len(slot_ids) != len(slots):
        raise ValueError("Duplicate core data slots")
    instance = json.loads((source / "Assets/halflife/thinkelastic.halflife/halflife.json").read_text())["instance"]
    bindings = instance["data_slots"]
    expected = {1: "os.bin", 2: "halflife.ini", 3: "halflife.elf", 4: "hlvalve.pak", 5: "extras.pak"}
    expected.update({10+i: f"halflife_{i}.sav" for i in range(10)})
    if (len(bindings) != len(expected) or {s["id"]: s["filename"] for s in bindings} != expected
            or not set(expected) <= slot_ids):
        raise ValueError("Incorrect game boot/save-slot bindings")
    if "ELF=halflife.elf\n" not in (common / "halflife.ini").read_text():
        raise ValueError("Launcher ELF mismatch")
    files = {}
    for path in sorted(source.rglob("*")):
        if path.is_symlink():
            raise ValueError("Unexpected symlink in deployment source: " + str(path))
        if not path.is_file():
            continue
        name = path.relative_to(source).as_posix()
        if name in STAGING_NOTES:
            continue
        if not is_payload(name):
            raise ValueError("Unexpected deployment payload: " + name)
        dest = card / name
        if any(p.is_symlink() for p in (dest, *dest.parents)):
            raise ValueError("Unexpected symlink in SD destination: " + name)
        files[name] = digest(path)
    if expected_files is not None and files != expected_files:
        mismatches = sorted(n for n in files.keys() | expected_files.keys() if files.get(n) != expected_files.get(n))
        raise ValueError("Staged files differ from the tested package: " + ", ".join(mismatches))
    # The installed Valve archive is trusted by size during routine updates.
    # Reading its entire contents dominates deployment time on slow SD readers.
    # Other files still use content comparison, independent of FAT timestamps.
    changed, unverified = [], []
    for name, expected_hash in files.items():
        dest = card / name
        if not dest.is_file() or dest.stat().st_size != (source / name).stat().st_size:
            changed.append(name)
        elif name == GAME_ARCHIVE and not verify_game_data:
            unverified.append(name)
        elif digest(dest) != expected_hash:
            changed.append(name)
    needed = sum((source / n).stat().st_size for n in changed)
    result = {"deployed": not dry_run, "card": str(card), "source": str(source),
              "changed_files": changed, "unchanged_files": sorted(files.keys() - set(changed)),
              "unverified_files": unverified,
              "copied_bytes": 0 if dry_run else needed, "pending_bytes": needed if dry_run else 0,
              "files": files, "core_version": core["metadata"]["version"],
              "experimental": experimental,
              "package_sha256": digest(Path(package)) if package else None}
    if dry_run:
        return result
    if needed > fs.f_bavail * fs.f_frsize:
        raise ValueError(f"Not enough free SD-card space for {needed:,} bytes")
    for name in changed:
        dest = card / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        fd, temporary = tempfile.mkstemp(prefix=".halflife-", dir=dest.parent)
        try:
            with os.fdopen(fd, "wb") as out, (source / name).open("rb") as stream:
                shutil.copyfileobj(stream, out, 1024 * 1024)
                out.flush()
                os.fsync(out.fileno())
            if digest(Path(temporary)) != files[name]:
                raise OSError("SD-card readback mismatch: " + name)
            os.replace(temporary, dest)
        finally:
            Path(temporary).unlink(missing_ok=True)
    if changed and hasattr(os, "sync"):
        os.sync()
    # Other unchanged files were verified during comparison. The receipt marks
    # an existing game archive left unread; newly copied archives are verified.
    for name in changed:
        if digest(card / name) != files[name]:
            raise OSError("Installed-file verification failed: " + name)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=ROOT / "build/pocket/halflife")
    parser.add_argument("--sd", default="")
    parser.add_argument("--package", type=Path, help="verify a staged tree against its tested package (required for custom FPGA builds)")
    parser.add_argument("--experimental", action="store_true",
                        help="install an explicitly marked experimental FPGA package with its build/RTL evidence")
    parser.add_argument("--dry-run", action="store_true", help="compare installed files without writing; also works on read-only cards")
    parser.add_argument("--verify-game-data", action="store_true",
                        help="also checksum the existing SD game archive (normally trusted by size)")
    args = parser.parse_args()
    try:
        receipt = install(args.source, Path(args.sd) if args.sd else find_card(),
                          package=args.package, dry_run=args.dry_run, verify_game_data=args.verify_game_data,
                          experimental=args.experimental)
    except (OSError, ValueError, KeyError, zipfile.BadZipFile) as error:
        raise SystemExit(str(error))
    if not args.dry_run:
        (ROOT / "build").mkdir(exist_ok=True)
        (ROOT / "build/deployment.json").write_text(json.dumps(receipt, indent=2) + "\n")
    for name in receipt["changed_files"]:
        print(f"{'Would copy' if args.dry_run else 'Copied'}: {name}")
    count = len(receipt["changed_files"])
    skipped = len(receipt["unchanged_files"])
    size = receipt["pending_bytes"] if args.dry_run else receipt["copied_bytes"]
    if receipt["unverified_files"]:
        print("Existing hlvalve.pak kept without reading or checksumming its contents.")
    print(f"{'Would copy' if args.dry_run else 'Copied'} {count} files ({size:,} bytes); "
          f"kept {skipped} existing files on {receipt['card']}. Saves preserved.")


if __name__ == "__main__":
    main()
