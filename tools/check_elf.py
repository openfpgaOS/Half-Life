#!/usr/bin/env python3
"""Validate the actual Pocket ELF's architecture, load ranges and entry point."""
import argparse
import json
from pathlib import Path
import struct


def check_elf(path):
    data = Path(path).read_bytes()
    if len(data) < 52 or data[:7] != b"\x7fELF\x01\x01\x01":
        raise ValueError("expected little-endian ELF32")
    fields = struct.unpack_from("<HHIIIIIHHHHHH", data, 16)
    kind, machine, version, entry, phoff, _, flags, ehsize, phsize, phnum, *_ = fields
    if kind != 2 or machine != 243 or version != 1 or ehsize != 52:
        raise ValueError("expected an executable RISC-V ELF")
    if flags & 6 != 2:
        raise ValueError("expected ilp32f (single-float ABI)")
    if phsize != 32 or not phnum or phoff + phsize * phnum > len(data):
        raise ValueError("invalid program headers")
    segments = []
    entry_ok = False
    for i in range(phnum):
        ptype, off, vaddr, _, filesz, memsz, pflags, _ = struct.unpack_from("<IIIIIIII", data, phoff + i * phsize)
        if ptype in (2, 3):
            raise ValueError("dynamic linkage is not supported by the Pocket loader")
        if ptype != 1 or not memsz:
            continue
        if filesz > memsz or off + filesz > len(data):
            raise ValueError("truncated or invalid load segment")
        end = vaddr + memsz
        if not (0x10400000 <= vaddr < end <= 0x13A00000 or 0x4000 <= vaddr < end <= 0x7800):
            raise ValueError(f"load segment is outside app memory: {vaddr:#x}..{end:#x}")
        if any(vaddr < other["end"] and end > other["start"] for other in segments):
            raise ValueError("overlapping load segments")
        entry_ok |= bool(pflags & 1 and vaddr <= entry < vaddr + filesz)
        segments.append({"start": vaddr, "end": end, "file_bytes": filesz, "memory_bytes": memsz})
    if not entry_ok:
        raise ValueError("entry point is not in an executable, file-backed segment")
    static_end = max((s["end"] for s in segments if s["start"] >= 0x10400000), default=0x10400000)
    return {"architecture": "rv32/ilp32f", "entry": entry, "segments": segments,
            "remaining_app_memory": 0x13A00000 - static_end}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    args = parser.parse_args()
    try:
        print(json.dumps(check_elf(args.elf), indent=2))
    except (ValueError, OSError) as error:
        raise SystemExit(str(error))
