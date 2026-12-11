#!/usr/bin/env python3
"""Subtract exact same-ELF prefixes to compare steady CPU work and SD requests."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import statistics


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def table(path, delimiter=","):
    with path.open() as stream:
        return list(csv.DictReader(stream, delimiter=delimiter))


def window(directory):
    full, prefix = directory / "full", directory / "prefix"
    a = json.loads((full / "summary.json").read_text())
    b = json.loads((prefix / "summary.json").read_text())
    assert a["elf_sha256"] == b["elf_sha256"] == sha(Path(a["elf_abspath"]))
    assert a["argv"] == b["argv"]
    for run in (a, b):
        assert run["memory_coherency"]["hazards"] == 0
        assert run["memory_coherency"]["hazards_worst_case"] == 0
        assert run["gpu_sync"]["ring_overflows"] == 0
        assert run["fast_textures"]["unsafe_switches"] == 0
    frames = table(full / "frames.csv")
    prefix_frames = table(prefix / "frames.csv")
    assert frames[:len(prefix_frames)] == prefix_frames
    steady = frames[len(prefix_frames):]
    old = {(r["kind"], r["addr"], r["function"]): r
           for r in table(prefix / "profile.tsv", "\t")}
    rows = []
    for r in table(full / "profile.tsv", "\t"):
        p = old.get((r["kind"], r["addr"], r["function"]), {})
        delta = {k: int(r[k]) - int(p.get(k, 0)) for k in ("self_cycles", "self_insns", "calls", "tailcalls")}
        assert all(v >= 0 for v in delta.values())
        if delta["self_cycles"]:
            rows.append(dict(function=r["function"], **delta))
    cycles = [int(r["est_cycles"]) for r in steady]
    # Newer qsim builds count timer-interrupt cycles in frames but not in any function.
    unattributed = sum(cycles) - sum(r["self_cycles"] for r in rows)
    assert 0 <= unattributed <= sum(cycles) // 100
    rows.sort(key=lambda r: r["self_cycles"], reverse=True)
    for r in rows:
        r["percent"] = 100 * r["self_cycles"] / sum(cycles)
    return dict(elf_sha256=a["elf_sha256"], argv=a["argv"], frames=len(steady),
                prefix_frames=len(prefix_frames), prefix_exact=True,
                exclusive_sum_equals_frame_cycles=unattributed == 0, unattributed_cycles=unattributed, mean_cycles=statistics.mean(cycles),
                median_cycles=statistics.median(cycles),
                storage={k: a["storage"][k] - b["storage"][k] for k in a["storage"]},
                audio={k: a.get("audio", {}).get(k, 0) - b.get("audio", {}).get(k, 0)
                       for k in a.get("audio", {})},
                fast_textures=a["fast_textures"], exclusive_profile=rows,
                inputs={str(p): sha(p) for d in (full, prefix) for p in d.iterdir() if p.is_file()})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--qsim", type=Path, required=True)
    parser.add_argument("--hardware-before-fps", type=float,
                        help="only supply if the before ELF was actually measured on Pocket")
    args = parser.parse_args()
    before, after = (window(args.directory / n) for n in ("before", "after"))
    assert before["frames"] == after["frames"]
    states = lambda name: [json.loads(line[10:]) for line in
        (args.directory / name / "full/console.log").read_text().splitlines() if line.startswith("HLP_STATE ")]
    assert states("before") == states("after")
    captures = []
    for p in sorted((args.directory / "before/full/ppm").glob("*.ppm")):
        other = args.directory / "after/full/ppm" / p.name
        assert p.read_bytes() == other.read_bytes(), p.name
        captures.append(dict(name=p.name, sha256=sha(p), exact=True))
    assert len(captures) >= 3
    result = dict(passed=True, elf_sha256=after["elf_sha256"], qsim_sha256=sha(args.qsim),
                  kind="Same-ELF prefix subtraction, fixed 0.1-second intro simulation steps",
                  hardware_fps_before=args.hardware_before_fps, hardware_fps_after=None, physical_pocket_verified=False,
                  before=before, after=after, game_states_exact=True, captures=captures,
                  mean_cpu_cycle_reduction_percent=100*(1-after["mean_cycles"]/before["mean_cycles"]),
                  steady_sd_request_reduction_percent=100*(1-after["storage"]["read_calls"]/before["storage"]["read_calls"]),
                  limitations=["CPU model excludes GPU latency, shared-memory contention, full kernel costs and SD latency",
                               "Separate fast texture bank is modeled functionally, not timed",
                               "Audio stream cursor is functional; PCM waveforms and hardware audio timing are not measured",
                               "No claim of achieving 15 FPS on hardware"])
    (args.directory / "verification.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps({k: v for k, v in result.items() if k not in ("before", "after")}, indent=2))


if __name__ == "__main__":
    main()
