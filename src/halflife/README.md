# Half-Life port internals

A native RV32 port of [Xash3D FWGS](https://github.com/FWGS/xash3d-fwgs) and
[hlsdk-portable](https://github.com/FWGS/hlsdk-portable) to openfpgaOS. The
engine, client and server link into one static RV32IMAFC/ILP32F application
that runs on the SDK's unmodified os30 runtime (`runtime/pocket`, SDK 1.2.0).
Since SDK 0.9.10, the standard os30 image is the Half-Life GPU profile, so
the port builds no FPGA of its own. `src/halflife/vendor/sdk-runtime.json`
records the exact runtime and core it ships with.

The user-facing README is [`../../README.md`](../../README.md). This file
describes how the port is put together, how to build and check it, and which
switches exist for comparisons.

## Layout

| Path | Contents |
| --- | --- |
| `Makefile`, `port.mk`, `modules.mk` | SDK custom-core Makefile (from `scripts/new.sh`), source lists and options, static module rules |
| `validation.mk` | Tests, simulator runs, RTL checks and packaging, reached through the per-game Makefile |
| `platform/` | Pocket glue: input, audio stream, PAK reader, math kernels, pose memos |
| `xash/` | Engine-side replacements and overlays: storage, video, sound, prefetch, server scheduling |
| `renderer/` | Mini-GL adapter (`renderer/gpu/of_gl1.c`) and the GPU command emitter (`of_emit_q2.c`, the only unit that includes `of_gpu.h`) |
| `fs/` | Virtual filesystem over data slots and the save banks |
| `game/` | Static module table for the client and server libraries |
| `tests/` | Host, RV32 and RTL tests, and scripted gameplay inputs (`tests/gameplay/`) |
| `tools/qsim/` | The frame-accurate simulator model used for gameplay and pixel checks |
| `vendor/` | Upstream checkouts (fetched, not tracked), dlmalloc, and the provenance receipts |
| `diagnostic/` | Early platform test (color bars, tone, file service), kept as a smoke test |

Python under `tools/` prepares upstream source lists, overlays and symbol
namespaces; Make and the SDK compile and link them. Objects live in
`.obj/halflife-{gpu,soft}` and `build/{hlsdk,xash-gpu,xash}/obj`.

## Build and run

Prerequisites: Python 3, GNU Make, a host C compiler, and the SDK toolchain
container or `riscv64-elf-gcc`/`g++` with `libsupc++`. The SDK supplies musl.
To build without the container, set `USE_SDK_CONTAINER=0`.

```sh
make -C src/halflife fetch                                # clone Xash3D FWGS and hlsdk-portable
make -C src/halflife prepare-data VALVE=/path/to/valve    # build/game-data/hlvalve.pak
make build   CORE=halflife                                # ELF and SD tree in build/pocket/halflife
make copy    CORE=halflife SDCARD=/path/to/card           # copy changed files, keep saves
make test    CORE=halflife                                # host, RV32 and simulator tests
make -C src/halflife gpu-qualify                          # gameplay sweep and RTL tests
make package CORE=halflife                                # release ZIP in releases/pocket/
```

`prepare-data` merges the retail PAKs and loose files of your own `valve`
folder into one archive. It normalizes names, checks bounds and required
files, and leaves out desktop binaries, configs, saves and addons. Your
installation is not changed. `make copy` finds a single mounted Pocket card
when `SDCARD` is omitted. It compares contents, copies only changed files with
readback, and never touches saves or other cores. For a read-only comparison,
run `python3 tools/deploy_pocket.py --sd /path/to/card --dry-run`.

`make package` refuses to build a ZIP unless a passing gameplay sweep exists
for the exact ELF, on a simulator of exactly the shipped core profile, and the
RTL tests ran on that profile's sources. The ZIP contains no Valve data and no
local paths. It includes the engine source (`Source/halflife-engine-source.zip`),
the licenses and the verification receipts.

`RENDERER=soft` builds the older CPU span renderer (`make -C src/halflife game`).
It is kept for comparisons only.

## Runtime options

`ARGS=` in `Assets/halflife/common/halflife.ini` is passed to the engine
command line. It accepts engine commands such as `+map c1a0` as well as these
switches:

| Switch | Effect |
| --- | --- |
| `-pocket-realtime-look` | A held D-pad direction or stick turns by the full frame time; new presses keep the 100 ms limit |
| `-pocket-early-flip` | Notify the OS of a finished GPU flip at main-loop boundaries, before the next draw |
| `-pocket-fixed60` | Request the fixed 60.02 Hz raster instead of automatic refresh |
| `+gl_pocket_profile 1` | Performance readout (`3` shows frame pacing instead) |
| `+con_notifytime 3` | Show engine log lines |

The readout shows `FPS` and `FRAME` (wall time) and `WAIT` (CPU time waiting
for GPU commands and presentation buffers). It also shows `SW`, the software
triangles per frame, and `T`, the physics ticks per frame. The `GPU`, `W`
and `P` digits show which hardware paths the probes enabled.

Most optimizations are console variables whose other value restores the
upstream behavior. This allows comparisons in the same build:

- **Rendering:**
  - `gl_pocket_gpu`, `gl_pocket_lightmaps`, `gl_pocket_litcache`, `gl_pocket_fragment`
  - `gl_pocket_skinning`, `gl_pocket_lod`, `gl_pocket_weapon`, `gl_pocket_watermesh`
  - `gl_pocket_clear`, `r_pocket_occlude`, `r_pocket_debris`, `r_pocket_nearlight`
- **Simulation:**
  - `sv_pocket_maxticks` (default 3), `sv_pocket_bigtick`, `sv_pocket_movesplit`, `sv_pocket_plan`
  - `sv_pocket_spread`, `sv_pocket_aimskip`, `cl_pocket_nopredict`, `cl_pocket_idealpitch`
  - `cl_pocket_rigid`, `cl_pocket_animlod`
- **Assets and audio:** `cl_pocket_async_assets`, `s_pocket_voices`, `s_pocket_hardware`, `s_pocket_speech`

The default is `sv_fps 0`, one physics step per rendered frame of up to
`sv_pocket_maxticks` × 40 ms. `sv_fps 25` restores the fixed step.

## Renderer

Xash's GL renderer runs on a small GL 1 adapter derived from the Quake II
port. It draws straight into an RGB565 framebuffer with a shared 16-bit depth
buffer. The size is 320×240 by default; 512×480 and 640×480 are in the video
options (`vid_setmode 0`, `1` or `2`) and change at once. 512×480 needs OS 1.1.2
or newer.

**Done by the os30 GPU:**
- World, model, sprite and HUD geometry: matrix transform, projection, indexed
  vertex reuse and triangle setup.
- Perspective texturing, vertex color, depth test and write.
- Lightmap multiply, fog, additive and alpha blending.
- Rigid character skinning.

**Done by the CPU:**
- Clipped or precision-sensitive geometry. Its triangles still go to the GPU
  for setup and rasterization.
- Animation poses, lighting, BSP visibility, physics and game logic.

Capability bits and pixel probes gate every hardware path, and each one has an
ordered CPU fallback. Textures are filtered bilinearly by the os30 GPU
("Texture filtering" in the video options); uploaded mip levels are not used.

GPU commands are batched per frame. Frame submission queues a flip and returns
to simulation and audio; the next framebuffer use waits on the previous fence.
Texture updates are copy-on-write while queued work still reads the old image,
and retired images are freed after their fence. Cached BSP geometry and
indexed studio meshes avoid resending vertices. The static world lighting
cache borrows the save/BSP workspace between loads.

## Audio

The engine mixes at 44.1 kHz into a stereo stream voice that the hardware
resamples to 48 kHz, using the exact 147/160 ratio. Compatible sound effects
and mono speech play on their own hardware mixer voices from the mixer's
immutable-PCM cache. Unsupported sounds and multi-word sentences stay on the
CPU mixer. WAV and MP3 are supported; Ogg, network voice and video playback
are left out. Loading in the background keeps the stream fed through the
file idle hook.

## Memory

The application range is `0x10400000..0x13a00000`, 54 MiB. The static image
takes about 11.5 MiB, which leaves about 42.5 MiB for allocations.

The engine, renderer, BSP, game modules, menu and temporary files use separate
dlmalloc arenas backed by one shared page pool. The pool is mapped once and
takes the whole heap except 640 KiB for musl. Small arena segments fill it from
the bottom; map arrays, textures and staging buffers fill it from the top.
Per-level memory is released before the next BSP loads. The gameplay sweep
loads every campaign map in one session to keep this honest.

Rarely used code is compiled with `-Os`; the list is `cold_units.txt`, and a
file should be added only after profiling it. `hot_order.txt` and
`tools/link_order.py` order the hot code and pin `.rodata`/`.data` just below
the 16 KiB-aligned `.bss`, so that code size changes don't move data across
D-cache sets. As a result the image grows in 16 KiB steps. After any large
change, check `remaining_app_memory`, which `tools/check_elf.py` reports for
every ELF it builds.

## Saves

Two alternating banks in slots 10–14 and 15–19 hold compressed configuration,
saves and thumbnails, each with a checksum and generation counter. A damaged
or incomplete new bank leaves the previous checkpoint intact. Each compressed
checkpoint must fit in 1.25 MiB minus its header. A sizing pass rejects
oversized snapshots before either bank changes.

The game keeps one older autosave (`autosave01`) and no older quicksave. When
a checkpoint does not fit, the oldest automatic save or quicksave is removed
and the write is retried; saves the player made are never removed. Autosaves
are compressed and written in about 10 ms slices per frame. Player saves, Quit
and level changes write at once.

The ten `halflife_*.sav` files are storage chunks, not desktop saves, and
packages never contain them. The saves avoid datatable entries 0–9, which the
Pocket can drop at exit.

## Validation

`make test` runs the host tests (ASan/UBSan filesystem and platform code, math
kernels, mixer, tools) and the RV32 unit tests. The release gate is
`make -C src/halflife gpu-qualify`, which runs these:

- **`gpu-sweep`:** the real ELF and your game data on
  `build/qsim-gpu`, a simulator built from the shipped os30 profile
  (`build/sdk-os30-core`, staged read-only from openfpgaCore). It covers New
  Game through the real menu; movement, combat, weapons and reload; quicksave,
  quickload and a CPU restart; the tram intro across level boundaries; and
  inventory across all ten On A Rail maps. It also covers saves in `c2a5e`
  and `c4a3`, and spawns every campaign and training map in the real memory
  range. The results go to `build/gpu-gameplay/verification.json`.
- **`gpu-rtl`:** triangle and geometry RTL of the same core, compared with the
  simulator model. `gpu-fragment-rtl` adds the fragment, alpha and blend
  arithmetic.

Other checks:

```sh
make -C src/halflife boot-test       # menu presentation, visible loading errors
make -C src/halflife hlsdk-test      # client/server export ABI in RV32
make -C src/halflife engine-test     # menu and audio boot without game data
python3 tools/measure_cpu_workloads.py --help   # CPU time of scripted scenes
python3 tools/benchmark_renderer.py --help      # per-map CPU cost and image diffs
```

Simulator cycle counts exclude GPU latency, SDRAM contention and SD timing, so
they rank changes but do not predict Pocket frame rates. Physical timing, the
display and a full campaign playthrough are outside these tests.

## Sources and licenses

| Source | Commit |
| --- | --- |
| [Xash3D FWGS](https://github.com/FWGS/xash3d-fwgs) | `00d9514ca6f3b5085e85dd6d78e81ffe590a9740` |
| [hlsdk-portable](https://github.com/FWGS/hlsdk-portable) | `6c168fc79d95c8ffb934fa37aaafbbd424e03c1a` |
| HLSDK FreeVGUI | `73bfb4659f3d9eb28b79e5b26baea8c6b888d5eb` |

`make -C src/halflife fetch` clones them; checkouts you supply are left alone.
Platform patches are generated overlays, and the build receipts record each
submodule commit, its dirty state and the hash of every compiler input. The
SDK files are taken unchanged from openfpgaSDK. `tools/bootstrap.py --record`
checks them and writes `src/halflife/vendor/reference.json`.

Xash3D FWGS is GPL-3.0, and hlsdk-portable is under the Half-Life SDK license.
The SDK and runtime are Apache-2.0. See `NOTICE` and `LICENSES/`.
