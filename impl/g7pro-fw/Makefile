# GameSir G7 Pro custom firmware — host tests + SDK-backed cross-build
#
# Host tests build and run natively on macOS/Linux with ASan/UBSan.
# The target ELF links our clean-room code against the prebuilt JieLi BR23 SDK
# LLVM bitcode archives using the native macOS pi32v2 toolchain
# (run scripts/setup-env.sh once, then `source scripts/env.sh`).

ROOT           ?= ../..
PI32_DIR       ?= $(ROOT)/toolchains/pi32v2
TOOLCHAIN_BIN  ?= $(ROOT)/toolchains/jl-toolchain/pi32v2/bin
SDK_DIR        ?= $(ROOT)/third_party/fw-AC63_BT_SDK
SDK_LIB_DIR    ?= $(SDK_DIR)/cpu/br23/liba
BUILTINS_A     ?= $(TOOLCHAIN_BIN)/../lib/clang/23/lib/pi32v2/libclang_rt.builtins.a

CC_PI32  := $(TOOLCHAIN_BIN)/pi32v2-clang
LD_PI32  := $(TOOLCHAIN_BIN)/pi32v2-ld.lld
OBJCOPY  := $(TOOLCHAIN_BIN)/pi32v2-objcopy
OBJDUMP  := $(TOOLCHAIN_BIN)/pi32v2-objdump
SIZE     := $(TOOLCHAIN_BIN)/pi32v2-size
HOST_CC  ?= cc

BUILD_DIR := build
TARGET    := $(BUILD_DIR)/g7pro

CROSS_SRCS := src/target/app_main.c src/target/board.c src/target/crt_init.c \
              src/target/sdk_glue.c src/target/sdk_wraps.c \
              src/core/g7_input.c src/core/g7_keys.c src/core/g7_hid.c \
              src/core/g7_trigger.c src/core/g7_action.c src/core/g7_store.c
CROSS_ASM  := src/target/startup.S
CROSS_OBJS := $(patsubst src/%.S,$(BUILD_DIR)/%.o,$(CROSS_ASM)) \
              $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(CROSS_SRCS))
EMU_OBJS   := $(CROSS_OBJS) $(BUILD_DIR)/target/libc_shim.o

CORE_HEADERS := include/g7_input.h include/g7_hal.h include/g7_board.h \
                include/g7_keys.h include/g7_hid.h include/g7_trigger.h \
                include/g7_action.h include/g7_store.h

CFLAGS_PI32 := -target pi32v2 -mcpu=r3 -Os -flto -ffunction-sections -fdata-sections \
               -fno-builtin -fno-stack-protector -Wall -Wextra -Iinclude
LDFLAGS_PI32 := -T ld/br23-g7pro.ld --gc-sections --strip-debug -Map=$(TARGET).map \
                --wrap=request_irq --wrap=xTaskCreate

SDK_LIBS := $(SDK_LIB_DIR)/system.a \
            $(SDK_LIB_DIR)/cpu.a \
            $(BUILTINS_A)

HOST_CFLAGS := -std=gnu11 -O1 -g -Wall -Wextra -Werror \
               -fsanitize=address,undefined -fno-sanitize-recover=all -Iinclude

.DEFAULT_GOAL := all
.PHONY: all test fw emu-fw info disasm clean

all: fw test

fw: $(TARGET).elf $(TARGET).bin

# Emulator variant: same image plus freestanding libc so pi32emu does not
# need the MaskROM helper page at 0x021127a4 (not mapped by the emulator).
emu-fw: $(BUILD_DIR)/g7pro-emu.elf

$(BUILD_DIR)/g7pro-emu.elf: $(EMU_OBJS) ld/br23-g7pro.ld
	$(LD_PI32) $(LDFLAGS_PI32) -Map=$(BUILD_DIR)/g7pro-emu.map $(EMU_OBJS) \
		--start-group $(SDK_LIBS) --end-group -o $@
	$(SIZE) $@

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.S | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_PI32) -c $< -o $@

$(BUILD_DIR)/%.o: src/%.c $(CORE_HEADERS) | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_PI32) -c $< -o $@

$(TARGET).elf: $(CROSS_OBJS) ld/br23-g7pro.ld
	$(LD_PI32) $(LDFLAGS_PI32) $(CROSS_OBJS) \
		--start-group $(SDK_LIBS) --end-group -o $@
	$(SIZE) $@

$(TARGET).bin: $(TARGET).elf
	$(OBJCOPY) -O binary $< $@

test: | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) tests/test_input.c src/core/g7_input.c -o $(BUILD_DIR)/test_input
	./$(BUILD_DIR)/test_input
	$(HOST_CC) $(HOST_CFLAGS) tests/test_board.c -o $(BUILD_DIR)/test_board
	./$(BUILD_DIR)/test_board
	$(HOST_CC) $(HOST_CFLAGS) tests/test_keys.c src/core/g7_keys.c -o $(BUILD_DIR)/test_keys
	./$(BUILD_DIR)/test_keys
	$(HOST_CC) $(HOST_CFLAGS) tests/test_hid.c src/core/g7_hid.c src/core/g7_input.c -o $(BUILD_DIR)/test_hid
	./$(BUILD_DIR)/test_hid
	$(HOST_CC) $(HOST_CFLAGS) tests/test_trigger.c src/core/g7_trigger.c -o $(BUILD_DIR)/test_trigger
	./$(BUILD_DIR)/test_trigger
	$(HOST_CC) $(HOST_CFLAGS) tests/test_action.c src/core/g7_action.c src/core/g7_input.c -o $(BUILD_DIR)/test_action
	./$(BUILD_DIR)/test_action
	$(HOST_CC) $(HOST_CFLAGS) tests/test_store.c src/core/g7_store.c -o $(BUILD_DIR)/test_store
	./$(BUILD_DIR)/test_store

disasm: $(TARGET).elf
	$(OBJDUMP) -h -d $(TARGET).elf | head -120

info:
	@echo "pi32 compiler : $(CC_PI32)"
	@echo "JieLi SDK     : $(SDK_DIR)"
	@$(PI32_DIR)/pi32fw info $(TARGET).bin 2>/dev/null || true

clean:
	rm -rf $(BUILD_DIR)
