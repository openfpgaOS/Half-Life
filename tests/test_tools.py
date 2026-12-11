import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from pack_assets import build_pak
from check_elf import check_elf
from package import verify_layout

ROOT = Path(__file__).resolve().parents[1]


class PackTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.source = self.root / "source"
        self.source.mkdir()

    def test_round_trip_and_reproducible_order(self):
        (self.source / "Maps").mkdir()
        (self.source / "Maps/TEST.BSP").write_bytes(b"\x1e\0\0\0" + bytes(range(256)) * 7000)
        (self.source / "empty").write_bytes(b"")
        (self.source / "liblist.gam").write_text('game "Half-Life"\n')
        first, second = self.root / "one.pak", self.root / "two.pak"
        manifest = build_pak(self.source, first)
        build_pak(self.source, second)
        self.assertEqual(first.read_bytes(), second.read_bytes())
        data = first.read_bytes()
        magic, offset, length = struct.unpack_from("<4sII", data)
        self.assertEqual(magic, b"PACK")
        self.assertEqual(offset + length, len(data))
        for record, item in zip(struct.iter_unpack("<56sII", data[offset:]), manifest["files"]):
            name, position, size = record
            self.assertEqual(name.rstrip(b"\0").decode(), item["name"])
            self.assertEqual(data[position:position + size],
                             (self.source / ("Maps/TEST.BSP" if item["name"] == "maps/test.bsp" else item["name"])).read_bytes())

    def test_reject_case_collisions_before_writing(self):
        (self.source / "a").write_text("one")
        (self.source / "A").write_text("two")
        output = self.root / "old.pak"
        output.write_bytes(b"keep")
        with self.assertRaisesRegex(ValueError, "collision"):
            build_pak(self.source, output)
        self.assertEqual(output.read_bytes(), b"keep")

    def test_reject_symlinks(self):
        (self.source / "link").symlink_to("/etc/passwd")
        with self.assertRaisesRegex(ValueError, "symlinks"):
            build_pak(self.source, self.root / "out.pak")

    def test_reject_output_inside_input(self):
        (self.source / "ok").write_bytes(b"ok")
        with self.assertRaisesRegex(ValueError, "outside"):
            build_pak(self.source, self.source / "out.pak")

    def test_reject_long_names(self):
        (self.source / ("a" * 56)).write_bytes(b"ok")
        with self.assertRaisesRegex(ValueError, "55"):
            build_pak(self.source, self.root / "out.pak")


class ELFTests(unittest.TestCase):
    @unittest.skipUnless((ROOT / "build/halflife-platform.elf").exists(), "build diagnostic first")
    def test_real_elf_and_invalid_load_range(self):
        source = ROOT / "build/halflife-platform.elf"
        self.assertGreater(check_elf(source)["remaining_app_memory"], 1024 * 1024)
        data = bytearray(source.read_bytes())
        phoff = struct.unpack_from("<I", data, 28)[0]
        phsize, phnum = struct.unpack_from("<HH", data, 42)
        for i in range(phnum):
            off = phoff + phsize * i
            if struct.unpack_from("<I", data, off)[0] == 1:
                struct.pack_into("<I", data, off + 8, 0x13B00000)
                break
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "wrong.elf"
            path.write_bytes(data)
            with self.assertRaisesRegex(ValueError, "outside app memory"):
                check_elf(path)


class PackageTests(unittest.TestCase):
    @unittest.skipUnless((ROOT / "build/halflife-platform-pocket.zip").exists(), "package first")
    def test_package_and_wrong_runtime(self):
        with zipfile.ZipFile(ROOT / "build/halflife-platform-pocket.zip") as archive:
            files = {name: archive.read(name) for name in archive.namelist()}
        verify_layout(files)
        self.assertFalse(json.loads(files["manifest.json"])["playable_half_life"])
        files["Assets/halflife/common/os.bin"] = b"incorrect runtime"
        with self.assertRaisesRegex(ValueError, "runtime hash mismatch"):
            verify_layout(files)


if __name__ == "__main__":
    unittest.main()
