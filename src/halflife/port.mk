# Half-Life source lists, module locations and compiler options.
# Included before the unmodified SDK build rules.
RENDERER ?= gpu
ifeq ($(filter $(RENDERER),gpu soft),)
$(error RENDERER must be gpu or soft)
endif
# The GPU release is the plain GPU package on the SDK runtime; the fragment-core
# packages (gpu-fragment-*) stay available but are not on the release path.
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
# The SDK linker script with the profiled hot functions listed first in .text
# (tools/link_order.py; placement only, regenerate with its profile command).
HOT_ORDER ?= hot_order.txt
APP_LD := $(OBJ_DIR)/app_ordered.ld
EXPORTS := $(HLSDK)/server_exports.c $(HLSDK)/client_exports.c \
	$(XASH)/filesystem_exports.c $(XASH)/renderer_exports.c $(XASH)/menu_exports.c
MODULE_OBJS := $(HLSDK)/server.o $(HLSDK)/client.o $(XASH)/engine.raw.o \
	$(XASH)/filesystem.o $(XASH)/renderer.o $(XASH)/menu.o
SRCS := game/modules.c fs/vfs.c platform/input.c platform/audio.c platform/trig_cache.c platform/visual_pose.c platform/memo_storage.c platform/rigid_pose.c \
	platform/pocket.c platform/memcmp.c $(EXPORTS)
SRCS_CXX = $(OF_CXXABI_SRC)
# Source paths in the ELF (assert __FILE__) are recorded relative to the repo.
PORT_FLAGS := -O3 -ffile-prefix-map=$(abspath $(ROOT))/= -fno-strict-aliasing -fno-tree-loop-distribute-patterns \
	-falign-functions=16 -falign-loops=8 -MMD -MP -Iplatform -Igame \
	-Ivendor/xash3d/3rdparty/miniz -DMINIZ_NO_ARCHIVE_APIS=1
CFLAGS := $(PORT_FLAGS) -std=gnu11
CXXFLAGS := $(PORT_FLAGS) -std=gnu++11
ifeq ($(OF_SDK_IN_CONTAINER),1)
# The SDK image's xPack toolchain supplies the RV32 C++ RTTI library.
CROSS ?= riscv-none-elf-
endif
VFS_WRAP := open close read write lseek dup stat fstat fsync mkdir unlink remove rename \
	chdir getcwd opendir readdir closedir fopen
LDFLAGS := $(foreach name,$(VFS_WRAP) sinf cosf sin cos,-Wl,--wrap=$(name)) -Wl,-Map,$(OBJ_DIR)/app.map

