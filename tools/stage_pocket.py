#!/usr/bin/env python3
"""Prepare a local SD-card folder with the tested core and licensed game data."""
import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import shutil
import zipfile

ROOT = Path(__file__).resolve().parents[1]


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def stage(package, data_dir, out):
    package, data_dir, out = Path(package), Path(data_dir), Path(out)
    game = data_dir / "hlvalve.pak"
    changed, unchanged = [], []

    def write_changed(name, data, expected=None):
        destination = out / name
        expected = expected or hashlib.sha256(data).hexdigest()
        if destination.is_file() and destination.stat().st_size == len(data) and digest(destination) == expected:
            unchanged.append(name)
            return
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(data)
        changed.append(name)

    with zipfile.ZipFile(package) as archive:
        manifest = json.loads(archive.read("manifest.json"))
        evidence = json.loads(archive.read("Verification/gameplay.json"))
        for name, expected in manifest["files"].items():
            path = PurePosixPath(name)
            if path.is_absolute() or ".." in path.parts:
                raise ValueError("unsafe archive path: " + name)
            if hashlib.sha256(archive.read(name)).hexdigest() != expected:
                raise ValueError("package hash mismatch: " + name)
        if digest(game) != evidence["assets"]["hlvalve.pak"]:
            raise ValueError("Valve PACK differs from the gameplay-tested data")
        # Installation archives contain no NV chunks, and staging never removes
        # existing saves. Refuse one if a future package accidentally adds it.
        for name in manifest["files"]:
            path = PurePosixPath(name)
            if path.parts[0] not in ("Cores", "Assets", "Platforms"):
                continue
            if path.suffix.lower() == ".sav":
                raise ValueError("package would overwrite a persistent save")
            write_changed(name, archive.read(name), manifest["files"][name])
        destination = out / "Assets/halflife/common/hlvalve.pak"
        if not destination.exists() or digest(destination) != evidence["assets"]["hlvalve.pak"]:
            temporary = destination.with_suffix(".pak.tmp")
            shutil.copyfile(game, temporary)
            if digest(temporary) != evidence["assets"]["hlvalve.pak"]:
                raise ValueError("staged Valve data failed verification")
            temporary.replace(destination)
            changed.append("Assets/halflife/common/hlvalve.pak")
        else:
            unchanged.append("Assets/halflife/common/hlvalve.pak")
        write_changed("README.txt", archive.read("README.txt"))
        write_changed("LOCAL-GAME-DATA.txt", (
            "This local folder includes your licensed Valve assets.\n"
            f"The separate {package.name} contains no Valve game data.\n"
            "Copy Cores, Assets and Platforms to the root of your Pocket SD card.\n").encode())
    return {"changed_files": changed, "unchanged_files": unchanged}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data-dir", type=Path, default=ROOT / "build/game-data")
    parser.add_argument("--out", type=Path, default=ROOT / "build/pocket-sd")
    parser.add_argument("--package",type=Path,default=ROOT/"build/halflife-pocket.zip")
    args = parser.parse_args()
    result = stage(args.package, args.data_dir, args.out)
    print(f"SD-card folder ready: {args.out.resolve()} (includes your local licensed data; "
          f"{len(result['changed_files'])} copied, {len(result['unchanged_files'])} unchanged)")


if __name__ == "__main__":
    main()
