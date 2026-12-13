#!/usr/bin/env python3
"""Package the simulator-tested game and corresponding source, without Valve assets."""
import argparse
import hashlib
import io
import json
from pathlib import Path
import zipfile

from bootstrap import PINS, runtime_receipt
from build_extras import build_extras
from build_hlsdk import repository_info
from check_elf import check_elf
from package import add_file, CORE, COMMON
from measure_fragment_sweep import measure as measure_fragment_sweep

ROOT = Path(__file__).resolve().parents[1]


def encoded(value):
    return (json.dumps(value, indent=2) + "\n").encode()


HOME = str(Path.home()).encode()


def portable(data):
    """Record build and test paths relative to the repository (sibling
    checkouts as ../name), so a release names no local directories."""
    for before, after in ((str(ROOT) + "/", ""), (str(ROOT), "."),
                          (str(ROOT.parent) + "/", "../"), (str(Path.home()), "~")):
        data = data.replace(before.encode(), after.encode())
    return data


def check_portable(files, where=""):
    local = [name for name, data in files.items() if HOME in data]
    if local:
        raise ValueError(f"local paths in {where or 'package'}: {', '.join(sorted(local))}")


def source_archive(xash="xash"):
    files = {}
    directories = ["src", "scripts", "tools", "dist", "LICENSES", "runtime", "src/halflife/vendor/hlsdk", "src/halflife/vendor/dlmalloc"]
    directories += ["src/halflife/vendor/xash3d/" + d for d in ("engine", "common", "public", "ref", "filesystem", "pm_shared",
                    "3rdparty/library_suffix", "3rdparty/mainui", "3rdparty/miniz", "3rdparty/MultiEmulator",
                    "3rdparty/bzip2", "3rdparty/mpg123", "3rdparty/extras")]
    for directory in directories:
        for p in (ROOT / directory).rglob("*"):
            if directory == "src" and p.is_relative_to(ROOT / "src/halflife/vendor"):
                continue  # vendor checkouts: only the parts listed above
            if p.is_file() and not p.is_symlink() and not any(part in {".git", "__pycache__"} for part in p.parts):
                files[p.relative_to(ROOT).as_posix()] = p.read_bytes()
    for name in ("Makefile", "README.md", "NOTICE", "src/halflife/vendor/reference.json"):
        files[name] = (ROOT / name).read_bytes()
    for name in ("src/halflife/vendor/sdk-runtime.json", "src/halflife/vendor/sdk-publish.json"):
        if (ROOT / name).exists():
            files[name] = (ROOT / name).read_bytes()
    for p in (ROOT / "src/halflife/vendor/xash3d").iterdir():
        if p.is_file() and p.name != ".git":
            files[p.relative_to(ROOT).as_posix()] = p.read_bytes()
    for name in ("hlsdk", "hlsdk/freevgui", "xash3d"):
        files[f"src/halflife/vendor/{name}/.pocket-source.json"] = encoded(repository_info(ROOT / "src/halflife/vendor" / name))
    for name in ("hlsdk", xash):
        files[f"BuildEvidence/{name}.json"] = portable((ROOT / f"build/{name}/build.json").read_bytes())
    check_portable(files, "source archive")
    data = io.BytesIO()
    with zipfile.ZipFile(data, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, contents in sorted(files.items()):
            add_file(archive, name, contents)
    return data.getvalue()


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--renderer",choices=("soft","gpu"),default="soft")
    parser.add_argument("--receipt",type=Path)
    parser.add_argument("--fragment-core",type=Path,help="a separately fitted, timing-qualified Half-Life GPU project")
    args=parser.parse_args()
    gpu=args.renderer=="gpu"
    if args.fragment_core and not gpu:raise ValueError("fragment core requires --renderer gpu")
    xash="xash-gpu" if gpu else "xash"
    simulator="qsim-alpha" if args.fragment_core else "qsim-gpu" if gpu else "qsim"
    if args.fragment_core:
        project=args.fragment_core.resolve()
        profile=project/"src/fpga/targets/pocket/variants/os30.mk"
        if not profile.exists():profile=project/"src/fpga/targets/pocket/ap_core.qsf"
        if "INCLUDE_HLP_WIDE" in profile.read_text():simulator="qsim-wide"
        simulator += "-fast"
    elf = ROOT / ("build/halflife-gpu.elf" if gpu else "build/halflife.elf")
    check_elf(elf)
    receipt_path=args.receipt or ROOT / ("build/gpu-gameplay/verification.json" if gpu else "build/gameplay-simulation/verification.json")
    receipt = json.loads(receipt_path.read_text())
    sweep = receipt.get("map_sweep", {})
    if (not receipt.get("passed") or receipt.get("elf_sha256") != hashlib.sha256(elf.read_bytes()).hexdigest()
            or len(receipt.get("checks",[]))<10
            or not sweep.get("full_packed_campaign") or sweep.get("failures") or sweep.get("attempted", 0) < 90):
        raise ValueError("run make -C src/halflife game-sweep (or gpu-fragment-sweep) for this exact ELF before packaging")
    simulator_path=ROOT / f"build/{simulator}/qsim"
    if receipt.get("qsim_sha256") != hashlib.sha256(simulator_path.read_bytes()).hexdigest():
        raise ValueError("gameplay verification used a different GPU simulator/profile; rerun the matching sweep")
    shipped_core = None
    if gpu and not args.fragment_core:
        # The plain GPU package runs on the SDK runtime's os30: the gameplay
        # model and the RTL tests must be of exactly that core and profile.
        shipped = json.loads((ROOT / "src/halflife/vendor/sdk-runtime.json").read_text())["core"]
        model = json.loads((ROOT / f"build/{simulator}/source-receipt.json").read_text())
        shipped_core = Path(model.get("core_project") or "/nonexistent")
        staged = shipped_core / "hlp-profile.json"
        staged = json.loads(staged.read_text()) if staged.is_file() else {}
        if staged.get("commit") != shipped["commit"] or staged.get("profile") != shipped["profile"]:
            raise ValueError(f"build/{simulator} does not model the SDK runtime's os30; run make -C src/halflife gpu-qualify")
    files = {p.relative_to(ROOT / "dist/halflife").as_posix(): p.read_bytes()
             for p in (ROOT / "dist/halflife").rglob("*") if p.is_file()}
    instance = json.loads(files["Assets/halflife/thinkelastic.halflife/halflife.json"])
    bindings = {slot["id"]: slot["filename"] for slot in instance["instance"]["data_slots"]}
    files[f"{COMMON}/halflife.elf"] = elf.read_bytes()
    build_extras(ROOT / "build/extras.pak")
    files[f"{COMMON}/extras.pak"] = (ROOT / "build/extras.pak").read_bytes()
    if hashlib.sha256(files[f"{COMMON}/extras.pak"]).hexdigest() != receipt["assets"]["extras.pak"]:
        raise ValueError("engine UI assets differ from the gameplay-tested assets")
    for name, expected in PINS.items():
        contents = (ROOT / "runtime/pocket" / name).read_bytes()
        if hashlib.sha256(contents).hexdigest() != expected:
            raise ValueError(f"runtime hash mismatch: {name}")
        files[f"{COMMON if name == 'os.bin' else CORE}/{name}"] = contents
    if runtime_receipt() is not None:
        files["Verification/sdk-runtime.json"] = runtime_receipt().read_bytes()
    if args.fragment_core:
        project=args.fragment_core.resolve()
        qualification=json.loads((project/"qualification.json").read_text())
        staged=json.loads((project/"source-receipt.json").read_text())
        if not qualification.get("passed") or not qualification.get("timing_met"):
            raise ValueError("fragment FPGA has not passed fit/timing qualification")
        published_path = ROOT / "src/halflife/vendor/sdk-publish.json"
        if published_path.exists():
            published = json.loads(published_path.read_text())
            if (published["runtime"]["os30.rbf_r"] != qualification["bitstream_sha256"] or
                    published["core_source_receipt_sha256"] != qualification["source_receipt_sha256"]):
                raise ValueError("Publish this FPGA and its matching kernel with make -C src/halflife/fpga publish before packaging")
        bitstream=(project/"os30.rbf_r").read_bytes()
        if hashlib.sha256(bitstream).hexdigest()!=qualification["bitstream_sha256"]:
            raise ValueError("fragment FPGA artifact changed")
        if hashlib.sha256((project/"source-receipt.json").read_bytes()).hexdigest()!=qualification["source_receipt_sha256"]:
            raise ValueError("FPGA qualification refers to different source inputs")
        core=json.loads(files[f"{CORE}/core.json"])
        metadata=core["core"]["metadata"]
        metadata["version"]+=f"-gpu{qualification['cpu_gpu_clock_mhz']}"
        metadata["description"]="Half-Life GPU fragment renderer"
        files[f"{CORE}/core.json"]=encoded(core)
        source=io.BytesIO()
        with zipfile.ZipFile(source,"w",zipfile.ZIP_DEFLATED) as archive:
            for name,digest in staged["source_sha256"].items():
                content=(project/name).read_bytes()
                if hashlib.sha256(content).hexdigest()!=digest:raise ValueError("FPGA source changed: "+name)
                add_file(archive,name,content)
            for name in ("LICENSE","NOTICE"):
                if name not in staged["source_sha256"]:
                    add_file(archive,name,(ROOT.parent/"openfpgaCore"/name).read_bytes())
        files[f"{CORE}/os30.rbf_r"]=bitstream
        files["Source/halflife-fpga-source.zip"]=source.getvalue()
        files["Verification/fpga-qualification.json"]=encoded(qualification)
        files["Verification/fpga-sources.json"]=encoded(staged)
        offload=measure_fragment_sweep(receipt_path.parent)
        if not offload["passed"]:raise ValueError("fragment sweep contains CPU rasterization")
        files["Verification/fragment-offload.json"]=encoded(offload)
    for p in (ROOT / "LICENSES").iterdir():
        if p.is_file(): files[f"LICENSES/{p.name}"] = p.read_bytes()
    files["NOTICE"] = (ROOT / "NOTICE").read_bytes()
    files["Source/halflife-engine-source.zip"] = source_archive(xash)
    files["Verification/gameplay.json"] = encoded(receipt)
    boot_checks = ROOT / "build/boot-console-tests/verification.json"
    if boot_checks.exists():
        boot = json.loads(boot_checks.read_text())
        runs = [run for run in boot.get("runs", []) if run["elf_sha256"] == receipt["elf_sha256"]]
        if boot.get("passed") and len(runs) == 3:
            for run in runs:
                summary = boot_checks.parent / run["name"] / "summary.json"
                if hashlib.sha256(summary.read_bytes()).hexdigest() != run["summary_sha256"]:
                    raise ValueError("boot-console test output changed: " + run["name"])
            files["Verification/boot-console.json"] = encoded(boot)
    reports=("gpu-benchmark","gpu-triangle-rtl","gpu-geometry-rtl","gpu-fog-benchmark","gpu-regression") if gpu else ("renderer-benchmark", "gpu-rtl")
    if args.fragment_core:reports=("gpu-alpha-rtl","fragment-math-rtl","gpu-fragment-final-benchmark","gpu-fragment-fog-benchmark","gpu-fragment-intro-benchmark","perf-fallback","perf-3fps","perf-native-audio","perf-music-off","perf-22khz","perf-texture-sync","perf-throughput","perf-brush-offset","perf-lobby","perf-frame-texture","perf-cpu","perf-followup","perf-hw-audio","perf-all-optimizations","perf-next-optimizations")
    if args.fragment_core:reports += ("perf-busy-scenes","perf-radical","perf-remaining","perf-float-math","perf-render-work","perf-geometry-work","perf-simulation-work","perf-algorithms","perf-async-assets","perf-common-assets","perf-sd-waits","save-prefetch","perf-review")
    for name in reports:
        path = ROOT / "build" / name / "verification.json"
        if path.exists():
            report = json.loads(path.read_text())
            if gpu and name.endswith("-rtl"):
                if not report.get("passed") or any(not Path(p).is_file() or hashlib.sha256(Path(p).read_bytes()).hexdigest()!=h
                    for p,h in report.get("source_sha256",{}).items()):
                    raise ValueError("rerun the native triangle and geometry RTL tests before packaging")
                if shipped_core is not None and str(shipped_core / "hlp-profile.json") not in report["source_sha256"]:
                    raise ValueError(f"{name} did not test the SDK runtime's os30 profile; run make -C src/halflife gpu-rtl")
                if args.fragment_core and name=="gpu-alpha-rtl":
                    parts=["src/fpga/common/os30/gpu_core.v","src/fpga/common/os30/gpu_tex_cache.v",
                           "src/fpga/common/os30/gpu_color_depth_cache.sv",
                           "src/fpga/common/gpu_geometry_worker.v","src/fpga/common/gpu_edge_walker.v",
                           "src/fpga/targets/pocket/os30/core_top.v",
                           "src/fpga/targets/pocket/pocket_fragment.vh","src/fpga/targets/pocket/pocket_alpha.vh"]
                    # Pinned cores take the profile from the variant registry.
                    parts+=(["src/fpga/targets/pocket/variants/os30.mk","src/fpga/targets/pocket/Makefile",
                             "src/fpga/targets/pocket/pocket_offset.vh","src/fpga/targets/pocket/pocket_geometry_fetch.vh"]
                            if staged.get("kernel") else ["src/fpga/targets/pocket/ap_core.qsf"])
                    for part in parts:
                        if report["source_sha256"].get(str(project/part))!=staged["source_sha256"][part]:
                            raise ValueError("RTL tests did not exercise the packaged FPGA inputs")
                    if "quartus_output_dir" in staged and not staged.get("kernel"):
                        for part in (str(Path(staged["quartus_output_dir"]).parent / "ap_core.qsf"),
                                     "src/fpga/targets/pocket/variants/os30.mk"):
                            if report["source_sha256"].get(str(project/part)) != staged["source_sha256"][part]:
                                raise ValueError("RTL tests did not exercise the Makefile-generated FPGA profile")
                if args.fragment_core and name=="fragment-math-rtl":
                    part="src/fpga/targets/pocket/pocket_fragment.vh"
                    if report["source_sha256"].get(str(project/part))!=staged["source_sha256"][part]:
                        raise ValueError("blend arithmetic tests used different FPGA inputs")
            if report.get("passed") and (name.endswith("-rtl") or report.get("elf_sha256") == receipt["elf_sha256"]):
                files[f"Verification/{name}.json"] = encoded(report)
        elif gpu and name.endswith("-rtl"):
            raise ValueError(f"missing {name} verification")
    for module in (xash, "hlsdk"):
        files[f"Verification/{module}-build.json"] = (ROOT / f"build/{module}/build.json").read_bytes()
        files[f"Verification/{module}-pocket.patch"] = (ROOT / f"build/{module}/pocket.patch").read_bytes()
    files["Verification/qsim-source.json"] = (ROOT / f"build/{simulator}/source-receipt.json").read_bytes()
    performance = ROOT / "build/game-profile/verification.json"
    if performance.exists():
        report = json.loads(performance.read_text())
        if report.get("elf_sha256") == receipt["elf_sha256"]:
            files["Verification/cpu-cost-model.json"] = encoded(report)
    files["README.txt"] = (
        "HALF-LIFE POCKET DEVELOPMENT CORE\n\n"
        "Real maps, menu, controls, combat, sound, tram transitions and persistent\n"
        "save/load pass RV32 simulator tests. See Verification/gameplay.json.\n"
        "Physical Pocket operation, frame rate and a full campaign playthrough\n"
        "remain unverified for this build. GPU geometry and fragment processing\n"
        "are enabled; the CPU prepares scene/model data. Video is 320x240 RGB565.\n"
        "Hardware effects and compatible mono speech are enabled, with room\n"
        "effects bypassed. Incompatible or uncached multiword sentences and\n"
        "unsupported sounds retain the streamed CPU mixer.\n"
        "A<hardware>/<software> in the readout shows the active audio paths.\n"
        "Startup messages stay visible until the first rendered frame.\n"
        "If loading stalls, report the last line visible on the Pocket screen.\n"
        "This archive contains NO Valve game data and NO synthetic game fixture.\n\n"
        "Extract Cores, Assets and Platforms onto your Pocket SD card.\n"
        "Prepare your licensed valve installation using the included source tools:\n"
        "  python3 tools/prepare_valve.py /path/to/valve /output/hlvalve.pak\n"
        "Copy hlvalve.pak to Assets/halflife/common/ before launching.\n"
        "The ten halflife_*.sav files are Pocket-managed checkpoint chunks; do not\n"
        "replace them with desktop .sav files. Both checkpoint banks together use\n"
        "2.5 MiB. Each compressed checkpoint must fit 1.25 MiB minus its header.\n"
        "D-pad walks/turns; A fire; B use; X jump; Y crouch; Start menu.\n"
        "L1+Left/Right strafe; R1+A/B look up/down; R1+X/Y next/previous weapon.\n"
        "Select+A alternate fire; Select+B last weapon; Select+X flashlight; Select+Y reload.\n"
        "Select+Up/Down aim vertically; Select+L/R previous/next weapon; Select+Start quicksave.\n"
        "Quickload is in the menu (Load Game).\n"
        "Exit through the game's Quit menu to finish saving. Sleep is unsupported.\n"
    ).encode()
    if gpu:
        files["README.txt"]=files["README.txt"].replace(
            b"remain unverified. GPU world rendering is enabled; models and effects\nuse the optimized CPU renderer.",
            b"remain unverified. This renderer uses native GPU geometry\nand rasterization with ordered CPU fallbacks. Frame submission is asynchronous.\nThe normal SDK build selects this GPU renderer.\nInstalling this archive replaces the existing Half-Life core executable.\nSee the source README for supported operations and remaining CPU work.")
    if args.fragment_core:
        files["README.txt"]=files["README.txt"].replace(
            b"The normal SDK build selects this GPU renderer.",
            b"This archive includes a custom GPU for fog, lightmap multiply and texture alpha.\nIt passed FPGA fit/static timing and simulator tests, but device FPS is unmeasured.\nBoth the executable and FPGA image must be installed. It remains experimental.")
        files["README.txt"]+=(f"\nFPGA CPU/GPU clock: {qualification['cpu_gpu_clock_mhz']} MHz.\n"
                             "Benchmark cycle counts exclude GPU latency and memory contention.\n").encode()
        if simulator.startswith("qsim-wide"):
            files["README.txt"]+=(
                "The wide-coordinate geometry extension is included.\n"
                "The gameplay readout should show GPU 1111 W1. FPS and FRAME use\n"
                "wall time; WAIT measures CPU waits for GPU/presentation buffers.\n"
            ).encode()
    # Missing game data is an explicit installation requirement; NV payloads are
    # created by the Pocket and are deliberately absent from update archives.
    external = {4, *range(10, 20)}
    for slot, name in bindings.items():
        if slot not in external and f"{COMMON}/{name}" not in files:
            raise ValueError(f"missing boot payload: {name}")
    for name in files:
        if name.startswith("Verification/"):
            files[name] = portable(files[name])
    check_portable(files)
    manifest = {"kind": "half-life-development", "renderer":args.renderer,"gameplay_simulator_verified": True,
                "fpga_fragment_extension":bool(args.fragment_core),
                "fpga_wide_geometry":simulator.startswith("qsim-wide"),
                "physical_pocket_verified": False, "hardware_performance_verified": False,
                "user_supplied": ["Assets/halflife/common/hlvalve.pak"],
                "pocket_managed": [f"halflife_{i}.sav" for i in range(10)],
                "files": {name: hashlib.sha256(data).hexdigest() for name, data in sorted(files.items())}}
    if args.fragment_core:manifest["cpu_gpu_clock_mhz"]=qualification["cpu_gpu_clock_mhz"]
    files["manifest.json"] = encoded(manifest)
    output = ROOT / ("build/halflife-fragment-pocket.zip" if args.fragment_core else "build/halflife-gpu-pocket.zip" if gpu else "build/halflife-pocket.zip")
    with zipfile.ZipFile(output, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data in sorted(files.items()): add_file(archive, name, data)
    with zipfile.ZipFile(output) as archive:
        if archive.testzip() is not None:
            raise ValueError("package CRC verification failed")
        for name, digest in manifest["files"].items():
            if hashlib.sha256(archive.read(name)).hexdigest() != digest:
                raise ValueError(f"package hash mismatch: {name}")
    print(f"Verified core package: {output} (simulator-tested; physical Pocket untested; Valve assets required)")


if __name__ == "__main__":
    main()
