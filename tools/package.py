#!/usr/bin/env python3
"""Package the clearly labelled platform diagnostic, not a playable Half-Life release."""
import hashlib
import io
import json
from pathlib import Path
import tempfile
import zipfile

from bootstrap import PINS, BASE_PINS, published_pins
from check_elf import check_elf
from pack_assets import build_pak

ROOT = Path(__file__).resolve().parents[1]
CORE = "Cores/thinkelastic.halflife"
COMMON = "Assets/halflife/common"


def verify_layout(files):
    def document(path):
        return json.loads(files[path])
    core = document(f"{CORE}/core.json")["core"]
    if core["magic"] != "APF_VER_1" or core["metadata"]["platform_ids"] != ["halflife"]:
        raise ValueError("incorrect core identity")
    for variant in core["cores"]:
        for key in ("filename", "chip32_vm"):
            if f"{CORE}/{variant[key]}" not in files:
                raise ValueError(f"missing core payload: {variant[key]}")
    slot_list = document(f"{CORE}/data.json")["data"]["data_slots"]
    slots = {item["id"]: item for item in slot_list}
    if len(slots) != len(slot_list):
        raise ValueError("duplicate data-slot IDs")
    instance = document("Assets/halflife/thinkelastic.halflife/halflife.json")["instance"]
    used = set()
    for item in instance["data_slots"]:
        if item["id"] in used or item["id"] not in slots:
            raise ValueError("invalid instance data-slot IDs")
        used.add(item["id"])
        filename = item["filename"]
        if Path(filename).name != filename or f"{COMMON}/{filename}" not in files:
            raise ValueError(f"missing or unsafe instance payload: {filename}")
        if filename.rsplit(".", 1)[-1] not in slots[item["id"]]["extensions"]:
            raise ValueError(f"extension is incompatible with slot: {filename}")
    expected = {1: "os.bin", 2: "halflife.ini", 3: "halflife-platform.elf", 4: "hlprobe.pak"}
    if {item["id"]: item["filename"] for item in instance["data_slots"]} != expected:
        raise ValueError("boot slots do not match the Quake2 OS loader contract")
    runtime = (published_pins(document("Verification/sdk-runtime.json"))
               if "Verification/sdk-runtime.json" in files else BASE_PINS)
    for name, digest in runtime.items():
        path = f"{COMMON}/{name}" if name == "os.bin" else f"{CORE}/{name}"
        if hashlib.sha256(files[path]).hexdigest() != digest:
            raise ValueError(f"runtime hash mismatch: {name}")
    ini = files[f"{COMMON}/halflife.ini"].decode()
    if "ELF=halflife-platform.elf\n" not in ini:
        raise ValueError("launcher ELF mismatch")


def make_package(root=ROOT):
    root = Path(root)
    elf = root / "build/halflife-platform.elf"
    check_elf(elf)
    files = {p.relative_to(root / "dist/pocket").as_posix(): p.read_bytes()
             for p in (root / "dist/pocket").rglob("*") if p.is_file()}
    files[f"{COMMON}/halflife-platform.elf"] = elf.read_bytes()
    for name in PINS:
        destination = f"{COMMON}/{name}" if name == "os.bin" else f"{CORE}/{name}"
        files[destination] = (root / "runtime/pocket" / name).read_bytes()
    if (root / "src/halflife/vendor/sdk-publish.json").exists():
        files["Verification/sdk-runtime.json"] = (root / "src/halflife/vendor/sdk-publish.json").read_bytes()
    with tempfile.TemporaryDirectory() as temp:
        source = Path(temp) / "probe"
        source.mkdir()
        (source / "probe.txt").write_text("Half-Life Pocket file-service probe\n")
        archive = Path(temp) / "hlprobe.pak"
        build_pak(source, archive)
        files[f"{COMMON}/hlprobe.pak"] = archive.read_bytes()
    for path in (root / "LICENSES").iterdir():
        if path.is_file():
            files[f"LICENSES/{path.name}"] = path.read_bytes()
    files["README.txt"] = (
        "Half-Life Pocket PLATFORM DIAGNOSTIC\n\n"
        "This is not a Half-Life game port. Engine/game code integration is pending.\n"
        "Extract Cores, Assets and Platforms to a Pocket SD card. Select the\n"
        "Half-Life platform test. Expect orange/white status text and color bars.\n"
        "Hold A for a quiet 500 Hz tone. Start exits. No game assets are included.\n"
        "The OS30 runtime is copied byte-for-byte from the local openfpgaSDK.\n"
        "This package has not been tested on a physical Pocket.\n"
    ).encode()
    # Bundle corresponding platform source and the exact SDK used to build it.
    source_zip = io.BytesIO()
    with zipfile.ZipFile(source_zip, "w", zipfile.ZIP_DEFLATED) as archive:
        paths = [root / "Makefile", root / "README.md", root / "NOTICE", root / "src/halflife/vendor/reference.json"]
        for directory in ("src", "scripts", "tools", "dist", "LICENSES", "runtime"):
            paths.extend(p for p in (root / directory).rglob("*") if p.is_file() and "__pycache__" not in p.parts
                         and not p.is_relative_to(root / "src/halflife/vendor"))
        for path in sorted(paths):
            add_file(archive, path.relative_to(root).as_posix(), path.read_bytes())
    files["Source/halflife-platform-source.zip"] = source_zip.getvalue()
    verify_layout(files)
    manifest = {"kind": "platform-diagnostic", "playable_half_life": False,
                "files": {name: hashlib.sha256(data).hexdigest() for name, data in sorted(files.items())}}
    files["manifest.json"] = (json.dumps(manifest, indent=2) + "\n").encode()
    output = root / "build/halflife-platform-pocket.zip"
    with zipfile.ZipFile(output, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data in sorted(files.items()):
            add_file(archive, name, data)
    with zipfile.ZipFile(output) as archive:
        unpacked = {name: archive.read(name) for name in archive.namelist()}
        verify_layout(unpacked)
        for name, expected in manifest["files"].items():
            if hashlib.sha256(unpacked[name]).hexdigest() != expected:
                raise ValueError(f"ZIP verification failed: {name}")
    print(f"Verified platform diagnostic package: {output}")
    return output


def add_file(archive, name, data):
    info = zipfile.ZipInfo(name, (2026, 10, 15, 0, 0, 0))
    info.compress_type = zipfile.ZIP_DEFLATED
    info.external_attr = 0o100644 << 16
    archive.writestr(info, data)


if __name__ == "__main__":
    make_package()
