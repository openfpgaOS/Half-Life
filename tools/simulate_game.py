#!/usr/bin/env python3
"""Exercise the real Pocket ELF with a user's licensed, packed Half-Life data.

Controller reports cross the OS input service. State reports observe the actual
server/client; no game state or CPU behavior is replaced by the test harness.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import math
from pathlib import Path
import re
import shlex
import shutil
import struct
import subprocess
import zlib

from check_elf import check_elf

ROOT = Path(__file__).resolve().parents[1]


def digest(path):
    with Path(path).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def require(condition, message):
    if not condition:
        raise ValueError(message)


def checkpoint(directory):
    """Independently decode the persisted storage, including its checksum."""
    banks = []
    for bank in range(2):
        payload = b"".join((directory / f"hlsave{i}.sav").read_bytes().ljust(0x40000, b"\0")
                           for i in range(bank * 5, bank * 5 + 5))
        if payload[:8] != b"HLPFS01\0":
            continue
        generation, compressed, raw_size, crc = struct.unpack_from("<4I", payload, 8)
        require(compressed <= 0x140000 - 24, "checkpoint size exceeds storage bank")
        require(zlib.crc32(payload[24:24 + compressed], zlib.crc32(payload[:20])) == crc,
                "checkpoint checksum failed")
        raw = zlib.decompress(payload[24:24 + compressed])
        require(len(raw) == raw_size, "checkpoint decompression length mismatch")
        count, = struct.unpack_from("<I", raw)
        offset, files = 4, {}
        for _ in range(count):
            name, size = struct.unpack_from("<256sI", raw, offset)
            name = name.split(b"\0", 1)[0].decode("ascii")
            offset += 260
            contents = raw[offset:offset + size]
            require(len(contents) == size and name not in files, "invalid checkpoint record")
            files[name] = {"bytes": size, "sha256": hashlib.sha256(contents).hexdigest()}
            offset += size
        require(offset == len(raw), "checkpoint has trailing data")
        banks.append({"generation": generation, "compressed_bytes": compressed, "raw_bytes": raw_size, "files": files})
    require(banks, "no valid checkpoint was persisted")
    return max(banks, key=lambda b: b["generation"])


def scripted_data(data, output, script):
    """Add only a test command file; leave licensed data and UI assets intact.

    qsim's process launcher accepts at most 32 arguments. Execute a cfg from
    a separate test PACK so a longer transition sequence cannot be truncated.
    """
    output.mkdir(parents=True, exist_ok=True)
    (output / "hlvalve.pak").symlink_to((data / "hlvalve.pak").resolve())
    base = (data / "extras.pak").read_bytes()
    offset, size = struct.unpack_from("<2I", base, 4)
    require(base[:4] == b"PACK" and size % 64 == 0 and offset + size <= len(base), "invalid UI PACK")
    name, contents = b"pocket-chapter.cfg", script.read_bytes()
    directory = base[offset:offset + size]
    require(all(directory[i:i + 56].split(b"\0", 1)[0] != name for i in range(0, size, 64)), "test script name collision")
    directory += struct.pack("<56sII", name, len(base), len(contents))
    (output / "extras.pak").write_bytes(b"PACK" + struct.pack("<2I", len(base) + len(contents), len(directory)) +
                                       base[12:] + contents + directory)
    return output


class Runner:
    def __init__(self, data, qsim, output, gpu_mode=2, elf=None, renderer="soft"):
        self.data, self.qsim, self.out = data.resolve(), qsim.resolve(), output.resolve()
        # Freeze the input so a subsequent build cannot change a running suite.
        self.elf = self.out / "halflife.elf"
        shutil.copy2(elf or ROOT / "build/halflife.elf", self.elf)
        self.elf_hash = digest(self.elf)
        self.results = []
        self.gpu_mode = gpu_mode
        self.renderer = renderer

    def run(self, name, args, controls=None, nv=None, quantum=5000, cap=15000000000, ppm=0, data=None,
            renderer_defaults=False):
        out = self.out / name
        out.mkdir(parents=True, exist_ok=True)
        # The hardware readout samples the wall clock. qsim advances its
        # synthetic clock on reads; disable the overlay for deterministic runs.
        if not renderer_defaults:
            args = (f"+gl_pocket_gpu {int(self.gpu_mode != 0)} +gl_pocket_profile 0 " if self.renderer == "gpu" else
                    f"+sw_pocket_gpu {self.gpu_mode} ") + args
        require(len(shlex.split(args)) < 32, f"{name}: command line exceeds qsim's 32-argument limit; use a cfg")
        command = [str(self.qsim), str(self.elf), "--app", str(ROOT / "src/halflife/tests/engine.app"),
                   "--data-dir", str(data.resolve() if data else self.data), "--out", str(out), "--args",
                   args,
                   "--clock-quantum", str(quantum), "--max-insns", str(cap), "--mem", "strict",
                   "--seed-mem", "197", "--gpu-sched", "lazy", "--quiet"]
        if controls:
            command += ["--input-script", str(ROOT / "src/halflife/tests/gameplay" / (controls + ".input"))]
        if nv:
            nv.mkdir(parents=True, exist_ok=True)
            command += ["--nv-dir", str(nv)]
        if ppm:
            command += ["--ppm-every", str(ppm)]
        with (out / "runner.log").open("w") as log:
            result = subprocess.run(command, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, timeout=900)
        summary = json.loads((out / "summary.json").read_text())
        console = (out / "console.log").read_text()
        require(result.returncode == 0 and summary["stop_reason"] == "guest exit(0)", f"{name}: guest failed")
        if self.renderer == "gpu":
            features = re.search(r"raw GPU hw_features = 0x([0-9a-fA-F]+)", console)
            # axi_periph_slave never advertises the SDK's reserved alpha bit.
            # Inventing it in qsim masked a 1,000+ triangle/frame CPU fallback
            # on Pocket, despite passing the private fragment pixel probes.
            require(features and not (int(features[1], 16) & (1 << 12)),
                    f"{name}: simulator advertises the unimplemented legacy GPU alpha capability")
        require(summary["elf_sha256"] == self.elf_hash and summary["memory_coherency"]["hazards"] == 0 and
                summary["memory_coherency"]["hazards_worst_case"] == 0 and summary["gpu_sync"]["ring_overflows"] == 0,
                f"{name}: ELF mismatch or cache coherency failure")
        fast = summary.get("fast_textures")
        if fast:
            require(fast["read_bytes"] > 0 and fast["unsafe_switches"] == 0,
                    f"{name}: fast texture bank unused or switched before draining the GPU")
            require(fast.get("unsafe_uploads") == 0 and fast.get("unsafe_flushes") == 0,
                    f"{name}: texture upload/cache flush with GPU work pending (or missing checks)")
        require("HLP_ENGINE_EXIT code=0" in console and
                not any(s in console for s in ("HLP_ERROR", "HLP_SAVE_ERROR", "Xash Error:", "Host Error:", "Unknown command: savequick")),
                f"{name}: engine/storage error")
        states = [json.loads(s[len("HLP_STATE "):]) for s in console.splitlines() if s.startswith("HLP_STATE ")]
        require(states, f"{name}: no active gameplay was observed")
        audio = re.search(r"HLP_AUDIO_STOP frames=(\d+) peak=(\d+)", console)
        require(audio and int(audio[1]) > 0, f"{name}: mixer did not submit audio")
        stream = summary.get("audio", {})
        require(stream.get("stream_opens", 0) > 0 and stream.get("stream_submitted", 0) == int(audio[1]),
                f"{name}: hardware-resampled stream was not exercised")
        hardware = summary.get("hardware_audio", {})
        hw_log = re.search(r"HLP_HW_AUDIO_STOP starts=(\d+) ended=(\d+)", console)
        if hw_log:
            require(hardware and hardware.get("errors") == 0 and
                    hardware.get("starts") == int(hw_log[1]),
                    f"{name}: hardware audio lacks matching functional device evidence")
        pictures = sorted((out / "ppm").glob("*.ppm"))
        for picture in pictures:
            pixels = picture.read_bytes()
            size = re.match(rb"P6\n(320 240|512 480|640 480)\n255\n", pixels)
            require(size and len(pixels) == 15 + math.prod(map(int, size[1].split())) * 3,
                    f"{name}: invalid RGB565-derived presentation")
        record = {"name": name, "command": command, "frames": summary["frames"],
                  "maps": sorted({s["map"] for s in states}), "audio_frames": int(audio[1]),
                  "audio_peak": max(int(audio[2]), hardware.get("peak", 0)),
                  "hardware_audio": hardware, "heap_reserved_peak": summary["heap_reserved_peak"],
                  "heap_size": summary["heap_size"], "coherency_hazards": 0,
                  "summary_sha256": digest(out / "summary.json"), "console_sha256": digest(out / "console.log"),
                  "pictures": {p.name: digest(p) for p in pictures}}
        if controls:
            record["input_sha256"] = digest(ROOT / "src/halflife/tests/gameplay" / (controls + ".input"))
        if data:
            record["scripted_extras_sha256"] = digest(data / "extras.pak")
        self.results.append(record)
        print(f"{name}: {summary['frames']} frames, maps={','.join(record['maps'])}, "
              f"peak reserved heap={record['heap_reserved_peak'] / 1048576:.2f} MiB", flush=True)
        return states, console


def near_frame(states, number):
    return min(states, key=lambda s: abs(s["frame"] - number))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data-dir", type=Path, default=ROOT / "build/game-data")
    parser.add_argument("--qsim", type=Path, default=ROOT / "build/qsim/qsim")
    parser.add_argument("--elf", type=Path, default=ROOT / "build/halflife.elf")
    parser.add_argument("--renderer", choices=("soft", "gpu"), default="soft")
    parser.add_argument("--sweep", action="store_true", help="also spawn every packed campaign/training map")
    parser.add_argument("--maps-only", action="store_true", help="run map spawns without the sequential gameplay scenarios")
    parser.add_argument("--out", type=Path, default=ROOT / "build/gameplay-simulation")
    parser.add_argument("--gpu-mode", type=int, choices=(0, 1, 2), default=2,
                        help="2 tests the Q16 path used by the SDK OS30 FPGA; 1 permits Q29; 0 CPU")
    parser.add_argument("--jobs", type=int, default=4, help="independent map-spawn processes (default 4)")
    args = parser.parse_args()
    require(args.jobs >= 1, "--jobs must be positive")
    # Clear only this tool's previous output, never game data or an arbitrary directory.
    if args.out.exists():
        require((args.out / ".gameplay-test-output").exists(), "output exists without the test directory marker")
        shutil.rmtree(args.out)
    args.out.mkdir(parents=True)
    (args.out / ".gameplay-test-output").touch()
    runner = Runner(args.data_dir, args.qsim, args.out, args.gpu_mode, args.elf, args.renderer)
    nv = runner.out / "nv"
    receipt = {"passed": False, "kind": "real Half-Life gameplay on simulated Pocket RV32 CPU",
               "physical_pocket_verified": False, "elf_sha256": runner.elf_hash,
               "gpu_mode": args.gpu_mode, "renderer": args.renderer, "gpu_schedule": "lazy",
               "qsim_sha256": digest(args.qsim), "elf": check_elf(runner.elf),
               "assets": {n: digest(args.data_dir / n) for n in ("hlvalve.pak", "extras.pak")},
               "checks": [], "runs": runner.results,
               "limitations": ["No physical Pocket or SD I/O timing test", "No measured hardware frame rate",
                               "Map spawning is not a complete campaign playthrough", "Combat and chapter tests grant inventory using the game's cheat command",
                               "Chapter test uses scripted landmark placement with damage and player collision disabled"]}
    try:
        if not args.maps_only:
            states, _ = runner.run("menu", "-pocket-active-frames 20 -pocket-report 10 -pocket-frames 100",
                                   controls="menu", quantum=200000, ppm=10)
            require(states[-1]["active_frame"] >= 20 and states[-1]["map"] == "c0a0", "menu did not launch New Game")
            receipt["checks"].append("A button starts New Game through the real menu")

            if args.renderer == "gpu":
                states, _ = runner.run("menu-defaults", "-pocket-active-frames 20 -pocket-report 10 -pocket-frames 100",
                                       controls="menu", quantum=200000, ppm=10, renderer_defaults=True)
                require(states[-1]["active_frame"] >= 20 and states[-1]["map"] == "c0a0",
                        "shipping renderer defaults did not launch New Game")
                receipt["checks"].append("New Game with shipping renderer defaults; legacy GPU alpha bit clear")

            states, console = runner.run("controls", "-pocket-active-frames 275 -pocket-report 5 +map t0a0",
                                         controls="controls", nv=nv, ppm=50)
            initial, saved = states[0], near_frame(states, 148)
            require(math.dist(initial["origin"], saved["origin"]) > 100, "forward movement failed")
            require(abs(initial["angles"][1] - saved["angles"][1]) > 20 and abs(saved["angles"][0]) > 10, "look controls failed")
            require(max(s["origin"][2] for s in states) - initial["origin"][2] > 20, "jump failed")
            require("Saving game to save/quick.sav" in console, "Select+Start quicksave failed")
            require(math.dist(saved["origin"], states[-1]["origin"]) > 50, "movement after the quicksave failed")
            receipt["checks"].append("D-pad movement, turning, Select+Up vertical aim, jump and Select+Start quicksave")
            receipt["checkpoint"] = checkpoint(nv)
            require("/valve/save/quick.sav" in receipt["checkpoint"]["files"], "quick save missing from durable checkpoint")
            states, _ = runner.run("restart", "-pocket-active-frames 20 -pocket-report 10 +load quick", nv=nv, ppm=10)
            require(math.dist(saved["origin"], states[-1]["origin"]) < 1 and states[-1]["health"] == saved["health"],
                    "restart did not recover saved game state")
            receipt["checks"].append("independent checkpoint CRC decode and game restore after full CPU restart")

            states, _ = runner.run("combat", "-pocket-active-frames 300 -pocket-report 5 +sv_cheats 1 +map c1a0 "
                                   "+wait 40 +impulse 101 +wait 10 +weapon_9mmhandgun", controls="combat", ppm=50)
            require(near_frame(states, 53)["clip"] == 17 and near_frame(states, 88)["clip"] < 17 and
                    near_frame(states, 118)["clip"] < near_frame(states, 88)["clip"] and
                    near_frame(states, 238)["clip"] == 17, "primary/secondary fire or reload failed")
            require(any(s["buttons"] & 4 for s in states) and states[-1]["weapon"] != 2,
                    "crouch or next weapon failed")
            receipt["checks"].append("primary and secondary fire consume ammo; reload restores magazine; crouch and weapon selection")
            require(runner.results[-1]["audio_peak"] > 0, "game audio stayed silent")

            states, _ = runner.run("tram", "-pocket-active-frames 3000 -pocket-report 100 +map c0a0",
                                   quantum=200000, cap=80000000000, ppm=100)
            require(len({s["map"] for s in states}) >= 4, "scripted tram did not cross three map boundaries")
            receipt["checks"].append("scripted tram, NPCs and automatic landmark transitions across at least four maps")

            # A separate process for each map cannot expose retained-cache leaks.
            # Exercise a varied sequence in one CPU session as well.
            sequence = ["c1a0", "c2a5", "c3a2f", "c4a1", "c4a3", "t0a0", "c0a0"]
            cycle_script = runner.out / "map-cycle.cfg"
            cycle_script.write_text("\n".join(
                f"{'map' if i == 0 else 'changelevel'} {level}\nwait 80"
                for i, level in enumerate(sequence)) + "\nquit\n")
            cycle_data = scripted_data(runner.data, runner.out / "cycle-data", cycle_script)
            states, _ = runner.run("map-cycle", "-pocket-frames 1000 -pocket-report 4 +exec pocket-chapter.cfg",
                                   data=cycle_data, quantum=200000, cap=40000000000)
            require(set(sequence) <= {s["map"] for s in states}, "repeated map changes did not reach every requested level")
            receipt["checks"].append("seven varied maps load consecutively without restarting the CPU or exhausting cached textures")

            # The whole campaign in one session: leaked decal polygons and small
            # blocks scattered over the page pool used to end this with "out of
            # memory" after 30 to 46 maps, and On A Rail after six.
            pak = (runner.data / "hlvalve.pak").open("rb")
            offset, size = struct.unpack_from("<2I", pak.read(12), 4)
            pak.seek(offset)
            directory = pak.read(size)
            names = (directory[i:i + 56].split(b"\0", 1)[0].decode() for i in range(0, size, 64))
            campaign = sorted(m[1] for m in (re.fullmatch(r"maps/(c\d+a\d\w*)\.bsp", n) for n in names) if m)
            campaign_script = runner.out / "campaign.cfg"
            campaign_script.write_text("\n".join(
                f"{'map' if i == 0 else 'changelevel'} {level}\nwait 30"
                for i, level in enumerate(campaign)) + "\nquit\n")
            campaign_data = scripted_data(runner.data, runner.out / "campaign-data", campaign_script)
            _, console = runner.run("campaign", "-pocket-report 8 -pocket-frames 9000 +exec pocket-chapter.cfg",
                                    data=campaign_data, quantum=200000, cap=900000000000)
            # The first one starts with "map", which logs no spawn line.
            spawned = set(re.findall(r"Spawn Server: (\w+)", console))
            require(len(campaign) > 90 and set(campaign[1:]) <= spawned, "campaign session did not reach every map")
            receipt["checks"].append(f"all {len(campaign)} campaign maps load in one session without restarting the CPU")

            # This autosave previously exhausted memory while duplicating the
            # uncompressed checkpoint. Exercise persistence at the heavy map, too.
            boss_nv = runner.out / "boss-nv"
            runner.run("boss-save", "-pocket-active-frames 24 -pocket-report 8 +map c4a3",
                       nv=boss_nv, quantum=200000)
            boss_checkpoint = checkpoint(boss_nv)
            require(boss_checkpoint["files"].get("/valve/save/autosave.sav", {}).get("bytes", 0) > 0,
                    "Nihilanth autosave was not persisted")
            states, _ = runner.run("boss-restart", "-pocket-active-frames 24 -pocket-report 8 +load autosave",
                                   nv=boss_nv, quantum=200000)
            require(states[-1]["map"] == "c4a3" and states[-1]["health"] > 0,
                    "Nihilanth autosave did not survive a full CPU restart")
            receipt["boss_checkpoint"] = boss_checkpoint
            receipt["checks"].append("Nihilanth autosave fits memory, passes independent CRC decoding, and restores after a CPU restart")

            dense_nv = runner.out / "dense-nv"
            runner.run("dense-save", "-pocket-report 8 +map c2a5e +wait 80 +save quick +wait 40 +quit",
                       nv=dense_nv, quantum=200000)
            dense_checkpoint = checkpoint(dense_nv)
            require("/valve/save/quick.sav" in dense_checkpoint["files"], "dense-map quicksave missing")
            states, _ = runner.run("dense-restart", "-pocket-active-frames 24 -pocket-report 8 +load quick",
                                   nv=dense_nv, quantum=200000)
            require(states[-1]["map"] == "c2a5e", "dense-map quicksave restored the wrong level")
            receipt["checks"].append("c2a5e quicksave and CPU restart fit within the real heap boundary")

            script = ROOT / "src/halflife/tests/gameplay/chapter.cfg"
            chapter_data = scripted_data(runner.data, runner.out / "chapter-data", script)
            chapter_nv = runner.out / "chapter-nv"
            states, _ = runner.run("chapter", "-pocket-report 8 -pocket-frames 700 +exec pocket-chapter.cfg",
                                   nv=chapter_nv, data=chapter_data, quantum=200000, cap=100000000000)
            expected = {"c2a2", "c2a2a", "c2a2b1", "c2a2b2", "c2a2c", "c2a2d", "c2a2e", "c2a2f", "c2a2g", "c2a2h"}
            require(expected <= {s["map"] for s in states}, "script did not reach every On A Rail map")
            armed = next((s for s in states if s["map"] == "c2a2" and s["weapon"] == 2 and s["clip"] == 17), None)
            require(armed and armed["weapons"], "chapter weapon setup failed")
            require(all((s["weapons"] & armed["weapons"]) == armed["weapons"] and s["clip"] == 17
                        for s in states if s["map"] != "c2a2"), "landmark transition lost inventory or ammunition")
            chapter_final = states[-1]
            chapter_checkpoint = checkpoint(chapter_nv)
            require("/valve/save/quick.sav" in chapter_checkpoint["files"], "chapter quicksave missing")
            states, _ = runner.run("chapter-restart", "-pocket-active-frames 24 -pocket-report 8 +load quick",
                                   nv=chapter_nv, quantum=200000)
            require(states[-1]["map"] == "c2a2h", "chapter save restored the wrong level")
            require(states[-1]["weapons"] == chapter_final["weapons"] and states[-1]["clip"] == chapter_final["clip"] and
                    math.dist(states[-1]["origin"], chapter_final["origin"]) < 1,
                    "chapter save did not restore inventory, ammunition and position")
            receipt["chapter_script_sha256"] = digest(script)
            receipt["chapter_checkpoint"] = chapter_checkpoint
            receipt["checks"].append("scripted landmark transitions preserve inventory/ammunition across all ten On A Rail maps, including a branch return, then save/restart")

        failures = []
        if args.sweep:
            manifest = json.loads((args.data_dir / "hlvalve.pak.json").read_text())
            maps = [p["name"][5:-4] for p in manifest["files"]
                    if re.fullmatch(r"maps/(?:c[0-5]a\d[a-z0-9]*|t0a0[a-z0-9]*)\.bsp", p["name"])]
            require(len(maps) >= 90, "campaign map set is incomplete")
        else:
            maps = ["c1a4k", "c2a5w", "c3a2f", "c4a1", "c4a3", "t0a0c"]
        def check_map(level):
            try:
                states, _ = runner.run("maps/" + level, f"-pocket-active-frames 16 -pocket-report 8 +map {level}", quantum=200000)
                require(states[-1]["active_frame"] >= 16 and any(s["map"] == level for s in states), f"{level}: no gameplay")
            except (ValueError, subprocess.TimeoutExpired) as error:
                print("FAILED: " + str(error), flush=True)
                return str(error)
            return None
        # Only independent map spawns run concurrently. Save/restart and
        # landmark scenarios above deliberately retain their sequential order.
        with ThreadPoolExecutor(max_workers=args.jobs) as pool:
            failures = [failure for failure in pool.map(check_map, maps) if failure]
        runner.results.sort(key=lambda r: r["name"])
        receipt["map_sweep"] = {"attempted": len(maps), "failures": failures, "full_packed_campaign": args.sweep}
        require(not failures, "one or more maps failed; inspect per-map logs")
        receipt["checks"].append(f"{len(maps)} campaign/training maps spawn and run within the device memory boundary")
        receipt["passed"] = True
    except (ValueError, subprocess.TimeoutExpired) as error:
        receipt["failure"] = str(error)
    finally:
        (runner.out / "verification.json").write_text(json.dumps(receipt, indent=2) + "\n")
    require(receipt["passed"], receipt.get("failure", "gameplay checks failed"))
    print("Real-game simulator checks passed. Physical Pocket testing remains outstanding.")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        raise SystemExit(str(error))
