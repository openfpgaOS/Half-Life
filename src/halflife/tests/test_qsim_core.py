# SPDX-License-Identifier: Apache-2.0
"""tools/build_qsim.py --core: the simulator models the staged core exactly."""
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import build_qsim  # noqa: E402

# make -C src/fpga/targets/pocket print-defs VARIANT=os30 for openfpgaCore
# 0d04f03 (core 0.9.7, the os30.rbf_r SDK 0.9.10 ships).
OS30_097 = """INCLUDE_VERT_TRI INCLUDE_DIRECT_COLOR INCLUDE_Z_BURST VEXII_CPU_OS30 INCLUDE_HW_MIXER
INCLUDE_TEX_MEM INCLUDE_XFORM EXCLUDE_GPU_LIGHT EXCLUDE_CLIP_TRI INCLUDE_CPU_RING EXCLUDE_GPU_COMMAND_DMA
EXCLUDE_GPU_PARAM_SPAN_LIST INCLUDE_XFORM_VERTEX_RAM INCLUDE_XFORM_RATIO_PIPE INCLUDE_GPU_CLAMP_PIPE
INCLUDE_Z_COMPARE_PARALLEL INCLUDE_CB_SPLIT_MULT INCLUDE_PSS_SPECULATIVE_STEP INCLUDE_SPAN_DEDICATED_MULT
INCLUDE_TEX_QUEUE_RAM INCLUDE_TEX_QUEUE_MLAB INCLUDE_EW_STEP_PREDECODE EXCLUDE_SYSREG_DIAG_READBACK
INCLUDE_GPU_RENDER_CACHE INCLUDE_DERIVE_PARALLEL_SCALE INCLUDE_Z_EARLY_RESTART INCLUDE_GPU_CLAMP_FLAGS_PIPE
INCLUDE_Z_WINDOW_PREDECODE INCLUDE_SDRAM_WQ_MLAB INCLUDE_CPU_WRQ_MLAB INCLUDE_SPAN_LOOKAHEAD INCLUDE_CRAM0_BURST
EXCLUDE_GPU_XFORM_MAC INCLUDE_GPU_SM64_GEOMETRY INCLUDE_GPU_GEOMETRY_WORKER EXCLUDE_OS30_RAW_LOAD
INCLUDE_HLP_FRAGMENT INCLUDE_HLP_ALPHA INCLUDE_HLP_WIDE INCLUDE_HLP_POLYGON_OFFSET INCLUDE_HLP_FETCH
INCLUDE_HLP_BLEND_REGISTERS INCLUDE_HLP_OFFSET_SPLIT INCLUDE_TEX_HOLD_B_FREE INCLUDE_HLP_FINISH_PIPE
INCLUDE_HLP_FOG_M10K INCLUDE_AUDIO_MIXER_COMPACT INCLUDE_EW_CLAMP_SELECT INCLUDE_FETCH_DATA_UNGATE
INCLUDE_SP_COUNT_FLAGS GC_NO_FOG GC_TRUECOLOR_ONLY GC_NO_ALIAS GC_NO_UART GC_NO_MIRROR GC_NO_VERT_TRI_CI
GC_NO_DEPTH_BIAS GC_ALPHA_GT_ONLY GC_SCANOUT_CHUNK40 GC_TEX_UPLOAD_CMD GC_LIGHTMAP_UNIT GC_ADAPTIVE_ARB
INCLUDE_CB_WINDOW1 GS_LIGHT_SCALE_REG GS_SPCOUNT_REG INCLUDE_CLK95 INCLUDE_GEOM_CULL_PIPE""".split()


class CoreProfileTests(unittest.TestCase):
    def test_caps_match_the_device(self):
        # The value the kernel reports on a Pocket running this core.
        self.assertEqual(build_qsim.core_hw_features(OS30_097), 0x23136753)
        self.assertEqual(build_qsim.core_cpu_hz(OS30_097), 95_000_000)
        # The rules, not a table of known answers: each switch moves its bit.
        base = build_qsim.core_hw_features(OS30_097)
        self.assertEqual(build_qsim.core_hw_features([m for m in OS30_097 if m != "EXCLUDE_GPU_PARAM_SPAN_LIST"]),
                         base | 1 << 15)
        self.assertEqual(build_qsim.core_hw_features([*OS30_097, "INCLUDE_PARAM_SPAN_Q29"]), base | 1 << 18)
        self.assertEqual(build_qsim.core_hw_features([m for m in OS30_097 if m != "INCLUDE_GPU_SM64_GEOMETRY"]),
                         base)  # bit 26 still clear: EXCLUDE_GPU_XFORM_MAC
        self.assertEqual(build_qsim.core_hw_features([m for m in OS30_097 if m not in
                         ("INCLUDE_GPU_SM64_GEOMETRY", "EXCLUDE_GPU_XFORM_MAC")]), base | 1 << 26)
        self.assertEqual(build_qsim.core_hw_features([*OS30_097, "INCLUDE_COMBINE"]), base | 1 << 27)
        self.assertEqual(build_qsim.core_hw_features([m for m in OS30_097 if m != "INCLUDE_TEX_MEM"]),
                         base & ~(1 << 25))
        self.assertEqual(build_qsim.core_hw_features([*OS30_097, "INCLUDE_ANALOGIZER"]), base | 1 << 3)
        self.assertTrue(base & 1 << 24)

    def test_every_macro_is_accounted_for(self):
        build_qsim.check_core(None, OS30_097)
        for bad in ([*OS30_097, "INCLUDE_SOMETHING_NEW"], [*OS30_097, "INCLUDE_COMBINE"],
                    [*OS30_097, "INCLUDE_PARAM_TRI"], [m for m in OS30_097 if m != "GC_NO_VERT_TRI_CI"],
                    [m for m in OS30_097 if m != "EXCLUDE_GPU_XFORM_MAC"],
                    [*OS30_097, "INCLUDE_COMPACT_SPAN"],
                    [m for m in OS30_097 if m != "EXCLUDE_GPU_PARAM_SPAN_LIST"]):
            with self.assertRaises(SystemExit):
                build_qsim.check_core(None, bad)

    def test_defines_follow_the_core(self):
        defines = build_qsim.core_defines(OS30_097)
        for d in ("HLP_QSIM_GC_NO_MIRROR", "HLP_QSIM_GC_TRUECOLOR_ONLY", "HLP_QSIM_CORE_NO_PARAM_SPAN_LIST",
                  "HLP_QSIM_CORE_NO_COMPACT_SPAN", "HLP_QSIM_CORE_NO_COLUMN_LIST", "HLP_QSIM_CORE_NO_PARAM_Q29",
                  "HLP_QSIM_CORE_NO_RAW_LOAD", *build_qsim.GC_FULL):
            self.assertIn(d, defines)
        self.assertNotIn("HLP_QSIM_GC_NO_MIRROR", build_qsim.core_defines([m for m in OS30_097 if m != "GC_NO_MIRROR"]))

    def test_variant_sources(self):
        source = ROOT / "src/halflife/tools/qsim"
        files = {p.name: p.read_text() for p in sorted({*source.glob("*.c"), *source.glob("*.h"), source / "Makefile"})}
        features = build_qsim.core_features(OS30_097)
        built, edits = build_qsim.derive(files, features, build_qsim.core_defines(OS30_097),
                                         build_qsim.core_hw_features(OS30_097), build_qsim.core_cpu_hz(OS30_097))
        self.assertIn("0x23136753u, 32, 48000", built["env.c"])
        self.assertIn("0x00000900u, 95000000u,", built["env.c"])
        self.assertIn("ENV_GPU_BASE, 0x01000000u, 1,", built["env.c"])     # fast texture bank (bit 25)
        self.assertIn("-DHLP_QSIM_GC_TRUECOLOR_ONLY", built["Makefile"])
        self.assertEqual(built["gpu.c"], files["gpu.c"])                     # every extension present
        self.assertTrue(all(features.values()))

    @unittest.skipUnless((ROOT / "build/sdk-os30-core/src/fpga").is_dir(), "run make -C src/halflife sdk-core first")
    def test_staged_core_rules_are_the_reviewed_ones(self):
        import core_profile
        project = ROOT / "build/sdk-os30-core"
        macros, _ = core_profile.macros(project)
        build_qsim.check_core(project, macros)
        self.assertEqual(build_qsim.core_hw_features(macros), 0x2313675b)   # bit 3: Analogizer video


if __name__ == "__main__":
    unittest.main()
