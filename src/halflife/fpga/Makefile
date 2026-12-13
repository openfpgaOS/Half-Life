# Half-Life FPGA core: the pinned openfpgaCore tree, built by its own Makefiles.
# src/halflife/vendor/core-pin.json pins the core commit, the Half-Life profile patch, the
# generated CPU netlist and boot ROM, and the SDK kernel they pair with.
# The profile is `make build VARIANT=os30 OS30_HALFLIFE=1` in that tree: os30
# plus the define-guarded Half-Life GPU extensions, firmware.mif kept as is.
.DEFAULT_GOAL := all
ROOT := $(realpath $(dir $(lastword $(MAKEFILE_LIST)))/../../..)
PYTHON ?= python3
CORE_BUILD ?= $(ROOT)/build/halflife-core
CORE_BUILD := $(abspath $(CORE_BUILD))
CORE_TARGET := $(CORE_BUILD)/src/fpga/targets/pocket
PIN := $(ROOT)/src/halflife/vendor/core-pin.json
pin = $(shell $(PYTHON) -c "import json;p=json.load(open('$(PIN)'));print($(1))")
JOB := $(call pin,p['profile']['job'])
FIT_SEED ?= $(call pin,p['profile']['seed'])
MIF_SHA256 := $(call pin,p['core']['generated']['src/fpga/targets/pocket/firmware.mif'])
# Timing-only option (pixel/cycle identical): separate hit/miss blend product
# registers, on in the core profile; BLEND_REGISTERS=0 drops them.
BLEND_REGISTERS ?= 1
# 95 (the released core: OS30_HALFLIFE_CLK95, the Pocket clock floor), 100
# (os30 default) or 90 (INCLUDE_CLK90); os.bin follows the CLK_FREQ_HZ register.
# Normal qualification needs timing at this clock.
CLOCK_MHZ ?= 95
ifeq ($(filter 90 95 100,$(CLOCK_MHZ)),)
$(error CLOCK_MHZ must be 90, 95 or 100)
endif
TIMING_TARGET_MHZ ?= 90
USE_QUARTUS_CONTAINER ?= 1
CORE_MAKE = $(MAKE) -C "$(CORE_TARGET)" $(call pin,' '.join(p['profile']['make'])) \
	JOB=$(JOB) SEED=$(FIT_SEED) KEEP_FIRMWARE_MIF=1 FIRMWARE_MIF_SHA256=$(MIF_SHA256) \
	OS30_HALFLIFE_BLEND_REGISTERS=$(BLEND_REGISTERS) \
	$(if $(filter 90,$(CLOCK_MHZ)),OS30_HALFLIFE_CLK90=1) \
	$(if $(filter 95,$(CLOCK_MHZ)),OS30_HALFLIFE_CLK95=1)
PREPARE = $(PYTHON) "$(ROOT)/tools/prepare_core_make.py" --out "$(CORE_BUILD)"

.PHONY: all stage clean build qualify experimental publish
all: qualify

stage:
	$(PREPARE)

clean: stage
	rm -rf "$(CORE_TARGET)/bld/$(JOB)"
	rm -f "$(CORE_BUILD)/os30.rbf_r" "$(CORE_BUILD)/qualification.json"
	rm -f "$(CORE_BUILD)/experimental.json" "$(CORE_BUILD)"/os30-experimental-*mhz.rbf_r

build: stage
	rm -f "$(CORE_BUILD)/os30.rbf_r" "$(CORE_BUILD)/qualification.json"
	rm -f "$(CORE_BUILD)/experimental.json" "$(CORE_BUILD)"/os30-experimental-*mhz.rbf_r
	$(CORE_MAKE) bld/$(JOB)/ap_core.qsf
	rm -rf "$(CORE_TARGET)/bld/$(JOB)/output_files"
	mkdir -p "$(CORE_TARGET)/bld/$(JOB)/output_files"
	$(PREPARE) --snapshot
ifeq ($(USE_QUARTUS_CONTAINER),1)
	$(CORE_MAKE) build
else
	$(CORE_MAKE) USE_QUARTUS_CONTAINER=0 -f Makefile -f "$(ROOT)/src/halflife/fpga/native.mk" native-build
endif
	$(PREPARE) --compiled

qualify: build
	$(PYTHON) "$(ROOT)/tools/build_fragment_core.py" --out "$(CORE_BUILD)" --qualify-only

# Explicit overclock export. Normal qualification still requires nonnegative
# timing slack at the actual PLL frequency.
experimental: build
	$(PYTHON) "$(ROOT)/tools/build_fragment_core.py" --out "$(CORE_BUILD)" --qualify-only --experimental --timing-target-mhz $(TIMING_TARGET_MHZ)

# Publish a timing-qualified build into runtime/pocket: FPGA image, SOF and the
# pinned SDK kernel/loader together, recorded in src/halflife/vendor/sdk-publish.json.
publish: stage
	$(PYTHON) "$(ROOT)/tools/build_fragment_core.py" --out "$(CORE_BUILD)" --qualify-only
	$(PYTHON) "$(ROOT)/tools/record_sdk_publish.py" --core "$(CORE_BUILD)"
