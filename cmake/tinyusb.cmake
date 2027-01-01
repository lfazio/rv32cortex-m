# SPDX-License-Identifier: Apache-2.0
#
# tinyusb (MIT, https://github.com/hathach/tinyusb): the USB device stack under
# EMU_NET_LINK=usb. A device with one function, CDC-NCM, which every PC takes for
# a network card; src/platform/stm32/usb_net.c is what is on top of it, and
# tusb_config.h beside that what it is built for.
#
#   tinyusb_attach(emu-stm32f746 OPT_MCU_STM32F7)
#
# Named file by file, the device's half and the controller of these parts alone:
# its own CMakeLists builds for a board of its own, and is not configured (see
# lwip.cmake). STM32CUBE_LOCAL_DIR works here too, under the name "tinyusb".

include(FetchContent)

set(TINYUSB_TAG "0.22.0" CACHE STRING "tinyusb release tag")

if(STM32CUBE_LOCAL_DIR AND EXISTS "${STM32CUBE_LOCAL_DIR}/tinyusb")
    message(STATUS "tinyusb: using local checkout")
    FetchContent_Declare(tinyusb
        SOURCE_DIR    "${STM32CUBE_LOCAL_DIR}/tinyusb"
        SOURCE_SUBDIR "not-a-directory")
else()
    FetchContent_Declare(tinyusb
        GIT_REPOSITORY "https://github.com/hathach/tinyusb.git"
        GIT_TAG        "${TINYUSB_TAG}"
        GIT_SHALLOW    TRUE
        GIT_PROGRESS   TRUE
        SOURCE_SUBDIR  "not-a-directory")
endif()

FetchContent_MakeAvailable(tinyusb)

function(tinyusb_attach tgt mcu)
    set(_src "${tinyusb_SOURCE_DIR}/src")
    set(_srcs
        "${_src}/tusb.c"
        "${_src}/common/tusb_fifo.c"
        "${_src}/device/usbd.c"
        "${_src}/class/net/ncm_device.c"
        "${_src}/portable/synopsys/dwc2/dcd_dwc2.c"
        "${_src}/portable/synopsys/dwc2/dwc2_common.c")

    # In the firmware and not in a library of its own: it includes the part's
    # header, with the part's definitions.
    target_sources(${tgt} PRIVATE
        ${_srcs}
        "${CMAKE_SOURCE_DIR}/src/platform/stm32/usb_net.c")
    target_include_directories(${tgt} SYSTEM PRIVATE "${_src}")
    target_include_directories(${tgt} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/platform/stm32")
    target_compile_definitions(${tgt} PRIVATE CFG_TUSB_MCU=${mcu})
    # Vendor code, not ours to make warning-clean.
    set_source_files_properties(${_srcs} PROPERTIES COMPILE_OPTIONS
        "-Wno-unused-parameter;-Wno-sign-compare;-Wno-undef;-Wno-missing-field-initializers")
endfunction()
