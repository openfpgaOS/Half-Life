# qsim — Half-Life frame model

`qsim` boots a production openfpgaOS app ELF (the file copied to the SD card)
in an emulated Analogue Pocket and reports a per-frame pixel/depth hash, a
modelled CPU cycle estimate and a per-function profile. This directory holds
the version used for the Half-Life port's performance and pixel-exact work:
the openfpgaSDK simulator extended with the Pocket os30 environment, the
Half-Life GPU extensions and the measurement instrumentation.

It is a native x86 program. Cycle counts are model estimates (no GPU latency,
SD timing or shared-memory contention), not device frame rates.

## Provenance

| stage | what |
|---|---|
| base | `openfpgaSDK/tools/qsim` (commit `ff05201`): CPU core, os25 environment, GPU raster model, profiler; its `main.c` profiler also attributes ordinary call edges, not only the SDK's call kinds |
| Half-Life patches | the observation, Pocket service, os30, fragment/alpha/wide/offset/fetch, fast-texture, CRAM0 and Pocket-resource patches that `tools/build_qsim.py` used to apply by text replacement, applied once (`--indexed-fetch --fast-textures --pocket-resources`) and carried on as source |
| frame model | further work in an untracked openfpgaCore build tree (`build/hl-release/qsim`, last change 2026-12-03): kernel timer callback, gc co-design GPU, CPU timing-model updates, instrumentation (below) |

The files here are that tree, minus its run scripts (which named
machine-local paths) and minus the Half-Life model files the build installs
from the rest of this repository, plus the core-profile corrections below:

| built as | kept at |
|---|---|
| `pocket_test_support.c` | `tools/qsim_support.c` (scripted input, NV directory, test options) |
| `pocket_audio_stream.c` | `tools/qsim_audio_stream.c` |
| `pocket_mixer.c`, `pocket_mixer.h` | `tools/qsim_mixer.c`, `tools/qsim_mixer.h` (hardware mixer) |
| `pocket_async_file.c` | `tools/qsim_async_file.c` (async data-slot reads) |
| `qsim_os30.c` | `tools/qsim_os30.c` (os30 triangles and the Half-Life fragment unit, GPL-3.0-or-later) |
| `pocket_fragment.h`, `pocket_fog.h` | `src/halflife/renderer/gpu/` (GPL-3.0-or-later) |

Before those corrections the full-profile build compiled to the same code as
the binary behind the recorded performance measurements (sha256
`4f4552d4…b66f`). The corrections (2026-12-10) make `--core` report and
execute what the staged core does:

| | measured tree | now |
|---|---|---|
| `caps->hw_features` | `0x2617E75B` | derived from the core: `0x23136753` for core 0.9.7 (bits 3, 15, 18, 26 clear, bit 24 set) |
| `caps->cpu_freq_hz` | 100 MHz | the core's clock (95 MHz) |
| 0x48 span lists, 0x4C columns | executed | drained without writes when the core leaves them out |
| texture mirroring (control bits 28/29) | honoured | ignored under `GC_NO_MIRROR` |
| 0x4E with the surface's truecolor flag clear | dropped | drawn in RGB565 under `GC_TRUECOLOR_ONLY` |
| 0x4A sticky state | cleared by any 0x48/0x49/0x4C | cleared on the RTL's raw size ranges only |
| palette, translucency, Q29 attribute scaling | os25 defaults | off when the core leaves them out |
| geometry region 0x4B (raw-LOAD) | access fault | reads zero, writes drop (`EXCLUDE_OS30_RAW_LOAD`) |
| services 5, 14, 15, 57, 58, 77–80, 82–85, 88, 90, 91 | ignored or fatal | modelled after the kernel (ENV_SPEC.md §12) |

On the Half-Life executable the corrected model gives the same pixels, depth,
GPU pixel counts, command words, game states and audio as the measured one on
all nine harness scenes; only the two caps lines in the console and a few
thousand instructions per run (capability checks, timer-tick placement)
differ.

## Building

Do not run `make` here: `env.c` and `gpu.c` include the installed files above.

```
python3 tools/build_qsim.py --core build/halflife-core     # exact model of a staged core
python3 tools/build_qsim.py --alpha --wide --fast-textures      # an explicit feature set
```

The source models the complete Half-Life os30 profile. Narrower variants
remove what the selected core lacks; the edits are listed in the build's
`source-receipt.json` (`variant_edits`) and `variant.patch`:

| option | effect |
|---|---|
| `--core DIR` | read the core's macro list (`core_profile.py`) and model exactly that profile: caps word and clock as the core's `axi_periph_slave` reports them, the gc commands and the lean os30 decode; refuses a macro it cannot account for |
| `--os30` | os30 caps and triangle commands; without it the os25 caps and GPU_STATUS are restored |
| `--fragments`, `--alpha`, `--wide`, `--polygon-offset`, `--geometry-fetch`, `--indexed-fetch` | keep the `HLP_QSIM_*` macro and GPU_STATUS bit (12–17) of each extension; each implies the ones before it |
| `--fast-textures` | advertise the 16 MiB texture bank (caps bit 25 and its window); without it only the caps change and the bank code stays unused |
| `--pre-gc` | build without the gc co-design model (`GCDEFS=`) |
| `--pocket-resources` | accepted for old command lines; the CPU model always uses the retained core's cache and predictor sizes |

With `--core`, every macro of the core is accounted for (`build_qsim.py`):

* modelled: the Half-Life extensions, `INCLUDE_TEX_MEM`, the gc macros
  `GC_NO_FOG`, `GC_NO_DEPTH_BIAS`, `GC_ALPHA_GT_ONLY`, `GC_TEX_UPLOAD_CMD`
  (0x67, GPU_STATUS bit 18), `GC_LIGHTMAP_UNIT` (0x66, bit 19), `GC_NO_MIRROR`,
  `GC_TRUECOLOR_ONLY`, and the absence of `INCLUDE_COMPACT_SPAN`,
  `INCLUDE_COLUMN_LIST`, `INCLUDE_PALETTE`, `INCLUDE_TRANSLUC`,
  `INCLUDE_PARAM_SPAN_Q29` and `EXCLUDE_GPU_PARAM_SPAN_LIST` (compile defines
  `HLP_QSIM_GC_*` / `HLP_QSIM_CORE_NO_*`, set in `GCDEFS`);
* required, because the model implements exactly that subset: vertex
  triangles and direct colour, `INCLUDE_XFORM` without the matrix MAC,
  lighting and 0x4F (`EXCLUDE_GPU_XFORM_MAC`, `EXCLUDE_GPU_LIGHT`,
  `EXCLUDE_CLIP_TRI`), the CPU ring without command DMA, the geometry worker,
  `GC_NO_VERT_TRI_CI` (0x4B drains), `EXCLUDE_OS30_RAW_LOAD`, the hardware mixer;
* refused if present: 0x49/0x4D param triangles, the combiner, cut
  perspective or depth;
* timing or area only (os30.mk lists them as "same pixels"), or not
  observable through the model (UART, alias view, sysreg diagnostics).

The caps word is `HW_FEATURES_RESOLVED` evaluated with the parameters os30
`core_top.v` passes; the build stops if that RTL text changes until the rule
is reviewed. `src/halflife/tests/test_qsim_core.py` checks the rule against the value a
Pocket reports, and `src/halflife/tests/qsim_core_profile_test.c` (run by every `--core`
build) checks the drains, mirroring and RGB565-only draws.
`QSIM_GC_NO_UPLOAD_CMD=1` / `QSIM_GC_NO_LIGHTMAP=1` hide the two gc commands
at run time. `tools/test_gpu_rtl.py` compiles the model's `gpu.c` with the
same defines next to the staged core's RTL.

## What the model adds to the SDK simulator

Environment (ENV_SPEC.md §12): os30 caps, async data-slot reads, audio
streams, the hardware mixer, NV files, CRAM0 ownership, scripted pad input,
`clock_gettime64`, the services-table timer readers, and the kernel timer
callback (services 43/44) delivered as a 1 kHz machine timer interrupt.

GPU: the os30 triangle path, the Half-Life fragment/alpha/wide/offset/fetch
extensions, the fast texture bank, the gc commands and their checks.

CPU timing: shift latency, late store-data reads, CSR costs and the retained
Pocket cache/predictor sizes (`cache.c`, `qsim_model_default_params()`).
`QSIM_P` and `QSIM_DC` override model parameters.

## Command line

```
qsim <elf> --out <dir> [--app <profile>] [--data-dir <dir>] [options]
  --args "<argv>"            guest arguments after argv[0]
  --frames N                 stop after N presented frames
  --profile                  timing model and profile (est_cycles, profile.tsv)
  --ppm-every K [--ppm-start S]   screenshots
  --gpu-sched eager|lazy|drain    GPU schedule (the Half-Life harnesses use lazy)
  --mem flat|lint|strict     memory-coherency model (the harnesses use strict)
  --seed-mem SEED            deterministic fill of memory the device leaves uninitialized
  --max-insns N, --quiet, --verbose, --heap-size N, --file NAME=PATH, --end-on TEXT
Half-Life additions:
  --input-script FILE        scripted pad input        --nv-dir DIR     NV files
  --clock-quantum N          virtual-clock spin step   --mixdown 4|16   mixer mixdown divisor
  --ext                      frames_ext.csv (CPU, I/O and GPU counters per frame)
  --io-trace                 io_trace.txt (every storage read/write)
  --snap-every N, --snap-at LIST   profile snapshots (with --profile)
  --device-clock PERMILLE    wall clock follows modelled cycles at 100 MHz x PERMILLE/1000
```

Environment variables for experiments, all off by default: the timer
interrupt (`QSIM_TIMER_OFF`, `QSIM_TIMER_PERIOD`, `QSIM_TIMER_RAND`,
`QSIM_TIMER_COST`), a frame-locked clock (`QSIM_CLOCK_FRAME_LOCK`), command
capture for RTL replay (`QSIM_GPU_NOBP`, `QSIM_M1_RINGBIN`, `QSIM_M1_DUMP`,
`QSIM_GCAP`, `QSIM_GCAP_DIR`, `QSIM_GCAP_MODE`), diagnostics (`QSIM_GC_LMCK`,
`QSIM_GC_TRACEPIX`, `QSIM_GC_TRACEFRAMES`, `QSIM_GC_PIXDUMP_DIR`,
`QSIM_GC_POISON`, `QSIM_ZDUMP_FLIPS`, `QSIM_ZDUMP_OUT`, `QSIM_PCSNAP`) and
CPU-model variations (`QSIM_LATEALU`, `QSIM_NOSB`, `QSIM_IC_RANDOM`,
`QSIM_SDRAM_CDC`, `GPU_NO_TEX_CACHE`). `m1_ext.c` and `m23_ext.c` document
theirs in their headers.

Outputs: `frames.csv` (per flip: `insns`, `est_cycles`, `gpu_cmd_words`,
`gpu_pixels`, `hash_px`, `hash_z`, …), `summary.json`, `console.log`,
`profile.tsv`/`profile_calls.tsv` (`--profile`), `ppm/`, and the model's
`m1_frames.csv`, `m1_ring.csv`, `m1_stage.csv`, `m1_summary.txt`,
`m23_frames.csv`. `hash_px` and `hash_z` compare across ELFs; command hashes
embed addresses and compare only runs of the same ELF.

The Makefile's `cpu-test` and `gputest` targets and its `run.sh`/`gate.sh`
comment refer to SDK files that are not part of this copy.

## Limits

* Kernel services, ecalls and DMA cost no modelled cycles.
* The GPU is functional: no GPU, SD or SDRAM-contention latency is modelled.
* Several CPU latencies are estimates; `cache.c` records each parameter's source.
* A difference in `est_cycles` below about 0.6% can be code placement.

ENV_SPEC.md describes the emulated environment: §1–§11 are the SDK's os25
specification, and §12 lists what this model adds or changes.
