# SPDX-License-Identifier: Apache-2.0
#
# Which guest image a firmware carries, and staging it where .incbin can
# reach it.
#
# **The image has to follow the frontend, and it did not.** Both boards
# baked `${RV32_GUEST}` whatever was compiled in, so a G4MH-only build --
# `-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=ON` -- carried a
# RISC-V binary and ran it through the RH850 decoder. That does not fail:
# the firmware boots, prints its banner, reports `backend jit-ir-thumb2`,
# and then produces nothing, because the decoder is being fed a program
# in another instruction set. It reads as the frontend being broken.
#
# The two frontends supply their images differently, which is why this is
# a function rather than a variable:
#
#   RV32   built here, by tests/guest, so the staging depends on a target
#          *and* on the file. Both are needed -- depending on the target
#          alone is an ordering constraint only, and that is how the copy
#          once ran a single time and left every later build carrying the
#          previous guest with nothing failing.
#
#   G4MH   checked in prebuilt, because it is compiled by Renesas CC-RH
#          and this tree cannot assume that exists. So there is no target
#          to depend on, only the file.
#
#   PPC    built here, and embedded as an **ELF** rather than a binary:
#          the e200z7 has two encodings of the same bytes, and which one
#          an image is in is a flag on its ELF segment that a raw binary
#          has nowhere to carry. Stripped, because the firmware carries
#          the whole file and the debug sections are four fifths of it.

function(emu_stage_guest_image out_bin)
    #
    # Where the image runs from, for the firmware's --load: empty means in
    # place, at EMU_GUEST_ROM_BASE. Returned as EMU_GUEST_LOAD_ADDR.
    #
    set(_load "")
    #
    # The copy lands in *this* directory's binary dir on purpose. A
    # cross-directory file dependency is where the two generators
    # diverge: OBJECT_DEPENDS on a path in another directory's scope
    # leaves the Makefile generator with "No rule to make target".
    #
    set(guest_bin "${CMAKE_CURRENT_BINARY_DIR}/guest_image.bin")

    #
    # An image from outside the tree, named by path.
    #
    # For anything this build does not produce -- OpenSBI's fw_jump.bin,
    # a kernel, a binary from another toolchain. There is no target to
    # depend on, only the file, exactly as for the prebuilt G4MH guest
    # below; and it is the *file* that is named, because a target-only
    # dependency is an ordering constraint and that is how one build came
    # to carry the previous guest with nothing failing.
    #
    # A path, not a name, so nothing here has to guess where it came
    # from:
    #
    #   -DEMU_GUEST_BIN=/path/to/fw_jump.bin
    #
    if(EMU_GUEST_BIN)
        if(NOT EXISTS "${EMU_GUEST_BIN}")
            message(FATAL_ERROR "EMU_GUEST_BIN does not exist: ${EMU_GUEST_BIN}")
        endif()
        set(_src "${EMU_GUEST_BIN}")
        set(_dep "${EMU_GUEST_BIN}")
        get_filename_component(_name "${EMU_GUEST_BIN}" NAME)
    elseif(EMU_GUEST_ARCH_RV32)
        set(RV32_GUEST "isatest"
            CACHE STRING "Guest image to embed in the firmware")
        set(_src "${CMAKE_BINARY_DIR}/guest/${RV32_GUEST}.bin")
        set(_dep "${_src}" "guest-${RV32_GUEST}")
        set(_name "${RV32_GUEST}.bin")
    elseif(EMU_GUEST_ARCH_PPC)
        set(PPC_GUEST "alu"
            CACHE STRING "PowerPC guest to embed in the firmware (alu, sys, coremark, crypto)")
        set(_src "${CMAKE_BINARY_DIR}/guest/ppc-${PPC_GUEST}.img")
        set(_dep "${_src}" "guest-ppc-${PPC_GUEST}")
        set(_name "ppc-${PPC_GUEST}.img")
    elseif(EMU_GUEST_ARCH_G4MH)
        set(G4MH_GUEST "guest"
            CACHE STRING "G4MH guest image to embed in the firmware: a name in tests/guest/g4mh, or an absolute path")
        if(IS_ABSOLUTE "${G4MH_GUEST}")
            # A guest built outside the tree -- CoreMark, by
            # scripts/g4mh-build-coremark.sh, which is not committed
            # because CoreMark is fetched rather than vendored.
            set(_src "${G4MH_GUEST}")
            get_filename_component(_name "${G4MH_GUEST}" NAME)
        else()
            set(_src "${CMAKE_SOURCE_DIR}/tests/guest/g4mh/${G4MH_GUEST}.bin")
            set(_name "g4mh/${G4MH_GUEST}.bin")
        endif()
        set(_dep "${_src}")
        #
        # **CC-RH links every one of these at 0x80000000** (`-start=` in
        # scripts/g4mh-build-guest.sh), which is guest RAM. Run in place at
        # EMU_GUEST_ROM_BASE the code works -- its branches are relative --
        # and every absolute address is wrong: each string the guest prints
        # reads as nothing, and smp.c's shared words land in whatever RAM
        # holds. The host's ctest passes --load for the same reason.
        #
        set(_load 0x80000000)

        if(NOT EXISTS "${_src}")
            message(FATAL_ERROR
                "G4MH guest image ${_src} does not exist. These are "
                "checked in prebuilt -- CC-RH is not assumed -- so a "
                "missing one is a wrong G4MH_GUEST rather than a missing "
                "toolchain.")
        endif()
    elseif(EMU_GUEST_ARCH_ARMV7M)
        #
        # A flat binary, as for RV32: the vector table is the first word
        # of the image, so the load address is VTOR and nothing has to be
        # carried that a `.bin` cannot say. Built by tests/guest with the
        # ARM toolchain the firmware already needs.
        #
        set(ARMV7M_GUEST "alu"
            CACHE STRING "ARMv7-M guest to embed in the firmware (alu, itblock, nvic, t2exec, hello, coremark, dhrystone, crypto, tcm, spwrite, ...: any guest-armv7m-NAME)")
        set(_src "${CMAKE_BINARY_DIR}/guest/armv7m-${ARMV7M_GUEST}.bin")
        set(_dep "${_src}" "guest-armv7m-${ARMV7M_GUEST}")
        set(_name "armv7m-${ARMV7M_GUEST}.bin")
    elseif(EMU_GUEST_ARCH_ARMV8M)
        # The same guests as ARMv7-M's, built -mcpu=cortex-m33, and those
        # that only ARMv8-M has.
        set(ARMV8M_GUEST "alu"
            CACHE STRING "ARMv8-M guest to embed in the firmware (alu, itblock, nvic, hello, coremark, dhrystone, crypto, ...: any guest-armv8m-NAME)")
        set(_src "${CMAKE_BINARY_DIR}/guest/armv8m-${ARMV8M_GUEST}.bin")
        set(_dep "${_src}" "guest-armv8m-${ARMV8M_GUEST}")
        set(_name "armv8m-${ARMV8M_GUEST}.bin")
    elseif(EMU_GUEST_ARCH_ARMV8M_TZ)
        # The same again, in the Secure state all along -- and tzone, which
        # is a program in both.
        set(ARMV8M_GUEST "tzone"
            CACHE STRING "ARMv8-M guest to embed in the firmware (tzone, alu, coremark, dhrystone, crypto, ...: any guest-armv8m-NAME)")
        set(_src "${CMAKE_BINARY_DIR}/guest/armv8m-${ARMV8M_GUEST}.bin")
        set(_dep "${_src}" "guest-armv8m-${ARMV8M_GUEST}")
        set(_name "armv8m-${ARMV8M_GUEST}.bin")
        if(ARMV8M_GUEST MATCHES "-sram$") # linked there: tests/guest
            set(_load 0x20010000)
        endif()
    elseif(EMU_GUEST_ARCH_ARMV81M)
        # And again -mcpu=cortex-m55, with the loops GCC makes for one.
        set(ARMV81M_GUEST "alu"
            CACHE STRING "ARMv8.1-M guest to embed in the firmware (alu, itblock, nvic, hello, coremark, dhrystone, crypto, vloops, ...: any guest-armv81m-NAME)")
        set(_src "${CMAKE_BINARY_DIR}/guest/armv81m-${ARMV81M_GUEST}.bin")
        set(_dep "${_src}" "guest-armv81m-${ARMV81M_GUEST}")
        set(_name "armv81m-${ARMV81M_GUEST}.bin")
    elseif(EMU_GUEST_ARCH_ARMV81M_TZ)
        # As armv8m-tz's: those, and tzone in its two halves.
        set(ARMV81M_GUEST "tzone"
            CACHE STRING "ARMv8.1-M guest to embed in the firmware (tzone, alu, coremark, dhrystone, crypto, vloops, ...: any guest-armv81m-NAME)")
        set(_src "${CMAKE_BINARY_DIR}/guest/armv81m-${ARMV81M_GUEST}.bin")
        set(_dep "${_src}" "guest-armv81m-${ARMV81M_GUEST}")
        set(_name "armv81m-${ARMV81M_GUEST}.bin")
    elseif(EMU_GUEST_ARCH_ARMV6M)
        # The guests that a Cortex-M0+ can run, built -mcpu=cortex-m0plus.
        set(ARMV6M_GUEST "v6m"
            CACHE STRING "ARMv6-M guest to embed in the firmware (v6m, alu, nvic, hello, coremark, dhrystone, crypto: any guest-armv6m-NAME)")
        set(_src "${CMAKE_BINARY_DIR}/guest/armv6m-${ARMV6M_GUEST}.bin")
        set(_dep "${_src}" "guest-armv6m-${ARMV6M_GUEST}")
        set(_name "armv6m-${ARMV6M_GUEST}.bin")
    elseif(EMU_GUEST_ARCH_M68K)
        # A flat binary with its vectors first; the RAM's top is its stack.
        set(M68K_GUEST "sys"
            CACHE STRING "68000 guest to embed in the firmware (sys, crypto)")
        set(_src "${CMAKE_BINARY_DIR}/guest/m68k-${M68K_GUEST}.bin")
        set(_dep "${_src}" "guest-m68k-${M68K_GUEST}")
        set(_name "m68k-${M68K_GUEST}.bin")
    else()
        #
        # Loud, because the alternative is a firmware that links against
        # whatever guest_image.bin happens to be left in the build
        # directory from a previous configuration.
        #
        message(FATAL_ERROR
            "No frontend selected, so there is no guest image to embed.")
    endif()

    add_custom_command(
        OUTPUT "${guest_bin}"
        COMMAND ${CMAKE_COMMAND} -E copy "${_src}" "${guest_bin}"
        DEPENDS ${_dep}
        COMMENT "Staging guest image ${_name}"
        VERBATIM)
    add_custom_target(guest-image-staged DEPENDS "${guest_bin}")

    set(${out_bin} "${guest_bin}" PARENT_SCOPE)
    set(EMU_GUEST_LOAD_ADDR "${_load}" PARENT_SCOPE)
endfunction()
