# SPDX-License-Identifier: Apache-2.0
# Half-Life diagnostics and qualification. Run from the repository root with
# make -f src/halflife/validation.mk <target>; the SDK Makefile owns normal builds.
.DEFAULT_GOAL := test
PYTHON ?= python3
SDK_SOURCE ?= ../openfpgaSDK
CORE ?= halflife
RENDERER ?= gpu
SDCARD ?=
CROSS ?= riscv64-elf-
HOST_CC ?= cc
QSIM ?= build/qsim/qsim
QSIM_SOURCE ?= src/halflife/tools/qsim
GAME_DATA ?= build/game-data
VALVE ?=
FRAGMENT_PROJECT ?= build/halflife-core
FRAGMENT_GAMEPLAY ?= build/gpu-fragment-gameplay
WIDE_GEOMETRY ?= 1
POLYGON_OFFSET ?= 0
FRAGMENT_PROFILE := $(if $(filter 1,$(POLYGON_OFFSET)),offset,$(if $(filter 1,$(WIDE_GEOMETRY)),wide,alpha))
FRAGMENT_QSIM := build/qsim-$(FRAGMENT_PROFILE)-fast
# The gameplay sweep models the staged core's GPU exactly: build_qsim.py reads
# its Half-Life profile (extensions, fast texture bank, gc commands) from the
# core's variant registry. FRAGMENT_QSIM keeps the name package_engine.py checks.
FRAGMENT_SIM_FLAGS := --core "$(FRAGMENT_PROJECT)" --output $(FRAGMENT_QSIM)
FRAGMENT_CLOCK_MHZ ?= 85
FRAGMENT_FIT_SEED ?= 2
SDK := src/sdk
# Written by tools/bootstrap.py and tools/record_sdk_publish.py when the SDK is imported.
IMPORTED := src/halflife/.sdk-imported
OBJ := build/obj
ARCH := -march=rv32imafc -mabi=ilp32f
WARN := -Wall -Wextra -Werror
CPPFLAGS := -Isrc/halflife/platform -I$(SDK)/include
CFLAGS := $(ARCH) -std=c11 -O2 $(WARN) -ffunction-sections -fdata-sections \
	-fno-strict-aliasing -fno-tree-loop-distribute-patterns \
	-falign-functions=16 -falign-loops=8 -nostdinc -isystem $(SDK)/musl/include -MMD -MP
LDFLAGS := $(ARCH) -static -nostdlib -T$(SDK)/app.ld -Wl,--gc-sections \
	-Wl,--no-warn-rwx-segments
SOURCES := src/halflife/platform/input.c src/halflife/platform/audio.c src/halflife/platform/pak.c \
	src/halflife/platform/pocket.c src/halflife/platform/selftest.c src/halflife/diagnostic/main.c
OBJECTS := $(patsubst %.c,$(OBJ)/%.o,$(SOURCES)) $(OBJ)/sdk_init.o
CRT := $(SDK)/musl/lib/crt1.o $(SDK)/musl/lib/crti.o

.PHONY: bootstrap fetch diagnostic test simulate package platform-package doctor game hlsdk hlsdk-test xash engine-test boot-test vfs-test engine-package game-test game-sweep prepare-data stage mixer-test
.NOTPARALLEL: boot-test
bootstrap:
	$(PYTHON) tools/bootstrap.py --source "$(SDK_SOURCE)"

$(IMPORTED):
	$(MAKE) -f src/halflife/validation.mk bootstrap

$(SDK)/app.ld: $(IMPORTED)
	@test -f $@

fetch:
	$(PYTHON) tools/fetch_sources.py

diagnostic: build/halflife-platform.elf

$(OBJ)/%.o: %.c $(IMPORTED) src/halflife/validation.mk
	@mkdir -p "$(@D)"
	$(CROSS)gcc $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(OBJ)/sdk_init.o: $(IMPORTED)
	@mkdir -p "$(@D)"
	$(CROSS)gcc $(CPPFLAGS) $(CFLAGS) -c $(SDK)/of_init.c -o $@

build/halflife-platform.elf: $(OBJECTS) $(SDK)/app.ld
	$(CROSS)gcc $(LDFLAGS) -Wl,-Map,build/halflife-platform.map $(CRT) $(OBJECTS) -L$(SDK)/musl/lib \
		-Wl,--start-group -lc -lm -lgcc -Wl,--end-group $(SDK)/musl/lib/crtn.o -o $@
	$(CROSS)size $@
	$(PYTHON) tools/check_elf.py $@

build/platform-tests: src/halflife/tests/platform_test.c src/halflife/platform/input.c src/halflife/platform/audio.c src/halflife/platform/pak.c src/halflife/platform/selftest.c $(wildcard src/halflife/platform/*.h)
	@mkdir -p build
	$(HOST_CC) -std=c11 -g -O1 $(WARN) -Isrc/halflife/platform -fsanitize=address,undefined \
		-fno-omit-frame-pointer src/halflife/tests/platform_test.c src/halflife/platform/input.c \
		src/halflife/platform/audio.c src/halflife/platform/pak.c src/halflife/platform/selftest.c -o $@

build/zone-tests: src/halflife/tests/zone_allocator_test.c src/halflife/xash/zone_allocator.c src/halflife/vendor/dlmalloc/dlmalloc.c
	$(HOST_CC) -std=c11 -D_GNU_SOURCE -DHLP_ZONE_TESTING -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
		src/halflife/tests/zone_allocator_test.c src/halflife/xash/zone_allocator.c -o $@

build/render-kernels-tests: src/halflife/tests/render_kernels_test.c src/halflife/platform/render_math.h src/halflife/renderer/pocket_blit.h
	@mkdir -p build
	$(HOST_CC) -std=c11 -O3 $(WARN) -fno-strict-aliasing -fno-math-errno -Isrc/halflife/platform -Isrc/halflife/renderer \
		-fsanitize=address,undefined src/halflife/tests/render_kernels_test.c -lm -o $@

build/trig-cache-tests: src/halflife/tests/trig_cache_test.c src/halflife/platform/trig_cache.c src/halflife/platform/render_math.h src/halflife/platform/float_math.h \
		src/halflife/platform/memo_storage.h src/halflife/platform/pose_memo.h
	$(HOST_CC) -std=c11 -O3 $(WARN) -Isrc/halflife/platform -fno-builtin -fsanitize=address,undefined \
		src/halflife/tests/trig_cache_test.c src/halflife/platform/trig_cache.c \
		-Wl,--wrap=sinf -Wl,--wrap=cosf -Wl,--wrap=sin -Wl,--wrap=cos -lm -o $@

build/xash-audio-tests: src/halflife/tests/xash_audio_test.c src/halflife/xash/audio.c src/halflife/platform/audio.c $(wildcard src/halflife/tests/xash_stubs/*.h)
	$(HOST_CC) -std=c11 -O2 $(WARN) -Isrc/halflife/tests/xash_stubs -I$(SDK)/include \
		-fsanitize=address,undefined src/halflife/tests/xash_audio_test.c src/halflife/platform/audio.c -o $@

build/xash-performance-tests: src/halflife/tests/xash_performance_test.c src/halflife/xash/performance.c src/halflife/tests/xash_stubs/common.h
	$(HOST_CC) -std=c11 -O2 $(WARN) -Isrc/halflife/tests/xash_stubs -I$(SDK)/include \
		-fsanitize=address,undefined src/halflife/tests/xash_performance_test.c -o $@

build/qsim-audio-stream-tests: src/halflife/tests/qsim_audio_stream_test.c tools/qsim_audio_stream.c
	$(HOST_CC) -std=c11 -O2 $(WARN) -fsanitize=address,undefined $< -o $@

build/qsim-mixer-tests: src/halflife/tests/qsim_mixer_test.c tools/qsim_mixer.c tools/qsim_mixer.h
	$(HOST_CC) -std=c11 -O2 $(WARN) -fsanitize=address,undefined $< -o $@

build/gpu-color-tests: src/halflife/tests/gpu_color_test.c src/halflife/renderer/gpu/pocket_blend.h
	@mkdir -p build
	$(HOST_CC) -std=c11 -O2 $(WARN) -Isrc/halflife/renderer/gpu -fsanitize=address,undefined src/halflife/tests/gpu_color_test.c -lm -o $@

build/studio-scratch-tests: src/halflife/tests/studio_scratch_test.c src/halflife/renderer/gpu/pocket_studio_scratch.inc
	@mkdir -p build
	$(HOST_CC) -std=c11 -g -O1 $(WARN) -Isrc/halflife/renderer/gpu -fsanitize=address,undefined src/halflife/tests/studio_scratch_test.c -o $@

build/topology-tests: src/halflife/tests/topology_test.c src/halflife/renderer/gpu/pocket_gl_topology.inc
	$(HOST_CC) -std=c11 -O2 $(WARN) -Isrc/halflife/renderer/gpu -fsanitize=address,undefined $< -o $@

build/mesh-lod-tests: src/halflife/tests/mesh_lod_test.c src/halflife/renderer/gpu/pocket_mesh_lod.c src/halflife/renderer/gpu/pocket_mesh_lod.h src/halflife/renderer/gpu/pocket_lod_policy.h
	$(HOST_CC) -std=c11 -O2 $(WARN) -Isrc/halflife/renderer/gpu -fsanitize=address,undefined,float-cast-overflow $< src/halflife/renderer/gpu/pocket_mesh_lod.c -lm -o $@

build/studio-lod-data-tests: src/halflife/tests/studio_lod_data_test.c src/halflife/renderer/gpu/pocket_studio_lod_data.c src/halflife/renderer/gpu/pocket_studio_lod_data.h src/halflife/renderer/gpu/pocket_mesh_lod.c src/halflife/renderer/gpu/pocket_mesh_lod.h
	$(HOST_CC) -std=c11 -O2 $(WARN) -Isrc/halflife/renderer/gpu -Isrc/halflife/vendor/xash3d/engine -Isrc/halflife/vendor/xash3d/common -Isrc/halflife/vendor/xash3d/3rdparty/library_suffix/include -fsanitize=address,undefined,float-cast-overflow $< src/halflife/renderer/gpu/pocket_studio_lod_data.c src/halflife/renderer/gpu/pocket_mesh_lod.c -lm -o $@

build/studio-lod-zone-tests: src/halflife/tests/studio_lod_data_test.c src/halflife/renderer/gpu/pocket_lod_alloc.h src/halflife/renderer/gpu/pocket_studio_lod_data.c src/halflife/renderer/gpu/pocket_mesh_lod.c
	$(HOST_CC) -std=gnu11 -O2 $(WARN) -D__OPENFPGAOS__ -DHLP_TEST_ZONE -Isrc/halflife/renderer/gpu -Isrc/halflife/vendor/xash3d/engine -Isrc/halflife/vendor/xash3d/common -Isrc/halflife/vendor/xash3d/3rdparty/library_suffix/include -fsanitize=address,undefined,float-cast-overflow $< src/halflife/renderer/gpu/pocket_studio_lod_data.c src/halflife/renderer/gpu/pocket_mesh_lod.c -lm -o $@

test: build/studio-lod-data-tests build/studio-lod-zone-tests

build/studio-skin-tests: src/halflife/tests/studio_skin_test.c src/halflife/renderer/gpu/pocket_studio_skin.inc src/halflife/renderer/gpu/pocket_studio_stream.inc src/halflife/renderer/gpu/pocket_model_packets.inc src/halflife/renderer/gpu/pocket_gl_topology.inc src/halflife/renderer/gpu/pocket_studio_dense.h
	$(HOST_CC) -std=gnu11 -O2 -Wall -Wextra -Wno-unused-function -Wno-unused-variable -Wno-misleading-indentation -Isrc/halflife/renderer/gpu -fsanitize=address,undefined,float-cast-overflow $< -lm -o $@

test: build/studio-skin-tests

build/water-phase-tests: src/halflife/tests/water_phase_test.c src/halflife/renderer/gpu/pocket_water.h
	$(HOST_CC) -std=c11 -O3 $(WARN) -Isrc/halflife/renderer/gpu -fsanitize=address,undefined,float-cast-overflow $< -lm -o $@

build/effect-batch-tests: src/halflife/tests/effect_batch_test.c src/halflife/renderer/gpu/pocket_effect_batch.h
	$(HOST_CC) -std=c11 -O2 $(WARN) -Isrc/halflife/renderer/gpu -fsanitize=address,undefined $< -o $@

build/float-math-tests: src/halflife/tests/float_math_test.c src/halflife/platform/float_math.h
	$(HOST_CC) -std=c11 -O3 $(WARN) -Isrc/halflife/platform -ffp-contract=off -fsanitize=address,undefined,float-cast-overflow $< -lm -o $@

build/scalar-math-tests: src/halflife/tests/scalar_math_test.c src/halflife/platform/clock_math.h src/halflife/platform/network_math.h
	$(HOST_CC) -std=c11 -O3 $(WARN) -Isrc/halflife/platform -ffp-contract=off -fsanitize=address,undefined,float-cast-overflow $< -lm -o $@

test: build/effect-batch-tests build/float-math-tests build/scalar-math-tests

build/memcmp-tests: src/halflife/tests/memcmp_test.c src/halflife/platform/memcmp.c
	$(HOST_CC) -std=c11 -O2 $(WARN) -fno-builtin -Dmemcmp=hlp_memcmp -fsanitize=address,undefined $^ -o $@

test: build/memcmp-tests

build/visual-pose-tests: src/halflife/tests/visual_pose_test.c src/halflife/platform/visual_pose.c src/halflife/platform/visual_pose.h
	$(HOST_CC) -std=c11 -O2 $(WARN) -Isrc/halflife/platform -fsanitize=address,undefined $< src/halflife/platform/visual_pose.c -lm -o $@

test: build/visual-pose-tests

build/rigid-pose-tests: src/halflife/tests/rigid_pose_test.c src/halflife/platform/rigid_pose.c src/halflife/platform/rigid_pose.h
	$(HOST_CC) -std=c11 -O2 $(WARN) -Isrc/halflife/platform -fsanitize=address,undefined $< src/halflife/platform/rigid_pose.c -o $@

test: build/rigid-pose-tests

build/world-list-tests: src/halflife/tests/world_list_test.c src/halflife/renderer/gpu/pocket_world_list.inc
	$(HOST_CC) -std=c11 -O2 $(WARN) -fsanitize=address,undefined $< -o $@

build/effect-bounds-tests: src/halflife/tests/effect_bounds_test.c src/halflife/renderer/gpu/pocket_effect_bounds.inc
	$(HOST_CC) -std=c11 -O2 $(WARN) -Wno-misleading-indentation -fsanitize=address,undefined $< -lm -o $@

test: build/world-list-tests build/effect-bounds-tests

build/water-mesh-tests: src/halflife/tests/water_mesh_test.c src/halflife/renderer/gpu/pocket_water_mesh.h src/halflife/renderer/gpu/pocket_water.h
	$(HOST_CC) -std=gnu11 -O2 $(WARN) -Wno-misleading-indentation -Isrc/halflife/renderer/gpu -fsanitize=address,undefined,float-cast-overflow $< -lm -o $@

test: build/water-mesh-tests

build/view-cache-tests: src/halflife/tests/view_cache_test.c src/halflife/renderer/gpu/pocket_view_cache.h
	$(HOST_CC) -std=c11 -O2 $(WARN) -Isrc/halflife/renderer/gpu -fsanitize=address,undefined $< -o $@

test: build/view-cache-tests

build/studio-color-tests: src/halflife/tests/studio_color_test.c src/halflife/renderer/gpu/pocket_studio_color.h
	$(HOST_CC) -std=c11 -O2 $(WARN) -Isrc/halflife/renderer/gpu -fsanitize=address,undefined $< -o $@

build/studio-pack-tests: src/halflife/tests/studio_pack_test.c src/halflife/renderer/gpu/pocket_studio_pack.h src/halflife/renderer/gpu/pocket_studio_lighting.h src/halflife/renderer/gpu/pocket_studio_dense.h src/halflife/renderer/gpu/pocket_studio_color.h
	$(HOST_CC) -std=c11 -O2 $(WARN) -Isrc/halflife/renderer/gpu -fsanitize=address,undefined,float-cast-overflow $< -lm -o $@

build/sound-cache-tests: src/halflife/tests/sound_cache_test.c src/halflife/xash/pocket_sound_cache.inc
	$(HOST_CC) -std=c11 -O2 $(WARN) -fsanitize=address,undefined $< -o $@

build/hw-audio-tests: src/halflife/tests/hw_audio_test.c src/halflife/xash/pocket_hw_audio.inc src/halflife/xash/pocket_hw_sentence.inc src/halflife/xash/hw_audio.h
	$(HOST_CC) -std=c11 -O2 $(WARN) -I$(SDK)/include -fsanitize=address,undefined,float-cast-overflow $< -lm -o $@

build/fog-tests: src/halflife/tests/fog_test.c src/halflife/renderer/gpu/pocket_fog.h
	@mkdir -p build
	$(HOST_CC) -std=c11 -O2 $(WARN) -Isrc/halflife/renderer/gpu -fsanitize=address,undefined src/halflife/tests/fog_test.c -lm -o $@

build/fragment-tests: src/halflife/tests/fragment_test.c src/halflife/renderer/gpu/pocket_fragment.h src/halflife/renderer/gpu/pocket_fog.h
	@mkdir -p build
	$(HOST_CC) -std=c11 -O2 $(WARN) -Isrc/halflife/renderer/gpu -fsanitize=address,undefined src/halflife/tests/fragment_test.c -lm -o $@

test: build/platform-tests build/zone-tests build/render-kernels-tests build/trig-cache-tests build/xash-audio-tests build/xash-performance-tests build/qsim-audio-stream-tests build/qsim-mixer-tests build/gpu-color-tests build/studio-scratch-tests build/topology-tests build/mesh-lod-tests build/water-phase-tests build/studio-color-tests build/studio-pack-tests build/sound-cache-tests build/hw-audio-tests build/fog-tests build/fragment-tests vfs-test
	ASAN_OPTIONS=detect_leaks=0 ./build/platform-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/view-cache-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/zone-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/render-kernels-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/trig-cache-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/float-math-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/scalar-math-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/memcmp-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/xash-audio-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/xash-performance-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/qsim-audio-stream-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/qsim-mixer-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/gpu-color-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/studio-scratch-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/topology-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/mesh-lod-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/studio-lod-data-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/studio-lod-zone-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/studio-skin-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/water-phase-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/water-mesh-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/effect-batch-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/visual-pose-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/rigid-pose-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/world-list-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/effect-bounds-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/studio-color-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/studio-pack-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/sound-cache-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/hw-audio-tests
	$(PYTHON) tools/test_sound_mix.py
	ASAN_OPTIONS=detect_leaks=0 ./build/fog-tests
	ASAN_OPTIONS=detect_leaks=0 ./build/fragment-tests
	$(PYTHON) -m unittest discover -s src/halflife/tests -p 'test_*.py' -v

build/qsim/qsim: tools/build_qsim.py tools/qsim_support.c
	$(PYTHON) tools/build_qsim.py --source "$(QSIM_SOURCE)"

simulate: diagnostic $(QSIM)
	$(PYTHON) tools/simulate.py --qsim "$(QSIM)"

platform-package: diagnostic
	$(PYTHON) tools/package.py

doctor:
	$(PYTHON) tools/doctor.py --renderer "$(RENDERER)" --data-dir "$(GAME_DATA)"

hlsdk: $(IMPORTED)
	$(PYTHON) tools/build_hlsdk.py --cross "$(CROSS)"

# Compile/link the real client and server together; the test uses explicit
# engine callbacks and requires no proprietary assets. It is not the game.
hlsdk-test: hlsdk $(QSIM)
	$(MAKE) -f src/halflife/validation.mk build/halflife-hlsdk-test.elf
	$(PYTHON) tools/simulate_hlsdk.py --qsim "$(QSIM)"

HLSDK_CPPFLAGS := -Isrc/halflife/game -Isrc/halflife/vendor/hlsdk/common -Isrc/halflife/vendor/hlsdk/engine -Isrc/halflife/vendor/hlsdk/cl_dll
HLSDK_OBJECTS := $(OBJ)/src/halflife/game/modules.o $(OBJ)/src/halflife/tests/hlsdk_test.o \
	$(OBJ)/hlsdk/server_exports.o $(OBJ)/hlsdk/client_exports.o \
	$(OBJ)/sdk_init.o $(OBJ)/sdk_cxxabi.o $(OBJ)/src/halflife/platform/visual_pose.o $(OBJ)/src/halflife/platform/rigid_pose.o build/hlsdk/server.o build/hlsdk/client.o

$(OBJ)/src/halflife/tests/hlsdk_test.o: src/halflife/tests/hlsdk_test.c $(IMPORTED) src/halflife/validation.mk
	@mkdir -p "$(@D)"
	$(CROSS)gcc $(CPPFLAGS) $(HLSDK_CPPFLAGS) $(CFLAGS) -c $< -o $@

$(OBJ)/src/halflife/game/modules.o: src/halflife/game/modules.c src/halflife/game/modules.h
	@mkdir -p "$(@D)"
	$(CROSS)gcc $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(OBJ)/hlsdk/%_exports.o: build/hlsdk/%_exports.c src/halflife/game/modules.h
	@mkdir -p "$(@D)"
	$(CROSS)gcc $(CPPFLAGS) $(HLSDK_CPPFLAGS) $(CFLAGS) -c $< -o $@

$(OBJ)/sdk_cxxabi.o: $(IMPORTED) src/halflife/validation.mk
	@mkdir -p "$(@D)"
	$(CROSS)g++ $(CPPFLAGS) $(filter-out -std=c11,$(CFLAGS)) -std=gnu++11 \
		-fno-exceptions -fno-rtti -c $(SDK)/of_cxxabi.cpp -o $@

build/halflife-hlsdk-test.elf: $(HLSDK_OBJECTS) $(SDK)/app.ld
	$(CROSS)gcc $(LDFLAGS) \
		-Wl,-Map,build/halflife-hlsdk-test.map $(CRT) $(HLSDK_OBJECTS) \
		-L$(SDK)/musl/lib -Wl,--start-group -lc -lm -lsupc++ -lgcc \
		-Wl,--end-group $(SDK)/musl/lib/crtn.o -o $@
	$(CROSS)size $@
	$(PYTHON) tools/check_elf.py $@

xash: $(IMPORTED)
	$(PYTHON) tools/build_xash.py --cross "$(CROSS)"

# Native GPU SDK build; the span renderer remains a comparison target.
.PHONY: gpu gpu-sweep gpu-package frame-texture-test
gpu:
	$(MAKE) -C src/halflife elf RENDERER=gpu

frame-texture-test: gpu
	$(PYTHON) tools/test_frame_textures.py --qsim "$(FRAGMENT_QSIM)/qsim"

# The release runs on the SDK runtime's os30 (src/halflife/vendor/sdk-runtime.json).
# Its FPGA source is staged read-only from openfpgaCore, so build/qsim-gpu models
# exactly the shipped profile and the RTL tests compile its macro list.
SDK_CORE ?= build/sdk-os30-core
.PHONY: sdk-core gpu-model gpu-rtl gpu-qualify
sdk-core:
	$(PYTHON) tools/stage_sdk_core.py --out "$(SDK_CORE)"

gpu-model: sdk-core
	$(PYTHON) tools/build_qsim.py --source "$(QSIM_SOURCE)" --core "$(SDK_CORE)" --output build/qsim-gpu

gpu-sweep: gpu gpu-model
	$(PYTHON) tools/simulate_game.py --elf build/halflife-gpu.elf --renderer gpu \
		--qsim build/qsim-gpu/qsim --data-dir "$(GAME_DATA)" --out build/gpu-gameplay --sweep

gpu-rtl: gpu-model
	$(PYTHON) tools/test_gpu_rtl.py --triangles --profile-project "$(SDK_CORE)"
	$(PYTHON) tools/test_gpu_rtl.py --geometry --profile-project "$(SDK_CORE)"

# Release qualification of the GPU build; gpu-package then only packages
# (it refuses receipts that do not match the exact ELF, model and RTL inputs).
gpu-qualify: gpu-sweep gpu-rtl

gpu-package:
	$(PYTHON) tools/package_engine.py --renderer gpu

.PHONY: gpu-fragment-core gpu-fragment-rtl gpu-fragment-sweep gpu-fragment-package gpu-fragment-stage gpu-fragment-copy gpu-fragment-check
.PHONY: core core-clean core-publish
# New cores come from src/halflife/vendor/core-pin.json (pinned openfpgaCore + Half-Life
# profile + SDK kernel); FRAGMENT_PROJECT above stays the published core that
# the current runtime/ pair and packages refer to.
CORE_BUILD_DIR ?= build/halflife-core
CORE_CLOCK_MHZ ?= 95
CORE_MAKE = $(MAKE) -C src/halflife/fpga CORE_BUILD="$(abspath $(CORE_BUILD_DIR))" CLOCK_MHZ=$(CORE_CLOCK_MHZ)
core gpu-fragment-core:
	$(CORE_MAKE) all
core-clean:
	$(CORE_MAKE) clean
core-publish:
	$(CORE_MAKE) publish

gpu-fragment-rtl:
	$(PYTHON) tools/build_qsim.py --source "$(QSIM_SOURCE)" $(FRAGMENT_SIM_FLAGS)
	$(PYTHON) tools/build_qsim.py --source "$(QSIM_SOURCE)" --alpha $(if $(filter 1,$(WIDE_GEOMETRY)),--wide) $(if $(filter 1,$(POLYGON_OFFSET)),--polygon-offset)
	# test_gpu_rtl.py compares with the model of the core's exact profile.
	$(PYTHON) tools/build_qsim.py --source "$(QSIM_SOURCE)" --core "$(FRAGMENT_PROJECT)"
	$(PYTHON) tools/test_gpu_rtl.py --fragment-project "$(FRAGMENT_PROJECT)"
	$(PYTHON) tools/test_fragment_math_rtl.py --header "$(FRAGMENT_PROJECT)/src/fpga/targets/pocket/pocket_fragment.vh"

gpu-fragment-sweep: gpu
	$(PYTHON) tools/build_qsim.py --source "$(QSIM_SOURCE)" $(FRAGMENT_SIM_FLAGS)
	$(PYTHON) tools/simulate_game.py --renderer gpu --gpu-mode 1 --sweep --elf build/halflife-gpu.elf --qsim $(FRAGMENT_QSIM)/qsim --data-dir "$(GAME_DATA)" --out "$(FRAGMENT_GAMEPLAY)"
	$(PYTHON) tools/measure_fragment_sweep.py "$(FRAGMENT_GAMEPLAY)"

gpu-fragment-package:
	$(PYTHON) tools/package_engine.py --renderer gpu --receipt "$(FRAGMENT_GAMEPLAY)/verification.json" --fragment-core "$(FRAGMENT_PROJECT)"

gpu-fragment-stage: gpu-fragment-package
	$(PYTHON) tools/stage_pocket.py --package build/halflife-fragment-pocket.zip --data-dir "$(GAME_DATA)" --out build/pocket-fragment-sd

gpu-fragment-copy:
	$(PYTHON) tools/deploy_pocket.py --source build/pocket-fragment-sd --package build/halflife-fragment-pocket.zip --sd "$(SDCARD)"

gpu-fragment-check:
	$(PYTHON) tools/deploy_pocket.py --source build/pocket-fragment-sd --package build/halflife-fragment-pocket.zip --sd "$(SDCARD)" --dry-run

# The span renderer is retained for simulator comparisons. Normal SDK builds
# select the GPU renderer, as does `make gpu`.
game:
	$(MAKE) -C src/halflife elf RENDERER=soft

engine-test: game $(QSIM)
	$(PYTHON) tools/simulate_engine.py --qsim "$(QSIM)"

boot-test: game gpu $(QSIM)
	# The GPU executable boots on the model of the staged core (true caps).
	$(PYTHON) tools/build_qsim.py --source "$(QSIM_SOURCE)" $(FRAGMENT_SIM_FLAGS)
	$(PYTHON) tools/test_boot_console.py --data-dir "$(GAME_DATA)" --gpu-qsim "$(FRAGMENT_QSIM)/qsim"

game-test: game $(QSIM)
	$(PYTHON) tools/simulate_game.py --qsim "$(QSIM)" --data-dir "$(GAME_DATA)"

game-sweep: game $(QSIM)
	$(PYTHON) tools/simulate_game.py --qsim "$(QSIM)" --data-dir "$(GAME_DATA)" --sweep

prepare-data:
	$(PYTHON) tools/prepare_valve.py "$(VALVE)" "$(GAME_DATA)/hlvalve.pak"
	$(PYTHON) tools/build_extras.py --out "$(GAME_DATA)/extras.pak"

mixer-test: xash
	$(PYTHON) tools/test_mixer.py

package: game-sweep
	$(PYTHON) tools/package_engine.py

engine-package: package

stage: package
	$(PYTHON) tools/stage_pocket.py --data-dir "$(GAME_DATA)"

vfs-test: build/vfs-tests
	$(PYTHON) tools/test_vfs.py

VFS_WRAP := open close read write lseek dup stat fstat fsync mkdir unlink remove rename \
	chdir getcwd opendir readdir closedir fopen
VFS_LDFLAGS := $(foreach name,$(VFS_WRAP),-Wl,--wrap=$(name))

build/vfs-tests: src/halflife/tests/vfs_test.c src/halflife/fs/vfs.c src/halflife/fs/vfs.h src/halflife/fs/store.inc src/halflife/fs/crc_combine.h src/halflife/fs/archive_prefetch.inc src/halflife/vendor/xash3d/3rdparty/miniz/miniz.c
	$(HOST_CC) -std=c11 -g -O1 $(WARN) -Isrc/halflife/fs -Isrc/halflife/vendor/xash3d/3rdparty/miniz \
		-DMINIZ_NO_ARCHIVE_APIS=1 -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES=1 -fsanitize=address,undefined -fno-omit-frame-pointer \
		src/halflife/tests/vfs_test.c src/halflife/fs/vfs.c src/halflife/vendor/xash3d/3rdparty/miniz/miniz.c $(VFS_LDFLAGS) -Wl,--wrap=malloc -Wl,--wrap=realloc -lm -o $@

build/halflife.elf: game

build/halflife-gpu.elf: gpu

-include $(OBJECTS:.o=.d) $(filter $(OBJ)/%,$(HLSDK_OBJECTS:.o=.d))
