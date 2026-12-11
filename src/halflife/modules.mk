# Half-Life static DLL namespace integration, after sdk.mk.
# FreeVGUI needs RTTI. Pull only libsupc++'s RTTI objects; allocation and guards
# come from of_cxxabi.cpp, and all C runtime calls resolve to SDK musl.
LIBS := -Wl,--start-group -lc -lm -lsupc++ -lgcc -Wl,--end-group

ifeq ($(SDK_DELEGATE),0)
.PHONY: modules
modules:
	cd "$(ROOT)" && $(PYTHON) tools/build_hlsdk.py --cross "$(CROSS)" --jobs $(JOBS)
	cd "$(ROOT)" && $(PYTHON) tools/build_xash.py --cross "$(CROSS)" --jobs $(JOBS) --renderer $(RENDERER) --output "$(abspath $(XASH))"

# Recheck vendor headers/options every time. The module Makefiles use sdk.mk's
# dependency/stamp rules and only replace objects/exports when inputs change.
$(EXPORTS) $(MODULE_OBJS): modules
	@test -s "$@"
$(APP_OBJS) $(OF_INIT_OBJ) $(OF_SDL2_OBJ): Makefile port.mk modules.mk $(SDK_DIR)/sdk.mk
$(BUILD_DIR)/app.elf: $(MODULE_OBJS)
$(APP_LD): $(SDK_DIR)/app.ld $(wildcard $(HOT_ORDER)) $(ROOT)/tools/link_order.py port.mk
	$(PYTHON) "$(ROOT)/tools/link_order.py" script --sdk-script "$(SDK_DIR)/app.ld" --order "$(HOT_ORDER)" --out "$@"
APP_OBJS += $(MODULE_OBJS)
-include $(APP_C_OBJS:.o=.d) $(APP_CXX_OBJS:.o=.d) $(OF_INIT_OBJ:.o=.d) $(OF_SDL2_OBJ:.o=.d)
endif

