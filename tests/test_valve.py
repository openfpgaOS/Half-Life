import importlib.util
from pathlib import Path
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from prepare_valve import REQUIRED, prepare, pak_entries
from pack_assets import build_pak


class ValvePackingTest(unittest.TestCase):
    def test_retail_archive_and_loose_overrides(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            valve = root / "valve"; valve.mkdir()
            retail = root / "retail"; retail.mkdir()
            for name in REQUIRED:
                path = retail / name; path.parent.mkdir(exist_ok=True, parents=True)
                path.write_bytes(b"test data")
            (retail / "dlls").mkdir()
            (retail / "dlls/hl.dll").write_bytes(b"desktop binary must be excluded")
            build_pak(retail, valve / "pak0.pak")
            (valve / "skill.cfg").write_bytes(b"loose override")
            (valve / "config.cfg").write_bytes(b"desktop settings must be excluded")
            output = root / "hlvalve.pak"
            result = prepare(valve, output)
            self.assertEqual(len(result["files"]), len(REQUIRED))
            entries = {name: (start, size) for name, _, start, size in pak_entries(output)}
            start, size = entries["skill.cfg"]
            self.assertEqual(output.read_bytes()[start:start + size], b"loose override")
            self.assertEqual((valve / "skill.cfg").read_bytes(), b"loose override")

    def test_missing_data_and_malformed_archive(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary); valve = root / "valve"; valve.mkdir()
            with self.assertRaisesRegex(ValueError, "missing Half-Life"):
                prepare(valve, root / "out.pak")
            (valve / "pak0.pak").write_bytes(b"PACK" + struct.pack("<II", 12, 65))
            with self.assertRaisesRegex(ValueError, "invalid PACK"):
                prepare(valve, root / "out.pak")
