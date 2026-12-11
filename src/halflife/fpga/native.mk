# Explicit native-tool option for hosts without an accessible container daemon.
# Included AFTER the upstream Pocket Makefile; it owns the project, profile,
# firmware and installers. Never mix these outputs with a container build.
.PHONY: native-build
native-build: $(BDIR)/ap_core.qsf
	@test "$(USE_QUARTUS_CONTAINER)" = 0
	rm -rf "$(BDIR)/db" "$(BDIR)/incremental_db"
	$(QRUN) quartus_map $(PROJECT) --write_settings_files=off > map-launch.log 2>&1
	$(QRUN) quartus_fit $(PROJECT) --recompile=off --write_settings_files=off --seed=$(SEED) --parallel=$(QPROCS) > fit-launch.log 2>&1
	$(QRUN) quartus_sta $(PROJECT) > sta-launch.log 2>&1
	$(QRUN) quartus_asm $(PROJECT) --write_settings_files=off > asm-launch.log 2>&1
	$(MAKE) install-bitstream
