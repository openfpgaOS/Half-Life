#!/usr/bin/env python3
"""Check packed-color byte lanes against OS30 RTL, without modifying the SDK/core."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import re
import build_qsim
import core_profile

ROOT = Path(__file__).resolve().parents[1]

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--core", type=Path, default=None,
                        help="openfpgaCore tree providing src/fpga/test (default: the staged project, else ../openfpgaCore)")
    parser.add_argument("--triangles", action="store_true")
    parser.add_argument("--geometry", action="store_true")
    parser.add_argument("--fragments", action="store_true")
    parser.add_argument("--alpha", action="store_true")
    parser.add_argument("--fragment-project", type=Path, help="test the staged core's exact GPU macros and parameters")
    parser.add_argument("--profile-project", type=Path,
                        help="like --fragment-project, but keep the selected scope (--triangles/--geometry): "
                             "the shipped core's macros and parameters, e.g. tools/stage_sdk_core.py's tree")
    parser.add_argument("--out", type=Path, help="keep this variant's results separate from release qualification")
    parser.add_argument("--qsim-model", type=Path, help="tools/build_qsim.py output to compare with (default: the one for this profile)")
    args = parser.parse_args()
    core_macros, profile_files = [], []
    if args.fragment_project and args.profile_project:
        raise SystemExit("pass either --fragment-project or --profile-project")
    project = (args.fragment_project or args.profile_project)
    project = project.resolve() if project else None
    if project:
        core_macros, profile_files = core_profile.macros(project)
    if args.fragment_project:
        args.fragments=True
        if "INCLUDE_HLP_ALPHA" in core_macros: args.alpha=True
    elif args.profile_project:
        if not (args.triangles or args.geometry):
            raise SystemExit("--profile-project needs --triangles or --geometry")
    elif args.fragments or args.alpha:
        raise SystemExit("Half-Life fragment RTL lives in the staged core: pass --fragment-project")
    # The shipped core's geometry extensions are tested in the geometry scope;
    # a --profile-project triangle run still compiles them into the RTL.
    extended = bool(args.fragment_project) or args.geometry
    wide="INCLUDE_HLP_WIDE" in core_macros and extended
    offset="INCLUDE_HLP_POLYGON_OFFSET" in core_macros and extended
    fetch="INCLUDE_HLP_FETCH" in core_macros and extended
    if args.core is None:
        pinned = project and core_profile.is_pinned(project)
        args.core = project if pinned else ROOT.parent / "openfpgaCore"
    if args.alpha: args.fragments=True
    if args.fragments: args.geometry=True
    if args.geometry: args.triangles=True
    output = args.out.resolve() if args.out else ROOT / ("build/gpu-alpha-rtl" if args.alpha else "build/gpu-fragment-rtl" if args.fragments else "build/gpu-geometry-rtl" if args.geometry else "build/gpu-triangle-rtl" if args.triangles else "build/gpu-rtl")
    output.mkdir(parents=True,exist_ok=True)
    # A failed rerun must never leave a successful receipt from older inputs.
    (output / "verification.json").write_text(json.dumps(dict(passed=False,status="running"))+"\n")
    source = output / "source"
    source.mkdir(parents=True, exist_ok=True)
    fpga = (project or args.core.resolve()) / "src/fpga"
    test_fpga = args.core.resolve() / "src/fpga"
    inputs = [test_fpga / "test" / n for n in ("tb_gpu.v", "altsyncram_stub.v", "tb_gpu_acceptance_main.cpp", "doom_capture_replay.h")]
    # Newer acceptance benches include the os30 truecolor blend checks (GPU_TEST_TRUECOLOR).
    inputs += [p for p in (test_fpga / "test" / n for n in ("gpu_os30_blend.h", "gpu_rc_fast_clear.h", "gpu_flow_commands.h"))
               if p.is_file()]
    if project:
        inputs += core_profile.gpu_sources(project)
        inputs += [ROOT/"src/halflife/tests/gpu_fast_texture.vh", *profile_files]
    else:
        inputs += [fpga / "common/os30" / n for n in ("gpu_core.v", "gpu_tex_cache.v")]
        inputs += [fpga / "common" / n for n in ("gpu_geometry_worker.v", "gpu_edge_walker.v")]
    if project:
        # The reference model is the build_qsim.py variant of this exact core
        # profile (python3 tools/build_qsim.py --core <project>).
        expected = build_qsim.core_features(core_macros)
        qsim = args.qsim_model or (build_qsim.default_output(expected) if args.fragment_project
                                   else ROOT / "build/qsim-gpu")
    else:
        expected = None
        qsim = args.qsim_model or ROOT / ("build/qsim-gpu" if args.triangles else "build/qsim")
    qsim = qsim.resolve()
    model = json.loads((qsim / "source-receipt.json").read_text())
    if expected is not None:
        built = {k: model[k] for k in ("polygon_offset", "geometry_fetch", "indexed_fetch", "fast_textures")}
        built.update(fragments=model["experimental_fragments"], alpha=model["experimental_alpha"], wide=model["wide_geometry"])
        if (any(built[k] != expected[k] for k in built) or
                model.get("compile_defines") != build_qsim.core_defines(core_macros)):
            raise SystemExit(f"{qsim} does not model this core profile; run tools/build_qsim.py --core {project}")
    gc_flags = ["-D" + d for d in model.get("compile_defines", model["gc_defines"])]
    inputs += [qsim / n for n in ("gpu.c", "gpu.h", "lint.c", "lint.h")]
    test = "gpu_triangles_rtl.cpp" if args.triangles else "gpu_lanes_rtl.cpp"
    inputs.append(ROOT / "src/halflife/tests" / test)
    if args.triangles:
        inputs += [ROOT / "tools/qsim_os30.c", ROOT / "src/halflife/renderer/gpu/pocket_triangle.h",
                   ROOT / "src/halflife/renderer/gpu/pocket_fragment.h", ROOT / "src/halflife/renderer/gpu/pocket_fog.h"]
    if fetch: inputs.append(ROOT/'src/halflife/tests/gpu_geometry_fetch.vh')
    pins = {}
    for path in inputs:
        pins[str(path)] = hashlib.sha256(path.read_bytes()).hexdigest()
        shutil.copy2(path, source / path.name)
    if (args.fragments or project) and ("p2c_zf_window_half" in (source / "gpu_core.v").read_text() or
                           "p2e_zf_window_half" in (source / "gpu_core.v").read_text()):
        # The reference testbench exposes depth-fold debug taps. The new
        # alpha pipeline moves that fold one stage later without changing it.
        tb=source / "tb_gpu.v"
        stage="p2e" if "p2e_zf_window_half" in (source/"gpu_core.v").read_text() else "p2c"
        tb.write_text(tb.read_text().replace("gpu.p2b_", "gpu."+stage+"_"))
    macros = ["GPU_TEST_OS30_LEAN", "GPU_TEST_TRUECOLOR", "GPU_TEST_NO_PALETTE", "GPU_TEST_NO_PARAM_TRI",
              "GPU_TEST_NO_PARAM_SPAN_Q29", "GPU_TEST_XFORM", "GPU_TEST_NO_CLIP_TRI"]
    if args.geometry: macros.append("HLP_RTL_GEOMETRY")
    if args.fragments: macros.append("HLP_RTL_FRAGMENTS")
    if args.alpha: macros.append("HLP_RTL_ALPHA")
    if wide: macros.append("HLP_RTL_WIDE")
    if offset: macros.append("HLP_RTL_POLYGON_OFFSET")
    if fetch: macros.append("HLP_RTL_FETCH")
    if project:macros.append("HLP_RTL_CPU_RING")
    # OS30_SHADER cores: every 0x69 program form against the model as well
    # (src/halflife/tests/gpu_triangles_rtl.cpp shader_cases).
    if args.fragments and "OS30_SHADER" in core_macros: macros.append("HLP_RTL_SHADER")
    if "INCLUDE_SCREEN_TINT" in core_macros:macros.append("HLP_RTL_SCREEN_TINT")
    for macro, define in (("INCLUDE_LIGHT_CLAMP", "GPU_TEST_LIGHT_CLAMP"), ("INCLUDE_GEOM_SHORT", "GPU_TEST_FLOW"),
                        ("INCLUDE_RC_LARGE_CLEAR", "GPU_TEST_LARGE_CLEAR")):
        if macro in core_macros: macros.append(define)
    params = dict(INCLUDE_COMPACT_SPAN=0, INCLUDE_COLUMN_LIST=0, GPU_EW_PARALLEL_DIVS=0,
                  INCLUDE_PARAM_TRI=0, INCLUDE_VERT_TRI=1, INCLUDE_PARAM_TRI_RECS=0,
                  GPU_Z_READ_WINDOW=4, GPU_CB_READ_WINDOW=2, INCLUDE_DIRECT_COLOR=1, INCLUDE_COMBINE=1,
                  INCLUDE_XFORM_RGB=1, INCLUDE_CLIP_TRI=0, INCLUDE_VTX_CACHE=1,
                  INCLUDE_GPU_XFORM_MAC=1, INCLUDE_GPU_LIGHT=0, INCLUDE_PALETTE=0, INCLUDE_PARAM_SPAN_Q29=0)
    if project:
        top=core_profile.core_top(project)
        cache_parameters=re.search(r"gpu_color_depth_cache\s*#\((.*?)\)\s*gpu_render_cache",top.read_text(),re.S)
        if not cache_parameters:raise ValueError("review staged render-cache instance")
        tb=source/"tb_gpu.v"
        changed,count=re.subn(r"(gpu_color_depth_cache\s*#\()(.*?)(\)\s*gpu_render_cache)",
            lambda m:m[1]+cache_parameters[1]+m[3],tb.read_text(),count=1,flags=re.S)
        if count!=1:raise ValueError("review testbench render-cache instance")
        tb.write_text(changed)
        text=tb.read_text()
        text=text.replace("    output reg  [7:0]  dbg_aw_max_len,",
                          "    output reg  [7:0]  dbg_aw_max_len,\n"
                          "    output reg [31:0] dbg_hlp_fast_fills,\n"
                          "    output reg [31:0] dbg_hlp_geometry_peak_used,\n"
                          "    output reg [31:0] dbg_hlp_geometry_wraps,")
        connections={"arready":"hlp_tex_ready","rvalid":"hlp_tex_valid",
                     "rdata":"hlp_tex_data","rlast":"hlp_tex_last"}
        for port,signal in connections.items():
            text,count=re.subn(r"(\.gpu_tex_mem_"+port+r"\()[^)]*(\))",
                               lambda m:m[1]+signal+m[2],text,count=1)
            if count!=1:raise ValueError("review testbench fast-texture port: "+port)
        text=text.replace("    .gpu_tex_mem_up_busy(1'b0),", """    .gpu_tex_mem_up_busy(1'b0),
    .gpu_tex_mem_arvalid(hlp_tex_arvalid),
    .gpu_tex_mem_araddr(hlp_tex_araddr),
    .gpu_tex_mem_arlen(hlp_tex_arlen),""")
        text=text.replace("// Backdoor write\n", '`include "gpu_fast_texture.vh"\n\n// Backdoor write\n',1)
        if fetch:
            # Replace the core bench's idle tie-offs with the fetch memory model.
            text=re.sub(r"    // HLP_FETCH_TIEOFF_BEGIN\n.*?    // HLP_FETCH_TIEOFF_END\n","",text,flags=re.S)
            text=text.replace(') gpu (\n', ''') gpu (
    .hlp_fetch_reset_n(reset_n),
    .hlp_fetch_arvalid(hlp_fetch_arvalid),.hlp_fetch_arready(hlp_fetch_ready),
    .hlp_fetch_araddr(hlp_fetch_araddr),.hlp_fetch_arlen(hlp_fetch_arlen),
    .hlp_fetch_rvalid(hlp_fetch_valid),.hlp_fetch_rdata(hlp_fetch_data),
    .hlp_fetch_rlast(hlp_fetch_last),.hlp_fetch_rresp(2'b0),
''',1)
            text=text.replace('// Backdoor write\n','`include "gpu_geometry_fetch.vh"\n\n// Backdoor write\n',1)
        text=text.replace("// Backdoor write\n", """// Check the producer's capacity invariant through stalls and pointer wrap.
always @(posedge clk) begin
    if (!reset_n || gpu.soft_reset || gpu.ring_reset) begin
        dbg_hlp_geometry_peak_used <= 0;
        dbg_hlp_geometry_wraps <= 0;
    end else begin
        if (gpu.g_geometry_worker.worker.used_words >
            ((1 << gpu.g_geometry_worker.worker.QUEUE_BITS)-1))
            $fatal(1, "Geometry output queue overflow");
        if (gpu.g_geometry_worker.worker.used_words > dbg_hlp_geometry_peak_used)
            dbg_hlp_geometry_peak_used <= gpu.g_geometry_worker.worker.used_words;
        if (gpu.g_geometry_worker.worker.emit && (&gpu.g_geometry_worker.worker.write_ptr))
            dbg_hlp_geometry_wraps <= dbg_hlp_geometry_wraps + 1;
    end
end

// Backdoor write
""",1)
        if offset:
            text += '''
// Depth bias must be ready before the fragment depth-compression warmup.
// Commands may queue behind previous draws, including during worker stalls.
always @(posedge clk) begin
    if (reset_n && gpu.hlp_offset_enabled &&
        gpu.g_zwarm != 0 && gpu.hlp_offset_valid != 0)
        $fatal(1, "Polygon offset was not ready for fragment startup");
end
'''
            # Append inside the module, not after its endmodule.
            text=text.replace("endmodule", "", 1)+"\nendmodule\n"
        tb.write_text(text)
        pins[str(top)]=hashlib.sha256(top.read_bytes()).hexdigest()
        # Mirror core_top.v's gpu_core parameters for this macro list.
        params.update(INCLUDE_COMBINE=int("INCLUDE_COMBINE" in core_macros),
                      INCLUDE_GPU_XFORM_MAC=int("EXCLUDE_GPU_XFORM_MAC" not in core_macros),
                      INCLUDE_PARAM_SPAN_LIST=int("EXCLUDE_GPU_PARAM_SPAN_LIST" not in core_macros),
                      GPU_Z_READ_WINDOW=8 if "INCLUDE_Z_WINDOW8" in core_macros else 4,
                      GPU_CB_READ_WINDOW=2 if "INCLUDE_CB_WINDOW2" in core_macros and
                      "INCLUDE_CB_WINDOW4" not in core_macros else 4,
                      GPU_WRITE_COMBINE=int("INCLUDE_GPU_RENDER_CACHE" not in core_macros),
                      INCLUDE_CPU_RING=int("INCLUDE_CPU_RING" in core_macros),
                      INCLUDE_COMMAND_DMA=int("EXCLUDE_GPU_COMMAND_DMA" not in core_macros))
        # Exercise the actual CPU upload transport and the external color/depth
        # cache with the same configuration as the staged Pocket top level.
    for path in (Path(__file__).resolve(),source/"tb_gpu.v"):
        pins[str(path)]=hashlib.sha256(path.read_bytes()).hexdigest()
    for name in ("gpu", "lint"):
        subprocess.run(["cc", "-O2", *gc_flags, "-c", str(source / (name + ".c")), "-o", str(output / (name + ".o"))], check=True)
    command = ["verilator", "--cc", "--exe", "--build", "-j", "4", "--trace", "-Wno-fatal", "-Wno-BADVLTPRAGMA",
               "--top-module", "tb_gpu", "--Mdir", str(output / "obj"), "-I" + str(source),
               *(["-DINCLUDE_GPU_SM64_GEOMETRY", "-DINCLUDE_GPU_GEOMETRY_WORKER"] if args.geometry else []),
               *(["-DINCLUDE_HLP_FRAGMENT"] if args.fragments else []),
               *(["-DINCLUDE_HLP_ALPHA"] if args.alpha else []),
               *("-D"+m for m in core_macros),
               # The os30 GPU copy lacks the shared core's cache/span-prep parameters.
               *(["-DGPU_TB_OS30_CORE"] if project else []),
               "-CFLAGS", "-std=c++17 -O2 " + " ".join("-D"+m for m in macros),
               "-LDFLAGS", f"{output / 'gpu.o'} {output / 'lint.o'}",
               *(f"-G{k}={v}" for k,v in params.items()),
               *(str(p) for p in sorted([*source.glob("*.v"),*source.glob("*.sv")])), str(source / test)]
    with (output / "build.log").open("w") as log:
        subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True)
    with (output / "run.log").open("w") as log:
        subprocess.run([str(output / "obj/Vtb_gpu")], stdout=log, stderr=subprocess.STDOUT, check=True, timeout=600)
    receipt = dict(passed=True, source_sha256=pins, command=command, qsim_model=str(qsim),
                   qsim_model_receipt_sha256=hashlib.sha256((qsim / "source-receipt.json").read_bytes()).hexdigest(),
                   qsim_compile_defines=model.get("compile_defines", model["gc_defines"]),
                   limitations="RTL fragment/command validation; not physical timing or FPGA-bitstream equivalence")
    (output / "verification.json").write_text(json.dumps(receipt, indent=2)+"\n")
    print((output / "run.log").read_text())

if __name__ == "__main__":
    main()
