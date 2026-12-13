#!/usr/bin/env python3
"""Stage the FPGA source of the os30 the SDK runtime ships, for the models and RTL tests.

src/halflife/vendor/sdk-runtime.json names the openfpgaCore commit and the
Make profile of runtime/pocket/os30.rbf_r. This exports that commit's
src/fpga with `git archive` (the openfpgaCore checkout is only read) and
records the profile next to it, so tools/core_profile.py, build_qsim.py --core
and test_gpu_rtl.py --profile-project all see the shipped macro list. Nothing
here builds or replaces the FPGA image.
"""
import argparse
import hashlib
import io
import json
from pathlib import Path
import shutil
import subprocess
import tarfile

ROOT = Path(__file__).resolve().parents[1]
RECEIPT = ROOT / "src/halflife/vendor/sdk-runtime.json"
PROFILE = "hlp-profile.json"


def stage(out, repository=None):
    core = json.loads(RECEIPT.read_text())["core"]
    repository = Path(repository or (ROOT / core["repository"])).resolve()
    out = Path(out).resolve()
    if not out.is_relative_to(ROOT / "build"):
        raise SystemExit("stage the SDK core under build/")
    marker = out / PROFILE
    if marker.exists():
        staged = json.loads(marker.read_text())
        if staged.get("commit") == core["commit"] and staged.get("profile") == core["profile"]:
            print(f"SDK os30 source {core['commit'][:7]} already staged in {out.relative_to(ROOT)}")
            return out
    elif out.exists() and any(out.iterdir()):
        raise SystemExit(f"{out} exists without {PROFILE}; not removing it")
    archive = subprocess.run(["git", "-C", str(repository), "archive", core["commit"], "src/fpga"],
                             check=True, capture_output=True).stdout
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    with tarfile.open(fileobj=io.BytesIO(archive)) as tar:
        tar.extractall(out, filter="data")
    marker.write_text(json.dumps({
        "repository": core["repository"], "commit": core["commit"], "profile": core["profile"],
        "archive_sha256": hashlib.sha256(archive).hexdigest(),
        "purpose": "FPGA source of the shipped SDK os30 for qsim (--core) and RTL tests; no image is built"},
        indent=2) + "\n")
    print(f"Staged openfpgaCore {core['commit'][:7]} src/fpga ({' '.join(core['profile'])}) in {out.relative_to(ROOT)}")
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", type=Path, default=ROOT / "build/sdk-os30-core")
    parser.add_argument("--repository", type=Path, help="openfpgaCore checkout (default: the receipt's)")
    args = parser.parse_args()
    stage(args.out, args.repository)


if __name__ == "__main__":
    main()
