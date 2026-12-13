# Half-Life for Analogue Pocket

A native RV32 port of Xash3D FWGS and Half-Life's client/server, using the
openfpgaOS design from `../Quake2` and the locally copied `../openfpgaSDK`.
The gameplay tests run the actual Pocket
executable with licensed Half-Life maps, models and sounds. This is a development
core: the user has run earlier builds on a Pocket, but this optimized build's
physical performance is not measured. The normal SDK build selects the native
GPU renderer, offloading geometry and pixel shading to the Half-Life FPGA.
The span renderer remains available for comparisons with `make -C src/halflife game`.
Simulator throughput is not device FPS.

`make -C src/halflife gpu` builds the native polygon renderer in
`build/halflife-gpu.elf`. It offloads substantially more geometry and raster work,
and queues presentation asynchronously. Physical Pocket FPS remains unmeasured.
See the native GPU section below for the implementation,
validation commands and limits.

## Build and run

Prerequisites: Python 3, GNU Make, a native C compiler, and the SDK toolchain
container (the upstream default), or `riscv64-elf-gcc`/`g++` with matching C++
headers and `libsupc++`. A core rebuild also needs Quartus 25.1 and bass.
The SDK supplies musl; the game does not link newlib or libstdc++.

```sh
# Native tools, for a machine without an accessible container daemon:
export USE_QUARTUS_CONTAINER=0 USE_SDK_CONTAINER=0
make -C src/halflife/fpga            # stage src/halflife/vendor/core-pin.json, fit, timing, assembly (no firmware build)
make -C src/halflife/fpga publish    # only after timing closes: FPGA + pinned SDK kernel into runtime/
make clean CORE=halflife
make -C src/halflife prepare-data VALVE="/path/to/Half-Life/valve"
make build CORE=halflife  # sdk.mk -> app.elf -> SDK image.sh -> build/pocket/halflife
make -C src/halflife boot-test       # both renderers: menu presentation and visible loading errors
make -C src/halflife gpu-fragment-sweep  # gameplay and every packed campaign/training map
make -C src/halflife gpu-fragment-stage  # qualified archive and SD tree with local game data
make copy SDCARD=/path/to/card  # install and verify readback; preserve saves
make -C src/halflife doctor          # checks exact executable and game-data verification hashes
```

The repository's `Makefile` is copied **unchanged** from `../openfpgaSDK/Makefile`.
It discovers Half-Life and dispatches `make build`, `make clean CORE=halflife`,
`make copy`, `make test` and `make package` to `src/halflife/Makefile`.
That per-game Makefile comes from the SDK's `scripts/new.sh` custom-core template
and includes the unmodified `src/sdk/sdk.mk`, as Quake2 does. `port.mk` contains
Half-Life's source lists and options; `modules.mk` adds the static module rules.
The SDK root's `make core` scaffolds a new application; rebuilding Half-Life's
FPGA uses `make -C src/halflife/fpga`. Extra diagnostics and qualification targets
live in `src/halflife/validation.mk`, invoked through the per-game Makefile.
The client/server/engine DLL namespaces require intermediate relocatable objects;
their generated Makefiles also include `sdk.mk`. Python prepares upstream source
lists, overlays and symbol namespaces; Make and the SDK compile and link them.
Objects live in `.obj/halflife-{gpu,soft}` and `build/{hlsdk,xash-gpu,xash}/obj`.
The SDK's compiler stamps prevent mixing host and container objects.

The FPGA core is the standard os30 of openfpgaCore 0.9.7, the image SDK 0.9.10
ships as `os30.rbf_r`: since that release, plain os30 is the Half-Life profile at
the 95 MHz Pocket clock (seed 36). It is built from one pinned source,
`src/halflife/vendor/core-pin.json`: an openfpgaCore commit (exported with `git archive`) and
SHA-256 pins for the generated inputs git does not track (the os30 CPU netlist
and the boot ROM `firmware.mif`) and for the SDK kernel (`os.bin`, `loader.bin`,
read from the pinned SDK commit) that boot ROM was linked with. The profile is
plain `make build VARIANT=os30` in the staged tree; the core keeps the pinned
`firmware.mif` (`KEEP_FIRMWARE_MIF=1`) and never rebuilds firmware, so the
bitstream always pairs with the pinned kernel. `src/halflife/vendor/sdk-publish.json` records
the published runtime pair; it changes only when `publish` replaces FPGA and
kernel together. The SDK headers and `sdk.mk` in `src/sdk` are synced from
openfpgaSDK and are independent of that pair.

### Native GPU renderer

The native renderer uses Xash's GL renderer with a local mini-GL adapter derived from
the Quake II Pocket port. The SDK runtime is published as a matched set. An isolated
FPGA fragment extension has passed fit and static timing at 85 MHz, as described
below; physical Pocket testing remains outstanding.
It renders directly to 320x240 RGB565 with a shared 16-bit depth buffer, avoiding
the span renderer's final packed-color conversion.

| Work | Native renderer on the extended Half-Life bitstream |
| --- | --- |
| World, mesh, sprite and HUD geometry | GPU matrix transform, projection, indexed vertex reuse, winding and triangle setup when representable by the fixed-point worker |
| Clipped or precision-sensitive geometry | CPU clipping/transform, then GPU triangle setup and rasterization |
| Opaque and binary-mask textures | GPU perspective sampling, vertex-color modulation, coverage and depth test/write |
| Constant-alpha translucency | GPU source-over blending where supported |
| Static world lighting | Optional bounded cache of prelit face textures, drawn in one GPU pass |
| Other opaque and masked lightmaps | GPU texture sampling, depth comparison and RGB565 multiplication |
| Fog, additive blending, partial texture alpha | GPU fragment pipeline; unsupported states retain ordered CPU fallbacks |
| Rigid character skinning | GPU bone transforms and immutable local vertices on the indexed-fetch core, within clipping/precision limits |
| Animation poses, lighting, BSP visibility, physics and game logic | CPU; unsupported skinning retains its CPU path |

Cached BSP geometry and indexed studio meshes avoid rebuilding/transmitting the
same vertex for every triangle. Texture updates use copy-on-write storage while
queued work still reads the old image. Retired images are freed after the fence.
GPU commands are published in batches; frame submission queues a flip and returns
to client/server simulation and audio. Frame-start clears are deferred until the
first draw/read, allowing view and visibility preparation to overlap too. The
next actual framebuffer use acquires the prior fence. CPU framebuffer fallbacks and texture-memory domain changes
retain the necessary waits. Opaque draws do not read the destination color.

Capability bits and separate RGB565/geometry pixel probes gate the hardware paths.
One translation unit owns the SDK's command ring. Cache-line-aligned uploads,
explicit cache maintenance and shared GPU/CPU depth protect mixed rendering.
The lighting cache borrows the reserved save/BSP workspace between loads. Up to
2 MiB of that workspace can hold level data while preserving contiguous save
capacity; unloading the level recovers the full BSP workspace.
Required workspace allocations retire GPU readers and evict that cache before
reusing its contiguous memory. Writable save pages and checkpoint compression
reuse the engine's memory regions. Required allocations can borrow free blocks
from other persistent pools under pressure; resettable caches never lend live
blocks. Cache misses defer new baking while retired images await the next frame
fence and retain existing entries. The normal rendering passes draw each missed
surface immediately. Model scratch grows for the current submodel and is reused between
meshes, instead of reserving desktop-sized arrays permanently. Level changes
release geometry caches and retired textures before reading the next BSP.
The static native build also omits the unused 128-byte desktop extension tail
from each BSP surface record; all active fields and texture detail are retained.

This is a limited GL backend: base textures are preserved at native resolution,
but sampling is nearest and uploaded mip levels are not used. Desktop extensions
are not advertised. Unsupported GL entry points fail explicitly instead of
pretending to draw. Physical Pocket speed and visual correctness still require
testing; a simulator run is not a campaign playthrough.
On older bitstreams without the fragment extension, fog remains a CPU operation. Its exponential factor uses the hardware single-
precision FPU instead of per-pixel software double arithmetic; two million
reference samples bound the factor error below 2e-7 and channel rounding to
one RGB565 step before subsequent blending.

```sh
make -C src/halflife gpu                         # also: make -C src/halflife elf
make -C src/halflife gpu-sweep                   # gameplay plus every packed campaign/training map
python3 tools/test_gpu_rtl.py --triangles
python3 tools/test_gpu_rtl.py --geometry
python3 tools/benchmark_renderer.py --renderer gpu \
  --elf build/halflife-gpu.elf --baseline build/halflife-performance-final.elf \
  --qsim build/qsim-gpu/qsim --out build/gpu-benchmark
make -C src/halflife gpu-package                 # separate build/halflife-gpu-pocket.zip
```

The benchmark fixes the game step to 25 ms and aligns samples by engine frame,
so driver timer reads and initial display flips cannot change the workload.
It compares the native renderer with GPU geometry disabled and, optionally, the
existing span renderer. Instruction counts and modeled CPU cycles exclude GPU
execution time and memory contention; they are not hardware FPS. Diagnostic
cvars are `gl_pocket_gpu`, `ofgl_geometry`, `gl_pocket_lightmaps` and
`gl_pocket_litcache`. Disabling a cache or offload retains its drawing fallback.

The hardware performance readout and the engine's log lines are off by default.
Add `+gl_pocket_profile 1` (readout) or `+con_notifytime 3` (log lines) to
`ARGS=` in `Assets/halflife/common/halflife.ini` to show them.
`FPS` and `FRAME` use elapsed wall time; `WAIT` is CPU time spent waiting for GPU
commands and presentation buffers, not total GPU execution time. `SW` counts
software-rasterized triangles per frame. The four `GPU` digits indicate RGB
triangles, geometry, fragment operations and alpha-plane support, respectively;
the extended core should show `GPU 1111 W1`, where `W1` confirms the wide-coordinate
geometry probe passed. The new polygon-offset core also shows `P1`; older
bitstreams show `P0` and retain the CPU offset path. Deterministic
simulator comparisons keep the readout off because qsim advances its synthetic
clock on timer reads; a separate New Game regression uses the shipping defaults.

`0.4.28-dev` specializes the collision narrow-phase traversal for the two BSP
node formats. It retains the original trace order, plane math, terminal and
error behavior. A validated last-pose hint avoids rescanning the complete pose
table on repeated model draws. Large cached checkpoint records now retain a
compressed-data CRC, allowing unchanged records to combine their checksums
instead of hashing the same bytes again. Small records retain direct hashing;
the save format and interrupted-write recovery are unchanged.

The performance display also shows an approximate five-second
P95 frame-time upper bound (16 ms bins) and maximum; `>=496ms` is an open-ended
last bin. `gl_pocket_profile 2` enables additional counters. `WORLD H/M/E/P`
shows hits, misses, evictions and allocation pressure per frame. `SKIN R`
counts rejection categories: disabled/state, precision/bounds, geometry,
pose capacity, and matrix range. `SKIN V GPU/LATE` counts vertices sent to
GPU skinning and vertices later posed on the CPU after an attempted GPU path;
it does not include models rejected before GPU skinning. `AUDIO R/L/C/D`
counts transitions to software for rate/range, hardware voice limit,
unsupported speech/sample cache, and device allocation in the latest window.
Counters do not model GPU execution time and detailed counters are disabled by
default. `s_pocket_voices` now defaults to 16 hardware voices (it was 8):
software mixing work grows with frame time, so slow frames paid for it
twice. Startup applies 16 after `config.cfg`, so an archived 8 from an older
build does not stick; to compare, add for example
`+gl_pocket_profile 2 +s_pocket_voices 8` to `ARGS=` in
`Assets/halflife/common/halflife.ini`, and restore `ARGS=` after the comparison.
These diagnostics cover only work that reaches their hooks.

Use `+gl_pocket_profile 3` in `ARGS=` to check frame pacing. Three rows replace
the world and skin counters. Every half second or so, compare `FPS` (render
loop completions, including empty frames) with the following observations.

- `PRES` gives OS-reported presentations per second. `REP 18/30` estimates that
  18 of 30 refreshes repeated the previous image. Repeats are expected when
  the display refreshes faster than the renderer.
- `OS LAT` gives the mean time from starting a GPU flip submission to the
  recorded presentation of that buffer. `N` counts matching samples. `GAP`
  gives the largest interval between consecutive observed presentation
  timestamps in the window. Late firmware accounting can shift these times.
  A dash means no usable measurement. qsim has no physical scanout clock.
- `Q`, `ACQ` and `SWAP` give average CPU microseconds per render-loop frame
  inside the queue drain, next-buffer acquisition and previous-swap wait,
  respectively. Other GPU waits can also contribute to `WAIT`. With
  `-pocket-early-flip`, `E` counts successful early acquisitions in this
  window and `ACQ` includes their service time.

Use the same scene for comparisons. The overlay itself adds drawing and
timer reads. Restore `+gl_pocket_profile 0` to disable it.

The first readout line ends with `T`, the server physics ticks per rendered
frame. With `sv_fps 25` a slow frame used to run up to seven ticks to catch
up, which made the next frame slower still; `sv_pocket_maxticks` (default 3,
`0` restores full catch-up) caps that. At 10 FPS or better the cap never
binds; below that the game runs slower than real time instead of spending
the frame on physics.

Reads during play run in the background since 2026-12-03. Eleven scripted scenes
(ten with shooting, and the cascade) had 102 blocking SD reads during play; now
none. The causes were: `S_RegisterSound` loading a sound before the deferred
start could hold it; `SND_GetChannelTimeLeft` reading every remaining word of an
announcement to compare times; the first use of a decal (`pocket_deferred_decal.inc`
places it when its picture has arrived, 1-3 frames later); and animation groups,
which no map warmed since the page pool grew to 42 MiB, because the free-memory
test still kept everything above 32 MiB free. The sounds of the held weapon are
read ahead while it is carried. `cl_pocket_async_assets 0` restores demand reads.
Level loads and saves still block.

To compare presentation timing on the Pocket LCD, add one of these switches
to `ARGS=` in `Assets/halflife/common/halflife.ini` and restart the game.
Remove both for the original behavior.

- `-pocket-early-flip` checks for the last GPU flip at main-loop boundaries.
  Once its fence completes, the game can notify the OS before the next draw.
  The draw still drains the queue and owns all resource retirement.
- `-pocket-fixed60` requests the fixed 60.02 Hz raster for comparison with
  automatic refresh. External displays can already use fixed timing.

Since 2026-12-03 the default is `sv_fps 0`: one physics step per rendered frame,
as long as the frame and at most `sv_pocket_maxticks` x 40 ms. The fixed 40 ms
step ran zero, one or two times per frame. The camera comes from the local
server, so it stood still in about 10 % of the frames below 40 ms and then
jumped; trams and doors did so at other frame times too. `sv_fps 25` in `ARGS=`
brings the old step back. The cost is 0-3 % more instructions per frame.

Four simulation trade-offs are on by default (`tools/simulation_overlay.py`);
each is a console variable registered at startup, and the value in brackets
restores the previous behaviour exactly:

- `sv_pocket_bigtick 1` [`0`]: the server ticks due in a frame (up to
  `sv_pocket_maxticks`) run as one physics step of 40, 80 or 120 ms. Game time
  advances exactly as before; entities move, think and relink once per frame,
  so NPCs think once per rendered frame below 10 FPS and thrown objects are
  integrated in longer steps. `T` on the readout then shows 1.
- `sv_pocket_movesplit 100` [`50`]: a player command longer than this many
  milliseconds is halved (repeatedly). At 7-9 FPS the player moves in two
  ~65 ms steps instead of four; stopping and acceleration are a little
  snappier.
- `cl_pocket_nopredict 1` [`0`]: in single player the client does not run the
  player move a second time. The local server answers within the same frame,
  so the view uses the same position as before; step and fall sounds come
  from the server.
- `cl_pocket_idealpitch 0` [`1`]: skips the six floor probes for the slope
  pitch, which the bundled client library never reads.

`0.4.27-dev` fixes a CPU trap immediately after saving. Closing the last
nonvolatile descriptor returns the entire CRAM0 chip to the bridge; the old
prefetch cache still advertised its completed staging ranges as CPU-readable.
Checkpoint reads and writes now drain outstanding DMA and invalidate those
staging entries before opening a save slot, including error paths. Completed
CPU cache data and queued lookahead survive, and partial warm jobs resume within
the existing copy budget. No FPGA or SDK runtime change is required.
The simulator now models this ownership change. The previous ELF reproduces
the device's exact `memcpy` load fault at `0x30510004`, called from
`hlp_vfs_prefetch_tick`. `tools/test_save_prefetch.py` checks repeated saves,
the user's checkpoint, and restart/load with immediate and delayed transfers.
The native filesystem test also protects CRAM staging after read-only restore
and failed saves. Qualification is recorded in `build/save-prefetch/verification.json`;
physical Pocket testing of this fix remains outstanding.

`0.4.26-dev` addresses waits that were hidden by the previous synchronous-read
counter. Starting a late sound now checks whether its complete first sample
is readable without waiting. If not, a bounded queue holds the sound while
simulation and rendering continue. This includes late ambient/HEV announcements.
At a sentence boundary, a second bounded queue holds the finished word until
the next word is ready, preserving its cursor and the unplayed words. The queue owns the sound name and position,
handles channel stop/volume/pitch/replacement messages, and is cleared when
sound stops or the level changes. Cached sounds keep the immediate path.
An uncached voice can begin a few frames later, with mouth animation following
actual playback. This changes audio timing instead of freezing the whole frame.
The queues hold at most 16 starts and 16 waiting word boundaries. Unsupported assets, a full queue, or 60
unsuccessful frame retries retain the original loading/error path. Restored
audio retains its original path.

The DMA scheduler copies completed staging data out within the existing
16 KiB/frame budget before starting another transfer that locks all of CRAM0.
Transient SDK BUSY responses leave requests queued for a later tick; genuine
I/O errors still abandon speculation. No new asset-data buffer is added.
`SD` reports CPU-blocked I/O time; `R` and `W` count foreground bytes. The
additional `SD MAX` line shows the worst frame in the reporting window,
`DMA` shows average consumer wait time, and `BG` counts completed background
read bytes separately. Background traffic alone does not imply a stalled frame.

Qualification is recorded in `build/perf-sd-waits/verification.json`. The SD
probe now observes entry into the guest wait loop and updates its instruction
clock at service hooks, so tight polling loops cannot hide until the next CPU
batch. Delayed transfers are an ordering stress test, not a model of physical
SD timing or proof of Pocket FPS. Required asset cache misses, restored audio, loads, saves and error fallbacks
can still block.

`0.4.25-dev` adds bounded raw-byte lookahead for all five ordinary bullet-hole
decals, all three player shell-casing sounds, and `spserver.cfg`. The first
active frames queue one range at a time when the asynchronous bridge is idle.
The locally supplied retail assets total 29,304 bytes. They reuse one existing
32 KiB archive-cache page rather than occupying reclaimable heap holes; later
sound allocations therefore cannot discard them before first use. Up to nine
ranges share that page. The total archive cache is reduced from 128 to 96 KiB
to preserve heap headroom for GPU geometry caches on large maps. Two pages
remain available for ordinary archive reads, and all three become available
again after consumption or reset.
The overall 256 KiB raw-asset cap and 16 KiB per-frame copy limit are unchanged.
PACK and nested WAD hints follow the winning search path, validate the byte
range, and leave file cursors, sound registration, texture IDs, RNG and command
execution untouched. Missing, oversized, compressed and loose-file resources
keep the normal demand path. Level changes and disabling async assets clear
the common lookahead; heap reclamation still frees transient speculative data.

The targeted replay windows now make zero synchronous gameplay reads instead
of four in `0.4.24-dev`: one bullet decal, two archive pages for a shell sound,
and one delayed configuration read. These are whole replay-window counts, not
per-frame rates. Qualification is recorded in
`build/perf-common-assets/verification.json`. Unexpected resources, transfers
that have not completed, loading and saves can still wait; this does not claim
zero SD stalls throughout the campaign or a measured hardware FPS gain.

`0.4.24-dev` extends asynchronous SD lookahead to the first words of server
sentences and ordinary server sounds. Reads start after sound selection, while
simulation and message processing continue. The existing next-word lookahead
remains, and animation groups skipped by the startup budget get a finite,
low-priority background queue. Asset resolution uses the winning Xash PACK
entry, preserving loose-file overrides and normal missing-file behavior.

Four staging ranges share the entire CRAM0 chip. A demand read must wait before
accessing any staging range while DMA owns that chip. The new cache instead
assembles completed bytes in ordinary CPU memory, allowing cached reads during
another transfer. It borrows at most 256 KiB from existing free CPU-arena
chunks, copies at most 16 KiB per frame, and releases copies after consumption,
before required CPU arenas grow, under memory pressure, and at map changes.
This prevents speculation from forcing persistent heap growth during a chapter.
Failed or rejected speculative
reads are abandoned; they cannot create a retry loop. Saves drain active DMA
before using the same file bridge. GPU textures remain in separate CRAM1.

`cl_pocket_async_assets 0` at the game console disables the new early hints and
CPU cache while retaining the older speech lookahead. For startup, use
`-pocket-async-assets 0`; it sets the default before engine initialization
without allocating an early cvar into the tightly packed startup heap.
No game clock, audio cursor, sfx
registration, or VOX cache-ownership flags change. Unexpected required misses,
assets outside the bounded lookahead, requests arriving before DMA completion,
level loading and save writes can still block. WAV decoding, model parsing and texture uploads still run through their
existing consumers; this is cooperative read-ahead, not a threaded engine.

Native tests protect the entire staging area during delayed DMA, check cached
reads without polling, enforce copy/memory limits, and exercise failed reads,
descriptor reuse, shutdown and reclamation. Sentence hints are compared with
the actual playback parser, including the locally supplied retail sentences.
`tools/build_async_probe.py` adds read tracing and an optional completion delay
to a private simulator copy. That delay is measured in guest instructions and
does not represent physical SD timing. The shipped SDK Makefiles and FPGA are
unchanged. Verification is recorded in
`build/perf-async-assets/verification.json`.

Against `0.4.23-dev`, the intro, combat, reception and industrial replay windows
make 4 synchronous gameplay reads instead of 27. Client effects, decals and a
delayed configuration read account for the remaining reads. All eleven full/prefix replay
pairs preserve RGB/depth hashes, GPU command/pixel counts, sampled game states
and streamed PCM hashes. CPU-model overhead is 0.32–1.19%; the expected benefit
is reduced SD waiting, which this model does not time. Delayed-completion runs
preserve the same output, and disabling the option restores the older read
pattern. Physical Pocket gains still require measurement.

`0.4.23-dev` replaces four repeated-work paths while keeping the 25 Hz game clock:

- Actor/grounded box queries use ordered membership bitsets and live bounds.
  General box queries use a bounded refitted BVH. Query ordering, free slots,
  flag changes, capacity limits and the original scan fallback are preserved.
- Physics uses an ordered minimum-deadline tree. Moving entities remain active;
  inert `MOVETYPE_NONE` entities are visited when their think timer is due.
  Stores update the index before the next iterator step, so a callback can
  wake, remove or reschedule another entity in the same tick. Forced retouch,
  custom physics, restore and oversized pools retain the original traversal.
- Single-player loopback packets carry immutable typed entity patches instead
  of encoding and decoding each field as a network bitstream. Original delta
  comparisons, custom encoders, quantization, baseline selection, packet merge
  and interpolation remain live. Pending readers own their storage. Startup,
  recording, playback, unsupported layouts and unavailable memory use the wire
  path; startup packets must stay portable for a later demo recording.
  Byte-identical entity and weapon states skip the field-mask callback, the
  visible list is built in the packet ring slots it will occupy, and an
  already ordered list is not sorted again.
- The two per-frame scans over every edict (packet visibility and the
  muzzle-flash/no-interpolation flag clear) skip edicts whose `effects` and
  `modelindex` already decide the outcome: no model or `EF_NODRAW` on a
  non-client, and no flag to clear. One byte per edict caches that fact;
  generated write barriers on those two fields and the bulk-store hooks of the
  entity index drop it. The stock `AddToFullPack` rejects such edicts before it
  reads anything else, so the callback sequence for all other edicts is
  unchanged.
- The renderer compiles the current PVS into a compact traversal program that
  survives camera movement. Stationary views retain the cheaper exact-view
  replay. BSP ordering, frustum tests, leaf marks and entity fragments remain
  live; overflowing programs fall back to the original BSP walk. This does
  not remove per-surface drawing or create a new GPU command processor.

Controls are `sv_pocket_spatial`, `sv_pocket_schedule`, `cl_pocket_snapshot`,
`sv_pocket_entskip` and `gl_pocket_clusters`, all enabled by default. Setting
any to zero selects its previous path. `sv_pocket_entskip 2` rechecks the
fields behind every skipped edict and prints `HLP_PACKSKIP stale` if a store
bypassed the barriers. Spatial mode 2 forces the BVH for measurement; mode 1 uses
the cheaper membership index for the stock actor queries. The classname/name
index caches up to 2,048 entities, with the original search above that size;
the engine's entity limit is unchanged.

Algorithm metadata borrows existing free chunks from CPU arenas. It cannot
grow mappings or consume the render/save arenas. This matters on the largest
maps: the first prototypes displaced useful geometry caches and were slower.
Whole-entity/extra raw-field snapshot comparisons were also discarded after
measurement. The SDK Makefiles, 320x240 video, hardware dry audio, disabled
music and existing experimental 100 MHz FPGA are unchanged.

Native checks include 300,000 wire-value comparisons, 20,000 snapshot merges,
20,000 mutable box queries, 20,000 deadline selections, 10,000 complete physics
callback sequences, and 20,000 moving-view/PVS comparisons with overflow and
stationary replay. Tests also cover allocation failure, map/pool reuse,
reentrant stores, baseline offsets, removal, delayed readers and demo gating.
`tools/test_local_snapshot_demo.py` records and plays two demos with the real
engine, reuses the startup header and returns to local gameplay. It does not
alter the existing VFS policy of keeping demo files in session memory only.
`tools/verify_algorithms.py` binds the final native tests, eleven replay windows,
stage measurements, demo roundtrip, texture regression and both 103-map GPU
sweeps to the shipping ELF in `build/perf-algorithms/verification.json`.

Against `0.4.22-dev`, modeled SIM cycles fall 6.4% in reception, 6.3% in the
lobby, 9.2% in the industrial scene and 4.5% in combat. Physics including its
game callbacks falls 11.1–18.9%, with identical tick counts. All eleven replay
windows reduce whole-frame CPU work, by 1.1–4.2%, and preserve every RGB/depth
hash, GPU pixel/command count, sampled game state and streamed PCM hash. The
smaller total gain reflects the remaining rendering and game-callback cost;
these CPU-model measurements do not establish Pocket FPS.

`0.4.22-dev` reduces simulation bookkeeping while keeping the 25 Hz update rate:

- Collision queries reject disjoint bounds before model/filter preparation,
  preserving custom collision callback order and trigger errors.
- Water candidate lists survive ordinary solid-entity movement. With no water
  candidates, point queries skip the area tree entirely. Changes to membership,
  linking and bulk restores still invalidate the cached result.
- Repeated visibility-leaf queries reuse identical world/BSP and entity bounds.
  The live bounds callback still runs on each link; output copies preserve the
  unused leaf-array tail, overflow handling and following entities.
- The physics loop avoids redundant address-to-entity-index validation after
  an already checked array lookup. Entity creation/removal and live callback
  changes retain their order.

Native comparisons cover 150,000 visibility queries, 100,000 collision/filter
queries, 20,000 live physics-loop sequences and moving/rotating water brushes.
The generic and stationary BSP traversal experiments were discarded after
measurement. The original hull collision math, SDK Makefiles, video settings,
game clocks and FPGA bitstream remain in use.

`tools/measure_simulation_stages.py` observes the existing stage boundaries
inside a private simulator copy without changing guest code or reading its
synthetic clock. It requires identical modeled frame cycles, pixels, depth,
commands, sampled state and PCM before accepting a stage measurement.
`tools/verify_simulation_work.py` binds that evidence, replay comparisons,
native tests and both GPU-profile map sweeps to the exact shipping ELF.

Against `0.4.21-dev`, modeled SIM cycles fall 8.4% in reception, 6.9% in the
lobby, 5.3% in the industrial scene and 6.7% in combat. Physics including its
game callbacks falls 9.8–15.4%, with identical physics tick counts. Nine of
eleven replay windows reduce whole-frame CPU work by 0.6–3.4%; the intro
increases 0.44% and one tram scene increases 0.08%. All eleven preserve every
RGB/depth hash, GPU pixel/command count, sampled game state and streamed PCM
hash. These are CPU-model results, not measured Pocket FPS.

`0.4.21-dev` reduces clipping, collision setup and audio bookkeeping:

- Clipped geometry projects surviving vertices after all clip planes have run.
  Shared inside vertices retain their cached projections; discarded intersections
  no longer pay for screen/depth conversion.
- Collision traces use fixed aligned stores instead of generic memory clearing.
  Movement queries skip clearing scratch structures whose fields are all assigned
  before use. Trace fields, padding, collision math and callback order are preserved.
- Audio peak diagnostics skip ranges explicitly zeroed by the mixer and stop
  rescanning after reaching the maximum possible peak. Other buffers use signed
  bounds instead of an absolute value for every sample. PCM, submission timing,
  partial writes, ring wrapping and the software fallback remain unchanged.

Native comparisons cover 100,000 clipped polygons, 200,000 trace initializers,
8,192 movement queries with poisoned scratch memory, and every 16-bit sample
magnitude. The clipping fixture needs 269,242 projections versus 799,446 with
the original schedule; that is a fixture result, not a whole-frame speedup.
The exact-output color cache and finer-precision GPU skinning experiments were
discarded after measurement. Model packet precision and compiler inlining,
the SDK Makefiles, 320x240 video, 25 Hz simulation and FPGA bitstream are retained.

Against `0.4.20-dev`, all eleven replay windows reduce modeled CPU work by
0.7–2.7%: reception 1.0%, lobby 0.9%, turning reception 1.3%, and intro 2.7%.
Every replay RGB/depth hash, GPU pixel/command count, sampled game state and
streamed PCM hash is identical. These are modest CPU-model gains, not measured
Pocket FPS. `tools/verify_geometry_work.py` binds the replay comparisons, native
tests, texture regression and both GPU-profile map sweeps to the exact ELF in
`build/perf-geometry-work/verification.json`.

`0.4.20-dev` reduces world and character rendering preparation:

- Ordinary character lighting and fallback bone transforms batch shared inputs
  so the CPU can keep them in registers. The arithmetic is preserved; chrome,
  weighted normals and additive lighting retain their existing paths.
- Dense model vertex checks avoid repeated float-to-memory transfers. Prepared
  texture coordinates use a four-way cache with a validated lookup hint. Its
  optional storage can be reclaimed for required game/save allocations, with a
  small fallback when memory is tight.
- World bounds reuse exact clip-plane and near-distance keys across intervening
  HUD or brush draws. Cached off-screen faces can be rejected before texture
  and lightmap preparation. Changed views and uncached faces remain live.
- Fullbright, detail and lightmap lists clear only their populated ranges,
  preserving draw order and cleanup when a pass is skipped.

Against `0.4.19-dev`, ten of eleven replay windows reduce modeled CPU work by
1.2–4.8%: reception 4.8%, lobby 3.7%, and the turning reception view 2.5%.
The intro increases by 0.2%; this is a modest improvement, not a measured
hardware FPS gain. All replay RGB/depth hashes, GPU pixel/command counts,
sampled game states and streamed audio match the previous executable.
Both GPU profiles pass all 103 maps plus the gameplay scenarios. Native checks
compare 1.28 million lighting samples and 640,000 bone transforms with the
original calculations, and 10,000 sparse-list passes with dense lists.
`build/perf-render-work/verification.json` binds those checks and the explicitly
bounded performance regression to the exact executable and source hashes.
The SDK Makefiles, framebuffer, simulation rate, audio defaults and FPGA
bitstream remain unchanged; physical Pocket performance still needs testing.

`0.4.19-dev` removes software-double arithmetic from common math paths:

- Simulation sine/cosine uses a compensated, bounded float kernel with RV32F
  fused operations; vector lengths use hardware float square roots. Huge and
  nonfinite angles retain libm. This changes rounding in simulation trig,
  rather than promising bit-identical arithmetic. The numerical sweep's
  largest observed absolute trig error is `5.96046448e-8`.
- Prediction, visual animation and particle vector interpolation use floats
  after calculating precise elapsed time. Degree conversion, projection/FOV
  construction and animated-texture ticks reuse results for identical inputs.
- Network angle encoding uses exact float reduction and integer quantization.
  Fused residuals retain the original integer truncation/rounding of float
  products. Directed multiplier bounds preserve the original protocol's edge
  cases; full-range integer fallbacks retain doubles.
- Entity/beam deadline comparisons use directed float bounds calculated from
  the precise clock. Clock changes, time rewinds and mid-frame visibility
  updates invalidate cached values. Network rate statistics telescope their
  time differences instead of repeating software-double arithmetic per entry.

Long-lived clocks, save/protocol interfaces, unsupported audio and exceptional
math inputs still retain double precision. This is a reduction of expensive
per-object work, not a binary-wide ban on double types. The SDK Makefiles,
320x240 video, 25 Hz simulation and FPGA bitstream remain unchanged.
The exact executable, remaining double costs, numerical tests and gameplay
checks are recorded in `build/perf-float-math/verification.json`.
Against `0.4.18-dev`, eleven replay windows reduce modeled CPU work by
2.2–9.3%: lobby 3.7%, reception 4.8%, combat 5.4%, and Xen 9.3%.
Software-double helper cycles fall by 60–92%, leaving 0.8–1.4% of modeled
CPU cycles. No double trig kernel or double square root executes in those
steady windows; sampled game state and every RGB frame hash match.
Both GPU profiles pass all 103 maps plus controls, combat, transitions,
save/load, texture ownership and speech checks. Host numerical tests cover
millions of inputs, with additional comparisons against the SDK's original
double libm in a separate SDK-built RV32F executable. These checks do not
measure physical Pocket FPS or replace a full campaign playthrough.

`0.4.18-dev` reduces work in six more parts of the frame:

- Studio draw preparation retains validated command counts and immutable
  skin-packet UV checks. Mesh replacement, eviction and level reset invalidate
  the retained data; queued GPU packets keep their existing retirement rules.
- Large water/effect primitives are split into ordered GPU-sized batches.
  Water polygons reuse source bounds inflated for the complete wave envelope,
  while camera bounds and precision checks remain live. Unsupported batches
  retain the original clipping path.
- An identical camera and PVS can replay the ordered world surface/leaf list.
  Entity fragments, lighting, decals and animated textures are still processed
  each frame. Camera, visibility, cull-state or map changes invalidate the list;
  overflow falls back to BSP traversal.
- Small distant characters reuse visual local bone poses for 150–250 ms.
  World placement and events remain live; close models, view weapons, players,
  sequence transitions and server collision bones retain their original path.
  The cache is bounded to eight poses and clears on level changes.
- Collision animation reuses exact quaternion endpoints without approximating
  physics. Unrotated box traces reject provable misses before constructing a
  hull. Entity deltas batch unchanged bits while preserving the original
  protocol, custom encoder callbacks and quantization.
- Compatible mono sentences use hardware playback. Multiword sentences with
  resident samples, matching rates/pitches/volumes and no time compression are
  copied into one bounded buffer, so word boundaries do not wait for a frame.
  Other sentences keep software mixing. Asynchronous prefetch now advances
  during audio service calls within long render frames as well.

`cl_pocket_animlod 0`, `gl_pocket_worldlist 0` and `s_pocket_speech 0`
individually disable the new visual-pose, world-list and sentence paths.
All three default to 1. Simulation remains at 25 Hz, with normal game speed;
the framebuffer is 320x240. No new FPGA resources or clock change are needed.
Compared with `0.4.17-dev`, the eleven fixed replay windows reduce modeled CPU
work by approximately 1.0–13.6%: reception 3.8%, lobby 6.6%, Xen 13.6%, combat
4.0%, grilles 4.6%, and industrial 3.6%. Sampled gameplay state matches.
Visual animation and hardware speech intentionally change some pixels/audio.
These are CPU-model measurements; they do not establish physical Pocket FPS.
Qualification and individual comparisons are recorded in
`build/perf-remaining/verification.json`.

`0.4.17-dev` adds distance-based character meshes and GPU skinning:

- Character meshes are reduced during level loading. Edge collapses preserve
  bone membership, material/UV/normal seams and open boundaries. Two levels
  have 3/6-unit endpoint bounds; screen-size, depth and hysteresis select them.
  Close characters, view weapons, special render effects and shadow draws keep
  their original meshes. Alpha/chrome meshes keep their original detail.
- Eligible ordinary vertices remain in bone-local coordinates. The existing
  geometry worker loads each bone's matrix, transforms that bone's vertices,
  and joins the retained vertex slots with the original indices. Bone poses
  and lighting still run on the CPU. This needs no new FPGA resources or RTL.
- Skinning shares the existing packet pool with CPU-posed geometry. A 64 KiB
  bone-matrix pool retains submitted data until GPU retirement; saturation
  falls back without overwriting readers. Exact corner welding and a more
  associative topology cache reduce duplicate uploads and repeated rebuilds.
- Reduced meshes are optional memory users. They yield to world geometry and
  required game allocations after GPU retirement, and are protected while
  being built/drawn. Reduction scratch returns to the shared page arena.
  A one-MiB temporary reservation keeps space available for world packets.
  This matters on memory-heavy maps: an early prototype starved the world
  cache and substantially regressed those scenes; it is not the release.

`gl_pocket_lod 0` restores full meshes; `gl_pocket_skinning 0` restores CPU
skinning. Both default to 1. Simulation remains at 25 Hz with normal game speed,
and the framebuffer remains 320x240. Texture resolution is unchanged.
Against `0.4.16-dev`, eleven fixed replay windows reduce modeled CPU work by
0.4–6.4%: reception 4.0%, saved lobby 4.7%, combat 5.7%, grilles 6.4%, intro
2.3%, industrial 1.5%, and Xen 0.4%. Sampled gameplay state, streamed audio
hashes and hardware-audio results match. These are CPU-model results, not
measurements of GPU/SDRAM contention or physical Pocket FPS.
The source and executable qualification is recorded in
`build/perf-radical/verification.json`; captures deliberately permit changes
from reduced geometry and fixed-point bone transforms. These changes do not
establish a doubled frame rate or the 15 FPS target on a physical Pocket.

`0.4.16-dev` targets the remaining busy character scenes:

- Bounded studio submodels prepare packed positions and lighting once, then
  gather directly through cached source vertex/normal pairs. This removes
  repeated per-vertex tag lookups and conversions from GPU packet submission.
  The extra scratch is 28 KiB; larger models retain the previous path. GPU
  packets still own their data until retirement.
- Character parts crossing the viewport retain shared GPU bounds when they
  fit the existing guard band and precision checks. Fully offscreen parts
  avoid per-packet preparation. Near and unrepresentable parts keep clipping.
- Model lighting is inlined, and models without local lights skip the empty
  per-vertex local-light pass. Animation rate and lighting results are unchanged.
- Simulation reuses exact think-time bounds for a repeated clock/step pair.
  Directed rounding preserves the original double comparisons, including
  deadlines between adjacent float values; no simulation updates are skipped.
- A fifth diagnostic line splits `DRAW` into `WORLD` (world surfaces), `MODEL`
  (studio model work, including poses), and `REST` (remaining drawing). These
  are wall times with nested audio excluded. GPU/SD waits remain inside them;
  do not add `WAIT` or `SD` to the stage totals. Readouts average roughly 0.5 s.

Against `0.4.15-dev`, modeled CPU work drops 4.4% in the saved lobby, 3.4% at
the reception desk, 3.6% in the intro, 2.8% in combat, 2.4% in the industrial
scene, and 3.7% at the grilles. The turning reception replay improves 1.1%.
These are incremental CPU-model gains, not measured Pocket FPS or a claim
that the heavy frames now meet 15 FPS. All twelve before/after replays retain
exact presented RGB/depth, GPU pixel work, sampled game state and streamed PCM.
The current Pocket checkpoint is included in those comparisons. Native tests
cover dense packet bounds/ownership and 701,000 think-time boundary cases.
Both indexed-fetch and fallback-wide gameplay sweeps exercise all 103 maps.
Evidence is in `build/perf-busy-scenes/verification.json` and
`build/lobby-heavy-20261019`. The FPGA and its clock are unchanged.

`0.4.15-dev` adds the next five performance passes:

- The GPU fetches complete indexed model packets from SDRAM. Cache-owned UVs
  and triangle indices survive reuse; the CPU updates posed positions and
  lighting. Up to eight compatible packets share one command reservation.
  Busy cache entries fall back to inline submission without a GPU fence.
  A rendered-pixel boot probe checks the new capability; older cores retain
  their existing path. `gl_pocket_indexed_fetch 0` selects the inline control.
- Server collision and attachment queries reuse exact local bone results,
  including partial bone chains. Model, animation, frame, interpolation and
  controller inputs identify each entry. Map resets invalidate the cache.
- Shared client/server movement math caches the original double-libm results
  after conversion to float, preserving its exact simulation arithmetic.
- Moving-platform loops walk an ordered movetype bitset. Instrumented stores
  update it immediately, including inside push callbacks. Free state, rider
  state, bounds and collision tests remain live. Restore and oversized entity
  pools use the original scan.
- Dry speech mixing combines gain, raw-stream merging and clipping in one
  output pass and clears the direct-stream scratch buffer only when used.
  Renderer descriptors also avoid repeated clearing of unchanged fields.

Compared with the deployed `0.4.14-dev` build, modeled CPU work changes by:

| Workload | CPU cycles | CPU command words |
| --- | ---: | ---: |
| Lobby | -3.2% | -80.3% |
| Intro | -1.4% | -55.5% |
| Quiet tram | +0.3% | unchanged |
| Combat | -1.6% | -56.0% |
| Industrial | -4.4% | -72.4% |
| Xen | -7.4% | unchanged |
| Grilles | -4.7% | -78.1% |

Save/reuse workloads improve by 2.1–2.4%. All nine comparisons retain exact
presented RGB/depth, sampled game state and streamed PCM. The new startup probe
adds six GPU-rendered pixels in private memory; gameplay pixel work is unchanged.
Same-executable indexed/inline controls also produce exact images, depth, pixel
work and audio. These are CPU-model results, **not measured Pocket FPS**.

Evidence for this release is in `build/perf-next-optimizations/verification.json`;
raw measurements and regressions are under `build/optimization-next-20261019`.
The FPGA predecodes the depth mode when draw state changes and compares both
live depth-accumulator halves in parallel. This shortens its feedback path
without adding pixel cycles. The selected FPGA source and actual timing are
recorded in `build/halflife-indexed100-verification.json`. The configured
100 MHz clock remains experimental; its static timing does not close.
CPU simulation, AI, skeletal posing/skinning, visibility and narrow-phase
collisions remain.
The SDK root `Makefile` and `src/sdk/sdk.mk` remain unchanged.

`0.4.14-dev` implements the remaining six optimization areas:

- Animated models reuse packed vertex positions within a pose, converted UVs
  for stable topology, and normalized lighting values. Bone animation and
  skinning still run on the CPU.
- Repeated degree conversions are cached before software-double arithmetic.
  Rendering uses bounded single-precision trigonometry; simulation and time
  calculations retain the original math. This can change individual edge pixels.
- The new FPGA geometry fetch unit reads immutable, aligned BSP fan records
  directly from SDRAM. The CPU submits three words per fan instead of copying
  all vertices into the command ring. Fetch, geometry and rasterization can
  overlap. An actual rendered-pixel boot probe gates the feature; older cores
  fall back to inline vertices. `gl_pocket_fetch 0` selects that control path.
  Retired-frame epochs and explicit barriers protect mutation and eviction.
- Water-content queries reuse immutable world results and bounded candidate
  lists. Live group, bounds, model and hull tests retain their original order
  and contents priority. Relinking, solid changes and restore invalidate caches.
- Animation groups are warmed at level registration within a 1 MiB budget
  and a free-memory threshold. Their model arena returns pages between levels.
  Speech hints queue three words ahead into four 64 KiB buffers, with one
  asynchronous SD request in flight. Demand reads remain the fallback.
- Entity classname/targetname searches use an index maintained by generated
  write barriers. Other keys and generic restore operations retain the stock
  search path. The vendor checkouts remain unchanged.

Against the deployed `0.4.13-dev` ELF, seven fixed simulator workloads show
4.3–9.8% less modeled CPU work and 11–79% fewer CPU-submitted GPU command words.
The intro's measured gameplay reads fall from 10 to 6 (477,008 to 229,616 bytes).
Save/reuse workloads show 5.6–6.3% less modeled CPU work. These are CPU-model
comparisons, **not measured Pocket FPS**; real GPU, SD and shared-memory latency
are not timed. AI, simulation, skeletal posing, visibility, collision narrow
phase and draw-list preparation still require the CPU.

The fetch FPGA was built through the core Makefiles at the requested 100 MHz.
It fits at 18,132/18,480 ALMs and 306/308 RAM blocks. Worst-case Fmax is 88.78 MHz,
setup slack is -1.264 ns, and hold slack is +0.031 ns. This remains an
experimental overclock and does not meet the 90 MHz timing target. Resolution,
25 Hz simulation, hardware audio, and disabled music retain their prior settings.

Reproducible evidence is in `build/perf-all-optimizations/verification.json`;
raw comparisons, frame inspection, campaign sweeps and RTL runs are under
`build/optimization-all-20261019`. The new FPGA source is staged in
`build/halflife-fetch100-s2-v2`. The SDK root `Makefile` and `src/sdk/sdk.mk`
remain byte-identical to `../openfpgaSDK`.

`0.4.13-dev` enabled autonomous hardware sound effects by default:

- The FPGA mixes and resamples ordinary mono effects at their native rate,
  including pitch, panning, forward loops and single-shot voiced WAVs. Once
  started, these sounds continue while the CPU renders or waits for SD data.
- Room reverb and underwater filtering are bypassed, as requested. The later
  0.4.18 sentence path offloads compatible speech too; unsupported sentences,
  stereo/compressed sounds and voice/cache overflow use the streamed mixer.
  Spatialization, sound loading and sentence parsing still run on the CPU.
- Samples have independent copies in a reclaimable 1 MiB cache, plus alignment
  padding. Both ends occupy private cache lines. Live voices pin their copies;
  generation handles prevent channel reuse from stopping a different sound.
  When all audible channels are on hardware, the CPU skips the paint/mix pass;
  channels left in software that are below the mixer's audibility threshold
  (distant ambient sounds) no longer force it: the stream gets the same zeros
  and the channels the same inaudible-timeout bookkeeping, without mixing.
- `s_pocket_hardware 0` restores the original software room-effects mixer;
  runtimes lacking the hardware capability or required services use that path
  automatically. Switching modes is intended for diagnosis, not seamless audio.
  `s_pocket_voices` defaults to eight effects, with voice 31 reserved for the
  stream. It can be raised to 31, but additional voices compete with rendering
  for SDRAM bandwidth. Overflow remains audible through software mixing.
  Distant ambient loops release their hardware slots and retain their cursor
  until audible again, avoiding silent sample reads and occupied slots.
- The timing line now includes `A<hardware>/<software>`: `A3/1` means three
  hardware voices and one audible CPU channel. Music remains disabled.

The retained FPGA already implements the mixer; this change does not replace
the bitstream or alter video resolution or simulation frequency. Its 177 RTL
checks pass, including stop/rearm, loops, volume ramps and stalled memory reads.
A fixed memory-delay sweep shows that 32 active voices can exceed the sample
budget, which is why this build starts with eight hardware effects. This is a
capacity check, not a measurement of shared-bus contention on the Pocket.

The simulator now models actual voice cursors, interpolation, end events,
generation handles and reads from committed SDRAM. Its effects PCM hash and peak
are separate from the streamed speech PCM. Full kernel service cost and physical
audio timing remain outside that model. Evidence is in
`build/perf-hw-audio/verification.json`; raw runs are under
`build/audio-offload-20261019`.

Three modes use the same ELF and fixed gameplay steps. The second comparison
isolates offload from the saving obtained by bypassing room effects. Values are
**total modeled CPU-cycle changes, not measured Pocket FPS**:

| Scene | Hardware dry vs CPU room effects | Hardware dry vs CPU dry |
| --- | ---: | ---: |
| Saved lobby | -1.4% | -1.4% |
| Moving intro tram | -5.3% | -5.2% |
| `c0a0e` spawn | -1.6% | -1.5% |
| Weapon/input sequence | -0.8% | -0.8% |
| Industrial `c2a5e` | -2.6% | +0.03% |
| Xen `c4a3` | -2.2% | -0.3% |
| Lobby grilles | -8.1% | -2.2% |

Increasing the synthetic audio tick from 20 to 50 ms, with the same game steps,
raises the intro and grille savings to 8.2% and 13.0% against the CPU room mix.
This simulates more audio work per frame; it is not a physical frame-time test.
Every sampled game state matches. A few speaking-character frames differ in
mouth pixels/depth because hardware playback uses its actual cursor instead
of the software mixahead cursor. Replayed captures are recorded for inspection.
With hardware disabled, the old 0.4.12 PCM stream and all steady frame hashes
match in the intro, weapon and saved-lobby compatibility tests.

`0.4.12-dev` continues the storage, sound and GPU submission work:

- Retired sentence words use a 256 KiB decoded-sound cache. Active channels
  retain ownership; memory pressure and map teardown can reclaim the cache.
- The next speech word can be read asynchronously into a single 64 KiB CRAM0
  buffer while the current word plays. Xash resolves the actual winning PACK
  entry. Busy, missing and failed reads retain the ordinary demand-read path;
  saves drain the shared SD bridge before writing. SD timing includes any
  remaining demand wait. Model sequence groups still load on demand.
- Checkpoints reuse compressed records for unchanged files, with a reclaimable
  768 KiB budget. Writes, truncation, renames and unlink invalidate records.
  The existing HLPFS01/zlib format and header-last dual-bank commit are retained,
  including the original compressor fallback when memory or capacity is tight.
  Restored records are prepared during startup: the saved-lobby test adds about
  182 million modeled startup cycles in exchange for smaller gameplay save hitches.
- Ordinary playback at exact half/integer rates avoids general double-precision
  cursor arithmetic. Half-rate nearest-neighbour playback shares sample loads
  and volume multiplication between repeated samples. Arbitrary pitch, time
  compression, interpolation, mouth timing and room effects retain their behavior.
- Up to eight consecutive BSP fans share one command reservation. RGB565 clears
  use a white texel in the current texture bank, avoiding the former forced
  SDRAM round trip. Frame acquisition still precedes texture binding; necessary
  bank-switch, upload and CPU-access fences remain intact.

Nine comparisons against the frozen `0.4.11-dev` binary check all 1,560 frames,
including depth and GPU pixel counts, sampled game states and the submitted PCM
stream. The 1,160 measured frames exclude matching startup prefixes. These are
**modeled CPU-cycle changes, not Pocket FPS measurements**:

| Scene | CPU cycles |
| --- | ---: |
| Saved lobby | -2.6% |
| Moving intro tram | -0.4% |
| `c0a0e` spawn | -1.6% |
| Lobby grilles | -4.2% |
| Weapon/input sequence | -2.0% |
| Industrial `c2a5e` | -0.9% |
| Xen `c4a3` | -0.8% |
| One save in an 80-frame window | -21.8% |
| Three saves in a 140-frame window | -29.5% |

The worst save frame drops from 318.1 to 127.9 million modeled cycles (59.8%).
Each steady world frame avoids two texture-bank switches: six of the sampled
scenes drop from two switches to zero; `c0a0e` drops from six to four. Physical
GPU waits, SD latency and shared-memory contention are not modeled, so their
performance benefit needs device measurement. The industrial window issues two
asset reads instead of four; the weapon window issues 24 instead of 26, with
eight now started asynchronously. The saved-state snapshots remain readable by
the previous implementation and by an independent zlib reader.

Evidence is in `build/perf-followup/verification.json`, with raw runs under
`build/perf-followup-20261019`. The observer now identifies the allocated depth
buffer explicitly and ignores its uninitialized contents before the first clear;
the old width heuristic also counted RGB565 color clears as depth. Baseline and
candidate were both rerun with the corrected observer. Native tests compare
40,000 mixer cases against unmodified upstream code and exercise failed/partial
save writes, allocation pressure and asynchronous read completion/failure.

Remaining work is substantial. Uncached studio animation/lighting, collision,
AI, changing-view visibility and command transport still use the CPU.
Speech decoding and incompatible sentence mixing also remain there.
Geometry fetch by address, compact fan commands,
ordered texture-bank commands, native RGB565 fills and GPU stall counters need
FPGA changes and a new fit; the retained core already uses 98% of ALMs and 99% of
RAM blocks. This package keeps that FPGA unchanged. These results do not establish
15 FPS or a doubling of performance on the Pocket.

`0.4.11-dev` reduces CPU preparation without changing the rendered output:

- Water computes its common time phase once per surface. Single-precision
  vertex math is used only where a conservative error bound proves that the
  original sine-table index is preserved; integer boundaries retain double
  precision. Game time and simulation precision are unchanged.
- Fully bounded opaque studio meshes fill the GPU command staging buffer
  directly. Static UV bounds and per-draw RGB565 normal colors are reused.
  The original clipping, depth-range and precision fallbacks remain active.
- Entity string searches scan live edict fields directly when the engine uses
  its ordinary string pool. Free/renamed/reused entities remain visible to each
  search; custom string callbacks retain the original implementation.

Seven fixed-step comparisons against `0.4.10-dev` use the same resource-adjusted
CPU model as the bottleneck audit. Startup prefixes are excluded from these
940 measured frames. All frame pixel hashes, sampled game states and GPU work
counts match. These are modeled CPU-cycle changes, **not measured Pocket FPS**:

| Scene | CPU cycles |
| --- | ---: |
| Saved lobby | -4.9% |
| Moving intro tram | -2.5% |
| `c0a0e` spawn | +0.5% |
| Lobby grilles | -4.2% |
| Weapon/input sequence | -3.3% |
| Industrial `c2a5e` | -2.6% |
| Xen `c4a3` | -12.7% |

The small `c0a0e` regression reflects increased modeled cache misses despite
slightly fewer instructions. SD prefetch, checkpoint compression, sound mixing
and FPGA logic are unchanged. This pass does not establish a hardware FPS target.
The previous texture-bank ordering fix and 25 Hz simulation setting are retained.
Reproduce the comparisons and combine their evidence with both GPU-profile
campaign/texture checks using `tools/measure_cpu_workloads.py` and
`tools/verify_cpu_optimization.py`. The checked report is
`build/perf-cpu/verification.json`; raw runs are in `build/perf-cpu-20261019`.

`0.4.10-dev` fixes the reproduced alternating wall-texture corruption. The
first draw selected its texture bank before acquiring the next framebuffer.
Acquisition could then run a gray RGB565 clear, which selects an SDRAM white
texture and leaves that bank selected. The first surface batch consequently
read SDRAM using a fast-texture address. Frame acquisition now happens before
texture selection. It still waits at the first draw, preserving overlap with
game logic and view preparation.

In consecutive saved-lobby frames, 19,102 foreground wall pixels alternated
between gray and stripes; the corrected frames have no changes in those wall
regions. An authored graphics regression also reproduces the old failure on
frames 1, 3, 5 and 7, while checking opaque/alpha textures in fast memory and
SDRAM over repeated buffer flips. Run it with:

```sh
make -f src/halflife/validation.mk frame-texture-test USE_SDK_CONTAINER=0
# Or select a separately built simulator:
python3 tools/test_frame_textures.py --qsim build/qsim-offset-fast/qsim
```

The regression uses the production GL submission and framebuffer acquisition
paths, with synthetic boot assets and no Valve data. It is not a game fixture.
`-pocket-frame-texture-test` runs only that diagnostic and exits without running
gameplay or writing a checkpoint. The fix does not change the FPGA or simulation rate;
physical Pocket confirmation remains required. See
`build/perf-frame-texture/verification.json` for comparisons and test receipts.

`0.4.9-dev` tests a 25 Hz server simulation in place of 50 Hz. The existing
elapsed-time accumulator still advances game time normally; physics uses
40 ms steps, so NPC and moving-platform updates are less frequent. The 30 FPS
render cap is independent. Set `sv_fps 50` to compare the previous simulation
rate. Fixed-step lobby tests at 25 and 100 ms render intervals keep the two
simulation clocks within one 40 ms step.

The direct studio path now binds its own vertex array before checking draw
state. A stale NULL array previously made it silently omit NPC meshes after
some world/UI draws. Animated model bounds are shared across mesh packets,
and inactive lights skip unnecessary software double-precision comparisons.
At 50 Hz these optimizations retain pixel-identical lobby captures and reduce
modeled CPU cycles from 9.08 to 8.77 million per frame. The 25 Hz test reduces
that to 8.14 million: **10.4% less modeled CPU work** against the build with
the NPC fix, including **7.2%** from the simulation-rate change. The older
0.4.8 executable omitted those NPCs, so its faster timing is not a rendering
equivalence baseline. These measurements do not establish 15 FPS on hardware.

Checkpoints retain their compressed output instead of compressing it again
for the write pass. Fast compression reduces modeled compression CPU work
by **63.6%** in the saved lobby test, with **10.9%** more compressed bytes.
Low-memory saves retain the bounded two-pass fallback; snapshots that exceed
the bank at the fast setting retry the previous denser compression level.
The format and interrupted-save recovery remain compatible. Physical SD write
time is not measured by this simulator. Evidence is recorded in
`build/perf-lobby/verification.json`; private saves and game assets are excluded
from release sources.

The NPC fix did not resolve the stationary-camera texture flashing; the
subsequent 0.4.10 investigation and regression are described above. The 100 MHz
FPGA remains the existing experimental bitstream; its timing limitation is
documented below.

`0.4.8-dev` adds GPU slope-scaled polygon offset. Moving brushes previously
required CPU projection and slope calculation even when the readout showed
`SW 0`. Command `0x64` reuses the GPU's existing depth-plane derivatives for
the stock GL factors; it adds no multiplier or divider. CPU-clipped triangles
can use the same offset calculation. Unusual factors and older cores retain
the previous path. The startup probe checks actual depth-buffer results before
enabling the feature. Polygon offset remains enabled, including on the tram,
doors and decals.

Base-texture and lightmap passes now reuse visibility bounds when their
polygon owner and camera/model transform still match. Geometry packet copies
also use their known word alignment. In a local copy of the user's `c0a0e`
autosave, 80 measured frames cost 9.17 versus 8.19 million modeled CPU cycles
per frame: **10.7% less CPU work**, or **1.12x modeled CPU throughput**. These
are not device FPS. The requested 2x speedup remains unverified; the preceding
`0.4.7` device screenshot showed 7.7 FPS, FRAME 129 ms and DRAW 87 ms.
The private checkpoint and Valve data are not included in release archives.
Detailed evidence is in `build/perf-brush-offset/verification.json`.
Both GPU profiles passed the 116-run suite (103 maps and 13 gameplay scenarios),
with no recorded software triangle/pixel rendering or cache ordering hazards.
The fixed-step saved scene and controls retain identical game states. Captures
can differ slightly along brush edges after switching from CPU to GPU projection;
variable-step controls also differ with qsim's timer-read-driven clock.
The experimental offset core passes 1,137 RTL rendering checks. Its expected
readout is `GPU 1111 W1 P1`; the qualified 85 MHz package keeps `P0` and the
compatible CPU offset calculation.

`0.4.7-dev` caches studio triangle connectivity and GPU vertex-slot partitions,
and submits ordinary animated meshes directly from source positions and normal
lighting. This avoids rebuilding expanded GL vertex/color/UV arrays each frame.
Chrome, local lights and extended UV formats retain the original path. Distant
meshes can share the GPU's wide-coordinate matrix when the coordinate error
bound is at most 1/32 pixel; close or clipped geometry retains its fallback.
Validated BSP cache handles avoid repeated hash scans. Moving brush faces are
culled in model space before building draw/lightmap chains. Identical weapon
updates and scalar delta fields skip redundant encoding work.

Against `0.4.6`, 260 measured intro frames use **12.4% less modeled CPU work**
(9.84 to 8.62 million cycles per frame, **1.14x modeled CPU throughput**).
This does **not** establish the requested 2x device performance. All intro
checkpoints and three captures match exactly. The 116-run gameplay suite covers
103 maps, with matching game-state checkpoints and no software triangle or
lightmap rendering. Of 42 common suite captures, 35 are exact; five differ at
2–135 pixels following geometry cache/coordinate changes, and two differ only
in the performance overlay. The topology cache has a 512 KiB budget and is
reclaimed for saves/level loads. Host sanitizer tests cover topology/UV seams,
cache eviction/allocation failure and delta equivalence. Evidence is in
`build/perf-throughput/verification.json`. The subsequent hardware screenshot
above shows that the requested device performance still needs more work.
Video resolution, simulation frequency, lighting and audio settings are unchanged.

`0.4.6-dev` orders texture-cache invalidation and fast-memory uploads after GPU
completion. These are immediate MMIO operations, so ordinary asynchronous draw
submission does not order them. In particular, flushing this core clears live
alpha request/response queues. A new simulator ordering check catches **675
flushes and 163 uploads with pending GPU work** in the old 300-frame intro run;
the corrected run records zero. The user reported flashing/corrupted textures
on both 85 and 100 MHz builds. This fixes an identified ordering violation;
whether it eliminates all flashing still needs device confirmation.

The same update bounds the game's box/sphere entity queries by the engine's
allocated entity prefix instead of its maximum capacity. Moving platforms
reject distant non-client entities before issuing expensive point traces;
players, platform riders and nearby objects keep the original collision path.
The 260 measured intro frames use **7.3% less modeled CPU work**, with identical
sampled game states and all three captured images. See
`build/perf-texture-sync/verification.json`. This does not establish 15 FPS:
the submitted slow-frame screenshot was **3.6 FPS / 270 ms**, including about
113 ms simulation, 141 ms drawing, 10 ms sound, 4 ms GPU waits and no SD reads.
The frame still contains substantial CPU simulation and geometry/submission
work; GPU wait time is already included in those stage measurements.

`0.4.5-dev-gpu85` mixes stereo effects at 22.05 kHz and uses the SDK hardware
stream voice to convert to the 48 kHz device rate. Of the 2,542 WAVs in the
tested retail install, 2,540 are 11.025 or 22.05 kHz; the two 44.1 kHz effects
are downsampled. Room-effect delay lengths and all engine audio clocks follow
the new rate. The queue still holds 120 ms of audio, and music stays disabled.
The 260-frame intro comparison in `build/perf-22khz/verification.json` measured
**5.2% less modeled CPU work**, with identical captured images and game-state
checkpoints. This excludes hardware memory/SD/GPU timing and does not establish
15 FPS. The preceding 0.4.4 build was reported at **7–8 FPS on Pocket**, with
some missing textures; that visual fault has not yet been reproduced or fixed.

`0.4.4-dev-gpu85` temporarily disables background music, including the intro's
`media/Prospero01.mp3`. Startup sets `MP3Volume 0` after loading saved settings,
and muted tracks skip file opening and decoder initialization as well as
streaming. Speech, ambient sounds and other sound effects remain enabled.
Music can be explicitly enabled for a session with `MP3Volume 1` and a new
track command (for example `cd loop 3`); the next startup disables it again.
Simulator profiling confirms zero MP3 decoder calls with music disabled and
nonzero effects output, including when starting with a saved music volume of
1.0. The explicit music-enabled control still plays the intro track. Evidence
is in `build/perf-music-off/verification.json`.
The user subsequently reported 7–8 FPS on Pocket with music disabled.

`0.4.3-dev-gpu85` follows the hardware report **FRAME about 300 ms, WAIT about
5 ms, SW 0, GPU 1111 W1**. The raster fallback fix is active; approximately
295 ms per frame lies outside explicitly measured GPU waits. This includes
CPU execution, OS/SD work and possible memory contention, not just game logic.
The installed version was not supplied with that reading; the last deployment
receipt is for 0.4.1. Neither 0.4.2 nor 0.4.3 has a measured hardware frame rate.

The final 44.1-to-48 kHz conversion now uses the SDK's hardware stream voice,
submitting painted stereo samples directly from the engine ring. Speech,
looping sounds, pitch, music decoding and room effects retain their engine
processing. This moves **final resampling**, not the entire sound engine, off
the CPU. Older runtimes retain the software resampler. The existing FPGA/OS
already provides this service; no SDK or RTL changes are needed.
Against the staged 0.4.2 ELF, this saves about 1% of modeled steady intro CPU
work, with identical sampled states and images. It is another incremental
change and does not establish 15 FPS. Evidence is in
`build/perf-native-audio/verification.json`. Host tests exercise source-ring
wraps, partial writes, queue bounds, native/fallback selection and consumed
sample cursors; the simulator also checks native-rate stream submissions.
The standard CPU comparison advances only about 45 ms of audio per scene
frame. A separate synthetic workload advancing about 340 ms of audio raises
modeled work to 19.09 million cycles per frame; MP3 synthesis alone accounts
for 20.7%. This is evidence to measure sound on the device, not a measured
Pocket bottleneck or frame-rate prediction. The probe is recorded in
`build/perf-native-audio/audio-load/profile-window.json`.

`0.4.2-dev-gpu85` followed a user report of approximately **3 FPS** on the
previous build. It caches exact libm sine/cosine results for repeated angles
and uses a bounded 128 KiB read cache for small requests into the read-only
game archives. Simulation timing, resolution and audio quality are unchanged.
In a 260-frame moving-intro window, excluding the identical startup prefix,
mean modeled CPU work falls from 12.71 to 11.84 million cycles per frame
(6.9%). SD read requests fall from 135 to 17; bytes read increase from 656,058
to 706,384 because of read-ahead. Captured pixels and sampled game states match
exactly. Read-ahead also increases startup bytes read; its effect on physical
loading time has not been measured. These are incremental optimizations,
**not evidence of reaching 15 FPS**. The comparison and function profiles are
in `build/perf-3fps/verification.json`.

The two additional readout lines show wall times in milliseconds:
`SIM` covers input and server simulation, `CL` covers client work before
rendering, `DRAW` covers screen rendering and `SND` covers audio. As of 0.4.3,
mixing during rendering or SD idle callbacks is charged to `SND` and removed
from the enclosing stage, with nested calls counted once. As of 0.4.9, `SD`
includes physical archive reads and checkpoint I/O, including open/seek/close;
`R` and `W` show KiB read and written per frame. `SAVE` covers checkpoint
compression and I/O together. `SAVE` overlaps `SD` and the enclosing stage,
so these values must not be added. GPU waits are likewise included in their
owning stage. These measurements distinguish CPU work, rendering backpressure
and SD/audio delays on the Pocket; qsim's synthetic timer cannot measure them.

Changing lightmaps now remain in SDRAM instead of consuming new fast-texture
allocations on each update. Level changes drain the GPU, reset the fast bank
and invalidate surviving handles before offsets are reused. The Pocket gameplay
suite now models its separate 16 MiB texture bank, including uploads, both
texture/alpha fetches and checks for a bank switch before GPU completion. Its
small command test verifies independent bank contents, alpha blending, SDRAM
depth, stale texture-cache behavior and detection of an unsafe switch. This is
a functional model; CRAM timing and memory contention still require hardware
measurement. The SDK root Makefile and SDK build rules remain unchanged.

`0.4.1-dev-gpu85` fixes a hardware-only blending fallback. The previous build
required the legacy `OF_HW_GPU_ALPHA` bit, which the Pocket RTL never advertises,
even after the private fragment/blending probes passed. This sent lightmap and
HUD blends through the CPU. A physical screenshot showed 0.6 FPS, 1,554 ms per
frame, only 5 ms of GPU waits and 1,347 software triangles per frame. qsim had
incorrectly advertised the legacy bit, hiding the failure. It now leaves that
bit clear, and gameplay verification rejects a simulator that advertises it.

With the corrected capability mask, the same 40-frame intro test produces 69,783
software triangles before the fix and zero afterwards. Median modeled CPU cost
drops from 113.86 to 11.06 million cycles; sampled game states match. Four
captures, including two from a separate 200-frame visible tram run, exactly
match the previous GPU reference.
Evidence is in `build/perf-fallback/verification.json`. The subsequent user
report is approximately 3 FPS; the 15 FPS hardware target has not been reached.

This build groups adjacent world surfaces into ordered batches, reuses GPU matrix
state and draw-state checks, avoids caching faces outside the view, and updates
moving lightmap UVs without rebuilding geometry. The renderer module uses LTO
before its symbols are isolated from the engine and game modules. The new GPU
command accepts fractional BSP positions at 1/256-unit precision and retains
more reciprocal precision for distant projection, moving additional world
transforms and projection off the CPU. Guard-band checks allow eligible faces
crossing the viewport edges to use the GPU without CPU clipping. Near-plane
crossings and geometry outside the safe bounds still use the existing fallback.

Earlier comparisons used the simulator's incorrect legacy alpha capability, so
they describe the intended GPU path rather than the shipped hardware behavior.
Against `0.3.2-dev-gpu85`, the 60-frame opening-scene sample reduces median modeled
CPU cycles by **43.5%**, with identical captured pixels and sampled game states.
The c1a0 and c1a3a samples improve by 27.3% and 17.6%. A separate
1,800-active-frame moving train run across four intro maps reduces median modeled
cycles by **26.2%**, with matching sampled game states. Small raster rounding
differences remain: the largest mean absolute RGB channel difference among its
19 captured frames is 0.117/255. Exact binaries, commands and limitations are
recorded in `build/gpu-fragment-intro-benchmark/verification.json`. These CPU-only
measurements exclude GPU execution time and shared-memory contention; they do
not demonstrate 15 FPS on the Pocket.

Measured median CPU cycles per frame, in millions, for the retained native build
before the fragment extension (`halflife-gpu-final.elf`):

| Scene | Existing span renderer | Native GPU geometry | Native CPU geometry |
| --- | ---: | ---: | ---: |
| c1a0 | 13.07 | 24.52 | 27.14 |
| c1a3a | 15.15 | 34.45 | 37.76 |
| c2a5e | 14.26 | 18.91 | 19.94 |
| c4a3 | 22.94 | 30.88 | 29.24 |

These short stationary scenes use matching game states. Geometry offload helps
three of them; the complete native pipeline still costs more CPU time than the
existing renderer. The c4a3 sample includes the level's introductory fade.
`build/gpu-benchmark/verification.json` records the exact executable and commands.
A separate underwater c3a2b comparison reduced the native fog fallback's modeled
CPU cycles by 68.5%, with identical sampled game states and both captured frames.
That before/after comparison is in `build/gpu-fog-benchmark/verification.json`.

The OS30 simulator extension models direct-color perspective curvature and indexed
attribute normalization, and is checked against independently executed RTL. Its
source and the copied SDK/core inputs are hashed in the verification receipts.

### FPGA fragment offload

The new development path removes the CPU's framebuffer fog, lightmap multiply,
additive blending and per-texel alpha loops. It also implements all eight depth
comparisons on the GPU, including exact equality for masked lightmaps. The CPU
uploads a cached inverse-depth fog curve when fog settings change. Texture alpha
uses the texture cache's second port; both color and alpha occupy the same memory
domain and remain alive until their last reader completes. Blend products and
normalization use separate pipeline stages. Color, depth, texture and queued
geometry work stay ordered without round trips through the CPU framebuffer.
The alpha-cache interface has registered request credits and an ordered response
buffer, so cache tag comparisons do not drive the whole fragment pipeline's
stall signal. Advanced blends register normalization before committing color;
that adds one GPU backend cycle without a CPU wait.

These operations require a **new FPGA bitstream**, not just a new ELF. Private
GPU status bits and rendered-pixel probes gate each extension. Existing cores
keep their ordered CPU fallbacks. `make -C src/halflife/fpga publish` publishes a
timing-qualified FPGA together with the pinned SDK kernel and loader.

The RTL is define-guarded source in openfpgaCore (`INCLUDE_HLP_FRAGMENT`,
`INCLUDE_HLP_ALPHA`, `INCLUDE_HLP_WIDE`, `INCLUDE_HLP_POLYGON_OFFSET`,
`INCLUDE_HLP_FETCH` in `common/os30/gpu_core.v`, `common/gpu_geometry_worker.v`,
`targets/pocket/os30/core_top.v` and `targets/pocket/pocket_*.vh`), selected by
`OS30_HALFLIFE=1` on the os30 variant; other variants are unaffected. To fit with
margin, the profile also selects behaviour-identical area mappings that the deployed
core inherited from the retained Quake2 release: the GPU write queue and CPU posted
writes in MLAB (`INCLUDE_SDRAM_WQ_MLAB`, `INCLUDE_CPU_WRQ_MLAB`, now part of plain
os30), the compact mixer with the /4 mix-down (`INCLUDE_AUDIO_MIXER_COMPACT`), the
fog table in one M10K (`INCLUDE_HLP_FOG_M10K`) and the SDRAM write buffer in an M10K
(`variants/os30-halflife.qsf`). It also inherits plain os30's span-start depth
prefetch (`INCLUDE_Z_PREFETCH`; `OS30_HALFLIFE_DEPTH_PREFETCH=0` drops it) and the
exclusion of the SM64 raw-load engine. The CPU is the os30 configuration with
single-cycle shifts and the early BTB redirect (`configs/os30.cfg` `RELAXED_SHIFT=0`,
`RELAXED_BTB=0`); its generated netlist is pinned by hash in `src/halflife/vendor/core-pin.json`.
The pinned commit contains all of them (openfpgaCore 0.9.7). The renderer side lives in
`src/halflife/renderer/gpu/pocket_gl_fragment.inc`. `tools/fragment_core.py` stages the pinned
tree without writing to either sibling repository; `tools/build_fragment_core.py`
publishes `os30.rbf_r` only when fit and static timing checks pass. Physical
Pocket validation is still required.

The builds described below (85 MHz, `trim100`, `offset100`, `indexed100`) were
staged by the previous flow: a retained Quake2 archive for CPU/audio/video plus
text patches on the core working tree's GPU. Their numbers are history; the
pinned flow replaces that staging. Its fits at seeds 1-20 (Quartus, no hardware)
use 17,902-18,021/18,480 ALMs, 1,833-1,848/1,848 LABs, 307/308 RAM blocks and
50/66 DSP blocks. The pinned seed 2 has setup slack -0.954 ns and hold slack
+0.040 ns at 100 MHz (91.29 MHz minimum main-clock Fmax). 100 MHz timing is
not closed, and the bitstream has not been tested on a physical Pocket.

The wide-coordinate build in `build/halflife-wide-core-v3/` passes Quartus 25.1
fit and all-corner timing at **85 MHz CPU/GPU**, placement seed 2, with minimum
slack **+0.085 ns**. It uses 18,082/18,480 ALMs, 307/308 RAM blocks and 50/66 DSP
blocks. Its geometry command reuses the existing multiplier, divider and vertex
storage. Simplifying the output queue's free-space check removes a redundant
subtraction from the critical path. The earlier fragment-only core used 18,041
ALMs with +0.028 ns slack; the wide extension adds no DSP or RAM blocks.
The earlier 100 MHz and 90 MHz candidates failed timing and are excluded from the package. The
85 MHz preset adjusts the PLL, reported CPU frequency, UART divider and SDRAM
refresh together; video and audio retain their separate clocks. CPU cycle
reductions below do not account for this clock change or establish device FPS.

To rebuild and validate a fresh project from the pin (requires Quartus and Verilator):

```sh
make -C src/halflife/fpga                      # 95 MHz, seed 36 (build/halflife-core)
make -C src/halflife/fpga publish              # runtime/pocket: os30.rbf_r, os.bin, loader, SOF
make -f src/halflife/validation.mk gpu-fragment-rtl    # RTL pixel tests against the staged core
make -f src/halflife/validation.mk gpu-fragment-sweep  # full simulated campaign, this ELF
python3 tools/test_geometry_fetch.py --project build/halflife-core
python3 tools/test_hw_audio_rtl.py --core build/halflife-core
```

The fit itself is `make build VARIANT=os30 OS30_HALFLIFE=1 JOB=os30-halflife` in
the staged core; the Makefile adds the pinned seed and `FIRMWARE_MIF_SHA256`.
The qualified-package targets (`gpu-fragment-*`) still default to the published
`build/halflife-wide-core-v3`, which the current `runtime/` pair belongs to.

Previous flow, kept as a record (its `CLOCK_MHZ=85`, `TRIM_UNUSED`, `WIDE_GEOMETRY`,
`POLYGON_OFFSET` and `GEOMETRY_FETCH` knobs are gone; the pinned profile always
includes every extension). For the requested 100 MHz overclock with a roughly
90 MHz timing target, it built a separate project:

```sh
make -C src/halflife/fpga experimental \
  CORE_BUILD="$PWD/build/halflife-trim100-blend-s2" CLOCK_MHZ=100 FIT_SEED=2 \
  TRIM_UNUSED=1 BLEND_REGISTERS=1 TIMING_TARGET_MHZ=90 \
  USE_QUARTUS_CONTAINER=0 USE_FIRMWARE_CONTAINER=0
python3 tools/test_gpu_rtl.py --fragment-project build/halflife-trim100-blend-s2 \
  --out build/gpu-trim100-blend-rtl
```

`TRIM_UNUSED=1` removes the immutable audio sample cache (streaming PCM always
bypasses it) and the optional N64-style horizontal display filter. It keeps
hardware audio interpolation, GPU geometry and fragment processing, CPU caches,
fast texture memory and the color/depth cache. The 100 MHz platform preset sets
the actual CPU/GPU/SDRAM PLL, frequency register, UART and refresh timing together;
the separate video and audio PLL is unchanged.

`BLEND_REGISTERS=1` gives the existing blend hit/miss multipliers separate result
registers and moves their selector into the rounding stage. This removes a late
mux from the limiting multiply/add path without adding a pixel cycle or changing
the blend arithmetic. The profile passes all 621 GPU rendering checks, including
alpha textures, stalled command delivery and cache misses. The unfiltered LCD
scanout tests and all 177 hardware mixer checks also pass.

The preceding `halflife-trim100-blend-s2` fit reaches **90.07 MHz at slow 85 C**
and **90.40 MHz at slow 0 C**, with the PLL configured for **100 MHz**. It uses
17,945/18,480 ALMs, 305/308 RAM blocks and 50/66 DSP blocks. At 100 MHz, worst
setup slack is **-1.103 ns** and worst hold slack is **+0.121 ns**; only the two
slow-corner CPU/GPU setup groups fail timing. This meets the requested roughly
90 MHz Fmax target but remains an overclock, with physical stability and FPS
unmeasured. The bitstream SHA-256 is
`5babe71c323fae19b783c1aa24a80e4d47d952995d4862ef37338d643055f37b`.
The first trimmed fit reached 87.67 MHz; registering the blend products separately
raised the worst-corner limit to 90.07 MHz. See the project's `experimental.json`
and `build/halflife-100mhz-verification.json` for the build and test receipts.

The `0.4.8` polygon-offset update uses a separate project:

```sh
make -C src/halflife/fpga experimental \
  CORE_BUILD="$PWD/build/halflife-offset100-s2" CLOCK_MHZ=100 FIT_SEED=2 \
  WIDE_GEOMETRY=1 TRIM_UNUSED=1 BLEND_REGISTERS=1 POLYGON_OFFSET=1 \
  TIMING_TARGET_MHZ=90 USE_QUARTUS_CONTAINER=0 USE_FIRMWARE_CONTAINER=0
python3 tools/build_qsim.py --polygon-offset
python3 tools/test_gpu_rtl.py --fragment-project build/halflife-offset100-s2 \
  --out build/gpu-offset-rtl
make -f src/halflife/validation.mk gpu-fragment-sweep \
  POLYGON_OFFSET=1 FRAGMENT_GAMEPLAY=build/offset-gameplay
```

The best completed offset fit reaches **88.39 MHz**, with setup slack **-1.313 ns**
and hold slack **+0.121 ns** at the configured 100 MHz clock. It uses
18,131/18,480 ALMs, 305/308 RAM blocks and 50/66 DSP blocks. This is slightly
below the 90 MHz target; it does not establish 100 MHz timing closure. The
matching build/RTL receipt is `build/halflife-offset100-verification.json`.

The explicit `experimental` target writes `os30-experimental-100mhz.rbf_r` and
`experimental.json`. It records both slow-corner Fmax values and every failed
timing check at the actual 100 MHz clock. A 90 MHz Fmax does **not** establish
100 MHz timing closure or physical stability. `qualification.json` continues to
report the actual timing result, and normal SDK publication and release packaging
still require complete timing closure. The experimental file is separate from
the qualified 85 MHz SDK and SD image.

Package this experiment with the existing gameplay-tested executable and deploy
it explicitly with the following commands. The original SDK publication and its
85 MHz package remain separate. The experimental package retains the failed
100 MHz timing result, verifies the matching OS/loader and RTL test receipts,
and uses the normal incremental installer to preserve saves and skip the
existing Valve archive.

```sh
python3 tools/package_experimental.py \
  --base build/halflife-fragment-pocket.zip \
  --core build/halflife-offset100-s2 \
  --verification build/halflife-offset100-verification.json \
  --gameplay build/offset-gameplay/verification.json \
  --qsim build/qsim-offset-fast/qsim \
  --output build/halflife-experimental-100mhz-pocket.zip
python3 tools/stage_pocket.py \
  --package build/halflife-experimental-100mhz-pocket.zip \
  --out build/pocket-experimental-100mhz-sd
python3 tools/deploy_pocket.py --experimental \
  --source build/pocket-experimental-100mhz-sd \
  --package build/halflife-experimental-100mhz-pocket.zip \
  --sd /path/to/card
```

The qualified build's `build/halflife-fragment-pocket.zip` contains both the new ELF and
FPGA image, source archives and verification receipts, without Valve data.
`build/pocket-fragment-sd/` also includes your local licensed game data. Copy its
**Cores**, **Assets** and **Platforms** folders onto the SD card together, or use
the incremental installer for the already staged build:

```sh
make -C src/halflife gpu-fragment-check SDCARD=/path/to/card  # read-only: list missing/changed files
make -C src/halflife gpu-fragment-copy SDCARD=/path/to/card   # copy only those files, verify readback
```

These commands check that the staged ELF, FPGA and game data match the tested
package. They do not rebuild or repackage it. The installer compares SHA-256
contents, reports copied/skipped file counts and bytes, and leaves identical
files untouched even if their timestamps differ. The
core version ends in `gpu85`; installing only the ELF leaves the old FPGA's CPU
fallbacks active. Existing Pocket-managed saves are not included or replaced.

The matched underwater c3a2b run drops from **334.49 to 21.19 million modeled CPU
cycles per frame (93.66%)**, with equal sampled game states. The enabled run
records zero software triangles, software pixels, or CPU lightmap composites.
See `build/gpu-fragment-fog-benchmark/verification.json` for exact inputs and
frame ranges. This is not a hardware FPS measurement. Compared with the CPU
fallback, the final captured frame has a mean absolute RGB channel difference
of 4.29/255; GPU perspective approximation and RGB565 rounding are not pixel
identical to the CPU shader. Fog-table tests bound factor error below one green
RGB565 unit before subsequent color operations for the tested configurations.

The earlier fragment-only build's four short stationary scenes cost 18.66, 19.91, 16.23 and 23.92 million
modeled CPU cycles respectively, 14–42% below the preceding native build. They
still cost more CPU time than the span renderer in the table above; GPU work and
SDRAM contention are not timed by qsim. Their exact results are in
`build/gpu-fragment-final-benchmark/verification.json`.

The CPU still runs gameplay, physics, BSP visibility, skeletal animation poses,
fallback skinning, model lighting, dynamic lightmap construction, clipping and precision
fallbacks, texture uploads, command preparation and audio. Unsupported blend
factors, varying vertex alpha, non-power-of-two textures, unusual fog ranges and
color masks retain software rasterization. `gl_pocket_fragment 0` disables the
extension for comparisons. The static prelit texture cache defaults off on the
extended GPU because lightmaps no longer need a CPU composition sweep.

The current extended-GPU gameplay suite passes 116 runs (103 map spawns and 13
scenarios), totaling 5,721 frames with zero recorded software triangles, software
pixels or CPU lightmap composites. `tools/measure_fragment_sweep.py` checks the
original receipt and log hashes before producing `offload-summary.json`.
These counters cover instrumented rendering fallbacks; initialization clears
are separate. The staged GPU passes 621 color/depth comparisons with the real
command-ring/cache configuration, batched overlapping triangles and live
switches between SDRAM and a delayed fast-texture interface model. Its extracted
blend RTL also passes all 7,864,320 RGB565 channel/alpha combinations against
exact integer division. These checks do not exercise the physical memory PHY.
Geometry cases cover fractional positions, distant projection, guard-band
crossings and all winding modes. The output-queue stress case fills the queue
under rasterizer backpressure, wraps its pointers and verifies a final draw
using the last upload. Queue capacity is asserted on every simulated clock.

### Installing the SDK build

Point `prepare-data` at your own Half-Life `valve` directory (for a Steam install,
`~/.local/share/Steam/steamapps/common/Half-Life/valve` on Linux):
`make -C src/halflife prepare-data VALVE=/path/to/valve`. The prepared data goes
to `build/game-data/`. The converter leaves the Steam
installation unchanged. It merges retail PAKs and loose files, normalizes names,
checks bounds and required files, and excludes desktop binaries, personal configs,
existing saves and addon directories.

Copy **Cores**, **Assets** and **Platforms** from `build/pocket/halflife/` to the root of
the Pocket SD card, then launch Half-Life in openFPGA. This local folder includes
your licensed game data. The separate `halflife-fragment-pocket.zip` includes no Valve data;
when using that ZIP, also copy your `hlvalve.pak` into `Assets/halflife/common/`.
`make copy` also discovers a single mounted Pocket card when `SDCARD` is omitted.
It builds and installs the GPU renderer; use `make -C src/halflife gpu-fragment-copy` for
the separately staged, gameplay-qualified package. `make -C src/halflife deploy` installs the already assembled SDK
build without rebuilding it. Both deploy paths compare application/core contents
and copy only changed files. An existing, matching-size `hlvalve.pak` is kept
without reading or checksumming it on the SD card. Missing or truncated archives
are copied and verified. Use `--verify-game-data` with `tools/deploy_pocket.py`
to request a full archive comparison. The receipt lists skipped archive checks
under `unverified_files`. Local staging still checks its inputs and skips unchanged files.
The installer rejects incomplete builds and read-only destinations, verifies the
runtime and copied files, and preserves existing saves and unrelated cores.
For a read-only comparison of the SDK build, run
`python3 tools/deploy_pocket.py --sd /path/to/card --dry-run`.
No physical device is modified by the build or stage commands.

Version `0.3.1-dev` (and `0.3.1-dev-gpu85`) keeps the text console visible
while mounting game data, restoring saves and initializing the engine. It
switches to the game framebuffer after the first completed presentation.
The GPU waits for that first frame once; later frames retain asynchronous
submission. If startup stalls, the last visible line identifies the loading
stage. This fixes hidden startup diagnostics; physical boot still needs testing.
`make -C src/halflife boot-test` checks both renderers' menu presentation and verifies that
invalid game/UI archives leave their errors on the terminal in simulation.

## Weapon model and moving lights

The view model is drawn by the GPU's vertex worker like any other model. The
engine gives it a depth range of its own, which every GPU path refused, so the
CPU projected about 1,200 triangles per frame. Now the depth buffer is cleared
before it (translucent water is drawn first; nothing after the weapon uses
depth) and camera space is enlarged 32 times around the eye: the same picture,
at distances where the fixed-point transform is accurate. Its arms reach behind
the near plane, so packets are decided by their own bones: off screen, GPU, or
CPU near clipping. The pose computed for its events is reused to draw it.
`gl_pocket_weapon 0` restores the CPU path.

A moving light (flashlight, muzzle flash, explosion) is added to a face's own
luxels, and the lightmap unit draws the face in one pass; the first frame
without the light restores it. Faces the light does not reach are left alone.
Faces with decals and those the unit refuses keep the second pass.

Whole-frame replay through the GPU RTL at lamp-dense spots of five maps, mean ms
per frame before and after: pistol 58.6 / 56.8, flashlight 51.1 / 50.4, MP5 firing
64.9 / 64.0, gluon gun 73.0 / 70.6, tau cannon 91.0 / 88.5. CPU time alone falls by
2 to 5 ms with a weapon. Not measured on a device.

Both changes uncovered a cache error in released builds: a mesh drawn by the
studio path and by the vertex-array path (while a muzzle flash lights it) shared
one packet layout, and triangles of characters and guns went missing or were torn.
Each path has its own entry now.

## Firing, debris and sparks

Shell casings, gibs and splinters went through the full path of an animated
character, close to 1 ms of CPU time for a 20-triangle piece:

- 94 of the 110 small single-sequence models never move against themselves. Their
  bones are posed once (`src/halflife/platform/rigid_pose.c`) and only those the selected
  body uses are placed. `cl_pocket_rigid 0` restores the normal path.
- Debris off screen is rejected by a sphere before its matrix is built, and nearby
  debris, gibs and pickups reuse their floor light for up to 4 frames (8 at rest)
  within `r_pocket_nearlight` units (24; 0 exact).
- Light from muzzle flashes is added per normal, not per drawn corner, so lit
  meshes, the firing weapon first, stay on the GPU path.

The tau cannon leaves about a hundred glow sprites. Those outside the view are
dropped before the depth sort, the sort merges indices instead of calling `qsort`,
a sprite at rest keeps its visibility answer, and line of sight is asked every
other frame, so a spark can appear or go one frame late. `r_pocket_debris 0`
restores the exact flash light, the early rejection and the sight test.

The table of objects hidden behind walls (`r_pocket_occlude`) keys records by an
object's address but must not depend on it: with places chosen by address, objects
evicted each other in one heap layout and not another, so one extra start-up
allocation changed which hidden models were drawn (intro frames 227-243). The table
is now open-addressed: a record lives until the level changes, a full table drops
only records idle for 64 frames, and an object that still finds no room is drawn.
The sample corner of a small model follows the order objects were first tested, not
their address. `src/halflife/tests/test_occlusion_slots.py` checks two address layouts against a
reference; the same ELF now renders identically with extra start-up allocations.
`hot_order.txt` is rebuilt from gameplay frames only (loading subtracted); it makes
drawing about 0.5 ms faster and a map load about 1 % slower.
The link also pins the data (`tools/link_order.py` `pin_data`): `.rodata` and
`.data` end just below the 16 KiB-aligned `.bss` instead of following the code, so a
change in code size no longer moves every data object across the D-cache sets (that
alone moved unrelated scenes by up to 1 %). The gap that sat before `.bss` now sits
before `.rodata`, so the image and the level pool keep their size.

Whole-frame replay through the GPU RTL at lamp-dense spots of five maps, mean ms per
frame before and after (worst frame): no weapon 47.4 / 46.9 (96 / 95), MP5 firing
70.1 / 67.3 (132 / 124), gluon gun 71.9 / 68.8 (133 / 117), tau cannon 88.1 / 78.5
(186 / 147). The windows include breaking crates, so they are not comparable with
the numbers above. c2a5e without firing is 0.5 to 1 ms slower in the CPU model
(cache placement). Not measured on a device.

## Animation in firefights

Monsters that hold a frame, loop a sequence whose length the 10 Hz tick divides, or
share an animation state recompute identical skeletons. Exact memos now skip them; every
key holds all input bits, model memory is named by address plus a generation the engine
bumps whenever model or sequence-group memory is freed (`src/halflife/platform/pose_memo.h`):

- Client `StudioCalcRotations` local poses and engine per-bone results (now across
  ticks, keyed by trig mode too) live in rings of per-bone records sized to each model.
  `SV_StudioSetupBones` keeps the world bones of a repeated pose at the same angles and
  origin.
- Slerp angles (`acos` and its sine) are memoized by the cosine; the two fractional
  sines skip the trig table. Client `AngleQuaternion` and `pfnMakeVectors` keep results
  by angle bits.

None of the memo storage (348 KB) is static: static data shrinks the level pool on every
map, and on `c2a5e` it cost the renderer its LOD data and 20 GPU rigs. `memo_storage.c`
takes one block 16 frames into play, only when the pool keeps the room optional warming
keeps (1.5 MiB plus twice the block; required allocations can reclaim it), returns it when the next level
loads, and hands it to any required allocation that runs short. Without it every memo
computes as the original code. Of the measured scenes, `c2a5e` and `c4a3` play without it
(c4a3 gives up about 1 ms a frame). `tools/measure_cpu_workloads.py` now also fails a case
whose last `HLP_MEM` line shows more allocation failures, or fewer rigs or LOD bytes, than
the control.

Five fighting grunts (`src/halflife/tests/gameplay/grunts.cfg`): 7.4 ms less CPU per frame in the
model, worst frame 228 -> 207 ms. Not measured on a device.

Release 0.5.1 adds five smaller exact savings:

- Studio bone matrices and vertex lists go straight into one GPU queue reservation,
  with the vertices next to the triangle indices so one indexed fetch covers both
  (`pocket_studio_skin.inc`).
- The bounds of an animated model are computed while its vertices are packed
  (`pocket_studio_dense.h`).
- Sound updates, silence checks, mixing and spatialization visit only the channels
  in the used-channel bitset (`pocket_hw_audio.inc`).
- An untouched stereo ring that is already silent is reused instead of cleared again
  (`src/halflife/xash/audio.c`).
- Delta encoding decides the common unchanged fields inline and sends the rest to the
  original comparator (`tools/build_xash.py`, `src/halflife/tests/test_delta_shortcut.py`).

Together they take 1.1 to 3.0% of the CPU time off each measured scene (grunts
126.0 -> 124.1 ms, `c4a3` 66.8 -> 65.3 ms), with identical pixels, depth, audio and
game state. Not measured on a device.

## Clears and memory

- The colour buffer is not cleared when the world covers the whole view: the eye is in
  a non-solid leaf, the viewport is the full screen, and no overview or wireframe is on.
  A hairline crack between faces then keeps the pixel of an earlier frame instead of
  grey; the one larger gap found (about 100 pixels in `c4a3`) blends in. `gl_pocket_clear 1`
  fills the buffer every frame.
- Depth for the weapon model is cleared only in a rectangle that holds it, not over the
  whole screen. The picture is the same.
- Auto-aim stops at the last entity in use, the weapon model no longer saves bones
  nobody reads, and model-name lookups remember their last answers.

Code and data share memory with the level; `c2a5e` ran out and fell back to a slower
path. 1.4 MB went back to it:

- The 393 source files in `src/halflife/cold_units.txt`, which take under 0.02 % of
  gameplay and 0.3 % of map loading each, are compiled with `-Os`. Add a file only after
  profiling it: `-O2` for everything makes collision traces 2 to 3 ms slower.
- The SDK's colour tables, unused with RGB565 output, have one slot instead of 16 (`OF_GPU_PALOOKUP_SLOTS`, set in
  `of_emit_q2.c`; the guard in the bundled `of_gpu.h` is not in the published SDK yet).
- Texture names hold 128 bytes (the longest in the game data has 65), the lightmap work
  buffer is 64x64 with a check, and Quake alias models, which the game does not have,
  are refused.

Whole-frame replay through the GPU RTL, same spots as above, mean ms per frame before
and after (worst frame):

| Scene | Five maps | `c2a5e` |
| --- | --- | --- |
| No weapon | 46.9 / 45.4 (95 / 92) | 45.0 / 35.4 (81 / 71) |
| Flashlight | 52.6 / 51.3 (98 / 94) | |
| Pistol | 59.2 / 56.7 (106 / 103) | 56.0 / 45.6 (93 / 82) |
| MP5 firing | 67.3 / 64.9 (124 / 120) | 63.5 / 53.8 (101 / 89) |
| Gluon gun | 68.8 / 66.4 (117 / 113) | |
| Tau cannon | 78.5 / 75.9 (147 / 143) | 73.9 / 63.9 (115 / 110) |

Not measured on a device.

## Slow areas

Found by a sweep in the simulator: a full turn at up to 24 walkable places on each of
97 campaign maps, monsters awake (1,934 places). Estimated frame time, before / after:
median place 50.8 / 50.2 ms, slowest twentieth 83 / 74, slowest hundredth 103 / 91; frames
above 150 ms of CPU time 1,056 / 283. Not measured on a device.

- **Water** is stored as patches of up to 32 shared corners in the GPU's fixed point
  (`pocket_water_mesh.h`), each with its own box. Level water made only of squares used
  to send every corner through the CPU, also when nothing of it was on screen: about
  20 ms a frame on `c2a5`, `c1a1b` and `c4a3`, and up to 1 MB of level memory. Waves and
  texture motion agree with upstream to one step of its sine table.
  `gl_pocket_watermesh 0` (before the map loads) restores the old storage.
- **Holes in water near the eye**: pieces of one draw that need the CPU path shared a
  cache of transformed corners, so later pieces repeated earlier ones. Since the screen is
  no longer cleared, old pictures showed through. The cache starts anew per piece.
- **Entity snapshots**: server and client keep 4x96 records instead of 4x64
  (`HLP_SNAPSHOT_ENTITIES`). With 128 or more visible entities every update was encoded
  from scratch, 25 ms a frame (`c1a2`). The most seen on the sweep is 132.
- **Monsters' detours** share 160 steps per frame (`sv_pocket_plan`, 0: unlimited). A
  monster looking for cover tried up to eight detours for each of a dozen places, 1,500
  steps and 300 ms in one frame. A search that runs out fails like any other, the routes
  over the node graph are tried next, and it continues with the next detour when asked
  again. Monsters move and find routes about as often as before.
- **Many monsters.** Three fixed-size caches of the model path gave way at once when a fight
  grew, so each further monster cost several times the one before:
  - GPU packets of characters: a packet knew four of its slots and searched all 512 for the
    next. Two linked lists find a matching or the oldest free slot directly, and the pool
    grows to 1,024 slots when memory allows (`pocket_model_packets.inc`).
  - Meshes: 16 sets of 8 entries, in which the parts of one soldier already pushed each other
    out. Now one pool of 256 entries that never drops what is in view (`pocket_gl_topology.inc`).
  - Bones per frame (512, now 1,024) and bodies with known bounds (128, now 512); what did not
    fit was posed by the CPU. Counters in the `HLP_MEM` line show if a limit is met again.

  CPU time with one more monster every second in view, before / after: 5 alien slaves
  123 / 105 ms, 11 soldiers 224 / 184, 18 houndeyes 142 / 89, 22 soldiers 378 / 179.
- **Monsters in step** (stutter). The game gives every monster its own moment to think, ten
  times a second. The engine moves an overdue think to the start of the frame, so one frame
  longer than 100 ms put all monsters in the same frame, for good: typically ten at once in
  the long frames and none in the frames before them. A frame that did its share now leaves
  the next monster to the following one, at most one frame late (`pocket_think_spread.inc`,
  `sv_pocket_spread 0` restores the old order). Detour searches take at most 64 steps per
  think (`sv_pocket_plan`), and a task that failed only for lack of steps goes on at the next
  think, up to three times, instead of failing. On the 14 maps with the most long frames,
  with the clock following the estimated frame time: frames over 30 ms longer than their
  neighbours 4.2 -> 2.2 %, mean difference between two frames 12.4 -> 7.9 ms, mean frame
  time unchanged. Thinks, shots and attacks stay within the spread of repeated runs.
- **Per-monster work** (each zombie or soldier in view cost 6-7 ms of CPU per frame, the held
  weapon 7.8 ms). Same pictures, frame hashes equal on 720-frame crowd runs:
  - Model lighting divided by a constant for every normal (23 cycles waiting each); now a
    multiply with an exact correction, equal to the division for all 3.2 billion finite
    inputs, and two normals per loop step without branches (`pocket_studio_kernels.h`).
  - The bounded sine/cosine of the animation code divided twice by constants; now it
    multiplies by their reciprocals (within its tested error bound, `render_math.h`).
  - Each bone was multiplied twice, once for the bone and once for the light transform;
    with equal parents (always, except under distortion/hologram/explosion effects) the
    second is a copy of the first.
  - Autoaim read two fields of every edict each frame (about 1 ms in large levels); it now
    visits only edicts whose takedamage may be DAMAGE_AIM. Every store goes through a write
    barrier, bulk stores rebuild the set (`sv_pocket_aimskip 2` checks it every frame).
  - Distant poses are kept for 20 models of up to 80 bones (was 8).
  8 zombies in view 87 -> 83 ms, 6 soldiers 109 -> 105, the 14 busiest campaign maps
  51.3 -> 50.3 ms. Tried and not kept: GPU skinning of near models (slower than their CPU
  path), other CPU tuning/scheduling options (no gain in the timing model), limbs of models
  4-10 m away at 10 Hz (0.6 %, not worth the less fluid animation).
- **Short traces** of one neighbourhood start at the node of the collision tree that holds
  it and test the entities found for the last one (`pocket_hull_region.inc`,
  `pocket_clip_region.inc`); results are identical bit for bit.
- **Firefights** (five grunts against the player: the collision functions took 15.3 ms of a
  152 ms frame, now 11.7). Bullets test every hitbox of a monster they pass near; a hitbox after the
  first that the bullet misses by more than a unit is skipped, as its walk could not change
  the result (`pocket_hitbox_miss.h`, a separating-axis test in the box's own planes). The two
  planes of a hitbox axis are built together. The 16-bit collision walk keeps the hull in
  registers; on the world's hulls, whose planes are checked when a map loads, it compares
  plane values with distances directly, chooses a child without a branch and learns whether
  the far side of a split is solid from the walk of that side instead of a separate descent
  (`tools/specialize_hull.py`). World-only traces of shells and gibs skip the entity loop, and
  the portal walk is skipped until a map links a portal. Results are identical bit for bit;
  `src/halflife/tests/test_trace_bounds.py` compares the walks and the hitbox rejection with Xash's own code.
- **Autosaves** stopped the game for 1.2 to 1.8 s, and again a few seconds later. Collecting
  the state takes one frame of 0.5 to 0.65 s; compression and then the writing of the save
  memory follow in slices of about 10 ms per frame (`src/halflife/xash/storage.c`,
  `hlp_vfs_commit_tick`), 6 to 9 s in all. The previous checkpoint stands until the last step;
  a slice waits for a background read that is under way, because both use the same memory
  chip. Saves made by the player, quitting and level changes write at once (2 to 3 s when the
  memory is nearly full). The picture of a save is 160x120.

  Writing had been free in the simulator. The system's own loops, run on the CPU RTL with the
  memory chip model, take 11.5 ms per 32 KiB written and 4.7 ms per 32 KiB read; a checkpoint
  of nearly full save memory is 0.75 s with them. Measured with that cost, reads delayed by
  2 million instructions per 64 KiB and the clock following the frame time: no frame over
  90 ms while an autosave is written, before one of 720 to 765 ms.

Background reads never made the simulated game wait, also with 25 ms and more per request
(1.2 million instructions per 64 KiB). A level change still reads 13 to 19 MB in 260 to
390 blocking requests, one after the other with the processing (5 to 8 s of CPU time).

## Controls

The layout follows the Quake port. L1 and R1 are modifiers, and Select adds
the extra actions Half-Life needs.

| Button | Alone | With L1 | With R1 | With Select |
| --- | --- | --- | --- | --- |
| D-pad Up/Down | Walk forward/back | | | Look up/down |
| D-pad Left/Right | Turn | Strafe | | Turn |
| A | Fire | | Look up | Alternate fire |
| B | Use | | Look down | Last weapon |
| X | Jump | | Next weapon | Flashlight |
| Y | Crouch | | Previous weapon | Reload |
| L / R | | | | Previous/next weapon |
| Start | Pause menu | | | Quicksave |

Docked controllers also have R2 for fire, L2 for alternate fire, R3 for the
last weapon and L3 to lock crouch; the left stick walks and strafes and the
right stick looks.

A face button's action is decided when it goes down: pressing or releasing
Select or R1 later does not change what a held button does. So Up/Down keeps
walking or looking, and fire can be held while R1 + B or Select + Up aims.
L1 is read while held, so pressing it during a turn turns it into a strafe. A button held when the
menu opens or closes does nothing until it is pressed again; walking goes on.
Quickload is in the menu only (Load Game, the quicksave entry).
Crouch + jump while running is the long jump once the module is picked up;
crouching in the air reaches higher ledges.

Turning and looking with the D-pad start slow (a one-frame tap turns 1.3
degrees) and reach full speed after 0.45 seconds. Auto-aim is on
(Configuration, Controls, advanced: `sv_aim`); the game ignores it on Hard.

For consistent turning below 10 FPS, add `-pocket-realtime-look` to `ARGS=` in
`Assets/halflife/common/halflife.ini`. A held D-pad direction or right stick
then uses the full engine frame time. New presses and reversals keep the
100 ms limit, and pausing, opening a menu or loading a level resets the hold.
Remove the flag to restore the 100 ms limit on every frame. This option
affects the camera only. The world still uses `sv_pocket_maxticks`.

Docked controllers: the sticks move and look, R2 fires, L2 is alternate fire,
L3 locks crouch until it is pressed again, R3 is the last weapon. Weapon cycling
selects immediately. In menus the D-pad moves, A selects and B goes back.
The main menu uses bitmap text sized for the 320×240 display.
Its background is the game's own artwork: the 2023 layout when the data has it,
otherwise the classic 800×600 one, reduced once at startup to a single 320×240
picture. Data without either keeps a plain gray menu.

## Saves

Two alternating banks in slots 10–14 and 15–19 hold compressed configuration,
game saves and thumbnails, with a checksum and generation counter. A damaged or
incomplete new bank leaves the previous checkpoint available. Writable RAM is
capped at 4 MiB; each compressed checkpoint must fit 1.25 MiB minus its header.
Checkpoint compression streams through a fixed-size workspace. A sizing pass
rejects oversized snapshots before either existing bank is changed.
Saves are compressed at the fast level. During play a checkpoint that does not
fit is rejected at once, without a slower denser re-encode; delete a save to
make room. Only the one-time migration of a bank written by an earlier core
(at boot) re-packs its largest records densely, so a bank that fit before
stays saveable.
Writable files grow in small linked blocks, avoiding whole-file reallocations
and their temporary second copies during saves.
Failed writes and oversized checkpoints report `HLP_SAVE_ERROR` and preserve the
previous checkpoint. Full-campaign save growth has not been qualified.

One older automatic save is kept (`autosave01`), no older quicksave. The engine used to
raise the counts in `gameinfo.txt` to two each, and three automatic saves with a manual
one filled the memory: the next save stayed in RAM and was lost on quitting, without a
word. When a checkpoint does not fit, the oldest numbered automatic save or quicksave is
removed and it is tried again; saves the player made are never removed. If it still does
not fit, the game says so on the screen. About three to four large saves fit.

Intermediate `.HL?` transition files remain in RAM; Xash reconstructs them when
loading a `.sav`. The ten `halflife_*.sav` files on the card are storage chunks,
not desktop Half-Life saves. Packages never contain or overwrite these chunks.
Exit using the game's Quit menu to finish saving. Sleep is disabled.

## Validation

`build/gameplay-simulation/verification.json` records the exact executable,
simulator and asset hashes, results, framebuffer hashes and heap boundaries.
Each run preserves its command, console log and machine summary. The tests cover:

- Starting New Game with the real menu and controller input service.
- Movement, turning, vertical aiming, jumping, crouching and weapon switching.
- Primary/secondary fire and reload; combat and chapter tests grant weapons with the
  game's `impulse 101` command.
- Quicksave, moving away, quickload, independent checkpoint decoding, and loading
  the same save after a full simulated CPU restart.
- The scripted introductory tram crossing at least three level boundaries, plus
  seven varied maps loaded consecutively in a single CPU session.
- Scripted landmark transitions preserving inventory and ammunition across all
  ten On A Rail maps, including a branch return, then quicksave and CPU restart.
  This test uses scripted landmark placement with damage and player collision disabled.
- Saving and restarting in the dense `c2a5e` map and loading Nihilanth's
  autosave in `c4a3` within the same memory limits.
- Spawning and running the packed campaign and training maps within the real
  application memory range. This is **not a full campaign playthrough**.

Additional checks:

```sh
make -C src/halflife test vfs-test   # ASan/UBSan platform/filesystem, asset and package checks
make -C src/halflife mixer-test     # patched mixer precision and source-boundary checks
make -C src/halflife hlsdk-test     # client/server export ABI and entity constructors in RV32
make -C src/halflife engine-test    # synthetic menu/audio boot without licensed assets
python3 tools/profile_game.py  # CPU cost model, not a hardware FPS measurement
python3 tools/benchmark_renderer.py --baseline /path/to/previous/halflife.elf
python3 tools/test_gpu_rtl.py --core ../openfpgaCore
```

The filesystem tests cover shared offsets, sparse writes, stdio, rename/unlink,
failed-write recovery, bounds, multi-slot checkpoints and damaged-bank recovery.
LeakSanitizer is disabled because this environment traces processes.

The local qsim additions model controller reports and persistent NV slots, capture
CPU RGB565 frames, implement `clock_gettime64`, and accept the file idle hook.
Cache checks run in strict mode with seeded memory and a delayed GPU. The full
gameplay sweep defaults to `--gpu-mode 2`, exercising the Q16 projection used by
the SDK OS30 image; the benchmark also checks Q29 and the CPU fallback.
The RTL test checks packed-color byte lanes, clamps, perspective, alignment and
700-span lists against the OS30 feature configuration. It records exact RTL inputs;
this is not verification of the FPGA bitstream or physical timing.
SD DMA latency, audio underruns,
FPGA timing and the physical display are outside these tests. The OS25 timing model
can identify expensive code but does not qualify the OS30 runtime's frame rate.

## Implementation and sources

This core uses the SDK's **OS30 FPGA system**, with a static RV32IMAFC / ILP32F
application. The SDK lives in `src/sdk/`, copied unchanged; `scripts/`, the Pocket
runtime and `src/halflife/Makefile` follow the other game ports' layout. Runtime
SHA-256 pins and the SDK publish manifest prevent mixed firmware/bitstream sets.
Video is 320×240 RGB565; the hardware stream voice resamples the engine's 44.1 kHz mix to
48 kHz stereo. WAV and MP3 are supported. Optional Ogg codecs, network voice,
multiplayer transports and video playback are excluded; local client/server
loopback remains enabled.

The application range is `0x10400000..0x13a00000`. The optimized static image occupies
about 13.6 MiB, leaving about 40.4 MiB for allocations. Engine state, renderer buffers,
BSP arrays, game modules, menu and temporary files use separate dlmalloc arenas
backed by one shared page pool. It is mapped once, at the first allocation, and
takes the whole heap except 640 KiB for musl's other users (file handles, stdio;
about 270 KiB measured over the campaign): the kernel never merges unmapped
regions, so growing on demand lost memory for good. Small arena segments, which
one long-lived object can pin across maps, fill the pool from the bottom; map
arrays, textures and staging buffers come from the top. Decal polygons and the
decal, HUD and menu pictures live in the persistent client arena. The gameplay
regression loads every campaign map in one session to keep this honest.
World memory grows for the current BSP and resets on unload; old model/sample
caches are released before loading the next map. Large renderer and temporary
file buffers return their pages for reuse when freed.
Save workspace and file-copy buffers are bounded; completed transition-save
scratch data is released before loading the next world.
Per-buffer audio mixing uses fixed-point phase stepping to avoid software double
arithmetic while retaining double-precision long-running channel cursors. Device
resampling uses the exact 147/160 ratio, tested sample for sample against the
original calculation. Model/UI textures omit mip levels their drawing paths do
not use; world textures retain all four levels.

World rasterization batches prelit surface spans into the GPU. Xash's internal
16-bit color is not RGB565, so two indexed byte lanes preserve it for the final
display conversion. The renderer checks capability bits, verifies an actual GPU
copy, and falls back to CPU rendering if the probe fails. Only one translation
unit owns SDK GPU state. Fences and cache flush/invalidation protect framebuffer
and texture ownership, including texture-cache reuse and translucent CPU draws.

CPU optimizations include paired RGB565 stores, ordinary-UV fast paths, bounded
float trigonometry for visual transforms, reusable vertex projections and `-O3`.
Gameplay and long-running clocks retain their original precision. The trig kernel
is checked at 2,000,001 angles against libm, and display conversion covers every
16-bit color, alignment and tail length. The benchmark checks identical rendered
frames with the vertex cache disabled. No resolution or texture-detail reduction
is enabled. Console cvars `sw_pocket_gpu` (0 CPU, 1 auto, 2 Q16) and
`sw_pocket_vertices` (0/1) support comparisons. `build/renderer-benchmark/verification.json`
records per-map CPU costs and GPU/CPU image differences; its numbers are not device FPS.

The 0.3 benchmark uses 40 active frames per scene, discards loading/warmup, and
compares the previous 0.2 ELF with Q16 GPU rendering. Median estimated CPU cycles:

| Scene | Previous | Optimized | Reduction |
| --- | ---: | ---: | ---: |
| `c1a0` | 19.51 million | 13.09 million | 32.9% |
| `c1a3a` | 22.16 million | 15.18 million | 31.5% |
| `c2a5e` | 19.11 million | 14.27 million | 25.3% |
| `c4a3` | 29.58 million | 23.56 million | 20.3% |

GPU perspective subdivision/quantization differs from the software sampler. In
these frame-40 comparisons the mean absolute RGB-channel difference is 0–0.323
on a 0–255 scale. Game-state samples match across CPU/GPU paths. GPU latency and
shared memory contention are not timed, so the table cannot predict Pocket FPS.

| Source | Commit |
| --- | --- |
| [Xash3D FWGS](https://github.com/FWGS/xash3d-fwgs) | `00d9514ca6f3b5085e85dd6d78e81ffe590a9740` |
| [hlsdk-portable](https://github.com/FWGS/hlsdk-portable) | `6c168fc79d95c8ffb934fa37aaafbbd424e03c1a` |
| HLSDK FreeVGUI | `73bfb4659f3d9eb28b79e5b26baea8c6b888d5eb` |

User-provided vendor checkouts are preserved. Platform patches live in generated
overlays. Receipts record actual submodule commits, dirty status and compiler input
hashes; the supplied Xash submodules differ from some superproject pins. `make -C src/halflife fetch`
can clone missing checkouts when networking is available.

`Source/halflife-engine-source.zip` inside the distribution includes sources, the
frozen SDK, runtime and notices. `make -C src/halflife game` works from that archive without Git.
Simulator source is included under `src/halflife/tools/qsim`: the frame model used for the
performance and pixel-exact work (provenance in `src/halflife/tools/qsim/README.md`).
`tools/build_qsim.py` builds its variants and installs the `tools/qsim_*.c` model
files; `--core build/halflife-core` models exactly the staged core's GPU
profile (caps word, clock, gc and lean os30 decode), which is how
`gpu-fragment-sweep`, `gpu-fragment-rtl` and `boot-test` build theirs.
`QSIM_SOURCE` or `QSIM` can select another checkout of that model or a prebuilt binary. Bootstrap records the exact imported files in
`src/halflife/vendor/reference.json`; override `SDK_SOURCE` or `CROSS` as needed.

The earlier diagnostic remains available as `make -C src/halflife diagnostic simulate platform-package`.
Its color bars and tone test are separate from the game. See `NOTICE` and `LICENSES`
for source and runtime license terms. Other ports' FPGA runtime qualification
does not establish Half-Life hardware compatibility.
