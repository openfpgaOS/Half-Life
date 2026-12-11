#!/usr/bin/env python3
"""Pair a tested game package with a separately verified experimental FPGA."""
import argparse
from datetime import date
import hashlib
import io
import json
from pathlib import Path
import zipfile

from deploy_pocket import CORE, COMMON, digest, package_payloads
from measure_fragment_sweep import measure


def encoded(value):
    return (json.dumps(value, indent=2) + "\n").encode()


def package_experiment(base, project, verification, output, gameplay=None, qsim=None):
    base, project, verification, output = map(Path, (base, project, verification, output))
    if output.resolve() == base.resolve():
        raise ValueError("Keep the qualified base package separate from the experiment")
    package_payloads(base)
    with zipfile.ZipFile(base) as archive:
        files = {name: archive.read(name) for name in archive.namelist() if name != "manifest.json"}
        manifest = json.loads(archive.read("manifest.json"))
    build = json.loads(verification.read_bytes())
    experiment = json.loads((project / "experimental.json").read_bytes())
    sources = json.loads((project / "source-receipt.json").read_bytes())
    polygon_offset = sources.get("polygon_offset", False)
    geometry_fetch = sources.get("geometry_fetch", False)
    fetch_rtl = project/'src/fpga/targets/pocket/pocket_geometry_fetch.vh'
    if not fetch_rtl.is_file():fetch_rtl = fetch_rtl.with_suffix('.v')
    indexed_fetch = geometry_fetch and "32'h65000002" in fetch_rtl.read_text()
    kernel = sources.get("kernel")
    if bool(gameplay) != bool(qsim) or ((polygon_offset or geometry_fetch) and not gameplay):
        raise ValueError("New GPU features require --gameplay and --qsim from their matching test run")
    if gameplay:
        gameplay, qsim = Path(gameplay), Path(qsim)
        tested = json.loads(gameplay.read_bytes())
        model_path = qsim.parent / "source-receipt.json"
        model = json.loads(model_path.read_bytes())
        previous = json.loads(files["Verification/gameplay.json"])
        if (not tested.get("passed") or tested.get("qsim_sha256") != digest(qsim) or
                tested.get("elf_sha256") != hashlib.sha256(files[f"{COMMON}/halflife.elf"]).hexdigest() or
                tested.get("assets") != previous.get("assets") or
                model.get("polygon_offset", False) != polygon_offset or
                model.get("geometry_fetch", False) != geometry_fetch or
                model.get("indexed_fetch", False) != indexed_fetch or
                not all(model.get(key) for key in ("wide_geometry", "experimental_fragments", "experimental_alpha", "fast_textures"))):
            raise ValueError("Experimental gameplay does not match the executable, assets or GPU features")
        offload = measure(gameplay.parent)
        if not offload["passed"]:
            raise ValueError("Experimental gameplay used CPU rasterization")
        if geometry_fetch and not offload.get("geometry_fetch_verified"):
            raise ValueError("GPU geometry-fetch probe failed in gameplay")
        if indexed_fetch and not offload.get("indexed_fetch_verified"):
            raise ValueError("GPU indexed-fetch probe failed in gameplay")
        if polygon_offset:
            for run in tested["runs"]:
                if "wide=1 offset=1" not in (gameplay.parent / run["name"] / "console.log").read_text():
                    raise ValueError("GPU polygon-offset probe failed: " + run["name"])
        for name in ("gameplay", "qsim-source", "fragment-offload"):
            files[f"Verification/base-{name}.json"] = files[f"Verification/{name}.json"]
        files["Verification/gameplay.json"] = gameplay.read_bytes()
        files["Verification/qsim-source.json"] = model_path.read_bytes()
        files["Verification/fragment-offload.json"] = encoded(offload)
    artifact = experiment["artifact"]
    if Path(artifact).name != artifact:
        raise ValueError("Experimental artifact must be in the build directory")
    files[f"{CORE}/os30.rbf_r"] = (project / artifact).read_bytes()
    files["Verification/fpga-build.json"] = verification.read_bytes()
    for local, packaged in (("experimental.json", "fpga-experiment"),
                            ("qualification.json", "fpga-qualification"),
                            ("source-receipt.json", "fpga-sources")):
        files[f"Verification/{packaged}.json"] = (project / local).read_bytes()
    if kernel:
        # Pinned-core builds embed the pinned boot ROM and pair with the SDK
        # kernel staged beside the core: the other half of that firmware link.
        for local, packaged, name in (("runtime/pocket/os.bin", f"{COMMON}/os.bin", "os.bin"),
                                      ("runtime/pocket/loader.bin", f"{CORE}/loader.bin", "loader.bin")):
            data = (project / local).read_bytes()
            if hashlib.sha256(data).hexdigest() != kernel["files"][name]:
                raise ValueError("Staged SDK kernel differs from its pin: " + name)
            files[packaged] = data
    else:
        # Legacy projects built firmware with the core Makefile; it must be
        # byte-identical to the base package's qualified SDK receipt.
        for local, packaged in (("src/firmware/os/bld/pocket/os.bin", f"{COMMON}/os.bin"),
                                ("src/fpga/targets/pocket/chip32/loader.bin", f"{CORE}/loader.bin")):
            if (project / local).read_bytes() != files[packaged]:
                raise ValueError("Experimental firmware differs from the game package: " + local)
    for name, test in build["rtl_tests"].items():
        receipt = Path(test["receipt"])
        if digest(receipt) != test["sha256"]:
            raise ValueError("RTL receipt changed: " + name)
        report = json.loads(receipt.read_bytes())
        if not test["passed"] or not report["passed"]:
            raise ValueError("RTL checks failed: " + name)
        for path, expected in report["source_sha256"].items():
            if digest(Path(path)) != expected:
                raise ValueError("RTL test source changed: " + path)
            # Media tests can use an earlier build only when those RTL files
            # are identical to the ones assembled into this FPGA.
            if "/src/fpga/" in path:
                relative = "src/fpga/" + path.split("/src/fpga/", 1)[1]
                if relative in sources["source_sha256"] and sources["source_sha256"][relative] != expected:
                    raise ValueError("RTL tests cover different FPGA source: " + relative)
        files[f"Verification/{name}.json"] = receipt.read_bytes()
    source_zip = io.BytesIO()
    with zipfile.ZipFile(source_zip, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, expected in sorted(sources["source_sha256"].items()):
            content = (project / name).read_bytes()
            if hashlib.sha256(content).hexdigest() != expected:
                raise ValueError("FPGA build source changed: " + name)
            archive.writestr(name, content)
        for name in ("LICENSE", "NOTICE"):
            if name not in sources["source_sha256"]:
                local = project / name
                if local.is_file():
                    archive.writestr(name, local.read_bytes())
                else:
                    with zipfile.ZipFile(io.BytesIO(files["Source/halflife-fpga-source.zip"])) as original:
                        archive.writestr(name, original.read(name))
    files["Source/halflife-fpga-source.zip"] = source_zip.getvalue()
    clock = experiment["cpu_gpu_clock_mhz"]
    core = json.loads(files[f"{CORE}/core.json"])
    metadata = core["core"]["metadata"]
    metadata["version"] = metadata["version"].rsplit("-gpu", 1)[0] + f"-gpu{clock}-exp"
    metadata["date_release"] = date.today().isoformat()
    metadata["description"] = f"Half-Life experimental {clock} MHz"
    files[f"{CORE}/core.json"] = encoded(core)
    readme = files["README.txt"].decode()
    readme = readme.replace(
        "It passed FPGA fit/static timing and simulator tests, but device FPS is unmeasured.",
        "FPGA fit and RTL tests passed. Static timing does NOT close at the configured clock.")
    old_clock = manifest["cpu_gpu_clock_mhz"]
    readme = readme.replace(f"FPGA CPU/GPU clock: {old_clock} MHz.", f"FPGA CPU/GPU clock: {clock} MHz.")
    files["README.txt"] = (readme +
        f"\nExperimental overclock: worst-case Fmax {experiment['cpu_gpu_fmax_mhz']} MHz; "
        f"setup slack {experiment['worst_slack_ns']} ns at {clock} MHz.\n"
        "Physical Pocket stability and FPS require device testing.\n").encode()
    if kernel:
        files["README.txt"] += (f"openfpgaOS kernel API {kernel['api_version']} (hardware mixer "
                                f"mix-down /{kernel['mixer_mixdown']}), paired with this FPGA.\n").encode()
    manifest.update(fpga_experimental=True, cpu_gpu_clock_mhz=clock,
                    kernel_api_version=kernel["api_version"] if kernel else None,
                    fpga_polygon_offset=polygon_offset,
                    fpga_geometry_fetch=geometry_fetch,
                    fpga_indexed_fetch=indexed_fetch,
                    base_package_sha256=digest(base),
                    files={name: hashlib.sha256(data).hexdigest() for name, data in sorted(files.items())})
    output.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(output, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data in sorted(files.items()):
            archive.writestr(name, data)
        archive.writestr("manifest.json", encoded(manifest))
    package_payloads(output, experimental=True)
    print(f"Verified experimental package: {output} ({metadata['version']})")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", type=Path, required=True)
    parser.add_argument("--core", type=Path, required=True)
    parser.add_argument("--verification", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--gameplay", type=Path, help="verification.json from this GPU feature profile")
    parser.add_argument("--qsim", type=Path, help="matching simulator executable")
    args = parser.parse_args()
    package_experiment(args.base, args.core, args.verification, args.output, args.gameplay, args.qsim)
