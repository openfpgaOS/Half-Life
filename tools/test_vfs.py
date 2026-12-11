#!/usr/bin/env python3
"""Run the host filesystem/checkpoint test with isolated backing files."""
import os
from pathlib import Path
import subprocess
import tempfile
import struct
import zlib

from pack_assets import build_pak

ROOT = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(prefix="hlp-vfs-", dir=ROOT / "build") as temporary:
    root = Path(temporary)
    source = root / "source"; source.mkdir()
    (source / "probe.txt").write_text("streamed file test\n")
    (source / "stream.bin").write_bytes(bytes((i * 17 + i // 251) & 255 for i in range(262177)))
    archive = root / "probe.pak"; build_pak(source, archive)
    subprocess.run([str(ROOT / "build/vfs-tests"), str(archive), *[str(root / f"slot{i}") for i in range(10)]],
                   env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"}, check=True)
    valid = 0
    for bank in range(2):
        payload = b''.join((root/f'slot{i}.blocks').read_bytes().ljust(262144,b'\0')
                           if (root/f'slot{i}.blocks').exists() else bytes(262144)
                           for i in range(bank*5,bank*5+5))
        if payload[:8] != b'HLPFS01\0':continue
        generation,packed,size,crc=struct.unpack_from('<4I',payload,8)
        assert zlib.crc32(payload[24:24+packed],zlib.crc32(payload[:20]))==crc
        raw=zlib.decompress(payload[24:24+packed]);assert len(raw)==size
        assert b'/valve/save/renamed.sav\0' in raw and b'/valve/save/interrupted.sav\0' not in raw
        valid+=1
    assert valid
    print('Independent Python zlib reader accepts cached HLPFS01 blocks after interrupted commit')
