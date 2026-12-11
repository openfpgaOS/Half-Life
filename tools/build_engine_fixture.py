#!/usr/bin/env python3
"""Create synthetic boot-test assets. These are NOT Half-Life game data."""
from pathlib import Path
import struct
import wave
from pack_assets import build_pak
from build_extras import build_extras

ROOT = Path(__file__).resolve().parents[1]


def build_fixture():
    source = ROOT / "build/engine-fixture/source"
    (source / "gfx").mkdir(parents=True, exist_ok=True)
    # An authored checkerboard font-sized lump satisfies the engine's mandatory
    # conchars presence probe. The actual console uses Xash's supplied fonts.
    pixels = bytes(255 if (x // 4 + y // 4) % 2 else 0 for y in range(128) for x in range(128))
    (source / "gfx/conchars").write_bytes(pixels)
    (source / "gfx/conchars.lmp").write_bytes(struct.pack("<II", 128, 128) + pixels)
    (source / "default.cfg").write_text("fps_max 30\nvolume 0.2\nsensitivity 3\nm_pitch 0.022\nm_yaw 0.022\n")
    (source / "valve.rc").write_text("exec default.cfg\nexec config.cfg\nstuffcmds\n")
    (source / "delta.lst").write_text("// Boot-only fixture; these are not gameplay delta tables.\n" + "".join(
        f"{table} gamedll {encoder}\n{{\nDEFINE_DELTA(origin[0], DT_FLOAT | DT_SIGNED, 16, 8.0)\n}}\n"
        for table, encoder in (("entity_state_t", "Entity_Encode"),
                               ("entity_state_player_t", "Player_Encode"),
                               ("custom_entity_state_t", "Custom_Encode"))))
    (source / "sound/pocket").mkdir(parents=True, exist_ok=True)
    with wave.open(str(source / "sound/pocket/test.wav"), "wb") as sound:
        sound.setparams((1, 2, 44100, 0, "NONE", "not compressed"))
        sound.writeframes(b"".join(struct.pack("<h", 4000 if (i // 44) % 2 else -4000) for i in range(22050)))
    (source / "FIXTURE.txt").write_text("Synthetic Xash3D boot fixture; no maps, models or Half-Life gameplay.\n")
    out = ROOT / "build/engine-fixture"
    build_pak(source, out / "hlvalve.pak")
    build_extras(out / "extras.pak")
    return out


if __name__ == "__main__":
    print(build_fixture())
