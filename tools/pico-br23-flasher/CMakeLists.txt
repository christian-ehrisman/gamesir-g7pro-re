# CMake build for the G7 Pro BR23 standalone/inline flasher (RP2040).
#
# Adapted from FM-1 Transporter (MIT, Copyright (c) 2026 kurogedelic).
# See LICENSE.
#
# Example:
#   cmake -S . -B build -G Ninja \
#     -DPICO_SDK_PATH=.../pico-sdk \
#     -DG7P_PIO_USB_SRC=.../Pico-PIO-USB \
#     -DCMAKE_TOOLCHAIN_FILE=.../pico-sdk/cmake/preload/toolchains/pico_arm_cortex_m0plus_gcc.cmake
cmake_minimum_required(VERSION 3.13)

# Pico-PIO-USB source (pinned upstream 0.6.1, MIT) is copied into the build
# directory and patched there
# (lib/pico-pio-usb-bulk-multi-xact.patch: several bulk packets per frame
# instead of one), leaving the vendored source pristine. 0.6.1 + this patch is
# the combination proven to enumerate BR23 UBOOT1.00 on this board; upstream
# 0.7.3 stalls after the first EP0 SETUP ACK. The path must be set before the
# SDK pulls in TinyUSB.
if (NOT DEFINED G7P_PIO_USB_SRC OR "${G7P_PIO_USB_SRC}" STREQUAL "")
    if (DEFINED ENV{G7P_PIO_USB_SRC} AND NOT "$ENV{G7P_PIO_USB_SRC}" STREQUAL "")
        set(G7P_PIO_USB_SRC "$ENV{G7P_PIO_USB_SRC}")
    else()
        set(G7P_PIO_USB_SRC ${CMAKE_CURRENT_LIST_DIR}/lib/Pico-PIO-USB)
    endif()
endif()
if (EXISTS ${G7P_PIO_USB_SRC}/src/pio_usb.c)
    set(G7P_PIO_USB_TREE ${G7P_PIO_USB_SRC})
elseif (EXISTS ${G7P_PIO_USB_SRC}/pio_usb.c)
    get_filename_component(G7P_PIO_USB_TREE ${G7P_PIO_USB_SRC} DIRECTORY)
else()
    message(FATAL_ERROR "Pico-PIO-USB source not found at ${G7P_PIO_USB_SRC}; "
                        "pass -DG7P_PIO_USB_SRC=/path/to/Pico-PIO-USB")
endif()
if (EXISTS ${G7P_PIO_USB_TREE}/library.properties)
    file(STRINGS ${G7P_PIO_USB_TREE}/library.properties G7P_PIO_USB_VERSION_LINE
         REGEX "^version=")
    if (NOT G7P_PIO_USB_VERSION_LINE STREQUAL "version=0.6.1")
        message(FATAL_ERROR "Pico-PIO-USB at ${G7P_PIO_USB_TREE} is "
                            "'${G7P_PIO_USB_VERSION_LINE}', expected version=0.6.1")
    endif()
endif()
set(G7P_PIO_USB_PATCH ${CMAKE_CURRENT_LIST_DIR}/lib/pico-pio-usb-bulk-multi-xact.patch)
set(PICO_PIO_USB_PATH ${CMAKE_BINARY_DIR}/Pico-PIO-USB-patched)
file(REMOVE_RECURSE ${PICO_PIO_USB_PATH})
file(COPY ${G7P_PIO_USB_TREE}/src DESTINATION ${PICO_PIO_USB_PATH})
execute_process(
    COMMAND patch -p1 --forward --quiet -i ${G7P_PIO_USB_PATCH}
    WORKING_DIRECTORY ${PICO_PIO_USB_PATH}
    RESULT_VARIABLE G7P_PATCH_RESULT)
if (NOT G7P_PATCH_RESULT EQUAL 0)
    message(FATAL_ERROR "Applying ${G7P_PIO_USB_PATCH} failed")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${G7P_PIO_USB_PATCH})

# Board: pico (standard Pico, GP0=D+, GP1=D-), xiao (Seeed XIAO RP2040).
set(G7P_BOARD pico CACHE STRING "Board: pico or xiao")
set_property(CACHE G7P_BOARD PROPERTY STRINGS pico xiao)
if (G7P_BOARD STREQUAL "xiao")
    set(G7P_BOARD_XIAO 1)
elseif (G7P_BOARD STREQUAL "pico")
    set(G7P_BOARD_XIAO 0)
else()
    message(FATAL_ERROR "G7P_BOARD must be pico or xiao, not ${G7P_BOARD}")
endif()

set(LOG 2)

include(pico_sdk_import.cmake)

project(g7p_br23_flasher C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

function(g7p_add_firmware TARGET)
    add_executable(${TARGET}
        src/main.c
        src/recovery.c
        src/pio_host.c
        src/usb_device.c
        src/log.c
        src/jieli_uboot.c
        src/transporter_proto.c
        src/g7p_storage.c
        src/g7p_flash.c
        src/newlib_lock.c
    )

    pico_generate_pio_header(${TARGET}
        ${CMAKE_CURRENT_LIST_DIR}/pio/usb_key.pio
    )

    target_include_directories(${TARGET} PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src)
    target_compile_definitions(${TARGET} PRIVATE
        G7P_BOARD_DEBUGPROBE=0
        G7P_BOARD_XIAO=${G7P_BOARD_XIAO}
        CFG_TUSB_DEBUG=${LOG}
    )

    target_link_libraries(${TARGET}
        pico_stdlib
        pico_multicore
        pico_unique_id
        pico_usb_reset_interface_headers
        pico_flash
        pico_sync
        hardware_flash
        hardware_pio
        hardware_gpio
        hardware_clocks
        hardware_dma
        hardware_watchdog
        tinyusb_device
        tinyusb_host
        tinyusb_pico_pio_usb
    )

    # The console is our own TinyUSB CDC device (src/usb_device.c, src/log.c);
    # pico_stdio_usb cannot coexist with the TinyUSB host stack.
    pico_enable_stdio_usb(${TARGET} 0)
    pico_enable_stdio_uart(${TARGET} 0)

    pico_add_extra_outputs(${TARGET})
endfunction()

g7p_add_firmware(g7p_br23_flasher)

# Host bring-up firmware: PIO USB host only, no USB_KEY (for an attached UBOOT).
g7p_add_firmware(g7p_br23_flasher_hostonly)
target_compile_definitions(g7p_br23_flasher_hostonly PRIVATE G7P_HOST_ONLY=1)
