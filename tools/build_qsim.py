#!/usr/bin/env python3
"""Build an isolated qsim variant from the vendored Half-Life frame model.

src/halflife/tools/qsim is the frame model used for the Half-Life performance and
pixel-exact work (see src/halflife/tools/qsim/README.md for its provenance). Its env.c
already carries the Pocket observation services this script used to patch in
(CPU flip recording, framebuffer clean, RGB565 capture, clock_gettime64,
idle hook, async files, audio streams, the hardware mixer, NV files, CRAM0
ownership, the kernel timer callback) and its gpu.c/env.c model the complete
Half-Life os30 GPU profile: fragments, alpha, wide vertices, polygon offset,
fan and indexed fetch, the fast texture bank and the gc co-design commands.

The full profile is built unchanged. Narrower variants are derived by
removing what the selected core lacks: feature macros, GPU_STATUS bits and
caps. The Half-Life model files kept beside this script (qsim_*.c, the
renderer's pocket_fragment.h/pocket_fog.h) are installed into the build.
The CPU interpreter and guest are never changed.
"""
import argparse
import difflib
import hashlib
import json
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]

# Feature macro, GPU_STATUS bit, receipt key; innermost first (gpu.c lists
# the macros in reverse, as the old incremental patches prepended them).
FEATURES = (
    ("HLP_QSIM_FRAGMENT", 12, "fragments"),
    ("HLP_QSIM_ALPHA", 13, "alpha"),
    ("HLP_QSIM_WIDE", 14, "wide"),
    ("HLP_QSIM_POLYGON_OFFSET", 15, "polygon_offset"),
    ("HLP_QSIM_FETCH", 16, "geometry_fetch"),
    ("HLP_QSIM_INDEXED_FETCH", 17, "indexed_fetch"),
)
# gc co-design core macros (os30.mk OS30_HALFLIFE) with a model counterpart.
GC_MODEL = ("GC_NO_FOG", "GC_NO_DEPTH_BIAS", "GC_ALPHA_GT_ONLY", "GC_TEX_UPLOAD_CMD", "GC_LIGHTMAP_UNIT")
GC_FULL = ["HLP_QSIM_" + m for m in GC_MODEL]
MAKEFILE_GC = ("GCDEFS  ?= -DHLP_QSIM_GC_NO_FOG -DHLP_QSIM_GC_NO_DEPTH_BIAS -DHLP_QSIM_GC_ALPHA_GT_ONLY \\\n"
               "           -DHLP_QSIM_GC_TEX_UPLOAD_CMD -DHLP_QSIM_GC_LIGHTMAP_UNIT")
CAPS_FULL = "0x2617E75Bu"      # os30 caps word with the fast texture bank (bit 25)
CAPS_OS30 = "0x2417E75Bu"      # os30 without the fast texture bank
CAPS_OS25 = "0x01A7E35Bu"      # the reference os25 environment
TEX_WINDOW = "ENV_GPU_BASE, 0x01000000u, 1,"
STATUS_OS30 = "(1u<<10) | (1u<<11) | "
# Files the Half-Life tree keeps outside src/halflife/tools/qsim, installed under the
# names env.c/gpu.c include.
INSTALLED = {
    "pocket_test_support.c": "tools/qsim_support.c",
    "pocket_audio_stream.c": "tools/qsim_audio_stream.c",
    "pocket_mixer.c": "tools/qsim_mixer.c",
    "pocket_mixer.h": "tools/qsim_mixer.h",
    "pocket_async_file.c": "tools/qsim_async_file.c",
    "qsim_os30.c": "tools/qsim_os30.c",
    "pocket_fragment.h": "src/halflife/renderer/gpu/pocket_fragment.h",
    "pocket_fog.h": "src/halflife/renderer/gpu/pocket_fog.h",
}
# Integrated behaviour that once came from patches here. A source without
# them is an older qsim: refuse it instead of silently building less.
INTEGRATED = {
    "env.c": ('#include "pocket_async_file.c"', '#include "pocket_test_support.c"', '#include "pocket_mixer.c"',
              "case 403: {", "case 43: m1_timer_set(E, a0, a1);", "case 104: break;",
              "E->cram_nv_holds++; E->cram_cpu=1;", "if(zname[0]=='*'){E->zbuffer_pointer=1;zname++;}",
              CAPS_FULL, TEX_WINDOW),
    "main.c": ('"--input-script"', '"--nv-dir"', '"--clock-quantum"', '"--mixdown"', '\\"fast_textures\\"',
               '\\"geometry_fetch\\"', '\\"indexed_fetch\\"', '\\"audio_pcm_fnv64\\"'),
    "gpu.c": ('#include "qsim_os30.c"', "static uint8_t hlp_texture_read(", "if (g->hlp_drawing) { gc_fragment("),
    "cache.c": ("p->ic_sets = 512;", "p->dc_sets = 512;", "p->sb_slots = 1; p->sb_ops = 4;",
                "p->btb_sets = 1024;", "p->gshare_counters = 16384;"),
    "Makefile": (MAKEFILE_GC,),
}


def default_output(features):
    """Default build directory for a feature set (shared with test_gpu_rtl.py)."""
    for key, name in (("indexed_fetch", "qsim-indexed"), ("geometry_fetch", "qsim-fetch"),
                      ("polygon_offset", "qsim-offset"), ("wide", "qsim-wide"), ("alpha", "qsim-alpha"),
                      ("fragments", "qsim-fragments"), ("os30", "qsim-gpu")):
        if features.get(key):
            return ROOT / "build" / name
    return ROOT / "build/qsim"


# ---------------------------------------------------------------------------
# A staged core's profile. Every macro in its list is accounted for: what the
# model implements, what it must match exactly, or what only changes timing
# or area. An unknown macro stops the build instead of being ignored.
# ---------------------------------------------------------------------------
# Implementation choices with the same pixels and commands (os30.mk documents
# them "timing only, same pixels"; the RTL test compiles them in).
TIMING_ONLY = {
    "INCLUDE_Z_BURST", "VEXII_CPU_OS30", "INCLUDE_XFORM_VERTEX_RAM", "INCLUDE_XFORM_RATIO_PIPE",
    "INCLUDE_GPU_CLAMP_PIPE", "INCLUDE_Z_COMPARE_PARALLEL", "INCLUDE_CB_SPLIT_MULT",
    "INCLUDE_PSS_SPECULATIVE_STEP", "INCLUDE_SPAN_DEDICATED_MULT", "INCLUDE_TEX_QUEUE_RAM",
    "INCLUDE_TEX_QUEUE_MLAB", "INCLUDE_EW_STEP_PREDECODE", "INCLUDE_GPU_RENDER_CACHE",
    "INCLUDE_DERIVE_PARALLEL_SCALE", "INCLUDE_Z_EARLY_RESTART", "INCLUDE_GPU_CLAMP_FLAGS_PIPE",
    "INCLUDE_Z_WINDOW_PREDECODE", "INCLUDE_SDRAM_WQ_MLAB", "INCLUDE_CPU_WRQ_MLAB",
    "INCLUDE_SPAN_LOOKAHEAD", "INCLUDE_CRAM0_BURST", "INCLUDE_HLP_BLEND_REGISTERS",
    "INCLUDE_HLP_OFFSET_SPLIT", "INCLUDE_TEX_HOLD_B_FREE", "INCLUDE_HLP_FINISH_PIPE",
    "INCLUDE_HLP_FOG_M10K", "INCLUDE_AUDIO_MIXER_COMPACT", "INCLUDE_EW_CLAMP_SELECT",
    "INCLUDE_FETCH_DATA_UNGATE", "INCLUDE_SP_COUNT_FLAGS", "GC_ADAPTIVE_ARB", "GC_SCANOUT_CHUNK40",
    "INCLUDE_CB_WINDOW1", "INCLUDE_CB_WINDOW2", "INCLUDE_Z_WINDOW8", "GS_LIGHT_SCALE_REG",
    "GS_SPCOUNT_REG", "INCLUDE_GEOM_CULL_PIPE",
    # OS30_OPTIMIZED (SDK 1.0 os30, os30.mk): two-word blend reads, M10K
    # texture queues, masked GPU bursts, paired triangle UV RAM, the first-line
    # framebuffer swap cutoff and the depth sampling changes. Implementation
    # only; openfpgaCore checks them with gpu-acceptance-os30-optimized and
    # tools/test_gpu_rtl.py --profile-project compiles them into the RTL tests.
    "OS30_TRIAL_BURSTS", "OS30_PACK_UV", "OS30_GUARD_FIRST_FETCH", "OS30_CB_LATE_ONLY",
    "OS30_TEX_TIMING", "OS30_SPAN_ORIGIN_RAM", "OS30_Z_FOLD_MISS", "OS30_Z_SAMPLE",
    # AUDIO_BANK=1: each mixer voice keeps one 32-byte line of immutable PCM;
    # the same samples, read from SDRAM less often.
    "INCLUDE_AUDIO_MIXER_BANK",
    # FASTPATH=1 (core 1.1.0, fastpath/fastpath.mk): shorter CPU, SDRAM and
    # texture memory paths and a GPU that waits less, with the same pixels;
    # openfpgaCore checks the GPU with gpu-fastpath-os30.
    "INCLUDE_FASTPATH", "INCLUDE_SDRAM_OVERLAP", "INCLUDE_CPU_PORT2", "INCLUDE_SDRAM_FASTCMD",
    "INCLUDE_LINE_WRAP", "INCLUDE_DATA_NO_RESET", "INCLUDE_GPU_STALL_REGS", "INCLUDE_SHORT_PATHS",
    "INCLUDE_SHORT_PATHS2", "INCLUDE_SDRAM_TIMING", "INCLUDE_LEAN_QUEUES", "INCLUDE_LEAN_CDC",
    "INCLUDE_LEAN_INPUT", "INCLUDE_IO_POST", "INCLUDE_RING_PUSH", "INCLUDE_WR_TRIM",
    "INCLUDE_SDRAM_WRITE_PIPE", "OS30_CPU_IDS", "GPU_WQ_ENTRIES=32", "INCLUDE_GPU_WQ_YIELD",
    "INCLUDE_GPU_FASTPATH", "INCLUDE_RC_QUICK_CLEAR", "INCLUDE_RC_EARLY_FILL", "INCLUDE_RC_READ_FIRST",
    "INCLUDE_GPU_READ_PASS", "INCLUDE_TEX_FAST_START", "INCLUDE_TEX_FAST_DATA", "INCLUDE_TEX_QUEUE_DEEP",
    "INCLUDE_GEOM_PIPE", "INCLUDE_VTX_THROUGH", "INCLUDE_DERIVE_PIPELINE", "INCLUDE_TRI_EARLY",
    "INCLUDE_SPAN_EARLY", "INCLUDE_EW_SKIP_ZEROS", "INCLUDE_EW_EARLY", "INCLUDE_PERSP_PAIR",
    # SDRAM_142=1: SDRAM at 142.5 MHz.
    "INCLUDE_SDRAM_SHORT", "INCLUDE_SDRAM_SHORT2", "INCLUDE_SCAN_CALC_PIPE", "INCLUDE_RC_FIRST_LEN",
    "OS30_FIT_MARGIN_PS=300",
    # SDRAM_158=1 (core 1.1.1): SDRAM at 158.3 MHz with fewer waiting clocks.
    "INCLUDE_OS30_SDRAM_FAST", "INCLUDE_SDRAM_EXACT", "INCLUDE_SDRAM_RATIO", "INCLUDE_SDRAM_REF_WAIT",
    "INCLUDE_SDRAM_SHORT3", "INCLUDE_SDRAM_SHORT4", "SDRAM_FRAME_CLK", "SDRAM_RATIO_5_3", "SDRAM_TRAS=8",
    "SDRAM_TRFC=13", "OS30_SDRAM_FAST_CLKOUT", "OS30_SDRAM_FAST_MHZ=158", "OS30_SDRAM_FAST_PHASE_PS=4342",
    "OS30_SDRAM_FAST_RD_HALF=2", "OS30_DQ_DDIO_H_FALSE_PATH", "OS30_MIXER_GXM_MULTICYCLE",
    "OS30_PERIPH_RD_MULTICYCLE", "OS30_FIT_HOLD_PS=60",
    # GPU_FLOW=1 (core 1.1.1): rows and triangles overlap, geometry is read
    # ahead; the same pixels, checked in openfpgaCore with gpu-flow-os30.
    "INCLUDE_BLEND_AHEAD", "INCLUDE_CB_WINDOW4", "INCLUDE_GEOM_SHORT", "INCLUDE_LIGHT_CLAMP",
    "INCLUDE_PIPE_LEAN", "INCLUDE_RC_FILL_WRAP", "INCLUDE_RC_LARGE_CLEAR", "INCLUDE_RC_WB_BUFFER",
    "INCLUDE_ROW_FLOW", "INCLUDE_SPAN_QUICK", "INCLUDE_TEX_B_FIRST", "INCLUDE_TEX_HUM",
    "INCLUDE_TRI_AHEAD", "INCLUDE_TRI_LEAN", "INCLUDE_WQ_LINES", "INCLUDE_WRITE_FLOW",
    "INCLUDE_WR_OVERLAP", "INCLUDE_ZWO_LOOKAHEAD", "INCLUDE_Z_HALF_SAMPLE", "INCLUDE_Z_SOURCE_FLOW",
    "INCLUDE_Z_TURN",
    # The dithered texture filter is off until a program sets its register
    # bit. The game does; the model ignores the bit and draws without it.
    "INCLUDE_TEX_DITHER", "TEX_DITHER_4X4", "TEX_DITHER_MAG", "INCLUDE_TEX_PALETTE",
    # TEX_BILINEAR=1 (core 1.2.0): the same register bit switches on a bilinear
    # filter and the dithering of shaded colours instead. With the bit off the
    # pixels are the same; openfpgaCore checks that with gpu-bilinear-os30.
    "INCLUDE_TEX_BILINEAR", "INCLUDE_OUT_DITHER",
    # BLEND_FLOW=1: see-through surfaces in less time, the same pixels, checked
    # in openfpgaCore with gpu-blend-flow-os30.
    "INCLUDE_BLEND_EARLY", "INCLUDE_BLEND_PASS", "INCLUDE_BLEND_PREFINISH", "INCLUDE_BLEND_RESTART",
    "INCLUDE_BLEND_READAHEAD", "BLEND_NO_WAITLOOK", "INCLUDE_TIMING_158", "OS30_FIT_MARGIN_PS=500",
    "OS30_FIT_HOLD_PS=180",
    # DOCK_INPUT=1: the controller words wait in a memory instead of registers.
    "INCLUDE_PAD_MEM",
    # Commands a program has to ask for, and Half-Life does not: depth clears
    # marked as GPU only, and the constant screen tint.
    "INCLUDE_RC_FAST_CLEAR", "INCLUDE_SCREEN_TINT",
}
# Hardware the model has no counterpart for and the guest cannot observe
# through it: the UART (GC_NO_UART removes it), the SM64 raw-LOAD alias view
# (GC_NO_ALIAS), sysreg diagnostic words (EXCLUDE_SYSREG_DIAG_READBACK).
# PS/2 ports of the Analogizer and the link port (ChisLink, link cable, wireless adapter): only
# the kernel reads them.
NOT_OBSERVABLE = {"GC_NO_UART", "GC_NO_ALIAS", "EXCLUDE_SYSREG_DIAG_READBACK", "INCLUDE_ANALOGIZER_PS2",
                  "INCLUDE_LINK_GBA", "INCLUDE_LINK_CABLE", "INCLUDE_LINK_CABLE_FAST"}
# Clock selection: caps->cpu_freq_hz (core_top.v CLK_HZ). The modelled clock
# and timer tick stay the measurement model's.
CLOCKS = {"INCLUDE_OS30_SDRAM166": 83_000_000, "INCLUDE_CLK90": 90_000_000,
          "INCLUDE_CLK96": 96_000_000, "INCLUDE_CLK95": 95_000_000}
# What the os30 frame model implements exactly; a core without one of these
# (or with one of FORBIDDEN) has GPU paths the model lacks.
REQUIRED = {"INCLUDE_VERT_TRI", "INCLUDE_DIRECT_COLOR", "INCLUDE_XFORM", "EXCLUDE_GPU_XFORM_MAC",
            "EXCLUDE_GPU_LIGHT", "EXCLUDE_CLIP_TRI", "INCLUDE_CPU_RING", "EXCLUDE_GPU_COMMAND_DMA",
            "INCLUDE_GPU_SM64_GEOMETRY", "INCLUDE_GPU_GEOMETRY_WORKER", "GC_NO_VERT_TRI_CI",
            "EXCLUDE_OS30_RAW_LOAD", "INCLUDE_HW_MIXER"}
FORBIDDEN = {"INCLUDE_PARAM_TRI", "INCLUDE_PARAM_TRI_RECS", "INCLUDE_COMBINE", "EXCLUDE_GPU_PERSPECTIVE",
             "EXCLUDE_GPU_DEPTH", "EXCLUDE_GPU"}
# Modelled through features, caps or compile defines (below).
MAPPED = {"INCLUDE_HLP_FRAGMENT", "INCLUDE_HLP_ALPHA", "INCLUDE_HLP_WIDE", "INCLUDE_HLP_POLYGON_OFFSET",
          "INCLUDE_HLP_FETCH", "INCLUDE_TEX_MEM", "EXCLUDE_GPU_PARAM_SPAN_LIST", "INCLUDE_COMPACT_SPAN",
          "INCLUDE_COLUMN_LIST", "INCLUDE_PALETTE", "INCLUDE_TRANSLUC", "INCLUDE_PARAM_SPAN_Q29",
          "INCLUDE_ANALOGIZER", "INCLUDE_ANALOGIZER_VGA", "INCLUDE_LINK", "GC_NO_MIRROR", "GC_TRUECOLOR_ONLY", "OS30_SHADER", *GC_MODEL}
# gpu_config_t switches for parameters a core leaves out (gpu_core.v drains
# those commands as CMDCLS_NONE).
ABSENT = {"INCLUDE_COMPACT_SPAN": "HLP_QSIM_CORE_NO_COMPACT_SPAN",
          "INCLUDE_COLUMN_LIST": "HLP_QSIM_CORE_NO_COLUMN_LIST",
          "INCLUDE_PALETTE": "HLP_QSIM_CORE_NO_PALETTE",
          "INCLUDE_TRANSLUC": "HLP_QSIM_CORE_NO_TRANSLUC",
          "INCLUDE_PARAM_SPAN_Q29": "HLP_QSIM_CORE_NO_PARAM_Q29"}
# The RTL the capability word below mirrors, normalized (comments and white
# space removed): common/os30/axi_periph_slave.v's HW_FEATURES_RESOLVED and
# FEAT_LINK, and the periph parameters in targets/pocket/os30/core_top.v.
# A changed rule stops the build until core_hw_features() is reviewed.
# Each rule lists every reviewed form: the 1.0.0 release core, then the
# OS30_SHADER core (INCLUDE_SHADER, HW_FEATURES bit 5).
CAPS_RULES_SHA256 = {
    "HW_FEATURES_RESOLVED": ("219e548e8e9d3c51cd1088919a06101af33036a61a5e949661d6cf390acbb28d",
                             "3eb41ae4150411fb056707f379191af727eff380b27992a8984442a83597b461"),
    "FEAT_LINK": ("302311926120a6d307b71d3dcd1cbdd770b533c8934d604eba8468e67a7ce397",),
    "periph_parameters": ("86d275a598e1cb3022877876ddf0886bf79340190e7c1df8dcfddf15e20a0002",
                          "185f522c29276fa895d17437fa93a7cb480c2121efbc409b408b1f8552c11753",
                          "55ec3fb3edb21f2e7468aa0eaa01452ff58e12c5dce00cbf661f619254b0746f"),
}


def _rtl_rules(project):
    import re
    strip = lambda t: re.sub(r"\s+", "", re.sub(r"//[^\n]*", "", t))
    fpga = Path(project) / "src/fpga"
    periph = strip((fpga / "common/os30/axi_periph_slave.v").read_text())
    top = strip((fpga / "targets/pocket/os30/core_top.v").read_text())
    rules = {}
    m = re.search(r"localparam\[31:0\]HW_FEATURES_RESOLVED=(.*?);", periph)
    rules["HW_FEATURES_RESOLVED"] = m and m[1]
    m = re.search(r"`ifdefINCLUDE_LINKlocalparam\[31:0\]FEAT_LINK=(.*?)`endif", periph)
    rules["FEAT_LINK"] = m and m[1]
    m = re.search(r"axi_periph_slave#\((.*?)\)periph\(", top)
    rules["periph_parameters"] = m and m[1]
    return {k: v and hashlib.sha256(v.encode()).hexdigest() for k, v in rules.items()}


def core_hw_features(macros):
    """caps->hw_features as the core's axi_periph_slave reports it.

    HW_FEATURES_RESOLVED with the parameters os30 core_top.v passes for the
    macro list; the kernel copies the register into the caps table."""
    m = set(macros)
    xform = "INCLUDE_XFORM" in m
    direct = bool(m & {"INCLUDE_DIRECT_COLOR", "INCLUDE_COMBINE", "INCLUDE_XFORM"})
    xform_rgb = "INCLUDE_GPU_SM64_GEOMETRY" not in m and xform and "EXCLUDE_GPU_XFORM_MAC" not in m
    bits = [
        (True, 0x0000_0001),                                   # bit 0 mixer available
        (True, 0x0000_0010),                                   # bit 4 span renderer
        (True, 0x0000_4000),                                   # bit 14 fragment pipeline
        ("EXCLUDE_GPU_PARAM_SPAN_LIST" not in m, 0x0000_8000), # bit 15
        ("EXCLUDE_GPU_PERSPECTIVE" not in m, 0x0000_2000),     # bit 13
        ("EXCLUDE_GPU_DEPTH" not in m, 0x0003_0000),           # bits 16-17
        ("INCLUDE_PARAM_SPAN_Q29" in m, 0x0004_0000),          # bit 18
        (True, 0x0000_0340),                                   # MIDI, FPU, save slots
        ("INCLUDE_LINK" in m, 0x0000_0004),                    # bit 2
        (bool(m & {"INCLUDE_ANALOGIZER", "INCLUDE_ANALOGIZER_VGA"}), 0x0000_0008),              # bit 3
        ("INCLUDE_HW_MIXER" in m, 0x0000_0002),                # bit 1
        ("INCLUDE_PARAM_TRI" in m, 0x0008_0000),               # bit 19
        ("INCLUDE_VERT_TRI" in m, 0x0010_0000),                # bit 20
        (direct, 0x0000_0400),                                 # bit 10
        (xform_rgb, 0x0400_0000),                              # bit 26
        ("INCLUDE_COLUMN_LIST" in m, 0x0020_0000),             # bit 21
        ("INCLUDE_PARAM_TRI_RECS" in m, 0x0040_0000),          # bit 22
        ("INCLUDE_COMPACT_SPAN" in m, 0x0080_0000),            # bit 23
        ("INCLUDE_TEX_MEM" in m, 0x0200_0000),                 # bit 25
        (direct and "INCLUDE_COMBINE" in m, 0x0800_0000),      # bit 27
        (xform, 0x2000_0000),                                  # bit 29 clip load
        (xform and "EXCLUDE_GPU_LIGHT" not in m, 0x4000_0000), # bit 30
        (True, 0x0100_0000),                                   # bit 24 SAVE_DT_WORD
        ("OS30_SHADER" in m, 0x0000_0020),                     # bit 5 material shader
    ]
    return sum(v for on, v in bits if on)


def core_cpu_hz(macros):
    """core_top.v CLK_HZ: caps->cpu_freq_hz."""
    for macro, hz in CLOCKS.items():
        if macro in macros:
            return hz
    return 100_000_000


def core_defines(macros):
    """Compiler defines of the model for a core's macro list (gc and lean os30)."""
    m = set(macros)
    defines = gc_defines(m)
    defines += ["HLP_QSIM_" + g for g in ("GC_NO_MIRROR", "GC_TRUECOLOR_ONLY", "GC_NO_VERT_TRI_CI") if g in m]
    if "EXCLUDE_GPU_PARAM_SPAN_LIST" in m: defines.append("HLP_QSIM_CORE_NO_PARAM_SPAN_LIST")
    defines += [d for macro, d in ABSENT.items() if macro not in m]
    if "EXCLUDE_OS30_RAW_LOAD" in m: defines.append("HLP_QSIM_CORE_NO_RAW_LOAD")
    if "OS30_SHADER" in m: defines.append("HLP_QSIM_OS30_SHADER")   # 0x69, GPU_STATUS bits 20-21
    return defines


def check_core(project, macros):
    """Refuse a core whose profile the model does not reproduce exactly."""
    m = set(macros)
    known = TIMING_ONLY | NOT_OBSERVABLE | set(CLOCKS) | REQUIRED | FORBIDDEN | MAPPED
    problems = [f"unclassified core macro {x}" for x in sorted(m - known)]
    problems += [f"model needs {x}" for x in sorted(REQUIRED - m)]
    problems += [f"model lacks the {x} path" for x in sorted(FORBIDDEN & m)]
    if "GC_TRUECOLOR_ONLY" in m and ("EXCLUDE_GPU_PARAM_SPAN_LIST" not in m or
                                     m & {"INCLUDE_COMPACT_SPAN", "INCLUDE_COLUMN_LIST"}):
        problems.append("GC_TRUECOLOR_ONLY with span lists: the model's span lists write 8-bit pixels")
    if project is not None:
        for rule, digest in _rtl_rules(project).items():
            if digest not in CAPS_RULES_SHA256[rule]:
                problems.append(f"capability rule {rule} changed in the core RTL; review core_hw_features()")
    if problems:
        raise SystemExit("tools/build_qsim.py --core: " + "; ".join(problems))


def core_features(macros):
    """Half-Life model selection for a core's VERILOG_MACRO list."""
    fetch = "INCLUDE_HLP_FETCH" in macros   # one engine advertises GPU_STATUS bits 16 and 17
    return dict(os30=True, fragments="INCLUDE_HLP_FRAGMENT" in macros, alpha="INCLUDE_HLP_ALPHA" in macros,
                wide="INCLUDE_HLP_WIDE" in macros, polygon_offset="INCLUDE_HLP_POLYGON_OFFSET" in macros,
                geometry_fetch=fetch, indexed_fetch=fetch, fast_textures="INCLUDE_TEX_MEM" in macros)


def gc_defines(macros):
    """Compiler defines of the gc co-design model for a core's macro list."""
    return ["HLP_QSIM_" + m for m in GC_MODEL if m in macros]


CPU_HZ_TEXT = "0x00000900u, 100000000u,"     # caps os_version, cpu_freq_hz


def derive(files, features, gc, hw_features=None, cpu_hz=None):
    """Return the variant sources (dict name -> text) and the edits made.

    gc is the list of compile defines (gc and core profile); hw_features and
    cpu_hz, given for a staged core, replace the caps words."""
    out = dict(files)
    edits = []

    def once(name, old, new, why):
        if out[name].count(old) != 1:
            raise ValueError(f"qsim source changed; review {name} variant edit ({why}): {old[:70]}")
        out[name] = out[name].replace(old, new)
        edits.append(f"{name}: {why}")

    for macro, bit, key in FEATURES:
        if not features[key]:
            once("gpu.c", f"#define {macro} 1\n", "", f"no {key}")
            once("gpu.c", f"(1u<<{bit}) | ", "", f"GPU_STATUS bit {bit} clear")
    if hw_features is not None:
        if not features["os30"]:
            raise ValueError("a staged core is an os30 core")
        once("env.c", CAPS_FULL, f"0x{hw_features:08X}u", f"core hw_features 0x{hw_features:08X}")
        if not hw_features & 0x0200_0000:
            once("env.c", TEX_WINDOW, "ENV_GPU_BASE, 0, 1,", "no texture bank window")
        if cpu_hz != 100_000_000:
            once("env.c", CPU_HZ_TEXT, f"0x00000900u, {cpu_hz}u,", f"core cpu_freq_hz {cpu_hz}")
    elif not features["os30"]:
        once("gpu.c", STATUS_OS30, "", "no os30 triangle commands (GPU_STATUS bits 10/11)")
        once("env.c", CAPS_FULL, CAPS_OS25, "os25 caps")
        once("env.c", TEX_WINDOW, "ENV_GPU_BASE, 0, 1,", "no texture bank window")
    elif not features["fast_textures"]:
        once("env.c", CAPS_FULL, CAPS_OS30, "fast texture bank not advertised (caps bit 25)")
        once("env.c", TEX_WINDOW, "ENV_GPU_BASE, 0, 1,", "no texture bank window")
    if gc != GC_FULL:
        once("Makefile", MAKEFILE_GC, "GCDEFS  ?=" + "".join(" -D" + d for d in gc),
             "gc/core model defines: " + (" ".join(gc) or "none (pre-gc core)"))
    return out, edits


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--source", type=Path, default=ROOT / "src/halflife/tools/qsim")
    parser.add_argument("--core", type=Path,
                        help="staged Half-Life core project: model exactly its GPU profile (replaces the feature flags)")
    parser.add_argument("--os30", action="store_true", help="isolated functional RGB565 triangle model (not GPU timing)")
    parser.add_argument("--fragments", action="store_true", help="model the experimental Half-Life FPGA fragment extension")
    parser.add_argument("--alpha", action="store_true", help="include the texture-alpha extension")
    parser.add_argument("--wide", action="store_true", help="include 32-bit fractional geometry uploads")
    parser.add_argument("--polygon-offset", action="store_true", help="derive polygon depth offset on the GPU")
    parser.add_argument("--geometry-fetch", action="store_true", help="ordered immutable BSP fan reads from SDRAM")
    parser.add_argument("--indexed-fetch", action="store_true", help="ordered indexed model command-list reads")
    parser.add_argument("--fast-textures", action="store_true", help="model the separate 16 MiB texture bank (functional, not timing)")
    parser.add_argument("--pre-gc", action="store_true",
                        help="fragment core without the gc co-design commands and lean fragment functions")
    parser.add_argument("--pocket-resources", action="store_true",
                        help="accepted for old command lines; the vendored CPU model always uses the retained core's cache/predictor sizes")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    core_macros = hw_features = cpu_hz = None
    if args.core:
        import core_profile
        core_macros, _ = core_profile.macros(args.core.resolve())
        check_core(args.core.resolve(), core_macros)
        features = core_features(core_macros)
        gc = core_defines(core_macros)
        hw_features, cpu_hz = core_hw_features(core_macros), core_cpu_hz(core_macros)
    else:
        if args.indexed_fetch: args.geometry_fetch = True
        if args.geometry_fetch: args.polygon_offset = True
        if args.polygon_offset: args.wide = True
        if args.wide: args.alpha = True
        if args.alpha: args.fragments = True
        if args.fragments: args.os30 = True
        if args.fast_textures and not args.os30:
            parser.error("--fast-textures requires --os30 (or --wide)")
        features = dict(os30=args.os30, fragments=args.fragments, alpha=args.alpha, wide=args.wide,
                        polygon_offset=args.polygon_offset, geometry_fetch=args.geometry_fetch,
                        indexed_fetch=args.indexed_fetch, fast_textures=args.fast_textures)
        gc = [] if args.pre_gc or not args.fragments else list(GC_FULL)
    source = args.source.resolve()
    out = (args.output or default_output(features)).resolve()
    out.mkdir(parents=True, exist_ok=True)

    vendored = {p.name: p.read_text() for p in sorted({*source.glob("*.c"), *source.glob("*.h"), source / "Makefile"})}
    for name, markers in INTEGRATED.items():
        missing = [m for m in markers if m not in vendored.get(name, "")]
        if missing:
            raise SystemExit(f"{source} is not the vendored Half-Life frame model ({name} lacks {missing[0]!r}); "
                             "see src/halflife/tools/qsim/README.md")
    clash = sorted(set(vendored) & set(INSTALLED))
    if clash:
        raise SystemExit(f"{source} carries files this script installs from the Half-Life tree: {clash}")
    built, edits = derive(vendored, features, gc, hw_features, cpu_hz)
    installed = {name: (ROOT / origin).read_bytes() for name, origin in INSTALLED.items()}
    for stale in [*out.glob("*.c"), *out.glob("*.h")]:
        if stale.name not in built and stale.name not in installed:
            stale.unlink()
    for name, text in built.items():
        (out / name).write_text(text)
    for name, data in installed.items():
        (out / name).write_bytes(data)
    patch = "".join("".join(difflib.unified_diff(vendored[n].splitlines(keepends=True), built[n].splitlines(keepends=True),
                                                 "a/" + n, "b/" + n)) for n in sorted(built) if built[n] != vendored[n])
    (out / "variant.patch").write_text(patch)
    command = ["make", "-j4"]
    result = subprocess.run(command, cwd=out, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out / "build.log").write_text(result.stdout)
    if result.returncode:
        raise SystemExit(result.stdout)
    if features["fast_textures"]:
        test_command = ["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-I" + str(out),
                        str(ROOT / "src/halflife/tests/qsim_fast_texture_test.c"),
                        str(out / "build/qsim/gpu.o"), str(out / "build/qsim/lint.o"),
                        "-lm", "-o", str(out / "fast-texture-test")]
        subprocess.run(test_command, check=True)
        test = subprocess.run([str(out / "fast-texture-test")], check=True,
                              text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / "fast-texture-test.log").write_text(test.stdout)
    if args.core:
        test_command = ["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-I" + str(out),
                        str(ROOT / "src/halflife/tests/qsim_core_profile_test.c"),
                        str(out / "build/qsim/gpu.o"), str(out / "build/qsim/lint.o"),
                        "-lm", "-o", str(out / "core-profile-test")]
        subprocess.run(test_command, check=True)
        test = subprocess.run([str(out / "core-profile-test")], check=True,
                              text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / "core-profile-test.log").write_text(test.stdout)

    def sha(data):
        return hashlib.sha256(data if isinstance(data, bytes) else data.encode()).hexdigest()
    receipt = {
        "source": str(source),
        "unmodified_files": {n: sha(t) for n, t in vendored.items()},
        "installed_files": {n: {"from": INSTALLED[n], "sha256": sha(d)} for n, d in installed.items()},
        "variant_edits": edits,
        "full_profile": all(features.values()),
        "variant_patch_sha256": sha(patch),
        "patched_env_sha256": sha(built["env.c"]),
        "patched_header_sha256": sha(built["env.h"]),
        "patched_main_sha256": sha(built["main.c"]),
        "gpu_sha256": sha(built["gpu.c"]),
        "gpu_header_sha256": sha(built["gpu.h"]),
        "cpu_cache_model_sha256": sha(built["cache.c"]),
        "test_support_sha256": sha(installed["pocket_test_support.c"]),
        "audio_stream_model_sha256": sha(installed["pocket_audio_stream.c"]),
        "mixer_model_sha256": {ext: sha(installed["pocket_mixer." + ext]) for ext in ("c", "h")},
        "async_file_model_sha256": sha(installed["pocket_async_file.c"]),
        "os30_extension_sha256": sha(installed["qsim_os30.c"]),
        "cpu_resource_model": "retained Pocket core cache/predictor sizes (vendored cache.c); latencies remain estimates",
        "core_project": str(args.core.resolve()) if args.core else None,
        "core_macros": core_macros,
        "gc_defines": gc,
        "compile_defines": gc,
        "caps_hw_features": f"0x{hw_features:08X}" if hw_features is not None else None,
        "caps_cpu_freq_hz": cpu_hz,
        "os30_functional": features["os30"],
        "experimental_fragments": features["fragments"],
        "experimental_alpha": features["alpha"],
        "wide_geometry": features["wide"],
        "polygon_offset": features["polygon_offset"],
        "geometry_fetch": features["geometry_fetch"],
        "indexed_fetch": features["indexed_fetch"],
        "fast_textures": features["fast_textures"],
        "core_profile_test_sha256": sha((ROOT / "src/halflife/tests/qsim_core_profile_test.c").read_bytes()) if args.core else None,
        "fast_texture_test_sha256": sha((ROOT / "src/halflife/tests/qsim_fast_texture_test.c").read_bytes()) if features["fast_textures"] else None,
        "build_command": command,
        "qsim_sha256": sha((out / "qsim").read_bytes()),
        "reference_behavior": "openfpgaCore/src/firmware/os/targets/pocket/video.c and os/kernel/syscall.c",
    }
    (out / "source-receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")
    shown = out.relative_to(ROOT) if out.is_relative_to(ROOT) else out
    print(f"Built {shown}: " + ("; ".join(edits) or "the measured source unchanged"))


if __name__ == "__main__":
    main()
