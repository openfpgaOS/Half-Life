#!/usr/bin/env python3
"""Prepare a staged Half-Life core for the openfpgaCore Makefiles.

Source preparation only; the fit is `make build` in the staged core. A missing
project is staged from src/halflife/vendor/core-pin.json (tools/fragment_core.py); an
existing one must still match its pin and receipt. --snapshot records the
generated Quartus project before compilation; --compiled, after `make build`,
records the project Quartus compiled once it is shown to be the same project.
"""
import argparse
import json
from pathlib import Path
import os
import re
import shutil

from fragment_core import ROOT, PIN, TARGET, sha, stage_project, verify_project, load_pin


def prepare(project, pin=PIN):
    if (project / "source-receipt.json").exists():
        verify_project(project, pin)
    else:
        stage_project(project, pin)


def snapshot(project, pin=PIN):
    receipt = verify_project(project, pin)
    job = receipt["profile"]["job"]
    for name in (f"{TARGET}/bld/{job}/ap_core.qsf", f"{TARGET}/bld/{job}/ap_core.qpf"):
        receipt["source_sha256"][name] = sha(project / name)
    qsf = (project / f"{TARGET}/bld/{job}/ap_core.qsf").read_text()
    macros = re.findall(r"^set_global_assignment -name VERILOG_MACRO (\w+)$", qsf, re.M)
    if not {"INCLUDE_HLP_FRAGMENT", "INCLUDE_HLP_FETCH"} <= set(macros):
        raise ValueError("Generated project lacks the Half-Life profile (OS30_HALFLIFE=1)")
    receipt["macros"] = macros
    receipt["blend_registers"] = "INCLUDE_HLP_BLEND_REGISTERS" in macros
    receipt["cpu_gpu_clock_mhz"] = 90 if "INCLUDE_CLK90" in macros else 95 if "INCLUDE_CLK95" in macros else 100
    for name, digest in load_pin(pin)["core"]["generated"].items():
        # The generated project must name the pinned netlist and keep the MIF.
        if name.endswith(".v") and str((project / name).resolve()) not in qsf:
            raise ValueError("Generated project does not compile the pinned CPU netlist")
        if sha(project / name) != digest:
            raise ValueError("Pinned input changed before compilation: " + name)
    shutil.copyfile(project / f"{TARGET}/bld/{job}/ap_core.qsf", project / f"{TARGET}/bld/{job}/ap_core.qsf.host")
    (project / "source-receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")


def effective_project(path):
    """Settings (last assignment wins) and the set of files/macros of a qsf,
    with every path resolved against the qsf's directory."""
    base = path.parent
    settings, files = {}, set()
    for line in path.read_text().splitlines():
        line = line.split("#")[0].strip()
        m = re.match(r"set_(?:global|instance)_assignment\s+(.*)", line)
        named = m and re.search(r"-name\s+(\S+)\s+(.*)", m.group(1))
        if not named:
            continue
        name, value = named.group(1), named.group(2).strip().strip('"')
        target = re.search(r"-to\s+(\S+)", m.group(1))
        if name.endswith("_FILE") or name == "SEARCH_PATH":
            value = value.split()[0].strip('"')
            files.add((name, os.path.normpath(value if os.path.isabs(value) else str(base / value))))
        elif name == "VERILOG_MACRO":
            files.add((name, value))
        else:
            settings[(name, target.group(1) if target else "")] = value
    return settings, files


def compiled(project, pin=PIN):
    """The container build regenerates the project with relative paths. Record
    the compiled qsf/qpf only if it is the snapshotted project: identical
    effective settings and the same source files and macros."""
    receipt = json.loads((project / "source-receipt.json").read_text())
    job = receipt["profile"]["job"]
    qsf = project / f"{TARGET}/bld/{job}/ap_core.qsf"
    host = project / f"{TARGET}/bld/{job}/ap_core.qsf.host"
    if sha(host) != receipt["source_sha256"][f"{TARGET}/bld/{job}/ap_core.qsf"]:
        raise ValueError("snapshot copy of the generated project changed")
    if effective_project(qsf) != effective_project(host):
        raise ValueError("compiled project differs from the snapshotted project")
    receipt["host_qsf_sha256"] = sha(host)
    for name in (f"{TARGET}/bld/{job}/ap_core.qsf", f"{TARGET}/bld/{job}/ap_core.qpf"):
        receipt["source_sha256"][name] = sha(project / name)
    (project / "source-receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--pin", type=Path, default=PIN)
    parser.add_argument("--snapshot", action="store_true")
    parser.add_argument("--compiled", action="store_true")
    args = parser.parse_args()
    project = args.out.resolve()
    if args.snapshot:
        snapshot(project, args.pin)
    elif args.compiled:
        compiled(project, args.pin)
    else:
        prepare(project, args.pin)
