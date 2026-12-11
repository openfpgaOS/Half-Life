#!/usr/bin/env python3
"""Stream a user's Half-Life valve installation into one Pocket PACK.

Loose files override numbered retail PAKs. Native desktop binaries and installed
mods are not copied. The input installation is never modified.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import tempfile

from pack_assets import MAX_SIZE

EXTENSIONS = {".bsp", ".wad", ".mdl", ".spr", ".wav", ".mp3", ".txt", ".lst", ".cfg",
              ".rc", ".tga", ".bmp", ".png", ".res", ".fnt", ".gam", ".ent", ".seq", ".sc", ".nod"}
# Machine-specific preferences are replaced by Pocket defaults. Stock gameplay
# scripts (skill.cfg, map scripts, etc.) remain in the archive.
DESKTOP_CONFIG = {"config.cfg", "autoexec.cfg", "userconfig.cfg", "joystick.cfg", "controller.cfg",
                  "video.cfg", "opengl.cfg", "mainui.cfg", "vfs.cfg"}
REQUIRED = {"maps/c0a0.bsp", "models/player.mdl", "gfx.wad", "halflife.wad", "decals.wad",
            "delta.lst", "liblist.gam", "skill.cfg"}


def asset_name(name):
    name = name.lower()
    if (not name or name.startswith("/") or any(c in name for c in "\\:") or
            any(p in ("", ".", "..") for p in name.split("/"))):
        raise ValueError(f"unsafe asset path: {name}")
    try:
        encoded = name.encode("ascii")
    except UnicodeEncodeError as error:
        raise ValueError(f"non-ASCII asset path: {name}") from error
    if len(encoded) >= 56 or any(c < 32 or c > 126 for c in encoded):
        raise ValueError(f"PACK path must fit 55 printable ASCII bytes: {name}")
    return name


def include(name):
    return (Path(name).suffix.lower() in EXTENSIONS and
            name.lower() not in DESKTOP_CONFIG and
            name.split("/", 1)[0].lower() not in {"save", "downloads", "download", "custom", "addons"})


def pak_entries(path):
    size = path.stat().st_size
    with path.open("rb") as source:
        header = source.read(12)
        if len(header) != 12 or header[:4] != b"PACK":
            raise ValueError(f"not a PACK archive: {path}")
        offset, length = struct.unpack_from("<II", header, 4)
        if offset < 12 or length % 64 or length // 64 > 65536 or offset + length > size:
            raise ValueError(f"invalid PACK directory: {path}")
        source.seek(offset)
        names = set()
        for _ in range(length // 64):
            raw, start, count = struct.unpack("<56sII", source.read(64))
            if b"\0" not in raw or start < 12 or start > offset or count > offset - start:
                raise ValueError(f"invalid PACK entry: {path}")
            name = asset_name(raw.split(b"\0", 1)[0].decode("ascii"))
            if name in names:
                raise ValueError(f"duplicate PACK entry: {path}: {name}")
            names.add(name)
            if include(name):
                yield name, path, start, count


def prepare(source, output):
    source, output = Path(source).resolve(strict=True), Path(output).resolve()
    if not source.is_dir() or source == output or source in output.parents:
        raise ValueError("input must be a valve directory, with the output outside it")
    files = sorted(source.rglob("*"))
    if any(p.is_symlink() for p in files):
        raise ValueError("symlinks in the asset tree are not supported")
    packs = [p for p in files if p.parent == source and re.fullmatch(r"pak\d+\.pak", p.name, re.I)]
    entries = {}
    for pack in sorted(packs, key=lambda p: int(p.stem[3:])):
        for name, path, start, count in pak_entries(pack):
            entries[name] = (path, start, count)
    names = set()
    for path in files:
        name = path.relative_to(source).as_posix()
        if not path.is_file() or not include(name):
            continue
        name = asset_name(name)
        if name in names:
            raise ValueError(f"case-insensitive loose asset collision: {name}")
        names.add(name)
        entries[name] = (path, 0, path.stat().st_size)
    missing = REQUIRED - entries.keys()
    if missing:
        raise ValueError("missing Half-Life assets: " + ", ".join(sorted(missing)))
    total = 12 + sum(e[2] for e in entries.values()) + 64 * len(entries)
    if len(entries) > 65536 or total > MAX_SIZE:
        raise ValueError("assets exceed PACK/data-slot limits")
    output.parent.mkdir(parents=True, exist_ok=True)
    records = []
    temporary = None
    stamps = {path: (path.stat().st_size, path.stat().st_mtime_ns) for path, _, _ in entries.values()}
    try:
        with tempfile.NamedTemporaryFile(prefix=output.name + ".", dir=output.parent, delete=False) as target:
            temporary = Path(target.name)
            target.write(b"PACK" + bytes(8))
            for name, (path, start, size) in sorted(entries.items()):
                record = {"name": name, "offset": target.tell(), "size": size}
                digest = hashlib.sha256()
                with path.open("rb") as stream:
                    stream.seek(start)
                    remaining = size
                    while remaining:
                        chunk = stream.read(min(remaining, 1024 * 1024))
                        if not chunk:
                            raise ValueError(f"asset changed during packing: {path}")
                        target.write(chunk); digest.update(chunk); remaining -= len(chunk)
                record["sha256"] = digest.hexdigest()
                records.append(record)
            for path, stamp in stamps.items():
                stat = path.stat()
                if (stat.st_size, stat.st_mtime_ns) != stamp:
                    raise ValueError(f"asset changed during packing: {path}")
            directory = target.tell()
            for record in records:
                target.write(struct.pack("<56sII", record["name"].encode("ascii"), record["offset"], record["size"]))
            target.seek(4)
            target.write(struct.pack("<II", directory, len(records) * 64))
        temporary.replace(output); temporary = None
    finally:
        if temporary:
            temporary.unlink(missing_ok=True)
    result = {"kind": "user-supplied Half-Life data", "source": str(source), "bytes": total,
              "files": records, "gameplay_verified": False}
    output.with_suffix(output.suffix + ".json").write_text(json.dumps(result, indent=2) + "\n")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("valve", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        result = prepare(args.valve, args.output)
    except (OSError, ValueError) as error:
        raise SystemExit(str(error))
    print(f"Packed {len(result['files'])} assets ({result['bytes']} bytes): {args.output}")
