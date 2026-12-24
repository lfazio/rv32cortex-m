# SPDX-License-Identifier: Apache-2.0
#
# The Pico SDK's headers: CMSIS for the RP2350 and its register fields.
#
# The part's own registers come from the vendor, as ST's do
# (cmake/stm32cube.cmake): CMSIS's core_cm33.h and RP2350.h, generated
# from Raspberry Pi's SVD, and hardware/regs/*.h, which name every field.
# Nothing else of the SDK is used -- not its build, its start-up code or
# its libraries, which would bring a C runtime and a linker script of
# their own where this tree has both -- so of the checkout only these
# directories are asked for, and the SVD that lies in one of them is what
# a debugger names the peripherals from (scripts/gdbtrace-rp2350.sh).
#
# BSD-3. Fetched at configure time into the build directory; point
# PICO_SDK_DIR at a checkout of the SDK to build offline.
#
# PICO_SDK_INCLUDES is what the platform puts on its include path.

set(PICO_SDK_TAG "2.3.1" CACHE STRING "Pico SDK release")
set(PICO_SDK_DIR "${CMAKE_BINARY_DIR}/pico-sdk" CACHE PATH "Pico SDK source")

set(_pico_cmsis "src/rp2_common/cmsis/stub/CMSIS")
set(_pico_regs "src/rp2350/hardware_regs/include")

if(NOT EXISTS "${PICO_SDK_DIR}/${_pico_cmsis}/Device/RP2350/Include/RP2350.h")
    find_package(Git QUIET)
    if(GIT_FOUND)
        message(STATUS "Fetching the Pico SDK's headers ${PICO_SDK_TAG} into ${PICO_SDK_DIR}")
        execute_process(COMMAND ${GIT_EXECUTABLE} clone -q --depth 1
            --filter=blob:none --sparse --branch "${PICO_SDK_TAG}"
            https://github.com/raspberrypi/pico-sdk.git "${PICO_SDK_DIR}")
        execute_process(COMMAND ${GIT_EXECUTABLE} -C "${PICO_SDK_DIR}"
            sparse-checkout set "${_pico_cmsis}" "${_pico_regs}"
            src/rp2350/hardware_regs)
    endif()
endif()
if(NOT EXISTS "${PICO_SDK_DIR}/${_pico_cmsis}/Device/RP2350/Include/RP2350.h"
   OR NOT EXISTS "${PICO_SDK_DIR}/${_pico_regs}/hardware/regs/clocks.h")
    message(FATAL_ERROR
        "The Pico SDK's headers are not in ${PICO_SDK_DIR} and could not be "
        "fetched. Clone https://github.com/raspberrypi/pico-sdk.git (tag "
        "${PICO_SDK_TAG}) and pass -DPICO_SDK_DIR=<path>.")
endif()

set(PICO_SDK_INCLUDES
    "${PICO_SDK_DIR}/${_pico_cmsis}/Core/Include"
    "${PICO_SDK_DIR}/${_pico_cmsis}/Device/RP2350/Include"
    "${PICO_SDK_DIR}/${_pico_regs}")
