#!/usr/bin/env python3
"""Stream a user's files into a deterministic GoldSrc PACK archive (no assets included)."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import tempfile

MAX_SIZE = 0x7FFFFFFF


def collect(root):
    root = Path(root).resolve(strict=True)
    if not root.is_dir():
        raise ValueError("asset source must be a directory")
    entries = []
    names = set()
    for path in sorted(root.rglob("*")):
        if path.is_symlink():
            raise ValueError(f"symlinks are not supported: {path}")
        if path.is_dir():
            continue
        if not path.is_file():
            raise ValueError(f"not a regular asset: {path}")
        name = path.relative_to(root).as_posix().lower()
        if any(part in ("", ".", "..") for part in name.split("/")) or any(c in name for c in "\\:"):
            raise ValueError(f"unsafe archive name: {name}")
        try:
            encoded = name.encode("ascii")
        except UnicodeEncodeError as error:
            raise ValueError(f"GoldSrc PACK needs ASCII names: {name}") from error
        if not 0 < len(encoded) < 56 or any(c < 32 or c >= 127 for c in encoded):
            raise ValueError(f"PACK name must fit 55 printable ASCII bytes: {name}")
        if name in names:
            raise ValueError(f"case-insensitive filename collision: {name}")
        names.add(name)
        entries.append((name, path, path.stat().st_size))
    if not entries or len(entries) > 65536:
        raise ValueError("expected 1..65536 PACK entries")
    if 12 + sum(item[2] for item in entries) + len(entries) * 64 > MAX_SIZE:
        raise ValueError("PACK exceeds the 2 GiB data-slot limit")
    return sorted(entries)


def build_pak(root, output):
    root, output = Path(root).resolve(), Path(output).resolve()
    if output == root or root in output.parents:
        raise ValueError("put the output outside the input tree")
    entries = collect(root)
    output.parent.mkdir(parents=True, exist_ok=True)
    manifest = []
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(dir=output.parent, prefix=output.name + ".", delete=False) as stream:
            temporary = Path(stream.name)
            stream.write(b"PACK" + bytes(8))
            for name, path, size in entries:
                offset = stream.tell()
                checksum = hashlib.sha256()
                copied = 0
                with path.open("rb") as source:
                    while chunk := source.read(1024 * 1024):
                        copied += len(chunk)
                        if copied > size:
                            raise ValueError(f"file changed during packing: {path}")
                        stream.write(chunk)
                        checksum.update(chunk)
                if copied != size:
                    raise ValueError(f"file changed during packing: {path}")
                manifest.append({"name": name, "offset": offset, "size": size, "sha256": checksum.hexdigest()})
            directory = stream.tell()
            for entry in manifest:
                stream.write(struct.pack("<56sII", entry["name"].encode("ascii"), entry["offset"], entry["size"]))
            stream.seek(4)
            stream.write(struct.pack("<II", directory, len(manifest) * 64))
        temporary.replace(output)
        temporary = None
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)
    return {"format": "PACK", "bytes": output.stat().st_size, "files": manifest}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        manifest = build_pak(args.source, args.output)
    except (OSError, ValueError) as error:
        raise SystemExit(str(error))
    args.output.with_suffix(args.output.suffix + ".json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"Packed {len(manifest['files'])} files ({manifest['bytes']} bytes): {args.output}")


if __name__ == "__main__":
    main()
