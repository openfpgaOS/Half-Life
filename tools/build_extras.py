#!/usr/bin/env python3
"""Pack the upstream Xash engine UI assets, using its distribution exclusions."""
import argparse
import shutil
import tempfile
from pathlib import Path
from pack_assets import build_pak

ROOT = Path(__file__).resolve().parents[1]


def build_extras(output):
    source = ROOT / "src/halflife/vendor/xash3d/3rdparty/extras/xash-extras"
    with tempfile.TemporaryDirectory(prefix="hlp-extras-") as temporary:
        stage = Path(temporary)
        for path in sorted(source.rglob("*")):
            relative = path.relative_to(source)
            if (not path.is_file() or any(p.startswith(".") for p in relative.parts)
                    or relative.parts[0] == "scripts" or path.suffix == ".svg"):
                continue
            dest = stage / relative
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, dest)
        return build_pak(stage, output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=ROOT / "build/extras.pak")
    output = parser.parse_args().out
    result = build_extras(output)
    print(f"Packed {len(result['files'])} engine UI assets into {output}")
