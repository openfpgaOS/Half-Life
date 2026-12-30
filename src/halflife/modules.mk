# Half-Life static DLL namespace integration, after sdk.mk.
# FreeVGUI needs RTTI. Pull only libsupc++'s RTTI objects; allocation and guards
# come from of_cxxabi.cpp, and all C runtime calls resolve to SDK musl.
LIBS := -Wl,--start-group -lc -lm -lsupc++ -lgcc -Wl,--end-group
ifeq ($(PGO),generate)
# libgcov's counter updaters and __gcov_info_to_gcda (platform/pgo_dump.c).
LIBS := -Wl,--start-group -lc -lm -lsupc++ -lgcc -lgcov -Wl,--end-group
endif
# tools/build_{hlsdk,xash}.py options of a PGO build (port.mk).
PGO_MODULE_ARGS = $(if $(PGO),--pgo-flags "$(PGO_FLAGS)" --pgo-modules "$(PGO_MODULES)" \
	--pgo-renderer-flags "$(PGO_RENDERER_FLAGS)")

# Profile-guided build from scratch (tools/pgo.py): instrumented training
# builds, qsim training runs, then build/pgo/halflife-gpu-pgo.elf.
.PHONY: pgo pgo-train pgo-build
pgo pgo-train pgo-build:
	cd "$(ROOT)" && $(PYTHON) tools/pgo.py $(patsubst pgo-%,%,$(patsubst pgo,all,$@)) --jobs $(JOBS)

ifeq ($(SDK_DELEGATE),0)
.PHONY: modules
modules:
	cd "$(ROOT)" && $(PYTHON) tools/build_hlsdk.py --cross "$(CROSS)" --jobs $(JOBS) \
		$(if $(PGO),--output "$(abspath $(HLSDK))" --file-prefix-as $(PGO_HLSDK_AS) $(PGO_MODULE_ARGS))
	cd "$(ROOT)" && $(PYTHON) tools/build_xash.py --cross "$(CROSS)" --jobs $(JOBS) --renderer $(RENDERER) --output "$(abspath $(XASH))" \
		$(if $(PGO),--file-prefix-as $(PGO_XASH_AS) $(PGO_MODULE_ARGS))

# Recheck vendor headers/options every time. The module Makefiles use sdk.mk's
# dependency/stamp rules and only replace objects/exports when inputs change.
$(EXPORTS) $(MODULE_OBJS): modules
	@test -s "$@"
$(APP_OBJS) $(OF_INIT_OBJ) $(OF_SDL2_OBJ): Makefile port.mk modules.mk $(SDK_DIR)/sdk.mk
$(BUILD_DIR)/app.elf: $(MODULE_OBJS)
$(APP_LD): $(SDK_DIR)/app.ld $(wildcard $(HOT_ORDER)) $(ROOT)/tools/link_order.py port.mk
	$(PYTHON) "$(ROOT)/tools/link_order.py" script --sdk-script "$(SDK_DIR)/app.ld" --order "$(HOT_ORDER)" --out "$@" \
		$(if $(filter generate,$(PGO)),--gcov-info)
ifneq ($(PGO),)
# Rebuild this Makefile's objects and the link script when the PGO mode or
# flags change (the generated module Makefiles carry their own flags).
PGO_STAMP := $(OBJ_DIR)/pgo.flags
PGO_STAMP_TEXT := $(PGO) $(PGO_FLAGS) / $(PGO_MODULES)
$(shell mkdir -p "$(OBJ_DIR)" && { test "$$(cat "$(PGO_STAMP)" 2>/dev/null)" = '$(PGO_STAMP_TEXT)' || echo '$(PGO_STAMP_TEXT)' > "$(PGO_STAMP)"; })
$(APP_OBJS) $(OF_INIT_OBJ) $(OF_SDL2_OBJ) $(APP_LD): $(PGO_STAMP)
endif
APP_OBJS += $(MODULE_OBJS)
-include $(APP_C_OBJS:.o=.d) $(APP_CXX_OBJS:.o=.d) $(OF_INIT_OBJ:.o=.d) $(OF_SDL2_OBJ:.o=.d)
endif

