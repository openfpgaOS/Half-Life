# Numerical regression executable using the same SDK compile/link rules.
.DEFAULT_GOAL := all
SDK_DIR := src/sdk
OBJ_DIR := build/no-double-20261020/rv32-math-build
BUILD_DIR := $(OBJ_DIR)
USE_SDK_CONTAINER := 0
SRCS := src/halflife/tests/rv32_float_math.c
CFLAGS := -O3 -std=gnu11 -Isrc/halflife/platform -MMD -MP
include $(SDK_DIR)/sdk.mk
all: $(BUILD_DIR)/app.elf
-include $(APP_OBJS:.o=.d)
.PHONY: all
