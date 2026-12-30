# Half-Life source lists, module locations and compiler options.
# Included before the unmodified SDK build rules.
RENDERER ?= gpu
ifeq ($(filter $(RENDERER),gpu soft),)
$(error RENDERER must be gpu or soft)
endif
# The release is the GPU package on the SDK runtime.
PACKAGE_TARGET := $(if $(filter gpu,$(RENDERER)),gpu-package,package)
PACKAGE_ZIP := build/halflife$(if $(filter gpu,$(RENDERER)),-gpu)-pocket.zip
PYTHON ?= python3
JOBS ?= 4
GAME_DATA ?= $(ROOT)/build/game-data
OBJ_DIR := $(ROOT)/.obj/halflife-$(RENDERER)
BUILD_DIR := $(OBJ_DIR)
DIST := $(ROOT)/dist/halflife
HLSDK := ../../build/hlsdk
XASH := ../../build/$(if $(filter gpu,$(RENDERER)),xash-gpu,xash)
ELF := $(ROOT)/build/halflife$(if $(filter gpu,$(RENDERER)),-gpu).elf
# Profile-guided optimization (tools/pgo.py; `make -C src/halflife pgo`).
# PGO=generate builds the instrumented training ELF and PGO=use the optimized
# one from the .gcda files next to the objects. Both keep every object, map
# and ELF under build/pgo, so the normal build is never touched; the two
# modes share object paths because GCC names a unit's profile after its object.
PGO ?=
ifneq ($(PGO),)
ifeq ($(filter $(PGO),generate use),)
$(error PGO must be generate or use)
endif
PGO_DIR := $(ROOT)/build/pgo
PGO_GENERATE_FLAGS := -fprofile-generate -fprofile-info-section -fprofile-update=single
PGO_USE_FLAGS ?= -fprofile-use -fprofile-partial-training -fprofile-correction -Wno-missing-profile
PGO_FLAGS := $(if $(filter generate,$(PGO)),$(PGO_GENERATE_FLAGS),$(PGO_USE_FLAGS))
# The renderer's OF_FASTTEXT kernels share the 14 KiB app BRAM. With the
# profile, GCC inlines, unrolls and clones into them until they need ~23 KiB;
# these keep them at the size they have without it.
PGO_RENDERER_USE_FLAGS ?= -fno-ipa-cp-clone -fno-unroll-loops -fno-tracer --param=max-inline-insns-auto=15
PGO_RENDERER_FLAGS := $(if $(filter use,$(PGO)),$(PGO_RENDERER_USE_FLAGS))
# Units that get PGO_FLAGS: port (this Makefile's sources), the engine
# modules engine/filesystem/renderer/menu and the game modules client/server.
PGO_MODULES ?= port engine filesystem renderer menu client server
# The default module directories, which __FILE__ strings keep naming.
PGO_HLSDK_AS := build/hlsdk
PGO_XASH_AS := $(patsubst ../../%,%,$(XASH))
OBJ_DIR := $(PGO_DIR)/obj/halflife-$(RENDERER)
BUILD_DIR := $(OBJ_DIR)
HLSDK := ../../build/pgo/obj/hlsdk
XASH := ../../build/pgo/obj/$(notdir $(XASH))
ELF := $(PGO_DIR)/halflife$(if $(filter gpu,$(RENDERER)),-gpu)-$(PGO).elf
endif
# The SDK linker script with the profiled hot functions listed first in .text
# (tools/link_order.py; placement only, regenerate with its profile command).
# The two builds have different functions and sizes, so each has its own file.
HOT_ORDER ?= $(if $(filter use,$(PGO)),hot_order_pgo.txt,hot_order.txt)
APP_LD := $(OBJ_DIR)/app_ordered.ld
EXPORTS := $(HLSDK)/server_exports.c $(HLSDK)/client_exports.c \
	$(XASH)/filesystem_exports.c $(XASH)/renderer_exports.c $(XASH)/menu_exports.c
MODULE_OBJS := $(HLSDK)/server.o $(HLSDK)/client.o $(XASH)/engine.raw.o \
	$(XASH)/filesystem.o $(XASH)/renderer.o $(XASH)/menu.o
SRCS := game/modules.c fs/vfs.c platform/input.c platform/audio.c platform/trig_cache.c platform/visual_pose.c platform/memo_storage.c platform/rigid_pose.c \
	platform/pocket.c platform/memcmp.c platform/strcasecmp.c $(EXPORTS)
SRCS_CXX = $(OF_CXXABI_SRC)
# Source paths in the ELF (assert __FILE__) are recorded relative to the repo.
PORT_FLAGS := -O3 -ffile-prefix-map=$(abspath $(ROOT))/= -fno-strict-aliasing -fno-tree-loop-distribute-patterns \
	-falign-functions=16 -falign-loops=8 -MMD -MP -Iplatform -Igame \
	-Ivendor/xash3d/3rdparty/miniz -DMINIZ_NO_ARCHIVE_APIS=1
ifneq ($(PGO),)
PORT_FLAGS += $(if $(filter port,$(PGO_MODULES)),$(PGO_FLAGS))
# Training builds write their counters to the console at exit (tools/pgo.py).
SRCS += $(if $(filter generate,$(PGO)),platform/pgo_dump.c)
endif
CFLAGS := $(PORT_FLAGS) -std=gnu11
CXXFLAGS := $(PORT_FLAGS) -std=gnu++11
ifeq ($(OF_SDK_IN_CONTAINER),1)
# The SDK image's xPack toolchain supplies the RV32 C++ RTTI library.
CROSS ?= riscv-none-elf-
endif
VFS_WRAP := open close read write lseek dup stat fstat fsync mkdir unlink remove rename \
	chdir getcwd opendir readdir closedir fopen
LDFLAGS := $(foreach name,$(VFS_WRAP) sinf cosf sin cos,-Wl,--wrap=$(name)) -Wl,-Map,$(OBJ_DIR)/app.map

