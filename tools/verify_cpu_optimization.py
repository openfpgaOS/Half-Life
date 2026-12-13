#!/usr/bin/env python3
"""Bind CPU comparisons, full gameplay sweeps and texture checks to one ELF."""
import argparse
import csv
import hashlib
import json
from pathlib import Path

from measure_cpu_workloads import CASES, STEADY_CASES, states
from measure_fragment_sweep import measure
from measure_frame_window import window

ROOT = Path(__file__).resolve().parents[1]


def sha(path):
    with Path(path).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def read(path):
    return json.loads(path.read_text())


def evidence(path):
    return dict(path=str(path.relative_to(ROOT)), sha256=sha(path))


def verify(work, baseline, output, workloads_name="final"):
    workloads = work / workloads_name
    proof = read(workloads / "verification.json")
    elf_hash = sha(ROOT / "build/halflife-gpu.elf")
    assert proof["passed"] and proof["elf_sha256"] == elf_hash == sha(workloads / "halflife.elf")
    cases={r["case"] for r in proof["runs"]}
    assert set(STEADY_CASES)<=cases<=set(CASES)
    assert len(proof["runs"]) == len(cases)
    followup='save_reuse' in cases
    if followup:assert {'save_late','save_reuse'}<=cases
    summaries = []
    for result in proof["runs"]:
        name = result["case"]
        current, control = workloads / name, baseline / name
        assert read(current / "comparison.json") == result
        assert result["passed"] and result["elf_sha256"] == elf_hash
        for group in ("source_sha256", "input_sha256"):
            for path, expected in result[group].items():
                assert sha(ROOT / path) == expected, path
        before, after = read(control / "window.json"), read(current / "window.json")
        for folder, saved in ((control, before), (current, after)):
            recalculated = window(folder)
            assert all(saved[k] == v for k, v in recalculated.items()), str(folder)
        assert before["qsim_sha256"] == after["qsim_sha256"] == proof["qsim_sha256"]
        assert before["argv"] == after["argv"]
        assert before["frames"] == after["frames"] == result["frames"]
        assert before["prefix_frames"] == after["prefix_frames"]
        assert states(control / "full/console.log") == states(current / "full/console.log")
        frames = []
        for folder in (control, current):
            with (folder / "full/frames.csv").open() as stream:
                frames.append(list(csv.DictReader(stream)))
        assert len(frames[0]) == len(frames[1])
        keys=("hash_px", "hash_z", "gpu_pixels") if result.get('command_changes_allowed') else ("hash_px", "hash_z", "gpu_pixels", "gpu_cmd_words")
        for a, b in zip(*frames):
            for key in keys:
                assert a[key] == b[key], (name, a["frame"], key)
        assert not any(result["frame_counter_differences"][k] for k in keys)
        if followup:
            a,b=(read(f/'full/summary.json') for f in (control,current))
            assert a['audio_pcm_fnv64']==b['audio_pcm_fnv64'] and result['audio_pcm_exact']
            assert a['audio']['submitted']==b['audio']['submitted']
        totals={}
        for label,folder in (('baseline',control),('candidate',current)):
            full,prefix=(read(folder/k/'summary.json') for k in ('full','prefix'))
            totals[label]=dict(
                texture_domain_switches=full['fast_textures']['domain_switches']-prefix['fast_textures']['domain_switches'],
                async_file_requests=full.get('async_file_requests',0)-prefix.get('async_file_requests',0),
                startup_cycles=sum(int(r['est_cycles']) for r in frames[0 if label=='baseline' else 1][:before['prefix_frames']]))
        for picture in result["captures"]:
            filename = picture["name"]
            assert sha(current / "full/ppm" / filename) == sha(control / "full/ppm" / filename) == picture["sha256"]
        instructions = [sum(r["self_insns"] for r in w["exclusive_profile"]) / w["frames"]
                        for w in (before, after)]
        change = 100 * (after["mean_cycles"] / before["mean_cycles"] - 1)
        assert change == result["cpu_cycle_change_percent"]
        summaries.append(dict(case=name, measured_frames=result["frames"],
                              compared_frames=len(frames[0]),
                              baseline_mean_cycles=before["mean_cycles"],
                              mean_cycles=after["mean_cycles"],
                              cpu_cycle_change_percent=change,
                              instruction_change_percent=100 * (instructions[1] / instructions[0] - 1),
                              all_frame_pixels_exact=True, game_states_exact=True,
                              depth_exact=True,audio_pcm_exact=result.get('audio_pcm_exact'),
                              gpu_pixel_work_unchanged=True,
                              command_changes_allowed=bool(result.get('command_changes_allowed')),
                              worst_frame_cycles=result.get('worst_frame_cycles'),
                              baseline_worst_frame_cycles=result.get('baseline_worst_frame_cycles'),
                              async_file_requests=result.get('async_file_requests'),
                              observed_totals=totals,
                              sd_requests=after["storage"],
                              comparison=evidence(current / "comparison.json")))
    checks = {}
    assets = {n: sha(ROOT / "build/game-data" / n) for n in ("hlvalve.pak", "extras.pak")}
    for profile in ("wide", "offset"):
        directory = work / ("release-" + profile)
        path = directory / "verification.json"
        test = read(path)
        assert test["passed"] and test["elf_sha256"] == elf_hash
        assert test["assets"] == assets and len(test["checks"]) >= 10
        assert test["qsim_sha256"] == sha(ROOT / f"build/qsim-{profile}-fast/qsim")
        assert test["map_sweep"]["full_packed_campaign"] and test["map_sweep"]["attempted"] >= 90
        offload = measure(directory)
        assert offload["passed"]
        texture_path = work / ("release-texture-" + profile) / "verification.json"
        textures = read(texture_path)
        assert textures["passed"] and textures["elf_sha256"] == elf_hash
        assert textures["qsim_sha256"] == test["qsim_sha256"]
        for run in textures["runs"]:
            assert not run["expected_failures"] and len(run["frames"]) == 16
            for kind in ("summary", "console"):
                filename = "summary.json" if kind == "summary" else "console.log"
                assert sha(texture_path.parent / run["name"] / filename) == run[kind + "_sha256"]
        checks[profile] = dict(gameplay=evidence(path), offload=evidence(directory / "offload-summary.json"),
                               textures=evidence(texture_path), runs=offload["runs"], frames=offload["frames"],
                               maps=test["map_sweep"]["attempted"], software_pixels=offload["software_pixels"])
    makefiles = ("Makefile", "src/sdk/sdk.mk")
    for name in makefiles:
        assert (ROOT / name).read_bytes() == (ROOT.parent / "openfpgaSDK" / name).read_bytes()
    sources = dict(proof["runs"][0]["source_sha256"])
    compatibility=None
    if followup:
        compat_path=work/'save-compat/verification.json';compat=read(compat_path)
        assert compat['passed'] and compat['elf_sha256']==elf_hash
        assert compat['baseline_elf_sha256']==proof['runs'][0]['baseline_elf_sha256']
        assert compat['qsim_sha256']==proof['qsim_sha256']
        for filename,digest in compat['nv_sha256'].items():
            assert sha(Path(compat['input_checkpoint'])/filename)==digest
        compatibility=evidence(compat_path)
    for name in ("tools/measure_cpu_workloads.py", "tools/verify_cpu_optimization.py",
                 "tools/package_engine.py", "src/halflife/validation.mk", "src/halflife/tests/water_phase_test.c",
                 "src/halflife/tests/studio_color_test.c", "src/halflife/tests/topology_test.c", "src/halflife/tests/test_entity_search.py", "README.md",
                 "src/halflife/tests/vfs_test.c","src/halflife/tests/sound_cache_test.c","src/halflife/tests/sound_mix_test.c",
                 "tools/test_sound_mix.py","tools/test_vfs.py","tools/build_qsim.py","tools/qsim_async_file.c",
                 "tools/test_checkpoint_compat.py",
                 "dist/halflife/Cores/thinkelastic.halflife/core.json"):
        sources[name] = sha(ROOT / name)
    version = read(ROOT / "dist/halflife/Cores/thinkelastic.halflife/core.json")["core"]["metadata"]["version"]
    report = dict(passed=True, kind="storage-audio-submission" if followup else "water-studio-entity-cpu-optimization", version=version,
                  elf_sha256=elf_hash, source_sha256=sources, workloads=summaries, gameplay=checks,
                  checkpoint_compatibility=compatibility,
                  profile_receipt=evidence(workloads / "verification.json"),
                  build_log=evidence(work / "final-build.log"), sdk_image_log=evidence(work / "sdk-image.log"),
                  host_tests=evidence(work / "host-tests.log"),
                  makefiles_unchanged={n: sha(ROOT / n) for n in makefiles},
                  physical_pocket_verified=False, hardware_fps=None,
                  limitations=["Resource-adjusted CPU model, not physical Pocket timing or measured FPS.",
                               "GPU latency, shared-memory contention and physical SD latency are not timed.",
                               "Fixed 0.1-second frame steps and a synthetic audio clock.",
                               "Campaign map spawns and scripted scenarios are not a complete playthrough.",
                               "The existing experimental 100 MHz FPGA does not close static timing.",
                               "The hardware stream still plays the CPU-mixed room effects; direct hardware voices would bypass DSP.",
                               "SD lookahead overlap is functionally checked, not a measured device latency improvement."])
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(report, indent=2) + "\n")
    print(f"Verified {len(summaries)} CPU workloads and both complete GPU-profile sweeps: {output}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", type=Path, default=ROOT / "build/perf-cpu-20261019")
    parser.add_argument("--baseline", type=Path, default=ROOT / "build/bottleneck-audit/resources")
    parser.add_argument("--out", type=Path, default=ROOT / "build/perf-cpu/verification.json")
    parser.add_argument("--workloads", default="final")
    args = parser.parse_args()
    verify(args.work.resolve(), args.baseline.resolve(), args.out.resolve(), args.workloads)
