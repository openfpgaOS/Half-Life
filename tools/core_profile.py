#!/usr/bin/env python3
"""Describe a staged Half-Life FPGA core project for the RTL test tools.

Two layouts exist:
  * pinned openfpgaCore tree (current): the Half-Life extensions are define-
    guarded source in openfpgaCore and the profile is
    `VARIANT=os30 OS30_HALFLIFE=1`; macros come from the core's own variant
    registry, so tests and fits always see the same list.
  * legacy text-patched projects (build/halflife-*-s2): macros come from the
    generated or source Quartus project file.
"""
import json
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
PROFILE_ARGS = ("VARIANT=os30", "OS30_HALFLIFE=1")


def is_pinned(project):
    mk = Path(project) / "src/fpga/targets/pocket/variants/os30.mk"
    return mk.is_file() and "OS30_HALFLIFE" in mk.read_text()


def profile_args(project):
    """Make arguments of the project's profile: a tree staged by
    tools/stage_sdk_core.py records the shipped SDK profile in hlp-profile.json."""
    staged = Path(project) / "hlp-profile.json"
    return tuple(json.loads(staged.read_text())["profile"]) if staged.is_file() else PROFILE_ARGS


def macros(project, extra=()):
    """Return (macros, provenance files) for the project's Half-Life profile."""
    project = Path(project)
    target = project / "src/fpga/targets/pocket"
    if is_pinned(project):
        out = subprocess.run(["make", "--no-print-directory", "-s", "-C", str(target),
                              "print-defs", *profile_args(project), *extra],
                             check=True, capture_output=True, text=True).stdout.split()
        files = [target / "variants/os30.mk", target / "Makefile"]
        if (project / "hlp-profile.json").is_file():
            files.append(project / "hlp-profile.json")
        return out, files
    receipt = json.loads((project / "source-receipt.json").read_text())
    qsf = ((project / receipt["quartus_output_dir"]).parent / "ap_core.qsf"
           if "quartus_output_dir" in receipt else target / "ap_core.qsf")
    found = re.findall(r"^set_global_assignment -name VERILOG_MACRO (\w+)$", qsf.read_text(), re.M)
    files = [target / "ap_core.qsf", qsf]
    if "quartus_output_dir" in receipt:
        files.append(target / "variants/os30.mk")
    return found, files


def gpu_sources(project):
    """GPU RTL as the os30 Quartus project assembles it."""
    fpga = Path(project) / "src/fpga"
    files = [fpga / "common/os30/gpu_core.v", fpga / "common/os30/gpu_tex_cache.v",
             fpga / "common/gpu_geometry_worker.v", fpga / "common/gpu_edge_walker.v",
             fpga / "common/os30/gpu_color_depth_cache.sv"]
    headers = fpga / "targets/pocket"
    names = ["pocket_fragment.vh", "pocket_alpha.vh", "pocket_offset.vh", "pocket_shader.vh", "pocket_row_flow.vh"]
    names.append("pocket_geometry_fetch.vh" if is_pinned(project) else "pocket_geometry_fetch.v")
    files += [headers / n for n in names if (headers / n).is_file()]
    return files


def core_top(project):
    return Path(project) / "src/fpga/targets/pocket/os30/core_top.v"
