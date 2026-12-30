#!/usr/bin/env python3
"""Profile-guided optimization of the Pocket ELF (GCC -fprofile-generate/-use).

  train    build instrumented ELFs (PGO=generate), play the training
           workloads on qsim, merge the counters into the .gcda files next to
           the objects under build/pgo/obj and archive them in build/pgo/profile
  restore  copy build/pgo/profile back next to the objects
  build    rebuild the optimized ELF (PGO=use) from the archived profile
  all      train, then build (`make -C src/halflife pgo`)
  order    optional: profile the optimized ELF on the training workloads and
           write build/pgo/hot_order.txt (tools/link_order.py profile) for
           `build --hot-order`. It moved the scenes by -0.3..+0.3 % (layout
           noise), so the release keeps src/halflife/hot_order.txt.

Instrumentation more than doubles the code: one build of everything would
leave the level pool ~7.6 MiB short, and memory fallbacks (lost GPU rigs and
LODs, evicted textures) would train the wrong paths. The modules are
instrumented in partitions instead (PARTITIONS), the other modules compiled for
size meanwhile, and every partition plays the same workloads, so each unit's
.gcda has the same run count. Each training run
must report the same memory state (HLP_MEM) as the normal ELF would; `train`
stops on any allocation failure.

Training never uses the frames tools/measure_cpu_workloads.py measures: other
maps of the same kinds (tram, interiors, combat, soldiers, Xen, industrial),
the gameplay sweep's control inputs, and one chapter with level changes.

Counters leave the guest at exit through the console (platform/pgo_dump.c):
the libgcov stream `gcov-tool merge-stream` reads, hex-encoded.
"""
import argparse
import concurrent.futures
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import zlib

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from simulate_game import scripted_data  # noqa: E402

PGO = ROOT / "build/pgo"
OBJ = PGO / "obj"
PROFILE = PGO / "profile"
TRAIN = PGO / "train"
GAME_DATA = ROOT / "build/game-data"
TESTS = ROOT / "src/halflife/tests"
# Modules instrumented together; each adds at most ~2.5 MiB to the image.
PARTITIONS = {"renderer": "renderer filesystem menu", "engine": "engine", "server": "server",
              "client": "client port"}
ALL_MODULES = "port engine filesystem renderer menu client server"
COMMON = "-pocket-report 20 +host_framerate 0.1 +gl_pocket_profile 0 "
# Four of them draw the world from far to near, as the game does by itself where
# the GPU is the limit (never so on qsim).
WORKLOADS = {
    # Tram ride after the measured intro map: scripted NPCs, moving brush models.
    "tram": dict(args="-pocket-active-frames 500 +map c0a0b"),
    # The sweep's movement/look/jump/quicksave input in the training course.
    "controls": dict(args="-pocket-active-frames 275 +map t0a0", controls="gameplay/controls.input", nv=True),
    # The sweep's fire/reload/crouch/weapon input, on the next map.
    "combat": dict(args="-pocket-active-frames 300 +gl_pocket_order 2 +sv_cheats 1 +map c1a1 +wait 40 +impulse 101 +wait 10 "
                        "+weapon_9mmhandgun", controls="gameplay/combat.input"),
    # Soldiers fighting the player outdoors (surface tension).
    "soldiers": dict(args="-pocket-active-frames 320", script="pgo/soldiers.cfg"),
    # Interiors and lifts.
    "offices": dict(args="-pocket-active-frames 200 +gl_pocket_order 2 +map c1a2"),
    "xen": dict(args="-pocket-active-frames 260 +map c4a1"),
    "xen2": dict(args="-pocket-active-frames 160 +gl_pocket_order 2 +map c4a2"),
    "industrial": dict(args="-pocket-active-frames 200 +gl_pocket_order 2 +map c3a2"),
    "pipes": dict(args="-pocket-active-frames 160 +map c2a4"),
    # Level changes, saves and loads (the sweep's chapter script).
    "chapter": dict(args="-pocket-frames 700", script="gameplay/chapter.cfg", nv=True),
}
GCOV_TAG_OBJECT_SUMMARY, GCOV_TAG_ARCS = 0xA1000000, 0x01A10000
MEMORY_FAILURES = ("failures", "map_failures", "rig_refused", "world_exhausted", "topo_refused")


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def make(mode, args, modules=ALL_MODULES, hot_order=None, use_flags=None, renderer_flags=None):
    command = ["make", "-C", str(ROOT / "src/halflife"), "elf", "RENDERER=gpu", f"PGO={mode}",
               f"PGO_MODULES={modules}", f"JOBS={args.jobs}"]
    if os.environ.get("USE_SDK_CONTAINER") is None:
        command.append("USE_SDK_CONTAINER=0")
    if hot_order:
        command.append(f"HOT_ORDER={Path(hot_order).resolve()}")
    if use_flags:
        command.append(f"PGO_USE_FLAGS={use_flags}")
    if renderer_flags is not None:
        command.append(f"PGO_RENDERER_USE_FLAGS={renderer_flags}")
    print("+", " ".join(command), flush=True)
    log = PGO / f"build-{mode}.log"
    with log.open("w") as stream:
        result = subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT)
    if result.returncode:
        raise SystemExit(f"build failed, see {log}")
    text = log.read_text()
    memory = re.findall(r'"remaining_app_memory": (\d+)', text)
    return PGO / f"halflife-gpu-{mode}.elf", int(memory[-1]) if memory else None


def remove_objects():
    """-fprofile-use reads the .gcda files only when a unit compiles."""
    for path in OBJ.rglob("*.o"):
        path.unlink()


def memory_line(console):
    lines = [line for line in console.splitlines() if line.startswith("HLP_MEM ")]
    if not lines:
        return {}
    return {k: int(v.rstrip("K").split("/")[0]) for k, v in
            (t.split("=", 1) for t in lines[-1].split()[1:] if "=" in t)}


def stream(console):
    """Decode the pgo_dump.c stream from a console log."""
    begin = console.rfind("HLP_PGO_BEGIN\n")
    end = re.search(r"HLP_PGO_END units=(\d+) bytes=(\d+)", console[begin:]) if begin >= 0 else None
    if not end:
        raise ValueError("no complete HLP_PGO stream")
    body = console[begin:begin + end.start()]
    data = bytes.fromhex("".join(line[8:] for line in body.splitlines() if line.startswith("HLP_PGO ")))
    if len(data) != int(end[2]):
        raise ValueError(f"HLP_PGO stream has {len(data)} bytes, expected {end[2]}")
    return data, int(end[1])


def play(args, elf, folder, name, profile=False):
    """Run one workload on qsim; return its console text."""
    spec = WORKLOADS[name]
    out = folder / name
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    data = GAME_DATA
    command = COMMON + spec["args"]
    if spec.get("script"):
        data = scripted_data(GAME_DATA, out / "data", TESTS / spec["script"])
        command += " +exec pocket-chapter.cfg"
    run = [str(args.qsim), str(elf), "--app", str(TESTS / "engine.app"), "--data-dir", str(data),
           "--out", str(out / "run"), "--args", command, "--clock-quantum", "20000", "--mem", "strict",
           "--seed-mem", "197", "--gpu-sched", "lazy", "--max-insns", "100000000000", "--quiet"]
    if spec.get("controls"):
        run += ["--input-script", str(TESTS / spec["controls"])]
    nv = out / "nv"
    nv.mkdir()
    run += ["--nv-dir", str(nv)]
    if profile:
        run += ["--profile"]
    with (out / "runner.log").open("w") as log:
        subprocess.run(run, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=3600)
    summary = json.loads((out / "run/summary.json").read_text())
    console = (out / "run/console.log").read_text(errors="replace")
    if summary["stop_reason"] != "guest exit(0)" or "HLP_ENGINE_EXIT code=0" not in console:
        raise ValueError(f"{name}: guest failed ({summary['stop_reason']})")
    if any(s in console for s in ("Host Error:", "Xash Error:", "HLP_ERROR", "HLP_SAVE_ERROR")):
        raise ValueError(f"{name}: engine error, see {out / 'run/console.log'}")
    memory = memory_line(console)
    bad = {k: memory[k] for k in MEMORY_FAILURES if memory.get(k)}
    if bad:
        raise ValueError(f"{name}: memory fallbacks {bad} would skew the profile")
    return console, dict(frames=summary["frames"], insns=summary.get("insns"), memory=memory)


def gcda_files(root):
    return sorted(p for p in root.rglob("*.gcda") if p.is_file())


def gcda_records(data):
    """(offset, tag, signed length) of each record after the 16-byte header."""
    offset = 16
    while offset + 8 <= len(data):
        tag, length = struct.unpack_from("<Ii", data, offset)
        yield offset, tag, length
        offset += 8 + max(length, 0)  # GCC writes all-zero counters as a negative length


def fix_summaries(files, runs):
    """Give every .gcda the object summary libgcov would have written.

    __gcov_info_to_gcda leaves the summary empty (runs=0, sum_max=0), and GCC
    16's LTO crashes reading such a profile. libgcov's own summary counts the
    runs and the largest arc counter in the whole program, which is the same
    in every file.

    The header's stamp is the instrumented compile's clock tick, and
    -fprofile-use seeds its generation counter from it, which moves code
    around. A stamp derived from the file name makes the optimized build
    depend on the counts alone.
    """
    largest = 0
    images = {path: bytearray(path.read_bytes()) for path in files}
    for data in images.values():
        for offset, tag, length in gcda_records(data):
            if tag == GCOV_TAG_ARCS and length > 0:
                counts = struct.unpack_from(f"<{length // 8}q", data, offset + 8)
                largest = max(largest, *counts)
    for path, data in images.items():
        offset, tag, length = next(gcda_records(data))
        if tag != GCOV_TAG_OBJECT_SUMMARY or length != 8:
            raise ValueError(f"{path}: unexpected .gcda layout")
        struct.pack_into("<II", data, offset + 8, runs, min(largest, 0xFFFFFFFF))
        struct.pack_into("<I", data, 8, zlib.crc32(str(path.relative_to(OBJ)).encode()))
        path.write_bytes(data)
    return largest


def train(args):
    tool = args.cross + "gcov-tool"
    for path in gcda_files(OBJ):
        path.unlink()
    shutil.rmtree(TRAIN, ignore_errors=True)
    manifest = {"workloads": WORKLOADS, "common_args": COMMON, "partitions": {},
                "qsim_sha256": sha256(args.qsim)}
    for part, modules in PARTITIONS.items():
        elf, remaining = make("generate", args, modules)
        folder = TRAIN / part
        folder.mkdir(parents=True)
        frozen = folder / "halflife.elf"
        shutil.copy2(elf, frozen)
        print(f"{part}: instrumented {modules}, remaining_app_memory={remaining}", flush=True)
        with concurrent.futures.ThreadPoolExecutor(args.runs) as pool:
            results = dict(zip(WORKLOADS, pool.map(lambda n: play(args, frozen, folder, n), WORKLOADS)))
        record = {"modules": modules, "elf_sha256": sha256(frozen), "remaining_app_memory": remaining, "runs": {}}
        for name, (console, info) in results.items():
            data, units = stream(console)
            path = folder / f"{name}.gcfn"
            path.write_bytes(data)
            subprocess.run([tool, "merge-stream", str(path)], check=True, stdout=subprocess.DEVNULL)
            (folder / name / "run/console.log").write_text(
                re.sub(r"HLP_PGO [0-9a-f]+\n", "", console))  # keep the log, drop the hex
            info.update(units=units, stream_bytes=len(data), stream_sha256=hashlib.sha256(data).hexdigest())
            record["runs"][name] = info
            print(f"  {name}: {info['frames']} frames, {units} units, {len(data)} bytes, "
                  f"pool={info['memory'].get('pool')}K", flush=True)
        manifest["partitions"][part] = record
    shutil.rmtree(PROFILE, ignore_errors=True)
    files = gcda_files(OBJ)
    manifest["sum_max"] = fix_summaries(files, len(WORKLOADS))
    for path in files:
        target = PROFILE / path.relative_to(OBJ)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)
    manifest["gcda_files"] = len(files)
    manifest["gcda_sha256"] = hashlib.sha256(b"".join(
        str(p.relative_to(OBJ)).encode() + b"\0" + p.read_bytes() for p in files)).hexdigest()
    (PROFILE / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"{len(files)} .gcda files in {PROFILE}")


def restore(args):
    files = gcda_files(PROFILE)
    if not files:
        raise SystemExit(f"no profile in {PROFILE}; run tools/pgo.py train")
    for path in gcda_files(OBJ):
        path.unlink()
    for path in files:
        target = OBJ / path.relative_to(PROFILE)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)
    return len(files)


def build(args):
    count = restore(args)
    remove_objects()
    elf, remaining = make("use", args, args.modules, args.hot_order, args.use_flags, args.renderer_flags)
    target = args.out or PGO / "halflife-gpu-pgo.elf"
    shutil.copy2(elf, target)
    print(f"{target}: {count} profiles, remaining_app_memory={remaining}")


def order(args):
    elf = PGO / "halflife-gpu-pgo.elf"
    folder = PGO / "order"
    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir(parents=True)
    frozen = folder / "halflife.elf"
    shutil.copy2(elf, frozen)
    shutil.copy2(OBJ / "halflife-gpu/app.map", folder / "app.map")
    with concurrent.futures.ThreadPoolExecutor(args.runs) as pool:
        list(pool.map(lambda n: play(args, frozen, folder, n, profile=True), WORKLOADS))
    runs = [str(folder / name / "run") for name in WORKLOADS]
    subprocess.run([sys.executable, str(ROOT / "tools/link_order.py"), "profile", "--map", str(folder / "app.map"),
                    "--out", str(PGO / "hot_order.txt"), *runs], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("train", "restore", "build", "order", "all"))
    parser.add_argument("--qsim", type=Path, default=ROOT / "build/qsim-gpu/qsim")
    parser.add_argument("--cross", default="riscv64-elf-")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4, help="compile jobs")
    parser.add_argument("--runs", type=int, default=6, help="parallel qsim runs")
    parser.add_argument("--modules", default=ALL_MODULES, help="modules built with the profile (build)")
    parser.add_argument("--hot-order", type=Path, help="link order for the optimized ELF (build)")
    parser.add_argument("--use-flags", help="override PGO_USE_FLAGS (build)")
    parser.add_argument("--renderer-flags", help="override PGO_RENDERER_USE_FLAGS (build)")
    parser.add_argument("--out", type=Path, help="copy of the optimized ELF (build; default build/pgo/halflife-gpu-pgo.elf)")
    args = parser.parse_args()
    args.qsim = args.qsim.resolve()
    PGO.mkdir(parents=True, exist_ok=True)
    if args.command == "restore":
        print(f"{restore(args)} profiles restored")
    elif args.command == "all":
        train(args)
        build(args)
    else:
        {"train": train, "build": build, "order": order}[args.command](args)


if __name__ == "__main__":
    main()
