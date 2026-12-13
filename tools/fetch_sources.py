#!/usr/bin/env python3
"""Fetch the pinned upstream sources (src/halflife/vendor/upstream-revisions.json).

The overlays (tools/build_xash.py, tools/build_hlsdk.py, ...) patch exact
upstream text, so the port builds only against the recorded commits:
  * a missing checkout is fetched at its pinned commit, with the submodule
    commits that commit records (shallow);
  * an existing checkout is verified, never modified: a different commit,
    different submodules or local changes are reported and fail the fetch.
The pins are updated deliberately, by editing src/halflife/vendor/upstream-revisions.json
after the overlays have been ported to the new upstream.
"""
import json
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]
PINS = ROOT / "src/halflife/vendor/upstream-revisions.json"


def git(dest, *args, log):
    result = subprocess.run(["git", "-C", str(dest), *args], text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log.append(f"$ git {' '.join(args)}\n{result.stdout}")
    return result


def submodule_lines(dest):
    status = subprocess.run(["git", "-C", str(dest), "submodule", "status", "--recursive"],
                            text=True, capture_output=True)
    # Commit and path only: the describe suffix depends on fetched tags.
    return status.returncode, [" ".join(line[1:].split()[:2]) for line in status.stdout.splitlines()], \
        [line for line in status.stdout.splitlines() if line[:1] in "-+U"]


def main():
    pins = json.loads(PINS.read_text())
    vendor = ROOT / "src/halflife/vendor"
    logs = ROOT / "build/logs"
    logs.mkdir(parents=True, exist_ok=True)
    failed = False
    for name, pin in pins.items():
        dest = vendor / name
        log = []
        if not dest.exists():
            dest.mkdir(parents=True)
            steps = [("init", "-q"), ("remote", "add", "origin", pin["url"]),
                     ("fetch", "--depth=1", "origin", pin["commit"]),
                     ("checkout", "-q", "--detach", "FETCH_HEAD"),
                     ("submodule", "update", "--init", "--recursive", "--depth=1")]
            for step in steps:
                if git(dest, *step, log=log).returncode:
                    print(f"{name}: git {step[0]} failed")
                    failed = True
                    break
        (logs / f"fetch-{name}.log").write_text("".join(log))
        head = subprocess.run(["git", "-C", str(dest), "rev-parse", "HEAD"], text=True, capture_output=True)
        if head.returncode:
            print(f"{dest} is not a Git checkout; preserved without modification")
            failed = True
            continue
        if head.stdout.strip() != pin["commit"]:
            print(f"{name}: checkout is at {head.stdout.strip()[:12]}, pinned {pin['commit'][:12]}")
            failed = True
        code, got, bad = submodule_lines(dest)
        want = [" ".join(line[1:].split()[:2]) for line in pin["submodules"]]
        if code or bad or got != want:
            print(f"{name}: submodules are incomplete or differ from the pin")
            failed = True
        dirty = subprocess.run(["git", "-C", str(dest), "status", "--porcelain"], text=True, capture_output=True)
        if dirty.stdout:
            print(f"{name}: checkout has local changes")
            failed = True
    if failed:
        print("Source retrieval is incomplete or differs from src/halflife/vendor/upstream-revisions.json; logs in build/logs/.")
    else:
        print("Upstream sources match src/halflife/vendor/upstream-revisions.json.")
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
