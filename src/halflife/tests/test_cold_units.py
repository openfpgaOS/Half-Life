"""Cold source files are compiled for size, and only those."""
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import build_hlsdk


class ColdUnits(unittest.TestCase):
    def test_selection(self):
        size = build_hlsdk.size_flags
        # Original and patched copies of a listed file, in either tree.
        self.assertEqual(size(ROOT / "src/halflife/vendor/hlsdk/dlls/barnacle.cpp"), build_hlsdk.SIZE_FLAGS)
        self.assertEqual(size(ROOT / "build/hlsdk/overlay/dlls/barnacle.cpp"), build_hlsdk.SIZE_FLAGS)
        # Physics, prediction and traces run every frame.
        for hot in ("engine/server/sv_phys.c", "engine/server/sv_world.c", "engine/common/pm_trace.c",
                    "engine/client/cl_pmove.c", "pm_shared/pm_shared.c", "engine/common/net_encode.c"):
            self.assertEqual(size(ROOT / "src/halflife/vendor/xash3d" / hot), [], hot)
        self.assertEqual(size(ROOT / "src/halflife/vendor/hlsdk/cl_dll/StudioModelRenderer.cpp"), [])

    def test_list_names_real_files(self):
        names = [line for line in (ROOT / "src/halflife/cold_units.txt").read_text().splitlines()
                 if line and line[0] != "#"]
        self.assertEqual(len(names), len(set(names)))
        roots = [ROOT, ROOT / "src/halflife/vendor/hlsdk", ROOT / "src/halflife/vendor/xash3d"]
        missing = [n for n in names if not any((r / (n + e)).exists() for r in roots for e in (".c", ".cpp"))]
        self.assertEqual(missing, [])


if __name__ == "__main__":
    unittest.main()
