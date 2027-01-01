# GameSir G7 Pro custom firmware — host tests + SDK-backed cross-build
#
# Host tests build and run natively on macOS/Linux with ASan/UBSan.
# The target ELF links our clean-room code against the prebuilt JieLi BR23 SDK
# LLVM bitcode archives using the native macOS pi32v2 toolchain
# (run scripts/setup-env.sh once, then `source scripts/env.sh`).

ROOT           ?= ../..
PI32_DIR       ?= $(ROOT)/toolchains/pi32v2
TOOLCHAIN_BIN  ?= $(ROOT)/toolchains/jl-toolchain/pi32v2/bin
JL_LINUX_DIR   ?= $(ROOT)/toolchains/jl-toolchain-linux
JL_LINUX_INC   ?= $(JL_LINUX_DIR)/pi32v2/include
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
              src/target/sdk_glue.c src/target/sdk_stubs.c src/target/sdk_wraps.c \
              src/target/g7_eeprom.c src/target/g7_log.c src/target/g7_adc.c src/target/g7_trig_target.c src/target/g7_stick_target.c src/target/g7_led_target.c src/target/g7_cfg_target.c src/target/g7_imu_target.c src/target/g7_power_target.c src/target/g7_rumble_target.c src/target/g7_ota_target.c \
              src/core/g7_input.c src/core/g7_keys.c src/core/g7_hid.c \
              src/core/g7_trigger.c src/core/g7_action.c src/core/g7_store.c \
              src/core/g7_engine.c src/core/g7_lkrec.c src/core/g7_stick.c src/core/g7_led.c src/core/g7_remap.c src/core/g7_gyro.c src/core/g7_eemap.c src/core/g7_hostsel.c src/core/g7_power.c src/core/g7_rumble.c src/core/g7_mode.c src/core/g7_ota.c src/core/g7_lq.c
CROSS_ASM  := src/target/startup.S
CROSS_OBJS := $(patsubst src/%.S,$(BUILD_DIR)/%.o,$(CROSS_ASM)) \
              $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(CROSS_SRCS))
EMU_OBJS   := $(CROSS_OBJS) $(BUILD_DIR)/target/g7_bt_emu.o $(BUILD_DIR)/target/libc_shim.o

# Real SDK configuration/board units from fw-AC63_BT_SDK/apps/hid (Apache-2.0).
# Compiling these instead of hand-copying constants means the prebuilt SDK
# archives see the exact board config of the HID demo app (BT stack/controller
# enables, log tags, driver/update settings).  The defines/includes are the
# ones the SDK's apps/hid/board/br23/Makefile computes; the JieLi Linux
# toolchain's pi32v2/include supplies the libc headers clang 23 does not ship.
SDK_CONFIG_DIR   := $(SDK_DIR)/apps/hid/config
SDK_CONFIG_NAMES := lib_btctrler_config lib_btstack_config lib_driver_config \
                    lib_media_config lib_system_config \
                    lib_update_config log_config
SDK_CONFIG_OBJS  := $(patsubst %,$(BUILD_DIR)/sdkcfg/%.o,$(SDK_CONFIG_NAMES))

# Stage-2 local Classic-BT adaptations (Apache-2.0 SDK sources adapted for
# the G7 Pro: HID user transport, EDR app glue, SDP/pool config, g7_bt.c).
SDK_BT_NAMES     := g7_edr_hid_user g7_comm_edr g7_profile_config g7_bt g7_softoff g7_motor \
                    g7_ble_hogp
SDK_BT_OBJS      := $(patsubst %,$(BUILD_DIR)/sdk_bt/%.o,$(SDK_BT_NAMES)) \
                    $(BUILD_DIR)/sdkcfg/mcpwm.o
# LE GATT glue for the HOGP peripheral; empty objects when G7_BLE=0.
# g7_ble_hogp.c includes the SDK's GATT table ble_hogp_profile.h as is.
$(BUILD_DIR)/sdk_bt/g7_ble_hogp.o: SDK_BT_INCLUDES += -I$(SDK_DIR)/apps/hid/modules/bt
SDK_GATT_DIR     := $(SDK_DIR)/apps/common/third_party_profile/jieli/gatt_common
ifeq ($(G7_BLE),1)
SDK_BT_OBJS      += $(BUILD_DIR)/sdkgatt/le_gatt_common.o $(BUILD_DIR)/sdkgatt/le_gatt_server.o \
                    $(BUILD_DIR)/sdkgatt/le_gatt_client.o
endif

# Stage-2 Bluetooth Classic configuration preinclude (BLE off, EDR HID/PNP on).
# Applied to every SDK config unit and local sdk_bt unit; shared with the USB
# preinclude so USB and BT units see identical board settings.
SDK_BT_PREINCLUDE  := include/sdk_bt/g7_sdk_bt_preinclude.h
SDK_BT_INCLUDES    := -Iinclude -Ibuild -include $(SDK_BT_PREINCLUDE)

# Non-config SDK source units from apps/hid/board/br23/Makefile that the
# prebuilt btctrler/btstack archives expect the application to compile, plus
# the hardware I2C low-level unit (not present in cpu.a/system.a).
SDK_UNIT_OBJS    := $(BUILD_DIR)/sdkcfg/adc_api.o $(BUILD_DIR)/sdkcfg/iic_hw.o

# Stage-1 CDC debug-log USB units.  Per-unit preinclude overrides the HID
# board config's USB class/PC-off defaults (see
# include/sdk_usb/g7_sdk_usb_preinclude.h).  descriptor.c is intentionally
# not compiled: our strong hooks in src/sdk_usb/g7_usb.c override the weak
# defaults in cpu.a(descriptor.c.o).
USD_SDK_DIR        := $(SDK_DIR)/apps/common/device/usb
SDK_USB_PREINCLUDE := include/sdk_usb/g7_sdk_usb_preinclude.h
# Wired gamepad in the middle (notes/24): 1 = HID class compiled in (the USB
# device re-enumerates as HID + CDC in WIRED mode), 0 = the CDC-only USB
# build as flashed before it (for flashing other work while the wired build
# waits for its recovery check). The value is written to a generated header
# so that changing it rebuilds the USB units. Default 0 until the wired build
# has been flashed once with Pico `info` confirmed first and verified live
# (AGENTS.md recovery-path rule); then make it 1.
G7_WIRED_HID ?= 0
# Bluetooth LE test build (notes/29, 2026-12-31): 1 = LE controller + host,
# HOGP peripheral and its GATT glue compiled in, started only by CDC `ble`.
# 0 = Classic-only image as before.
G7_BLE ?= 0
G7_LIB_HID_CB_OFF := $(if $(filter 1,$(G7_BLE)),0x74,0x60)
G7_BUILD_CFG := build/g7_build_cfg.h
SDK_USB_CFLAGS := -Iinclude -Ibuild -include $(SDK_USB_PREINCLUDE)
SDK_USB_OBJS       := $(BUILD_DIR)/sdk_usb/usb_config.o \
                      $(BUILD_DIR)/sdk_usb/usb_device.o \
                      $(BUILD_DIR)/sdk_usb/user_setup.o \
                      $(BUILD_DIR)/sdk_usb/g7_cdc.o \
                      $(BUILD_DIR)/sdk_usb/g7_usb_hid.o \
                      $(BUILD_DIR)/sdk_usb/g7_usb.o
# Emulator-only g7_usb.o skips the unmodeled USB SIE init (G7_EMU_BUILD).
EMU_SDK_USB_OBJS   := $(filter-out $(BUILD_DIR)/sdk_usb/g7_usb.o,$(SDK_USB_OBJS)) \
                      $(BUILD_DIR)/sdk_usb_emu/g7_usb.o

SDK_INCLUDE_DIRS := \
    include_lib include_lib/driver include_lib/driver/device \
    include_lib/driver/cpu/br23 include_lib/system include_lib/system/generic \
    include_lib/system/device include_lib/system/fs include_lib/system/ui \
    include_lib/system/math/cpu/br23 include_lib/btctrler \
    include_lib/btctrler/port/br23 include_lib/update include_lib/agreement \
    include_lib/btstack/third_party/common include_lib/btstack/third_party/rcsp \
    include_lib/media/media_develop include_lib/media/media_develop/media \
    include_lib/media/media_develop/media/cpu/br23 \
    include_lib/media/media_develop/media/cpu/br23/asm \
    apps/hid/include apps/hid/board/br23 apps/common apps/common/include \
    apps/common/third_party_profile/jieli \
    apps/common/third_party_profile/jieli/JL_rcsp \
    apps/common/third_party_profile/jieli/JL_rcsp/rcsp_updata \
    apps/common/third_party_profile/jieli/JL_rcsp/bt_trans_data \
    apps/common/third_party_profile/jieli/gatt_common \
    apps/common/third_party_profile/jieli/online_db \
    apps/common/third_party_profile/jieli/trans_data_demo \
    apps/common/third_party_profile/common apps/common/device \
    apps/common/device/usb include_lib/ai_stack/JL_rcsp include_lib/btstack \
    cpu/br23 include_lib/system/ex_mcu apps/common/code_switch/include \
    apps/common/device/optical_mouse_sensor/include \
    apps/common/device/touch_pad apps/common/audio cpu/br23/audio_dec \
    cpu/br23/audio_enc apps/common/device/usb/device \
    apps/common/device/usb/host
SDK_INCLUDES := $(addprefix -I$(SDK_DIR)/,$(SDK_INCLUDE_DIRS)) -I$(JL_LINUX_INC)

SDK_DEFINES := -DSUPPORT_MS_EXTENSIONS -DCONFIG_RELEASE_ENABLE -DCONFIG_CPU_BR23 \
    -DCONFIG_EQ_SUPPORT_ASYNC -DCONFIG_MIXER_CYCLIC -DCONFIG_FREE_RTOS_ENABLE \
    -DCONFIG_DNS_ENABLE -DCONFIG_MMU_ENABLE -DCONFIG_SBC_CODEC_HW \
    -DCONFIG_MSBC_CODEC_HW -DCONFIG_AEC_M=640 -DCONFIG_AUDIO_ONCHIP \
    -DCONFIG_MEDIA_DEVELOP_ENABLE -D__GCC_PI32V2__ -DCONFIG_NEW_ECC_ENABLE \
    -DEVENT_HANDLER_NUM_CONFIG=2 -DEVENT_TOUCH_ENABLE_CONFIG=0 \
    -DEVENT_POOL_SIZE_CONFIG=256 -DCONFIG_EVENT_KEY_MAP_ENABLE=0 \
    -DTIMER_POOL_NUM_CONFIG=10 -DAPP_ASYNC_POOL_NUM_CONFIG=0 \
    -DSDK_VERSION_CFG_DEFINE=0x240001 -DSDK_VERSION_DATE_DEFINE=20241231 \
    -DVFS_ENABLE=1 -DUSE_SDFILE_NEW=1 -DVFS_FILE_POOL_NUM_CONFIG=0 \
    -DSDFILE_VERSION=0x020000 -DVM_MAX_SIZE_CONFIG=16*1024 \
    -DVM_ITEM_MAX_NUM=256 -DCONFIG_TWS_ENABLE -DCONFIG_HID_CASE_ENABLE \
    -DCONFIG_TRANSFER_ENABLE -DCONFIG_LITE_AEC_ENABLE=0 -DCONFIG_LITE_AUDIO \
    -DCONFIG_LMP_RESET_ENABLE -DCONFIG_LMP_REFRESH_ENCRYPTION_KEY_ENABLE \
    -DCONFIG_LINK_DISTURB_SCAN_ENABLE=0 -DCONFIG_BTCTRLER_TASK_DEL_ENABLE \
    -DCONFIG_UPDATA_ENABLE -DCONFIG_OTA_UPDATA_ENABLE -DCONFIG_ITEM_FORMAT_VM \
    -DTCFG_APP_BT_EN=1 -DUSB_PC_NO_APP_MODE -D__SHELL__

# Every project header: a hand-kept list went stale (2026-12-23: g7_gyro.h
# grew, target objects kept the old struct layout -> RAM overwrite, FreeRTOS
# list crash loop on hardware).
CORE_HEADERS := $(wildcard include/*.h)

CFLAGS_PI32 := -target pi32v2 -mcpu=r3 -Os -flto -ffunction-sections -fdata-sections \
               -fno-builtin -fno-stack-protector -Wall -Wextra -Iinclude
CFLAGS_SDK_CONFIG := -target pi32v2 -mcpu=r3 -Oz -flto -ffunction-sections \
                    -fdata-sections -fno-builtin -fno-stack-protector -w \
                    -Wno-implicit-int -Wno-incompatible-pointer-types \
                    -Iinclude \
                    '-D_ABS(x)=__builtin_abs(x)' \
                    $(SDK_DEFINES) $(SDK_INCLUDES)
LDFLAGS_PI32 := -T ld/br23-g7pro.ld --gc-sections --strip-debug -Map=$(TARGET).map \
                --wrap=request_irq --wrap=xTaskCreate \
                --wrap=syscfg_read --wrap=syscfg_write \
                --wrap=norflash_erase --wrap=norflash_write --wrap=sfc_erase \
                --wrap=sfc_write --wrap=vm_write --wrap=sys_event_notify --wrap=os_taskq_post_type --wrap=wdt_clear --wrap=os_taskq_pend --wrap=os_mutex_pend --wrap=os_mutex_post --wrap=get_link_key --wrap=put_link_key --wrap=delete_link_key \
                --wrap=hci_event_handler --wrap=lmp_event_handler --wrap=lmp_hci_create_connection

# btctrler.a MUST come before btstack.a: btctrler's ll_keys.o has weak
# definitions of ll_generate_dh_key/ll_read_local_p256_public_key, and lld
# would otherwise pull btstack's mesh_hci.o strongly (bringing mesh log tags
# and mesh code the HID app does not include).
SDK_LIBS := $(SDK_LIB_DIR)/system.a \
            $(SDK_LIB_DIR)/cpu.a \
            $(SDK_LIB_DIR)/btctrler.a \
            $(SDK_LIB_DIR)/btstack.a \
            $(SDK_LIB_DIR)/update.a \
            $(SDK_LIB_DIR)/crypto_toolbox_Osize.a \
            $(BUILTINS_A)

HOST_CFLAGS := -std=gnu11 -O1 -g -Wall -Wextra -Werror \
               -fsanitize=address,undefined -fno-sanitize-recover=all -Iinclude

# Patched pi32emu with BR23 IRQ/tick/SWI/P33+GPIO key model
# (probes/pi32emu-br23-irq.patch, built in cache/pi32emu-src).
PI32EMU ?= $(ROOT)/cache/pi32emu-src/target/release/pi32emu
PYTHON  ?= python3
STOCK_FLASH ?= $(ROOT)/binaries/g7pro-official/backups/controller-v255-full-flash.bin
STOCK_SHA256 ?= e158b1b4f264257bd62555f9d53393661d88e289457e773868d870e3f640bc16
IMAGE_TOOL := $(PYTHON) tools/g7image.py

.DEFAULT_GOAL := all
.PHONY: all test fw emu-fw emu-test pre-flash-check bt-link-check pack image-check info disasm clean cfgsim cfgtool-test

all: fw test

fw: $(TARGET).elf $(TARGET).bin

# Emulator variant: same image plus freestanding libc so pi32emu does not
# need the MaskROM helper page at 0x021127a4 (not mapped by the emulator).
emu-fw: $(BUILD_DIR)/g7pro-emu.elf

emu-test: $(BUILD_DIR)/g7pro-emu.elf
	$(PYTHON) tools/emu_smoke.py --nm $(TOOLCHAIN_BIN)/pi32v2-nm \
		$(BUILD_DIR)/g7pro-emu.elf $(PI32EMU)
	$(PYTHON) tools/emu_smoke.py --nm $(TOOLCHAIN_BIN)/pi32v2-nm \
		--key1 0x717FCFFF --steps 100000 --expect-isp-reason 1 \
		$(BUILD_DIR)/g7pro-emu.elf $(PI32EMU)

$(BUILD_DIR)/g7pro-emu.elf: $(EMU_OBJS) $(SDK_CONFIG_OBJS) $(SDK_UNIT_OBJS) $(EMU_SDK_USB_OBJS) ld/br23-g7pro.ld
	$(LD_PI32) $(LDFLAGS_PI32) -Map=$(BUILD_DIR)/g7pro-emu.map $(EMU_OBJS) $(SDK_CONFIG_OBJS) $(SDK_UNIT_OBJS) $(EMU_SDK_USB_OBJS) \
		--start-group $(SDK_LIBS) --end-group -o $@
	$(SIZE) $@

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

.PHONY: FORCE
FORCE:
$(G7_BUILD_CFG): FORCE | $(BUILD_DIR)
	@printf '#define G7_WIRED_HID %s\n#define G7_BLE %s\n' '$(G7_WIRED_HID)' '$(G7_BLE)' > $@.tmp; \
	 if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv $@.tmp $@; echo "build config: G7_WIRED_HID=$(G7_WIRED_HID) G7_BLE=$(G7_BLE)"; fi

$(BUILD_DIR)/sdkcfg/%.o: $(SDK_CONFIG_DIR)/%.c $(SDK_BT_PREINCLUDE) $(G7_BUILD_CFG) $(JL_LINUX_INC)/string.h | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_SDK_CONFIG) $(SDK_BT_INCLUDES) -c $< -o $@

$(BUILD_DIR)/sdkcfg/adc_api.o: $(SDK_DIR)/cpu/br23/adc_api.c $(SDK_BT_PREINCLUDE) $(G7_BUILD_CFG) $(JL_LINUX_INC)/string.h | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_SDK_CONFIG) $(SDK_BT_INCLUDES) -c $< -o $@

$(BUILD_DIR)/sdk_bt/%.o: src/sdk_bt/%.c $(SDK_BT_PREINCLUDE) $(G7_BUILD_CFG) $(CORE_HEADERS) $(JL_LINUX_INC)/string.h | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_SDK_CONFIG) $(SDK_BT_INCLUDES) -c $< -o $@

$(BUILD_DIR)/sdkgatt/%.o: $(SDK_GATT_DIR)/%.c $(SDK_BT_PREINCLUDE) $(G7_BUILD_CFG) $(JL_LINUX_INC)/string.h | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_SDK_CONFIG) $(SDK_BT_INCLUDES) -c $< -o $@

$(BUILD_DIR)/sdkcfg/mcpwm.o: $(SDK_DIR)/cpu/br23/mcpwm.c $(SDK_BT_PREINCLUDE) $(G7_BUILD_CFG) $(JL_LINUX_INC)/string.h | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_SDK_CONFIG) $(SDK_BT_INCLUDES) -c $< -o $@

$(BUILD_DIR)/sdkcfg/iic_hw.o: $(SDK_DIR)/cpu/br23/iic_hw.c $(SDK_BT_PREINCLUDE) $(G7_BUILD_CFG) $(JL_LINUX_INC)/string.h | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_SDK_CONFIG) $(SDK_BT_INCLUDES) -c $< -o $@

$(BUILD_DIR)/sdk_usb/usb_config.o: $(USD_SDK_DIR)/usb_config.c $(SDK_USB_PREINCLUDE) $(G7_BUILD_CFG) $(SDK_BT_PREINCLUDE) $(JL_LINUX_INC)/string.h | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_SDK_CONFIG) $(SDK_USB_CFLAGS) -c $< -o $@

$(BUILD_DIR)/sdk_usb/usb_device.o: $(USD_SDK_DIR)/device/usb_device.c $(SDK_USB_PREINCLUDE) $(G7_BUILD_CFG) $(SDK_BT_PREINCLUDE) $(JL_LINUX_INC)/string.h | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_SDK_CONFIG) $(SDK_USB_CFLAGS) -c $< -o $@

$(BUILD_DIR)/sdk_usb/user_setup.o: $(USD_SDK_DIR)/device/user_setup.c $(SDK_USB_PREINCLUDE) $(G7_BUILD_CFG) $(SDK_BT_PREINCLUDE) $(JL_LINUX_INC)/string.h | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_SDK_CONFIG) $(SDK_USB_CFLAGS) -c $< -o $@

$(BUILD_DIR)/sdk_usb/g7_cdc.o: src/sdk_usb/g7_cdc.c $(SDK_USB_PREINCLUDE) $(G7_BUILD_CFG) $(JL_LINUX_INC)/string.h | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_SDK_CONFIG) $(SDK_USB_CFLAGS) -c $< -o $@

$(BUILD_DIR)/sdk_usb/g7_usb_hid.o: src/sdk_usb/g7_usb_hid.c $(SDK_USB_PREINCLUDE) $(G7_BUILD_CFG) $(CORE_HEADERS) $(JL_LINUX_INC)/string.h | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_SDK_CONFIG) $(SDK_USB_CFLAGS) -c $< -o $@

$(BUILD_DIR)/sdk_usb/g7_usb.o: src/sdk_usb/g7_usb.c $(SDK_USB_PREINCLUDE) $(G7_BUILD_CFG) $(JL_LINUX_INC)/string.h | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_SDK_CONFIG) $(SDK_USB_CFLAGS) -c $< -o $@

$(BUILD_DIR)/sdk_usb_emu/g7_usb.o: src/sdk_usb/g7_usb.c $(SDK_USB_PREINCLUDE) $(G7_BUILD_CFG) $(JL_LINUX_INC)/string.h | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_SDK_CONFIG) -DG7_EMU_BUILD=1 $(SDK_USB_CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: src/%.S | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_PI32) -c $< -o $@

$(BUILD_DIR)/%.o: src/%.c $(CORE_HEADERS) | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC_PI32) $(CFLAGS_PI32) -c $< -o $@

$(TARGET).elf: $(CROSS_OBJS) $(SDK_CONFIG_OBJS) $(SDK_UNIT_OBJS) $(SDK_USB_OBJS) $(SDK_BT_OBJS) ld/br23-g7pro.ld
	$(LD_PI32) $(LDFLAGS_PI32) $(CROSS_OBJS) $(SDK_CONFIG_OBJS) $(SDK_UNIT_OBJS) $(SDK_USB_OBJS) $(SDK_BT_OBJS) \
		--start-group $(SDK_LIBS) --end-group -o $@
	$(SIZE) $@
	@# g7_bt.c finds the lib static `hid` via hid_interrupt_callback = hid + G7_LIB_HID_CB_OFF
	@# (0x60; 0x74 with the LE host stack, G7_BLE=1).
	@$(TOOLCHAIN_BIN)/pi32v2-nm $@ | python3 -c 'import sys; m={l.split()[2]:int(l.split()[0],16) for l in sys.stdin if len(l.split())==3}; ok=m.get("hid_interrupt_callback",0)-m.get("hid",0)==$(G7_LIB_HID_CB_OFF) and m["btstack_data_start"]<=m["hid"]<m["btstack_data_end"]; sys.exit(0 if ok else 1)' || \
		{ echo "ERROR: lib hid/hid_interrupt_callback layout changed; fix G7_LIB_HID_CB_OFF in src/sdk_bt/g7_bt.c"; rm -f $@; exit 1; }

$(TARGET).bin: $(TARGET).elf
	$(OBJCOPY) -O binary $< $@

# Prove the full Bluetooth controller + host stack links and fits in the
# app slot (not entered yet; Stage 2 will call btstack_init from app_main).
bt-link-check: $(CROSS_OBJS) $(SDK_CONFIG_OBJS) $(SDK_UNIT_OBJS) $(SDK_USB_OBJS) $(SDK_BT_OBJS) ld/br23-g7pro.ld
	@mkdir -p $(BUILD_DIR)
	$(LD_PI32) $(LDFLAGS_PI32) -u btstack_init \
		-Map=$(BUILD_DIR)/g7pro-bt.map $(CROSS_OBJS) $(SDK_CONFIG_OBJS) $(SDK_UNIT_OBJS) $(SDK_USB_OBJS) $(SDK_BT_OBJS) \
		--start-group $(SDK_LIBS) --end-group -o $(BUILD_DIR)/g7pro-bt.elf
	$(SIZE) $(BUILD_DIR)/g7pro-bt.elf
	$(TOOLCHAIN_BIN)/pi32v2-nm -g --defined-only $(BUILD_DIR)/g7pro-bt.elf | \
		grep -E ' (btstack_init|btctrler_task_init|bredr_controller_init|le_controller_init)$$'

# Pre-flash safety gate: host unit tests, both pi32emu smoke runs (normal boot
# + early Home+Options ISP combo with PORTA MMIO check), and static ELF safety
# invariants on the production target ELF.
pre-flash-check: test emu-test $(TARGET).elf
	$(PYTHON) tools/emu_smoke.py --elf-check-only --nm $(TOOLCHAIN_BIN)/pi32v2-nm \
		--objdump $(OBJDUMP) $(TARGET).elf

ifeq ($(G7_SKIP_PREFLIGHT),1)
PACK_PREFLIGHT_DEPS :=
else
PACK_PREFLIGHT_DEPS := pre-flash-check
endif

# Build the offline flash image: keep the stock boot chain/headers/VM/PRCT/
# BTIF/tone intact and replace only the active slot B's app.bin (dirhead at
# 0x86000 + 0x68797-byte SFC stream at 0x86020), recomputing its CRCs.
# Outputs:
#   build/g7pro-flash.bin   full 1 MiB image (for offline verify/archive)
#   build/g7pro-slot.bin    dirhead+stream (write at SPI 0x86000 with UBOOT)
pack: $(TARGET).bin $(PACK_PREFLIGHT_DEPS)
	@test -f "$(STOCK_FLASH)" || { echo "missing stock backup: $(STOCK_FLASH)" >&2; exit 1; }
	$(IMAGE_TOOL) pack "$(STOCK_FLASH)" $(TARGET).bin $(BUILD_DIR)/g7pro-flash.bin \
		--area-out $(BUILD_DIR)/g7pro-slot.bin --expect-sha256 $(STOCK_SHA256)

image-check: $(TARGET).bin
	@test -f "$(STOCK_FLASH)" || { echo "missing stock backup: $(STOCK_FLASH)" >&2; exit 1; }
	$(IMAGE_TOOL) verify "$(STOCK_FLASH)"
	$(IMAGE_TOOL) roundtrip "$(STOCK_FLASH)"
	$(IMAGE_TOOL) pack "$(STOCK_FLASH)" $(TARGET).bin $(BUILD_DIR)/g7pro-flash.bin \
		--area-out $(BUILD_DIR)/g7pro-slot.bin --expect-sha256 $(STOCK_SHA256)
	$(IMAGE_TOOL) verify $(BUILD_DIR)/g7pro-flash.bin $(TARGET).bin

test: | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) tests/test_input.c src/core/g7_input.c -o $(BUILD_DIR)/test_input
	./$(BUILD_DIR)/test_input
	$(HOST_CC) $(HOST_CFLAGS) tests/test_board.c -o $(BUILD_DIR)/test_board
	./$(BUILD_DIR)/test_board
	$(HOST_CC) $(HOST_CFLAGS) tests/test_keys.c src/core/g7_keys.c -o $(BUILD_DIR)/test_keys
	./$(BUILD_DIR)/test_keys
	$(HOST_CC) $(HOST_CFLAGS) tests/test_hid.c src/core/g7_hid.c src/core/g7_input.c -o $(BUILD_DIR)/test_hid
	./$(BUILD_DIR)/test_hid
	$(HOST_CC) $(HOST_CFLAGS) tests/test_trigger.c src/core/g7_trigger.c src/core/g7_lkrec.c -o $(BUILD_DIR)/test_trigger
	./$(BUILD_DIR)/test_trigger
	$(HOST_CC) $(HOST_CFLAGS) tests/test_action.c src/core/g7_action.c src/core/g7_input.c -o $(BUILD_DIR)/test_action
	./$(BUILD_DIR)/test_action
	$(HOST_CC) $(HOST_CFLAGS) tests/test_store.c src/core/g7_store.c -o $(BUILD_DIR)/test_store
	./$(BUILD_DIR)/test_store
	$(HOST_CC) $(HOST_CFLAGS) tests/test_ota.c src/core/g7_ota.c -o $(BUILD_DIR)/test_ota
	./$(BUILD_DIR)/test_ota
	$(HOST_CC) $(HOST_CFLAGS) tests/test_lq.c src/core/g7_lq.c -o $(BUILD_DIR)/test_lq
	./$(BUILD_DIR)/test_lq
	$(HOST_CC) $(HOST_CFLAGS) tests/test_engine.c src/core/g7_engine.c src/core/g7_input.c -o $(BUILD_DIR)/test_engine
	./$(BUILD_DIR)/test_engine
	$(HOST_CC) $(HOST_CFLAGS) tests/test_lkrec.c src/core/g7_lkrec.c -o $(BUILD_DIR)/test_lkrec
	./$(BUILD_DIR)/test_lkrec
	$(HOST_CC) $(HOST_CFLAGS) tests/test_stick.c src/core/g7_stick.c src/core/g7_lkrec.c -o $(BUILD_DIR)/test_stick
	./$(BUILD_DIR)/test_stick
	$(HOST_CC) $(HOST_CFLAGS) tests/test_led.c src/core/g7_led.c -o $(BUILD_DIR)/test_led
	./$(BUILD_DIR)/test_led
	$(HOST_CC) $(HOST_CFLAGS) tests/test_remap.c src/core/g7_remap.c src/core/g7_eemap.c src/core/g7_lkrec.c -o $(BUILD_DIR)/test_remap
	./$(BUILD_DIR)/test_remap
	$(HOST_CC) $(HOST_CFLAGS) tests/test_gyro.c src/core/g7_gyro.c -o $(BUILD_DIR)/test_gyro
	./$(BUILD_DIR)/test_gyro
	$(HOST_CC) $(HOST_CFLAGS) tests/test_hostsel.c src/core/g7_hostsel.c -o $(BUILD_DIR)/test_hostsel
	./$(BUILD_DIR)/test_hostsel
	$(HOST_CC) $(HOST_CFLAGS) tests/test_power.c src/core/g7_power.c -o $(BUILD_DIR)/test_power
	./$(BUILD_DIR)/test_power
	$(HOST_CC) $(HOST_CFLAGS) tests/test_mode.c src/core/g7_mode.c -o $(BUILD_DIR)/test_mode
	./$(BUILD_DIR)/test_mode
	$(HOST_CC) $(HOST_CFLAGS) tests/test_rumble.c src/core/g7_rumble.c -o $(BUILD_DIR)/test_rumble
	./$(BUILD_DIR)/test_rumble
	@if command -v node >/dev/null 2>&1; then $(MAKE) --no-print-directory cfgtool-test; \
	 else echo "cfgtool-test skipped (node not installed)"; fi

# Config tool (tools/g7-config, skill g7-config): cfgsim runs the firmware's own
# blob parser and remap engine on the host; cfgtool-test checks the tool (and the
# workbench encoder it shares) against them.
CFGSIM_SRC := tools/cfgsim.c src/core/g7_remap.c src/core/g7_lkrec.c
cfgsim: $(BUILD_DIR)/cfgsim
$(BUILD_DIR)/cfgsim: $(CFGSIM_SRC) include/g7_remap.h include/g7_input.h include/g7_gyro.h | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) $(CFGSIM_SRC) -o $@
cfgtool-test: $(BUILD_DIR)/cfgsim
	node $(ROOT)/tools/g7-config/test.js

disasm: $(TARGET).elf
	$(OBJDUMP) -h -d $(TARGET).elf | head -120

info:
	@echo "pi32 compiler : $(CC_PI32)"
	@echo "JieLi SDK     : $(SDK_DIR)"
	@$(PI32_DIR)/pi32fw info $(TARGET).bin 2>/dev/null || true

clean:
	rm -rf $(BUILD_DIR)
