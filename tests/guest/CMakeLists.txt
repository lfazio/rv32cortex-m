# SPDX-License-Identifier: Apache-2.0
#
# Guest images. These are RISC-V binaries that run *inside* the emulator,
# so they are built with the RISC-V toolchain regardless of what the
# emulator itself is being built for. If that toolchain is missing the
# targets are skipped rather than failing the build: the emulator is still
# perfectly buildable without them.

find_program(RISCV_GCC
    NAMES riscv64-unknown-elf-gcc riscv32-unknown-elf-gcc riscv64-elf-gcc
    DOC "RISC-V cross compiler for guest images")
find_program(RISCV_OBJCOPY
    NAMES riscv64-unknown-elf-objcopy riscv32-unknown-elf-objcopy
          riscv64-elf-objcopy)

#
# The 68000's guests: big-endian, linked from ROM at zero, where the
# vectors are, with the RAM of the bare board (include/m68k/m68k_memmap.h).
# start.S gives every vector a handler that names it; rt.S and rt.c are
# what GCC calls for a 68000, because a distribution's libgcc is a
# 68020's. -fno-pie because Debian's GCC defaults to it, and
# -mstrict-align because -m68000 does not say it.
#
if(EMU_GUEST_ARCH_M68K)
    set(_m68k_hint "${PROJECT_SOURCE_DIR}/build/m68k-tools/bin")
    find_program(M68K_GCC NAMES m68k-linux-gnu-gcc m68k-elf-gcc
                 HINTS "${_m68k_hint}"
                 DOC "68000 compiler; scripts/fetch-m68k-tools.sh gets one")
    find_program(M68K_OBJCOPY NAMES m68k-linux-gnu-objcopy m68k-elf-objcopy
                 HINTS "${_m68k_hint}")
    if(M68K_GCC AND M68K_OBJCOPY)
        set(_m68k_dir "${CMAKE_BINARY_DIR}/guest")
        set(_m68k_src "${CMAKE_CURRENT_SOURCE_DIR}/m68k")
        file(MAKE_DIRECTORY "${_m68k_dir}")

        function(add_m68k_guest name)
            cmake_parse_arguments(A "" "OPT" "SOURCES;EXTRA_SOURCES;FLAGS" ${ARGN})
            set(srcs "")
            foreach(f start.S rt.S rt.c ${A_SOURCES})
                list(APPEND srcs "${_m68k_src}/${f}")
            endforeach()
            list(APPEND srcs ${A_EXTRA_SOURCES})
            if(NOT A_OPT)
                set(A_OPT "-O1")
            endif()
            set(out "${_m68k_dir}/m68k-${name}")
            add_custom_command(
                OUTPUT "${out}.bin"
                COMMAND ${M68K_GCC} -m68000 -mstrict-align ${A_OPT} -g
                        -ffreestanding -fno-pie -no-pie -nostdlib -fno-builtin
                        -fno-common -fno-tree-loop-distribute-patterns
                        -Wall -Wextra -Wa,--register-prefix-optional
                        -Wl,--build-id=none -I "${_m68k_src}" ${A_FLAGS}
                        -T "${_m68k_src}/guest.ld" ${srcs} -o "${out}.elf"
                COMMAND ${M68K_OBJCOPY} -O binary "${out}.elf" "${out}.bin"
                DEPENDS ${srcs} "${_m68k_src}/guest.ld" "${_m68k_src}/m68k_guest.h"
                COMMENT "Building 68000 guest m68k-${name}.bin"
                VERBATIM)
            add_custom_target(guest-m68k-${name} ALL DEPENDS "${out}.bin")
        endfunction()

        # Exceptions, their frames, user state, trace, STOP and an interrupt.
        add_m68k_guest(sys SOURCES sys.c sys_stubs.S)
        # Its MC68901: time-outs that end a STOP, by their own vectors.
        add_m68k_guest(mfp SOURCES mfp.c)

        # A program for an Atari, which its operating system loads and moves:
        # linked at zero, its relocations kept for elf2prg.py.
        function(add_atari_program name)
            set(_st_src "${CMAKE_CURRENT_SOURCE_DIR}/atarist")
            set(_st_srcs "${_st_src}/prg_start.S" "${_st_src}/${name}.c"
                         "${_m68k_src}/rt.S" "${_m68k_src}/rt.c")
            set(_st_out "${_m68k_dir}/atarist-${name}")
            add_custom_command(
                OUTPUT "${_st_out}.prg"
                COMMAND ${M68K_GCC} -m68000 -mstrict-align -O1 -g
                        -ffreestanding -fno-pie -no-pie -nostdlib -fno-builtin
                        -fno-common -fno-tree-loop-distribute-patterns
                        -Wall -Wextra -Wa,--register-prefix-optional
                        -Wl,--build-id=none -Wl,--emit-relocs
                        -Wl,--no-warn-rwx-segments
                        -T "${_st_src}/prg.ld" ${_st_srcs} -o "${_st_out}.elf"
                COMMAND ${Python3_EXECUTABLE} "${_st_src}/elf2prg.py"
                        "${_st_out}.elf" "${_st_out}.prg"
                DEPENDS ${_st_srcs} "${_st_src}/prg.ld" "${_st_src}/tos.h"
                        "${_st_src}/report.h" "${_st_src}/elf2prg.py"
                COMMENT "Building Atari program atarist-${name}.prg"
                VERBATIM)
            add_custom_target(guest-atarist-${name} ALL DEPENDS "${_st_out}.prg")
        endfunction()

        # An Amiga's whole ROM, which asks the machine about itself.
        if(M68K_AMIGA)
            set(_am_src "${CMAKE_CURRENT_SOURCE_DIR}/amiga")
            set(_am_srcs "${_am_src}/rom_start.S" "${_am_src}/romtest.c"
                         "${_m68k_src}/rt.S" "${_m68k_src}/rt.c")
            set(_am_out "${_m68k_dir}/amiga-romtest")
            add_custom_command(
                OUTPUT "${_am_out}.rom"
                COMMAND ${M68K_GCC} -m68000 -mstrict-align -O1 -g
                        -ffreestanding -fno-pie -no-pie -nostdlib -fno-builtin
                        -fno-common -fno-tree-loop-distribute-patterns
                        -Wall -Wextra -Wa,--register-prefix-optional
                        -Wl,--build-id=none -Wl,--no-warn-rwx-segments
                        -T "${_am_src}/rom.ld" ${_am_srcs} -o "${_am_out}.elf"
                COMMAND ${M68K_OBJCOPY} -O binary --gap-fill 0xff
                        --pad-to 0x1000000 "${_am_out}.elf" "${_am_out}.rom"
                DEPENDS ${_am_srcs} "${_am_src}/rom.ld"
                COMMENT "Building the Amiga ROM amiga-romtest.rom"
                VERBATIM)
            add_custom_target(guest-amiga-romtest ALL DEPENDS "${_am_out}.rom")
        endif()
        # And the ROM that starts a Linux on the 4000 with a 68040, with a
        # program in a Linux's place that says what it was told.
        if(M68K_AMIGA AND M68K_020)
            set(_boot "${CMAKE_SOURCE_DIR}/boot/amiga")
            set(_am_flags -m68040 -msoft-float -O2 -g -ffreestanding -fno-pie
                -no-pie -nostdlib -fno-builtin -fno-common
                -fno-stack-protector -fno-strict-aliasing
                -fno-tree-loop-distribute-patterns --param=min-pagesize=0
                -Wall -Wextra -Wa,--register-prefix-optional
                -Wl,--build-id=none -Wl,--no-warn-rwx-segments)
            add_custom_command(
                OUTPUT "${_m68k_dir}/amiga-linux.rom"
                COMMAND ${M68K_GCC} ${_am_flags} -T "${_boot}/rom.ld"
                        "${_boot}/rom.S" "${_boot}/loadlinux.c"
                        -o "${_m68k_dir}/amiga-linux.elf"
                COMMAND ${M68K_OBJCOPY} -O binary --gap-fill 0xff
                        --pad-to 0x1000000 "${_m68k_dir}/amiga-linux.elf"
                        "${_m68k_dir}/amiga-linux.rom"
                DEPENDS "${_boot}/rom.S" "${_boot}/loadlinux.c" "${_boot}/rom.ld"
                COMMENT "Building the Amiga ROM amiga-linux.rom"
                VERBATIM)
            add_custom_command(
                OUTPUT "${_m68k_dir}/amiga-bootinfo.elf"
                COMMAND ${M68K_GCC} ${_am_flags} -T "${_am_src}/bootinfo.ld"
                        "${_am_src}/bootinfo_start.S" "${_am_src}/bootinfo.c"
                        -o "${_m68k_dir}/amiga-bootinfo.elf"
                DEPENDS "${_am_src}/bootinfo_start.S" "${_am_src}/bootinfo.c"
                        "${_am_src}/bootinfo.ld"
                COMMENT "Building the Amiga guest amiga-bootinfo.elf"
                VERBATIM)
            add_custom_target(guest-amiga-linux ALL
                DEPENDS "${_m68k_dir}/amiga-linux.rom"
                        "${_m68k_dir}/amiga-bootinfo.elf")
        endif()

        find_package(Python3 COMPONENTS Interpreter QUIET)
        if(M68K_ATARI_ST AND Python3_FOUND)
            add_atari_program(autotest)
            add_atari_program(copyfile)
            if(M68K_020)
                add_atari_program(falcon) # what only that machine has
            endif()
        endif()
    else()
        message(STATUS "No 68000 compiler; its guests are skipped "
                       "(scripts/fetch-m68k-tools.sh)")
    endif()
endif()

#
# **Before the RISC-V early return below, not after it.**
#
# That return skips the rest of this file when the RISC-V toolchain is
# absent, which is right for RV32 images and wrong for these: they are
# built with the ARM toolchain and have nothing to do with RISC-V.
# Placed after the return, an ARMv7-M-only tree builds no guest at all
# and nothing says so -- the same shape as the three RISC-V tests this
# tree once queued in a PowerPC-only build.
#
# hello.S is hand-written assembly and 16-bit only; alu.c is compiled C,
# which is what found three decode defects the hand-written one could
# not. Both go through the same link script and start-up, so a guest
# installs its own .data rather than depending on the loader.
#
# **And each is built twice where there is an ARMv8-M frontend too**, as
# armv7m-NAME for a Cortex-M4 and armv8m-NAME for a Cortex-M33 -- and
# armv81m-NAME for a Cortex-M55: the same source, by a compiler that then
# uses what the core adds. V7_ONLY is for a guest that asks what only the
# Cortex-M7 answers, V8_ONLY for one that asks what only ARMv8-M has (the
# M55 with it), V81_ONLY for what only ARMv8.1-M does. The armv8m ones are
# armv8m-tz's too, and the armv81m ones armv81m-tz's: a program that never
# leaves the Secure state is one of the core without the extension.
#
# And a fourth time as armv6m-NAME, for a Cortex-M0+, which has no divide
# and takes libgcc's: all of them but those, and NO_V6, which is for one
# that has an instruction or a fault register of ARMv7-M's in it. V6_ONLY,
# the other way, asks what it refuses.
#
# Of vloops.c, built for RV32 and for ARMv8.1-M. 4 is a test; a figure of
# translated code wants enough to outlast the translator.
set(VLOOPS_ROUNDS "4" CACHE STRING "vloops rounds of each loop")
set(VLOOPS_ONLY "all" CACHE STRING "the one loop of vloops.c to run, by its name, or all")
if(EMU_GUEST_ARCH_ARMV7M OR EMU_GUEST_ARCH_ARMV8M OR
   EMU_GUEST_ARCH_ARMV8M_TZ OR EMU_GUEST_ARCH_ARMV81M OR
   EMU_GUEST_ARCH_ARMV81M_TZ OR EMU_GUEST_ARCH_ARMV6M)
    find_program(ARM_GCC arm-none-eabi-gcc)
    find_program(ARM_OBJCOPY arm-none-eabi-objcopy)
    if(ARM_GCC AND ARM_OBJCOPY)
        set(_m7_dir "${CMAKE_BINARY_DIR}/guest")
        set(_m7_src "${CMAKE_CURRENT_SOURCE_DIR}/armv7m")
        file(MAKE_DIRECTORY "${_m7_dir}")

        #
        # SOURCES are relative to tests/guest/armv7m; EXTRA_SOURCES are
        # absolute, for a benchmark whose code lives elsewhere. OPT is
        # -O1 unless a guest says otherwise: the test guests want the
        # compiler to leave their instructions recognisable, and a
        # benchmark wants what a product would ship.
        #
        function(add_armv7m_guest name)
            cmake_parse_arguments(A "V7_ONLY;V8_ONLY;V81_ONLY;NO_V6;V6_ONLY" "OPT"
                                  "SOURCES;EXTRA_SOURCES;FLAGS;LIBS" ${ARGN})
            set(srcs "")
            foreach(f IN LISTS A_SOURCES)
                list(APPEND srcs "${_m7_src}/${f}")
            endforeach()
            list(APPEND srcs ${A_EXTRA_SOURCES})
            if(NOT A_OPT)
                set(A_OPT "-O1")
            endif()
            foreach(_arch armv6m armv7m armv8m armv81m)
                string(TOUPPER "${_arch}" _on)
                set(_built ${EMU_GUEST_ARCH_${_on}})
                if(EMU_GUEST_ARCH_${_on}_TZ)
                    set(_built ON)
                endif()
                if(NOT _built OR
                   (A_V7_ONLY AND NOT _arch STREQUAL "armv7m") OR
                   (A_V8_ONLY AND _arch STREQUAL "armv7m") OR
                   (_arch STREQUAL "armv6m" AND (A_NO_V6 OR A_V8_ONLY)) OR
                   (A_V6_ONLY AND NOT _arch STREQUAL "armv6m") OR
                   (A_V81_ONLY AND NOT _arch STREQUAL "armv81m"))
                    continue()
                endif()
                set(_cpu cortex-m4)
                set(_libs ${A_LIBS})
                if(_arch STREQUAL "armv8m")
                    set(_cpu cortex-m33)
                elseif(_arch STREQUAL "armv81m")
                    # With its vector unit and its registers, as a product
                    # would be: every guest is one that has an FP context.
                    set(_cpu cortex-m55 -mfloat-abi=hard)
                elseif(_arch STREQUAL "armv6m")
                    # GCC reads a Cortex-M0+'s inline assembly in the old
                    # syntax unless it is told not to.
                    set(_cpu cortex-m0plus -masm-syntax-unified)
                    list(APPEND _libs -lgcc)
                endif()
                add_custom_command(
                    OUTPUT "${_m7_dir}/${_arch}-${name}.bin"
                    COMMAND ${ARM_GCC} -mthumb -mcpu=${_cpu} ${A_OPT} -g
                            -ffreestanding -nostdlib -fno-builtin -fno-common
                            -Wall -Wextra -I "${_m7_src}" ${A_FLAGS}
                            -T "${_m7_src}/guest.ld" ${srcs} ${_libs}
                            -o "${_m7_dir}/${_arch}-${name}.elf"
                    COMMAND ${ARM_OBJCOPY} -O binary
                            "${_m7_dir}/${_arch}-${name}.elf"
                            "${_m7_dir}/${_arch}-${name}.bin"
                    DEPENDS ${srcs} "${_m7_src}/guest.ld" "${_m7_src}/core1.h"
                    COMMENT "Building guest ${_arch}-${name}.bin"
                    VERBATIM)
                add_custom_target(guest-${_arch}-${name} ALL
                                  DEPENDS "${_m7_dir}/${_arch}-${name}.bin")
            endforeach()
        endfunction()

        add_armv7m_guest(hello SOURCES hello.S)
        add_armv7m_guest(alu   SOURCES start.S alu.c)
        add_armv7m_guest(itblock NO_V6 SOURCES start.S itblock.c)
        add_armv7m_guest(nvic  SOURCES start.S nvic.c frame.S)
        # The driver-shaped workload: the peripheral window, against RAM.
        add_armv7m_guest(mmiobench NO_V6 SOURCES start.S mmiobench.c)
        # An imprecise store's BusFault, 100 times: same-on-both-backends.py.
        add_armv7m_guest(stepover V7_ONLY SOURCES stepover.S)
        # A fault at a block's first instruction, then a lockup.
        add_armv7m_guest(faulthead SOURCES faulthead.S)
        # The M7's map: code in the ITCM, the DTCM and the SRAM above it.
        add_armv7m_guest(tcm V7_ONLY SOURCES tcm.S)
        # Every way an instruction writes sp, as the M7 answered.
        add_armv7m_guest(spwrite V7_ONLY SOURCES spwrite.S)
        # PendSV taken after an ISB, before what follows, every round.
        add_armv7m_guest(isbpend SOURCES isbpend.S)
        # An execute-never function, called where the MPU applies and at
        # the priorities where it does not.
        add_armv7m_guest(execprio NO_V6 SOURCES start.S execprio.c)
        # Rows of floating-point instructions, drawn for each core by
        # fpmix.py: what translated code keeps between two of them.
        find_package(Python3 COMPONENTS Interpreter QUIET)
        if(Python3_FOUND)
            foreach(_c "m7;V7_ONLY;-mfpu=fpv5-sp-d16" "m33;V8_ONLY;-mfpu=fpv5-sp-d16"
                    "m55;V81_ONLY;-mfpu=auto")
                list(GET _c 0 _cpu)
                list(GET _c 1 _only)
                list(GET _c 2 _fpu)
                set(_rows "${_m7_dir}/fpmix-${_cpu}-rows.S")
                add_custom_command(
                    OUTPUT "${_rows}"
                    COMMAND ${Python3_EXECUTABLE} "${_m7_src}/fpmix.py" --cpu ${_cpu}
                            > "${_rows}"
                    DEPENDS "${_m7_src}/fpmix.py"
                    VERBATIM)
                add_armv7m_guest(fpmix-${_cpu} NO_V6 ${_only} SOURCES start.S fpmix.c
                                 EXTRA_SOURCES "${_rows}"
                                 FLAGS -mcpu=cortex-${_cpu} ${_fpu} -mfloat-abi=hard)
                # One maker of the rows, which are a guest of two cores: two made them
                # at once, and a third read what was there by then.
                add_custom_target(fpmix-${_cpu}-rows DEPENDS "${_rows}")
                foreach(_arch armv7m armv8m armv81m)
                    if(TARGET guest-${_arch}-fpmix-${_cpu})
                        add_dependencies(guest-${_arch}-fpmix-${_cpu} fpmix-${_cpu}-rows)
                    endif()
                endforeach()
            endforeach()
            # And of Helium's, its VPT blocks and tail-predicated loops (vecmix.py).
            set(_rows "${_m7_dir}/vecmix-rows.S")
            add_custom_command(
                OUTPUT "${_rows}"
                COMMAND ${Python3_EXECUTABLE} "${_m7_src}/vecmix.py" --seed 1 > "${_rows}"
                DEPENDS "${_m7_src}/vecmix.py" "${_m7_src}/fpmix.py"
                        "${CMAKE_SOURCE_DIR}/scripts/mve-table.py"
                VERBATIM)
            add_armv7m_guest(vecmix NO_V6 V81_ONLY SOURCES start.S fpmix.c
                             EXTRA_SOURCES "${_rows}"
                             FLAGS -mcpu=cortex-m55 -mfpu=auto -mfloat-abi=hard)
        endif()
        # Something of each kind for a trace to show (tests/armv7m-swo).
        add_armv7m_guest(swotrace V7_ONLY SOURCES start.S swotrace.c)
        # What a Cortex-M0+ refuses, faults and masks, execprio's among it.
        add_armv7m_guest(v6m V6_ONLY SOURCES start.S v6m.c)
        # What its MTB says of a program, and one for a debugger to set up.
        add_armv7m_guest(mtb V6_ONLY SOURCES start.S mtb.c)
        add_armv7m_guest(mtb-tool V6_ONLY SOURCES start.S mtb.c FLAGS -DMTB_TOOL)
        # Two cores, as an RP2350 starts the second (docs/frontend/armv7m.md):
        # short for a slice of an instruction, long for two threads.
        add_armv7m_guest(smp SOURCES start.S smp.c)
        add_armv7m_guest(smp-short SOURCES start.S smp.c FLAGS -DSMP_SHORT)
        add_armv7m_guest(smp-long SOURCES start.S smp.c
                         FLAGS -DSMP_LONG -DSMP_LOOP)
        # A system reset, and what the next start finds: one core and two.
        add_armv7m_guest(again SOURCES start.S again.c)
        add_armv7m_guest(again-smp SOURCES start.S again.c FLAGS -DAGAIN_CORES)
        # What two are worth, and the same work for one (smpwork.c).
        set(SMPWORK_JOBS "240" CACHE STRING "smpwork's jobs, each 16 buffers sorted and summed")
        foreach(_v "" "-alone")
            set(_alone "")
            if(_v)
                set(_alone -DSMPWORK_ALONE)
            endif()
            add_armv7m_guest(smpwork${_v} OPT -O2 SOURCES start.S
                             EXTRA_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/smpwork.c"
                             FLAGS -DSMPWORK_JOBS=${SMPWORK_JOBS}u ${_alone})
        endforeach()
        # ARMv8-M's stack limits: every way sp moves down, one address
        # under no limit, one it meets and one it breaks.
        add_armv7m_guest(stklim V8_ONLY SOURCES start.S stklim.c stklim.S)
        # A program in two halves, for the Security Extension: GCC's gates
        # and what it does around them, two images linked apart -- the
        # Non-secure one against the import library the Secure link leaves
        # -- and put in one file (tz/tzone.h). And once more in RAM, for an
        # RP2350 (--part): what has its attribution unit where the flash is
        # here is its boot ROM, over and over.
        foreach(_image armv8m-tzone armv81m-tzone armv8m-tzone-sram)
            string(REGEX REPLACE "-.*" "" _arch "${_image}")
            string(TOUPPER "${_arch}" _on)
            if(NOT EMU_GUEST_ARCH_${_on}_TZ)
                continue()
            endif()
            set(_at 0x08000000)
            set(_pad 0x08008000)
            if(_image MATCHES "-sram$")
                set(_at 0x20010000)
                set(_pad 0x20018000)
            endif()
            set(_cpu cortex-m33)
            if(_arch STREQUAL "armv81m")
                set(_cpu cortex-m55)
            endif()
            set(_tz "${_m7_dir}/${_image}")
            set(_tzcc ${ARM_GCC} -mthumb -mcpu=${_cpu} -mfloat-abi=softfp
                      -O1 -g -ffreestanding -nostdlib -fno-builtin -fno-common
                      -Wall -Wextra -DTZONE_ROM=${_at}u
                      -Wl,--defsym=TZONE_ROM=${_at})
            add_custom_command(
                OUTPUT "${_tz}.bin"
                COMMAND ${_tzcc} -mcmse -T "${_m7_src}/tz/s.ld"
                        -Wl,--cmse-implib "-Wl,--out-implib=${_tz}-gates.o"
                        "${_m7_src}/start.S" "${_m7_src}/tz/tzone_s.c" -lgcc
                        -o "${_tz}-s.elf"
                COMMAND ${_tzcc} -T "${_m7_src}/tz/ns.ld"
                        "${_m7_src}/start.S" "${_m7_src}/tz/tzone_ns.c"
                        "${_tz}-gates.o" -lgcc -o "${_tz}-ns.elf"
                COMMAND ${ARM_OBJCOPY} -O binary "${_tz}-ns.elf" "${_tz}-ns.bin"
                COMMAND ${ARM_OBJCOPY} -O binary --gap-fill 0xff
                        --pad-to ${_pad} "${_tz}-s.elf" "${_tz}-s.bin"
                COMMAND ${CMAKE_COMMAND} "-DOUT=${_tz}.bin"
                        "-DIN=${_tz}-s.bin;${_tz}-ns.bin"
                        -P "${_m7_src}/tz/join.cmake"
                DEPENDS "${_m7_src}/start.S" "${_m7_src}/tz/tzone_s.c"
                        "${_m7_src}/tz/tzone_ns.c" "${_m7_src}/tz/tzone.h"
                        "${_m7_src}/tz/s.ld" "${_m7_src}/tz/ns.ld"
                        "${_m7_src}/tz/join.cmake"
                COMMENT "Building guest ${_image}.bin"
                VERBATIM)
            add_custom_target(guest-${_image} ALL DEPENDS "${_tz}.bin")
        endforeach()
        # Plain C loops GCC vectorises for Helium, and the same without it,
        # which the first is held to: see RV32's vloops, further down.
        foreach(_v vloops vloops-s)
            set(_nomve "")
            if(_v STREQUAL "vloops-s")
                set(_nomve -mcpu=cortex-m55+nomve)
            endif()
            add_armv7m_guest(${_v} V81_ONLY OPT -O3
                SOURCES start.S
                EXTRA_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/vloops.c"
                FLAGS ${_nomve} -ffp-contract=off -DVLOOPS_ROUNDS=${VLOOPS_ROUNDS} -DVLOOPS_ONLY=${VLOOPS_ONLY})
        endforeach()
        # And by clang, where there is one that has the target: it
        # vectorises nearly every one of the 39 loops, tail-predicated, and
        # GCC 15 about fifteen. The start-up and the link stay GCC's.
        find_program(ARM_CLANG clang)
        if((EMU_GUEST_ARCH_ARMV81M OR EMU_GUEST_ARCH_ARMV81M_TZ) AND ARM_CLANG)
            set(_cl ${ARM_CLANG} --target=thumbv8.1m.main-none-eabihf
                    -mcpu=cortex-m55 -mfloat-abi=hard)
            execute_process(COMMAND ${_cl} -x c -c /dev/null -o /dev/null
                            RESULT_VARIABLE _cl_no OUTPUT_QUIET ERROR_QUIET)
            if(_cl_no EQUAL 0)
                set(_o "${_m7_dir}/armv81m-vloops-clang")
                add_custom_command(
                    OUTPUT "${_o}.bin"
                    COMMAND ${_cl} -O3 -g -ffreestanding -fno-common
                            -ffp-contract=off -fno-math-errno
                            -Wno-unknown-attributes -Wno-ignored-attributes
                            -DVLOOPS_ROUNDS=${VLOOPS_ROUNDS} -DVLOOPS_ONLY=${VLOOPS_ONLY}
                            -c "${CMAKE_CURRENT_SOURCE_DIR}/vloops.c" -o "${_o}.o"
                    COMMAND ${ARM_GCC} -mthumb -mcpu=cortex-m55
                            -mfloat-abi=hard -nostdlib
                            -Wl,--no-warn-execstack -T "${_m7_src}/guest.ld"
                            "${_m7_src}/start.S" "${_o}.o" -lgcc -o "${_o}.elf"
                    COMMAND ${ARM_OBJCOPY} -O binary "${_o}.elf" "${_o}.bin"
                    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/vloops.c"
                            "${_m7_src}/start.S" "${_m7_src}/guest.ld"
                    COMMENT "Building guest armv81m-vloops-clang.bin"
                    VERBATIM)
                add_custom_target(guest-armv81m-vloops-clang ALL
                                  DEPENDS "${_o}.bin")
            endif()
        endif()

        #
        # **The Thumb-2 encoder, as a guest, executing what it emits.**
        #
        # This is the one that justifies the frontend: the backend's
        # emitters can only be executed on hardware today, and three of
        # its defects were live for months because no host suite could
        # reach them. Here the real `src/backend/thumb2/encode.c` is
        # compiled into a Cortex-M guest, so an x86 host runs it.
        #
        # It reaches outside tests/guest for that source, which is
        # deliberate: a copy would be a second encoder and would agree
        # with itself.
        #
        add_armv7m_guest(t2exec NO_V6
            SOURCES start.S t2exec.c
            EXTRA_SOURCES "${CMAKE_SOURCE_DIR}/src/backend/thumb2/encode.c"
            FLAGS -I "${CMAKE_SOURCE_DIR}/include" -DEMU_HOST_JIT_THUMB2=1)
    endif()
endif()

#
# PowerPC, compiled. Before the early return for the same reason as the
# ARMv7-M guests above, and *classic Book E*, because GCC has no VLE
# code generator -- so these are the only guests that exercise that half
# of the e200z7 decoder, and the assembly guest in ppc/ is the only one
# that exercises VLE.
#
# They are run as ELF. The frontend picks its decoder from the image's
# PF_PPC_VLE segment flag, and a raw binary has nowhere to carry one.
#
# -mcpu=8540 is the nearest thing GCC has to an e200: Book E, isel, no
# classic FPU with -msoft-float, and none of the POWER-only forms
# (mfocrf, popcntb) that the e200 decodes as illegal. -msdata=none keeps
# r2 and r13 out of it, so crt0 has no small-data bases to set up.
#
# There is no 32-bit libgcc beside a powerpc64 cross compiler, so a
# guest here cannot use 64-bit division or soft-float without a runtime
# from outside this build: scripts/ppc-build-runtime.sh builds picolibc
# and compiler-rt's builtins into PPC_RUNTIME, and the guests that need
# them -- Dhrystone, whose report is in doubles, and Whetstone, which is
# libm -- are built when it is there and skipped with a message when it
# is not. The games link the same one.
#
# **And GCC cannot emit the core's FPU**: it dropped its SPE back end in
# version 9, so everything above is soft-float. clang kept it, and
# -mefpu2 is this core's half exactly -- single precision in the GPRs,
# no double -- so EFPU2_SOURCES are compiled by clang, when there is one
# that can, and linked by GCC with the rest. Its calling convention is
# the soft-float one.
#
if(EMU_GUEST_ARCH_PPC)
    find_program(PPC_GCC NAMES powerpc-linux-gnu-gcc powerpc64-linux-gnu-gcc
                               powerpc-eabi-gcc)
    find_program(PPC_GUEST_OBJCOPY NAMES powerpc-linux-gnu-objcopy
                                         powerpc64-linux-gnu-objcopy
                                         powerpc-eabi-objcopy)
    if(PPC_GCC AND PPC_GUEST_OBJCOPY)
        set(_ppc_dir "${CMAKE_BINARY_DIR}/guest")
        set(_ppc_src "${CMAKE_CURRENT_SOURCE_DIR}/ppc")
        file(MAKE_DIRECTORY "${_ppc_dir}")

        #
        # A clang that can target the e200z7's FPU, asked rather than
        # assumed: a clang built without the PowerPC back end skips the
        # EFPU2 guest instead of failing the build.
        #
        find_program(PPC_CLANG NAMES clang clang-21 clang-20 clang-19)
        set(PPC_RUNTIME "${PROJECT_SOURCE_DIR}/build/ppc-runtime" CACHE PATH
            "scripts/ppc-build-runtime.sh's output, for the guests that need a libc")
        file(GLOB _ppc_headers "${_ppc_src}/*.h")
        set(PPC_EFPU2_FLAGS --target=powerpc-unknown-eabi -mcpu=e500 -mspe
                            -mefpu2 -ffp-contract=off)
        if(PPC_CLANG AND NOT DEFINED PPC_CLANG_EFPU2)
            file(WRITE "${_ppc_dir}/efpu2-probe.c" "float f(float a) { return a * a; }\n")
            execute_process(
                COMMAND ${PPC_CLANG} ${PPC_EFPU2_FLAGS} -c "${_ppc_dir}/efpu2-probe.c"
                        -o "${_ppc_dir}/efpu2-probe.o"
                RESULT_VARIABLE _rc OUTPUT_QUIET ERROR_QUIET)
            if(_rc EQUAL 0)
                set(PPC_CLANG_EFPU2 ON CACHE INTERNAL "clang emits EFPU2")
            else()
                set(PPC_CLANG_EFPU2 OFF CACHE INTERNAL "clang emits EFPU2")
            endif()
        endif()

        # Which SPE the core has, for the guests that ask what its
        # alignment rule and SPEFSCR are: the two cores' differ.
        if(PPC_SPE2)
            set(_ppc_spe2 "-DPPC_SPE2=1")
        else()
            set(_ppc_spe2 "-DPPC_SPE2=0")
        endif()

        function(add_ppc_guest name)
            cmake_parse_arguments(A "" "OPT"
                                  "SOURCES;EXTRA_SOURCES;EFPU2_SOURCES;FLAGS;LIBS"
                                  ${ARGN})
            set(srcs "${_ppc_src}/crt0.S")
            foreach(f IN LISTS A_SOURCES)
                list(APPEND srcs "${_ppc_src}/${f}")
            endforeach()
            list(APPEND srcs ${A_EXTRA_SOURCES})
            if(NOT A_OPT)
                set(A_OPT "-O1")
            endif()
            set(deps ${srcs} ${A_LIBS})
            foreach(f IN LISTS A_EFPU2_SOURCES)
                get_filename_component(stem "${f}" NAME_WE)
                if(NOT IS_ABSOLUTE "${f}")
                    set(f "${_ppc_src}/${f}")
                endif()
                set(obj "${_ppc_dir}/ppc-${name}-${stem}.o")
                add_custom_command(
                    OUTPUT "${obj}"
                    COMMAND ${PPC_CLANG} ${PPC_EFPU2_FLAGS} ${A_OPT} -g
                            -ffreestanding -fno-builtin -fno-common -fno-pic
                            -Wall -Wextra -I "${_ppc_src}" ${_ppc_spe2} ${A_FLAGS}
                            -c "${f}" -o "${obj}"
                    # The headers by name: a generated answer table that
                    # changes must rebuild the object that includes it.
                    DEPENDS "${f}" ${_ppc_headers}
                    COMMENT "Compiling ${f} for EFPU2"
                    VERBATIM)
                list(APPEND srcs "${obj}")
                list(APPEND deps "${obj}")
            endforeach()
            #
            # .elf is what a host run loads and a debugger reads; .img
            # is the same ELF stripped, which is what a firmware embeds.
            #
            add_custom_command(
                OUTPUT "${_ppc_dir}/ppc-${name}.elf" "${_ppc_dir}/ppc-${name}.img"
                COMMAND ${PPC_GCC} -m32 -mbig-endian -mcpu=8540 -msoft-float
                        -msdata=none ${A_OPT} -g
                        -ffreestanding -nostdlib -fno-builtin -fno-common
                        -fno-pic -static -Wl,--build-id=none
                        -Wl,-z,max-page-size=0x1000
                        -Wall -Wextra -I "${_ppc_src}" ${_ppc_spe2} ${A_FLAGS}
                        -T "${_ppc_src}/cguest.ld" ${srcs} ${A_LIBS}
                        -o "${_ppc_dir}/ppc-${name}.elf"
                COMMAND ${PPC_GUEST_OBJCOPY} --strip-all
                        "${_ppc_dir}/ppc-${name}.elf" "${_ppc_dir}/ppc-${name}.img"
                DEPENDS ${deps} "${_ppc_src}/cguest.ld" "${_ppc_src}/ppc_clock.h"
                COMMENT "Building PowerPC guest ppc-${name}.elf"
                VERBATIM)
            add_custom_target(guest-ppc-${name} ALL
                              DEPENDS "${_ppc_dir}/ppc-${name}.elf"
                                      "${_ppc_dir}/ppc-${name}.img")
        endfunction()

        add_ppc_guest(alu SOURCES alu.c)
        # The SPE as DSP code uses it, checked against C and timed: no
        # compiler here emits SPE, so the kernels are assembly.
        set(PPC_SPEBENCH_ITERATIONS "1000" CACHE STRING "spebench iterations")
        add_ppc_guest(spebench SOURCES spebench.c spe_kernels.S
                      FLAGS -Wa,-mspe -DITERATIONS=${PPC_SPEBENCH_ITERATIONS})
        # The SPE spebench does not use -- the guarded and word multiplies,
        # the accumulates, the halfword loads and word stores, the
        # divides, brinc -- checked against C from the SPE Programming
        # Environments Manual, and timed.
        set(PPC_SPEDSP_ITERATIONS "1000" CACHE STRING "spedsp iterations")
        add_ppc_guest(spedsp SOURCES spedsp.c spedsp_kernels.S spe_kernels.S
                      FLAGS -Wa,-mspe -DITERATIONS=${PPC_SPEDSP_ITERATIONS})
        # And the e200z760n3's, SPE 2.1, in a build that has it.
        if(PPC_SPE2)
            set(PPC_SPE2DSP_ITERATIONS "1000" CACHE STRING "spe2dsp iterations")
            add_ppc_guest(spe2dsp SOURCES spe2dsp.c spe2dsp_kernels.S spe_kernels.S
                          FLAGS -Wa,-mspe -Wa,-mspe2
                                -DITERATIONS=${PPC_SPE2DSP_ITERATIONS})
        endif()
        if(PPC_CLANG_EFPU2)
            add_ppc_guest(efpu2 EFPU2_SOURCES efpu2.c)
        else()
            message(STATUS "PowerPC: no clang that emits EFPU2; skipping ppc-efpu2")
        endif()
        add_ppc_guest(sys SOURCES sys.c sys_stubs.S)
        add_ppc_guest(mmu SOURCES mmu.c sys_stubs.S mmu_stubs.S)
        # intc_stubs.S last: its hardware vector page must follow every
        # handler that has to stay in the image's first 64 KiB.
        add_ppc_guest(intc SOURCES intc.c sys_stubs.S intc_stubs.S)
        add_ppc_guest(swt SOURCES swt.c sys_stubs.S intc_stubs.S)
        add_ppc_guest(park SOURCES park.c)
        add_ppc_guest(smp SOURCES smp.c smp_stubs.S FLAGS -DPPC_CRT0_SMP)
        add_ppc_guest(smp-vle SOURCES smp.c smp_stubs.S
                      FLAGS -DPPC_CRT0_SMP -DSMP_START_VLE)
    else()
        message(STATUS "No PowerPC compiler: the compiled e200z7 guests will not be built")
    endif()
endif()

if(NOT RISCV_GCC OR NOT RISCV_OBJCOPY)
    message(STATUS "RISC-V toolchain not found: guest images will not be built")
    return()
endif()

# Every extension the emulator implements, so the default guest exercises
# what the core actually supports and a new extension reaches the images by
# editing one line. D is absent deliberately: the emulator implements F
# only, matching the single-precision FPU of the Cortex-M4F/M7 targets.
#
# Zcb is supported by the emulator but deliberately absent here. Building
# the guest with it cost ~9% on CoreMark at an identical instruction count:
# the compiler swaps 32-bit encodings for compressed ones, and under
# expand-then-execute a compressed instruction is never cheaper to
# interpret than the 32-bit form it replaces, only cheaper to store. Add
# _zcb back if guest flash is the binding constraint.
#
# This is a CACHE variable, so an existing build tree keeps its old value:
# pass -DRV_GUEST_MARCH=... explicitly when changing it.
set(RV_GUEST_MARCH
    "rv32imafc_zicsr_zifencei_zicbom_zicboz_zba_zbb_zbc_zbs_zacas"
    CACHE STRING "ISA for guest images")
# ilp32 rather than ilp32f: the guest ABI stays soft-float so images built
# with and without F are interchangeable, and F is exercised explicitly by
# the self-test rather than implicitly by the calling convention.
set(RV_GUEST_MABI  "ilp32" CACHE STRING "ABI for guest images")

set(guest_dir "${CMAKE_CURRENT_SOURCE_DIR}")

# Headers are named explicitly in every image's DEPENDS. A custom command
# depends on what it lists and nothing else, so without this a header edit
# rebuilt nothing and the image kept the previous definitions -- silently,
# which is how the same omission in the firmware's image staging produced
# firmware carrying a stale guest.
file(GLOB_RECURSE guest_headers CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/*.h")
set(guest_out "${CMAKE_BINARY_DIR}/guest")
file(MAKE_DIRECTORY "${guest_out}")

# The link script is generated so the guest's idea of how much RAM exists
# always matches what the platform maps. See guest.ld.in.
set(guest_ld "${guest_out}/guest.ld")
configure_file("${guest_dir}/guest.ld.in" "${guest_ld}" @ONLY)

# Build one guest image, producing both .elf (for debugging) and .bin
# (what the target actually loads).
function(add_guest_image name)
    # LIBS is separate from FLAGS because position matters: a linker
    # resolves -l against the objects *already* seen, so a library given
    # with the compile flags -- which come first -- is scanned before
    # anything needs it and silently contributes nothing.
    cmake_parse_arguments(G "" "" "SOURCES;EXTRA_SOURCES;FLAGS;LIBS" ${ARGN})

    set(elf "${guest_out}/${name}.elf")
    set(bin "${guest_out}/${name}.bin")

    # SOURCES are relative to this directory; EXTRA_SOURCES are absolute,
    # so third-party benchmark sources can be pulled in from anywhere.
    set(srcs "")
    foreach(s IN LISTS G_SOURCES)
        list(APPEND srcs "${guest_dir}/${s}")
    endforeach()
    list(APPEND srcs ${G_EXTRA_SOURCES})

    add_custom_command(
        OUTPUT "${elf}"
        COMMAND ${RISCV_GCC}
                -march=${RV_GUEST_MARCH} -mabi=${RV_GUEST_MABI}
                -O2 -g -ffreestanding -nostdlib -fno-builtin
                -fno-common -Wall -Wextra
                ${G_FLAGS}
                -T "${guest_ld}"
                ${srcs}
                ${G_LIBS}
                -o "${elf}"
        DEPENDS ${srcs} ${guest_headers} "${guest_ld}"
        COMMENT "Building guest image ${name}.elf"
        VERBATIM)

    add_custom_command(
        OUTPUT "${bin}"
        COMMAND ${RISCV_OBJCOPY} -O binary "${elf}" "${bin}"
        DEPENDS "${elf}"
        COMMENT "Building guest image ${name}.bin"
        VERBATIM)

    add_custom_target(guest-${name} ALL DEPENDS "${bin}")
endfunction()

#
# isatest is told how the *emulator* was configured, because one of the
# behaviours it checks is a build option: whether a misaligned access
# completes or raises. The architecture permits either, so the test has
# to assert what this build chose -- and passing the flag here is what
# keeps the two from drifting. Its floating point is F's, D's and
# Zfh's cases in one, all of them or none.
#
set(_isatest_march ${RV_GUEST_MARCH})
if(NOT RV32_EXT_D)
    string(REPLACE "rv32imafc" "rv32imac" _isatest_march ${_isatest_march})
endif()
add_guest_image(isatest  SOURCES start.S isatest.c
                FLAGS -march=${_isatest_march}
                      -DRV32_EXT_SDTRIG=$<BOOL:${RV32_EXT_SDTRIG}>
                      -DRV32_MISALIGNED=$<BOOL:${RV32_MISALIGNED}>
                      -DRV32_EXT_PMP=$<BOOL:${RV32_EXT_PMP}>
                      -DRV32_EXT_ZK=$<BOOL:${RV32_EXT_ZK}>
                      -DRV32_EXT_ZKR=$<BOOL:${RV32_EXT_ZKR}>)
add_guest_image(hello    SOURCES start.S hello.c)
# E-Trace through the Trace Control Interface, as a debugger drives it
# (docs/trace.md; tests/trace/etrace_check.py reads its output). For the
# base ISA and C alone: the reference decoder reads the program through
# objdump's text and knows no Zba's sh2add, nor the other B forms.
add_guest_image(etrace   SOURCES start.S etrace.c
                FLAGS -march=rv32imac_zicsr -mabi=ilp32
                      -DRV32_EXT_PMP=$<BOOL:${RV32_EXT_PMP}>)
# The same, traced for 1.9M instructions: what tracing costs a backend.
add_guest_image(etrace-long SOURCES start.S etrace.c
                FLAGS -march=rv32imac_zicsr -mabi=ilp32 -DETRACE_N=40000
                      -DRV32_EXT_PMP=$<BOOL:${RV32_EXT_PMP}>)

# Data trace (E-Trace chapter 15; docs/trace.md, stage 3): every kind of
# access this build's hart makes, under each of the encoder's options.
# tests/trace/etrace_data_check.py runs it on Spike too. Its vector
# instructions are its own: none of the compiler's.
set(_dt_march "rv32ima")
if(RV32_EXT_F)
    string(APPEND _dt_march "f")
endif()
if(RV32_EXT_D)
    string(APPEND _dt_march "d")
endif()
string(APPEND _dt_march "c_zicsr_zifencei_zicboz_zacas")
if(RV32_EXT_ZVE32X)
    string(APPEND _dt_march "_zve32x")
endif()
add_guest_image(etrace-data SOURCES start.S etrace-data.c
                FLAGS -march=${_dt_march} -mabi=ilp32 -fno-tree-vectorize
                      -DRV32_MISALIGNED=$<BOOL:${RV32_MISALIGNED}>
                      -DRV32_EXT_PMP=$<BOOL:${RV32_EXT_PMP}>
                      -DRV32_EXT_F=$<BOOL:${RV32_EXT_F}>
                      -DRV32_EXT_D=$<BOOL:${RV32_EXT_D}>
                      -DRV32_EXT_SDTRIG=$<BOOL:${RV32_EXT_SDTRIG}>
                      -DRV32_EXT_ZVE32X=$<BOOL:${RV32_EXT_ZVE32X}>)

# The test finisher, three ways: what a supervisor payload powers off
# through, and what a bare guest can stop with too.
add_guest_image(finisher-pass  SOURCES start.S finisher.c FLAGS -DFINISH=0x5555)
add_guest_image(finisher-fail  SOURCES start.S finisher.c FLAGS -DFINISH=0x00073333)
add_guest_image(finisher-reset SOURCES start.S finisher.c FLAGS -DFINISH=0x7777)

#
# The framebuffer from the guest's side, through the bus at the addresses
# a real guest uses. The unit test drives the device's ops table
# directly; this proves the path is *reachable*, which is a different
# claim and the one this project has most often found missing.
#
# DOOM, fetched rather than vendored -- it is GPL-2.0 and this tree is
# Apache-2.0. See doom.cmake for the whole arrangement.
include(${CMAKE_CURRENT_SOURCE_DIR}/doom.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/quake.cmake)

set(FBTEST_FRAMES "60" CACHE STRING "frames the fbtest guest draws")
add_guest_image(fbtest   SOURCES start.S fbtest.c
    FLAGS -DFBTEST_FRAMES=${FBTEST_FRAMES}u)
# And one that never asks for a frame, as Linux's driver never does.
add_guest_image(fbscan   SOURCES start.S fbscan.c)

#
# The A extension, as a guest the JIT actually sees.
#
# isatest covers the same instructions and cannot guard their *lowering*:
# it arms PMP early, and the JIT is gated on fetch_guard, so every atomic
# in it is interpreted whatever the translator can do. This one arms
# nothing and stays in M-mode.
#
set(ATOMIC_ROUNDS "2000" CACHE STRING "atomic iterations in the atomics guest")
add_guest_image(atomics
    SOURCES start.S atomics.c
    FLAGS -DATOMIC_ROUNDS=${ATOMIC_ROUNDS})

# Several harts, each seen by the others (docs/frontend/rv32.md). With one
# hart it is a program that finds no other.
foreach(_v "" "-short" "-long")
    set(_short "")
    if(_v)
        string(REPLACE "-" "-DSMP_" _short "${_v}")
        string(TOUPPER "${_short}" _short)
    endif()
    add_guest_image(smp${_v} SOURCES start.S smp.c
                    FLAGS -march=rv32imafc_zicsr_zifencei_zicbom_zicboz_zacas
                          -mabi=ilp32 ${_short})
endforeach()

# And work they share out, for what several are worth (docs/os.md).
set(SMPWORK_JOBS "240" CACHE STRING "smpwork's jobs, each 16 buffers sorted and summed")
add_guest_image(smpwork SOURCES start.S smpwork.c
                FLAGS -march=rv32imac_zicsr -mabi=ilp32
                      -DSMPWORK_JOBS=${SMPWORK_JOBS}u)

# Peripheral drivers running as guest code, talking to real silicon
# through the passthrough window. Only meaningful on the STM32 target; on
# the host runner the peripheral window is backed by plain memory, so it
# runs but drives nothing.
add_guest_image(stm32drv SOURCES start.S stm32drv.c)

# A real peripheral interrupt taken by guest code. Like stm32drv, only
# meaningful on the board; on the host the peripheral window is plain
# memory, so it detects the absent timer and reports rather than hanging.
add_guest_image(irqtest SOURCES start.S irqtest.c)

# The same two things on the RP2350: its drivers (a pin, a timer,
# SHA-256, the PIO, a UART looped back) and its timer's interrupt.
add_guest_image(rp2350drv SOURCES start.S rp2350drv.c)
#
# Drives a virtio queue to completion and waits for the interrupt. Needs
# the emulator started with --virtio-console; without one it reports
# that and exits rather than hanging.
#
add_guest_image(virtiotest SOURCES start.S virtiotest.c)

# A station on a network over virtio-net, for scripts/vnet-check.py.
add_guest_image(vnet SOURCES start.S vnet.c)
# And a serial port on a USB cable over virtio-usb, for scripts/vusb-check.py.
add_guest_image(vusb SOURCES start.S vusb.c)

# The CMSIS-Core shim, taking the same interrupt through the vendor API
# rather than through APLIC registers.
add_guest_image(cmsistest
    SOURCES start.S cmsistest.c cmsis/cmsis_rv32.c
    FLAGS -I "${guest_dir}/cmsis")

# Compute-bound workload for throughput measurement.
add_guest_image(bench    SOURCES start.S bench.c)

# Integer vector kernels with the RVV intrinsics (vecbench.c): what the
# JIT does with the vector unit. Built whatever the emulator's options,
# as every image is; run only where -DRV32_EXT_ZVE32X=ON, where its test
# below asks for its markers and its checksum on both backends.
set(VECBENCH_ROUNDS "40" CACHE STRING "vecbench rounds of its kernels")
set(VECBENCH_ONLY "0xFF" CACHE STRING "vecbench's kernels, a bit each (vecbench.c)")
add_guest_image(vecbench SOURCES start.S vecbench.c
                FLAGS -march=${RV_GUEST_MARCH}_zve32x
                      -DVECBENCH_ROUNDS=${VECBENCH_ROUNDS}
                      -DVECBENCH_ONLY=${VECBENCH_ONLY})

# Every unmasked single-width integer operation at every width, three
# group sizes and vl's edges (vecops.c): one checksum on each backend and
# board -- for the N6's MVE lowering, which no host suite reaches.
add_guest_image(vecops SOURCES start.S vecops.c
                FLAGS -march=${RV_GUEST_MARCH}_zve32x)

# The integer compares into a mask, every form, plain and masked, with
# the mask written in place (veccmp.c): one checksum a group on each
# backend and board -- EMU_IR_VCMP's lowerings.
add_guest_image(veccmp SOURCES start.S veccmp.c
                FLAGS -march=${RV_GUEST_MARCH}_zve32x)

# What a program does with a mask (vecmaskop.c): the mask logicals,
# vcpop, vfirst, vid and viota -- EMU_IR_VMLOG, VMSCAN, V_ID, VIOTA --
# and, in the -f build, the single-precision compares, EMU_IR_VFCMP.
add_guest_image(vecmaskop SOURCES start.S vecmaskop.c
                FLAGS -march=${RV_GUEST_MARCH}_zve32x)
add_guest_image(vecmaskop-f SOURCES start.S vecmaskop.c
                FLAGS -march=${RV_GUEST_MARCH}_zve32f)

# The operations compilers reach for, their encodings made at run time
# (vecgen.c): EMU_IR_VFN's, VTOX and XTOV, and in the -f build the FP
# minimum, maximum, sign, conversion and reduction operations -- reserved
# forms among them. One checksum an operation, on each backend and board.
set(VECGEN_CASES "24" CACHE STRING "vecgen cases of each operation")
foreach(_v "" "-f")
    add_guest_image(vecgen${_v} SOURCES start.S vecgen.c
                    FLAGS -march=${RV_GUEST_MARCH}_zve32$<IF:$<STREQUAL:${_v},-f>,f,x>
                          -DVECGEN_CASES=${VECGEN_CASES}u)
endforeach()

# Every encoding of the vector unit there is, the reserved ones with them,
# against Spike (vecall.c): built for the level the emulator has, and for
# Zve32x where it has none. The f registers are what they are here, not the
# soft-float guests': a NaN box is part of what is asked.
set(_vecall_fd "")
if(RV32_EXT_F)
    set(_vecall_fd "f")
    if(RV32_EXT_D)
        set(_vecall_fd "fd")
    endif()
endif()
set(_vecall_v "${RV32_VECTOR_LEVEL}")
if(NOT _vecall_v)
    set(_vecall_v "zve32x")
endif()
set(VECALL_CASES "16" CACHE STRING "vecall cases of each encoding")
set(VECALL_REPS "1" CACHE STRING "vecall runs of each case (10 on a board)")
add_guest_image(vecall SOURCES start.S vecall.c
                FLAGS -march=rv32ima${_vecall_fd}c_zicsr_zifencei_${_vecall_v}
                      -DVECALL_CASES=${VECALL_CASES}u -DVECALL_REPS=${VECALL_REPS}u)

# The fixed-point rounding modes on data made of ties (vecround.c): what
# random words hardly reach, so the JIT's lowerings of rne, rdn and rod
# get a checksum to agree with -- on the host's two backends, and on the
# F746 against the host.
add_guest_image(vecround SOURCES start.S vecround.c
                FLAGS -march=${RV_GUEST_MARCH}_zve32x)

# Results at the edge of underflow (fpedge.c): what an FPU detecting
# tininess before rounding answers differently from RISC-V.
add_guest_image(fpedge SOURCES start.S fpedge.c)

# The dot-product kernels against a 64-bit reference, shape by shape
# (dotcheck.c): y's array takes what the guest RAM leaves, up to 40000
# halfwords, so the strides past Helium's gather reach run where the RAM
# allows them (-DEMU_GUEST_RAM_KIB=256 on the N6).
math(EXPR _dot_elems "(${EMU_GUEST_RAM_KIB} - 24) * 512")
if(_dot_elems GREATER 40000)
    set(_dot_elems 40000)
endif()
add_guest_image(dotcheck SOURCES start.S dotcheck.c FLAGS -DDOT_ELEMS=${_dot_elems}u)
add_guest_image(fpedge-v SOURCES start.S fpedge.c
                FLAGS -march=${RV_GUEST_MARCH}_zve32f)

# Single-precision vector kernels (vfbench.c): vecbench's counterpart
# for Zve32f, run only where it is built.
set(VFBENCH_ROUNDS "20" CACHE STRING "vfbench rounds of its kernels")
set(VFBENCH_ONLY "0x7F" CACHE STRING "vfbench's kernels, a bit each (vfbench.c)")
add_guest_image(vfbench SOURCES start.S vfbench.c
                FLAGS -march=${RV_GUEST_MARCH}_zve32f
                      -DVFBENCH_ROUNDS=${VFBENCH_ROUNDS}
                      -DVFBENCH_ONLY=${VFBENCH_ONLY})

# Plain C loops GCC vectorises (vloops.c), and the same source without
# the vector unit, which is what the first is held to: a line a loop
# (vloops-check.py). -ffp-contract=off so that the two add and multiply
# alike; the loops that want a fused multiply-add say fmaf.
foreach(_v vloops vloops-s)
    set(_march ${RV_GUEST_MARCH})
    if(_v STREQUAL "vloops")
        set(_march ${RV_GUEST_MARCH}_zve32f_zvl128b)
    endif()
    add_guest_image(${_v} SOURCES start.S vloops.c
                    FLAGS -march=${_march} -O3 -ffp-contract=off
                          -DVLOOPS_ROUNDS=${VLOOPS_ROUNDS} -DVLOOPS_ONLY=${VLOOPS_ONLY})
endforeach()

# And its loops of 64-bit integers and doubles (vloops64.h).
if(RV32_EXT_ZVE64D)
    foreach(_v vloops64 vloops64-s)
        # The scalar one with D, which zve64d names in the other.
        string(REGEX REPLACE "^(rv32i?m?a?)fc" "\\1fdc" _march ${RV_GUEST_MARCH})
        if(_v STREQUAL "vloops64")
            set(_march ${RV_GUEST_MARCH}_zve64d_zvl128b)
        endif()
        add_guest_image(${_v} SOURCES start.S vloops.c
                        FLAGS -march=${_march} -O3 -ffp-contract=off -DVLOOPS_64=1
                              -DVLOOPS_ROUNDS=${VLOOPS_ROUNDS}
                              -DVLOOPS_ONLY=${VLOOPS_ONLY})
    endforeach()
endif()

# The vector unit's single precision on special values (vecfp.c), for
# the board, where SoftFloat and the host-float comparisons run on an M7.
add_guest_image(vecfp SOURCES start.S vecfp.c
                FLAGS -march=${RV_GUEST_MARCH}_zve32f)

# The masked forms under masks of both values (vecmask.c): widening,
# narrowing, single-width and vmerge -- what the corpus does not reach
# for Thumb-2's masked widening.
add_guest_image(vecmask SOURCES start.S vecmask.c
                FLAGS -march=${RV_GUEST_MARCH}_zve32x)

# What the inlined memory path is worth, and what turns it off.
#
# Two images from one source, differing in one -D: the kernel between
# the markers is identical and only the privilege and the translation
# change. `rv_ir_fast_mem` inlines guest RAM accesses in the first and
# declines in the second -- for *two* reasons, since `pmp_active` is set
# by privilege alone and is true for anything below M-mode whether or
# not a PMP entry exists. See the file header.
add_guest_image(sv32bench-bare
    SOURCES start.S sv32bench.c FLAGS -DSV32BENCH_PAGING=0
            -DRV32_EXT_PMP=$<BOOL:${RV32_EXT_PMP}>)
add_guest_image(sv32bench-paged
    SOURCES start.S sv32bench.c FLAGS -DSV32BENCH_PAGING=1
            -DRV32_EXT_PMP=$<BOOL:${RV32_EXT_PMP}>)

# Another physical page of code at an address that was running, and SFENCE.VMA for
# that address alone (remap.c).
add_guest_image(remap
    SOURCES start.S remap.c FLAGS -DRV32_EXT_PMP=$<BOOL:${RV32_EXT_PMP}>)

# Floating point, and deliberately no PMP: isatest arms one early, after
# which fetch_guard sends everything to the interpreter and no FP change
# can be measured on the JIT at all. See CLAUDE.md.
add_guest_image(fptest   SOURCES start.S fptest.c)

# Driver-shaped workload for the passthrough window. Unlike bench, this one
# only measures anything on the STM32: the host runner backs the peripheral
# window with plain memory, so both halves of each comparison take the same
# path and the ratio is 1 by construction.
add_guest_image(mmiobench SOURCES start.S mmiobench.c)

# A fault stepped over a hundred times, for same-on-both-backends.py:
# assembly with no start-up, its own trap handler, linked where the
# runner loads a flat image.
add_custom_command(
    OUTPUT "${CMAKE_BINARY_DIR}/guest/stepover.bin"
    COMMAND ${RISCV_GCC} -march=rv32i_zicsr -mabi=ilp32 -nostdlib
            -Wl,-Ttext=0x80000000 -o "${CMAKE_BINARY_DIR}/guest/stepover.elf"
            "${CMAKE_CURRENT_SOURCE_DIR}/stepover.S"
    COMMAND ${RISCV_OBJCOPY} -O binary "${CMAKE_BINARY_DIR}/guest/stepover.elf"
            "${CMAKE_BINARY_DIR}/guest/stepover.bin"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/stepover.S"
    COMMENT "Assembling RV32 guest stepover.bin"
    VERBATIM)
add_custom_target(guest-stepover ALL
                  DEPENDS "${CMAKE_BINARY_DIR}/guest/stepover.bin")

# ---------------------------------------------------------------------
# CoreMark
# ---------------------------------------------------------------------
#
# Built from an upstream checkout rather than vendored, because CoreMark's
# licence governs how results may be reported and keeping the source
# pristine keeps that unambiguous. Point COREMARK_DIR at a checkout, or let
# it be fetched.

set(COREMARK_DIR "${CMAKE_BINARY_DIR}/coremark-src" CACHE PATH "CoreMark source")
set(COREMARK_ITERATIONS "2" CACHE STRING "CoreMark iterations")

if(NOT EXISTS "${COREMARK_DIR}/core_main.c")
    find_package(Git QUIET)
    if(GIT_FOUND)
        message(STATUS "Fetching CoreMark into ${COREMARK_DIR}")
        execute_process(
            COMMAND ${GIT_EXECUTABLE} clone --depth 1 -q
                    https://github.com/eembc/coremark.git "${COREMARK_DIR}"
            RESULT_VARIABLE _cm_rc)
    endif()
endif()

if(EXISTS "${COREMARK_DIR}/core_main.c")
    add_guest_image(coremark
        SOURCES start.S
        EXTRA_SOURCES
            "${COREMARK_DIR}/core_main.c"
            "${COREMARK_DIR}/core_list_join.c"
            "${COREMARK_DIR}/core_matrix.c"
            "${COREMARK_DIR}/core_state.c"
            "${COREMARK_DIR}/core_util.c"
            "${guest_dir}/coremark/core_portme.c"
        FLAGS
            -I "${COREMARK_DIR}"
            -I "${guest_dir}/coremark"
            -DPERFORMANCE_RUN=1
            -DITERATIONS=${COREMARK_ITERATIONS}
            -Wno-unused-parameter -Wno-sign-compare -Wno-implicit-fallthrough)
    #
    # And compiled for the vector unit: what GCC vectorises in CoreMark --
    # parts of the matrix kernels, whole-register spills -- run on the
    # vector unit, and CoreMark's own CRCs say whether it got them right.
    # Its figures are the vector unit's on code a compiler wrote.
    add_guest_image(coremark-v
        SOURCES start.S
        EXTRA_SOURCES
            "${COREMARK_DIR}/core_main.c"
            "${COREMARK_DIR}/core_list_join.c"
            "${COREMARK_DIR}/core_matrix.c"
            "${COREMARK_DIR}/core_state.c"
            "${COREMARK_DIR}/core_util.c"
            "${guest_dir}/coremark/core_portme.c"
        FLAGS
            -march=${RV_GUEST_MARCH}_zve32x
            -I "${COREMARK_DIR}"
            -I "${guest_dir}/coremark"
            -DPERFORMANCE_RUN=1
            -DITERATIONS=${COREMARK_ITERATIONS}
            -Wno-unused-parameter -Wno-sign-compare -Wno-implicit-fallthrough)
    #
    # The same benchmark as an ARMv7-M guest, for the one question the
    # generated cases cannot answer: is translated code *faster*. They
    # say whether each instruction is right; this is thousands of them
    # in the proportions a compiler emits, with a SysTick interrupt
    # landing every ten thousand.
    #
    #
    # Its own iteration count, and not COREMARK_ITERATIONS: that one is
    # sized for a microcontroller running an interpreter, and at its
    # default of 2 CoreMark declares the run invalid -- "Must execute for
    # at least 10 secs" -- and prints "Errors detected". This guest's
    # second is a million instructions, so forty iterations is eleven of
    # them and a fraction of a real one on a host.
    #
    set(ARMV7M_COREMARK_ITERATIONS "40" CACHE STRING
        "CoreMark iterations in the ARMv7-M guest")
    if(COMMAND add_armv7m_guest)
        add_armv7m_guest(coremark
            OPT -O2
            SOURCES start.S
            EXTRA_SOURCES
                "${COREMARK_DIR}/core_main.c"
                "${COREMARK_DIR}/core_list_join.c"
                "${COREMARK_DIR}/core_matrix.c"
                "${COREMARK_DIR}/core_state.c"
                "${COREMARK_DIR}/core_util.c"
                "${guest_dir}/coremark/core_portme.c"
            FLAGS
                -I "${COREMARK_DIR}"
                -I "${guest_dir}/coremark"
                -DPERFORMANCE_RUN=1
                -DITERATIONS=${ARMV7M_COREMARK_ITERATIONS}
                -Wno-unused-parameter -Wno-sign-compare
                -Wno-implicit-fallthrough)
    endif()
    # And as a 68000 guest, with its MC68901's timer A for a clock.
    if(EMU_GUEST_ARCH_M68K AND COMMAND add_m68k_guest AND M68K_GCC)
        add_m68k_guest(coremark
            OPT -O2
            EXTRA_SOURCES
                "${COREMARK_DIR}/core_main.c"
                "${COREMARK_DIR}/core_list_join.c"
                "${COREMARK_DIR}/core_matrix.c"
                "${COREMARK_DIR}/core_state.c"
                "${COREMARK_DIR}/core_util.c"
                "${guest_dir}/coremark/core_portme.c"
            FLAGS
                -I "${COREMARK_DIR}"
                -I "${guest_dir}/coremark"
                -DPERFORMANCE_RUN=1
                -DITERATIONS=${COREMARK_ITERATIONS}
                -Wno-unused-parameter -Wno-sign-compare
                -Wno-implicit-fallthrough)
    endif()
    # And for the e200z7, with the time base for a clock -- three times:
    # the second programs the TLB in its start-up and runs the whole
    # benchmark under it, which is what measures the JIT under a
    # programmed MMU, and the third fills the TLB on demand from a miss
    # handler, a 4 KB page at a time, which is what measures a TLB write.
    if(EMU_GUEST_ARCH_PPC AND PPC_GCC)
        foreach(_v coremark coremark-tlb coremark-tlbmiss)
            set(_tlb "")
            if(_v STREQUAL "coremark-tlb")
                set(_tlb -DPPC_CRT0_TLB)
            elseif(_v STREQUAL "coremark-tlbmiss")
                set(_tlb -DPPC_CRT0_TLBMISS)
            endif()
            add_ppc_guest(${_v}
                OPT -O2
                EXTRA_SOURCES
                    "${COREMARK_DIR}/core_main.c"
                    "${COREMARK_DIR}/core_list_join.c"
                    "${COREMARK_DIR}/core_matrix.c"
                    "${COREMARK_DIR}/core_state.c"
                    "${COREMARK_DIR}/core_util.c"
                    "${guest_dir}/coremark/core_portme.c"
                FLAGS
                    -I "${COREMARK_DIR}"
                    -I "${guest_dir}/coremark"
                    -DPERFORMANCE_RUN=1
                    -DITERATIONS=${ARMV7M_COREMARK_ITERATIONS}
                    ${_tlb}
                    -Wno-unused-parameter -Wno-sign-compare
                    -Wno-implicit-fallthrough)
        endforeach()
    endif()
else()
    message(STATUS "CoreMark source not available; skipping the coremark image")
endif()

# ---------------------------------------------------------------------
# TinyCrypt: AES-128 and SHA-256
# ---------------------------------------------------------------------
#
# Intel's TinyCrypt, BSD-3-Clause, fetched rather than vendored -- same
# arrangement as CoreMark.
#
# **This is the only guest that executes bit manipulation.** A trace
# histogram of CoreMark, Dhrystone and bench over 400,000 sampled
# instructions each found zero rotations, bit-extracts or
# count-leading-zeros: compilers emit shifts and masks for ordinary C, and
# the Zbb lowerings had nothing to measure against. SHA-256 is built from
# rotations and AES from byte permutes, so this is what makes them visible.
#
# It checks itself against FIPS-197 appendix B and FIPS-180-2 before it
# measures anything, which matters more here than elsewhere: a crypto
# primitive fails catastrophically, so one wrong bit in a rotation
# changes every byte downstream and cannot be mistaken for noise.
set(TINYCRYPT_DIR "${CMAKE_BINARY_DIR}/tinycrypt-src"
    CACHE PATH "TinyCrypt source")
set(CRYPTO_ROUNDS "200" CACHE STRING "AES+SHA rounds in the crypto guest")

if(NOT EXISTS "${TINYCRYPT_DIR}/lib/source/aes_encrypt.c")
    find_package(Git QUIET)
    if(GIT_FOUND)
        message(STATUS "Fetching TinyCrypt into ${TINYCRYPT_DIR}")
        execute_process(
            COMMAND ${GIT_EXECUTABLE} clone --depth 1 -q
                    https://github.com/intel/tinycrypt.git "${TINYCRYPT_DIR}"
            RESULT_VARIABLE _tc_rc)
    endif()
endif()

if(EXISTS "${TINYCRYPT_DIR}/lib/source/aes_encrypt.c")
    add_guest_image(crypto
        SOURCES start.S crypto.c
        EXTRA_SOURCES
            "${TINYCRYPT_DIR}/lib/source/aes_encrypt.c"
            "${TINYCRYPT_DIR}/lib/source/aes_decrypt.c"
            "${TINYCRYPT_DIR}/lib/source/sha256.c"
            "${TINYCRYPT_DIR}/lib/source/utils.c"
        FLAGS
            -I "${TINYCRYPT_DIR}/lib/include"
            -DCRYPTO_ROUNDS=${CRYPTO_ROUNDS}
            -Wno-sign-compare -Wno-unused-parameter)
    #
    # The same guest for ARMv7-M. It needs nothing but a console, and it
    # is the harshest of the compiled guests on a translator: one wrong
    # bit in a rotation or a carry changes every byte downstream, and it
    # checks itself against FIPS-197 and FIPS-180-2 before it reports.
    #
    if(COMMAND add_armv7m_guest)
        add_armv7m_guest(crypto
            OPT -O2
            SOURCES start.S
            EXTRA_SOURCES
                "${guest_dir}/crypto.c"
                "${TINYCRYPT_DIR}/lib/source/aes_encrypt.c"
                "${TINYCRYPT_DIR}/lib/source/aes_decrypt.c"
                "${TINYCRYPT_DIR}/lib/source/sha256.c"
                "${TINYCRYPT_DIR}/lib/source/utils.c"
            FLAGS
                -I "${TINYCRYPT_DIR}/lib/include"
                -DCRYPTO_ROUNDS=${CRYPTO_ROUNDS}
                -Wno-sign-compare -Wno-unused-parameter)
    endif()
    if(EMU_GUEST_ARCH_PPC AND PPC_GCC)
        add_ppc_guest(crypto
            OPT -O2
            EXTRA_SOURCES
                "${guest_dir}/crypto.c"
                "${TINYCRYPT_DIR}/lib/source/aes_encrypt.c"
                "${TINYCRYPT_DIR}/lib/source/aes_decrypt.c"
                "${TINYCRYPT_DIR}/lib/source/sha256.c"
                "${TINYCRYPT_DIR}/lib/source/utils.c"
            FLAGS
                -I "${TINYCRYPT_DIR}/lib/include"
                -DCRYPTO_ROUNDS=${CRYPTO_ROUNDS}
                -Wno-sign-compare -Wno-unused-parameter)
    endif()
    if(EMU_GUEST_ARCH_M68K AND M68K_GCC AND M68K_OBJCOPY)
        add_m68k_guest(crypto
            OPT -O2
            EXTRA_SOURCES
                "${guest_dir}/crypto.c"
                "${TINYCRYPT_DIR}/lib/source/aes_encrypt.c"
                "${TINYCRYPT_DIR}/lib/source/aes_decrypt.c"
                "${TINYCRYPT_DIR}/lib/source/sha256.c"
                "${TINYCRYPT_DIR}/lib/source/utils.c"
            FLAGS
                -I "${TINYCRYPT_DIR}/lib/include"
                -DGUEST_UART=0xFF8000u -DCRYPTO_ROUNDS=${CRYPTO_ROUNDS}
                -Wno-sign-compare -Wno-unused-parameter)
    endif()
else()
    message(STATUS "TinyCrypt source not available; skipping the crypto image")
endif()

# ---------------------------------------------------------------------
# Dhrystone
# ---------------------------------------------------------------------

#
# netlib's Dhrystone 2.1, unmodified except for the run count -- see the
# note in dhry_portme.c, which supplies the libc it expects.
#
# TIMES, which is Dhrystone's default and is left selected by *not*
# defining TIME. The other path takes time()'s return value for a count of
# seconds and never references HZ at all, so a 1 MHz tick read straight out
# of mtime came back as 470016000 microseconds per run. Under TIMES the
# tick rate is declared instead, and HZ below is the CLINT's -- 1 MHz on
# every platform, which is what makes it a constant here.
set(DHRY_RUNS "20000" CACHE STRING "Dhrystone runs through the benchmark")

if(EXISTS "${guest_dir}/dhrystone/dhry_1.c")
    add_guest_image(dhrystone
        SOURCES start.S
        EXTRA_SOURCES
            "${guest_dir}/dhrystone/dhry_1.c"
            "${guest_dir}/dhrystone/dhry_2.c"
            "${guest_dir}/dhrystone/dhry_portme.c"
        FLAGS
            # First, so that <sys/times.h> and <sys/types.h> find the
            # shims in dhrystone/sys/ rather than the toolchain's -- which
            # is what lets dhry.h keep its unmodified includes.
            -I "${guest_dir}/dhrystone"
            -DHZ=1000000
            -DDHRY_RUNS=${DHRY_RUNS}
            -DREG=register
            #
            # gnu89, because these sources are 1988 K&R and a modern
            # default rejects them outright -- old-style definitions,
            # implicit int, and `extern long time();` with no parameter
            # list. Modernising them would mean editing the measured
            # code, which is the one thing a benchmark must not have done
            # to it, so the standard moves instead of the source.
            #
            -std=gnu89
            -Wno-implicit-fallthrough -Wno-implicit-int
            -Wno-builtin-declaration-mismatch -Wno-return-type
            -Wno-implicit-function-declaration
            #
            # libgcc, for the soft-float double routines. Dhrystone's
            # *reporting* arithmetic -- the DMIPS and per-second figures
            # at the end -- is float, and K&R promotion makes it double,
            # so it pulls in __muldf3 and friends. This emulator's FPU is
            # single-precision by design, so those are libgcc's.
            #
            # It does not touch the measurement: the timed loop is pure
            # integer, and this runs once after it. Worth stating,
            # because "the benchmark links soft-float" reads like it
            # would.
            #
        LIBS -lgcc)

    # And as an ARMv7-M guest, with SysTick for a clock.
    if(COMMAND add_armv7m_guest)
        add_armv7m_guest(dhrystone
            OPT -O2
            SOURCES start.S
            EXTRA_SOURCES
                "${guest_dir}/dhrystone/dhry_1.c"
                "${guest_dir}/dhrystone/dhry_2.c"
                "${guest_dir}/dhrystone/dhry_portme.c"
            FLAGS
                -I "${guest_dir}/dhrystone"
                -DHZ=1000000
                -DDHRY_RUNS=${DHRY_RUNS}
                -DREG=register
                -std=gnu89
                -Wno-implicit-fallthrough -Wno-implicit-int
                -Wno-builtin-declaration-mismatch -Wno-return-type
                -Wno-implicit-function-declaration
                -Wno-unused-parameter -Wno-old-style-definition
                -Wno-missing-prototypes -Wno-sign-compare
            LIBS -lgcc)
    endif()

    # And for the e200z7, with the time base for a clock. Integer, so
    # GCC as for CoreMark; the report's doubles are compiler-rt's.
    if(EMU_GUEST_ARCH_PPC AND PPC_GCC)
        if(EXISTS "${PPC_RUNTIME}/lib/libbuiltins.a")
            add_ppc_guest(dhrystone
                OPT -O2
                EXTRA_SOURCES
                    "${guest_dir}/dhrystone/dhry_1.c"
                    "${guest_dir}/dhrystone/dhry_2.c"
                    "${guest_dir}/dhrystone/dhry_portme.c"
                FLAGS
                    -I "${guest_dir}/dhrystone"
                    -DHZ=1000000
                    -DDHRY_RUNS=${DHRY_RUNS}
                    -DREG=register
                    -std=gnu89
                    -Wno-implicit-fallthrough -Wno-implicit-int
                    -Wno-builtin-declaration-mismatch -Wno-return-type
                    -Wno-implicit-function-declaration
                    -Wno-unused-parameter -Wno-old-style-definition
                    -Wno-missing-prototypes -Wno-sign-compare
                LIBS "${PPC_RUNTIME}/lib/libbuiltins.a")
        else()
            message(STATUS "No PowerPC runtime at ${PPC_RUNTIME} "
                           "(scripts/ppc-build-runtime.sh); skipping ppc-dhrystone")
        endif()
    endif()
endif()

# ---------------------------------------------------------------------
# Whetstone
# ---------------------------------------------------------------------

#
# The floating-point counterpart to Dhrystone and to CoreMark, both of
# which are integer. Vendored from kreier/benchmark's single-precision
# Arduino port -- single precision because that is the FPU this emulator
# has, on the host and on the M4F/M7 alike; the double-precision original
# would have measured libgcc's soft float instead.
#
# LOOP: upstream defaults to 1000, which is 100 million Whetstone
# instructions. 100 is a tenth of that: 10.7 million guest instructions
# on RV32 and 8.4 million on the e200z7, 0.30 s on the host interpreter
# and 0.08 s on the JIT. (It was 86 million while this image's libm was
# soft-float; see -mabi below.)
#
# **The rate is not LOOP-invariant, so any figure has to name its LOOP.**
# Measured here: 113.6 KIPS at 10, 116.3 at 100, 125.1 at 1000. That is
# not a warm-up artefact. Modules 7 and 11 -- the trigonometric and the
# sqrt/exp/log one -- are 99.4% of the instruction count between them
# (confirmed by building with each N zeroed and differencing), and both
# get cheaper per iteration as their inputs converge: module 11's X rises
# toward 1.0, where logf's argument reduction has least to do. So a
# longer run is not simply a more accurate measurement of the same thing.
set(WHET_LOOPS "100" CACHE STRING "Whetstone LOOP count (100 = 10M Whetstone instructions)")

# Upstream's per-module reports. Off by default because upstream says
# timing runs want them off, and on because they are the only correctness
# check this benchmark has: the digest is what gets compared between
# backends, between frontends and between the host and the board. There
# is nothing to compare it against in advance -- see the note at the top
# of whetstone.c about the expected value that is not 1.0.
option(WHET_PRINTOUT "Whetstone: print each module's result" OFF)
if(WHET_PRINTOUT)
    set(_whet_printout -DPRINTOUT=1)
else()
    set(_whet_printout "")
endif()

if(EXISTS "${guest_dir}/whetstone/whetstone.c")
    add_guest_image(whetstone
        SOURCES start.S
        EXTRA_SOURCES
            "${guest_dir}/whetstone/whetstone.c"
            "${guest_dir}/whetstone/whetstone_portme.c"
        FLAGS
            -DWHET_LOOPS=${WHET_LOOPS}
            ${_whet_printout}
            #
            # **The hard-float ABI, and without it this benchmark does
            # not measure the FPU at all.**
            #
            # RV_GUEST_MABI is ilp32 for the reason stated at the top of
            # this file -- images built with and without F stay
            # interchangeable. But the ABI also picks the multilib, and
            # rv32imac/ilp32's libm is compiled *soft-float*: every
            # sinf, logf and float multiply in Whetstone becomes
            # __mulsf3 and friends. Sampling 200,002 instructions from
            # the middle of a run found **zero** FP instructions.
            #
            # So the FP benchmark was measuring libgcc's integer soft
            # float. ilp32f selects rv32imafc/ilp32f, whose libm uses
            # the F extension, which is what makes the number mean
            # something -- and it is why this is the one image that
            # overrides the shared ABI.
            #
            -mabi=ilp32f
            #
            # Modules 7 and 11 are the transcendental functions, so they
            # come from newlib rather than from anything written here --
            # a hand-rolled sinf would be what a third of the benchmark
            # measured. On this multilib they live in libc.a: libm.a
            # holds one empty object, which is why -lm is not what the
            # link names.
            #
        LIBS -lc -lgcc)
    #
    # The digest build, always: LOOP 10 with upstream's per-module
    # reports, which tests/guest/whetstone/compare-digest.py holds equal
    # across frontends and backends. The timed image above stays as
    # upstream wants a timing run.
    #
    add_guest_image(whetstone-digest
        SOURCES start.S
        EXTRA_SOURCES
            "${guest_dir}/whetstone/whetstone.c"
            "${guest_dir}/whetstone/whetstone_portme.c"
        FLAGS -DWHET_LOOPS=10 -DPRINTOUT=1 -mabi=ilp32f
        LIBS -lc -lgcc)

    #
    # And for the Cortex-Ms that may have an FPU, with SysTick for a clock: its
    # registers pass the arguments, which also chooses a libm that uses it.
    #
    if(COMMAND add_armv7m_guest)
        foreach(_v whetstone whetstone-digest)
            if(_v STREQUAL "whetstone")
                set(_wf -DWHET_LOOPS=${WHET_LOOPS} ${_whet_printout})
            else()
                set(_wf -DWHET_LOOPS=10 -DPRINTOUT=1)
            endif()
            add_armv7m_guest(${_v} NO_V6
                OPT -O2
                SOURCES start.S
                EXTRA_SOURCES
                    "${guest_dir}/whetstone/whetstone.c"
                    "${guest_dir}/whetstone/whetstone_portme.c"
                FLAGS ${_wf} -mfloat-abi=hard
                LIBS -lc -lgcc)
        endforeach()
    endif()

    #
    # And for the e200z7's FPU, which is the reason to build it: the
    # benchmark compiled by clang for EFPU2, and libm from the EFPU2
    # build of picolibc, so sinf and logf are efsmul and efsadd too. The
    # soft-float picolibc would make modules 7 and 11 -- 99.4% of the
    # run -- a benchmark of compiler-rt, the mistake the -mabi note
    # above records for RV32. The report and its doubles are GCC's and
    # compiler-rt's, outside the timed region.
    #
    if(EMU_GUEST_ARCH_PPC AND PPC_GCC)
        if(PPC_CLANG_EFPU2 AND EXISTS "${PPC_RUNTIME}/efpu2/lib/libc.a")
            foreach(_v whetstone whetstone-digest)
                if(_v STREQUAL "whetstone")
                    set(_wf -DWHET_LOOPS=${WHET_LOOPS} ${_whet_printout})
                else()
                    set(_wf -DWHET_LOOPS=10 -DPRINTOUT=1)
                endif()
                add_ppc_guest(${_v}
                    OPT -O2
                    EFPU2_SOURCES "${guest_dir}/whetstone/whetstone.c"
                    EXTRA_SOURCES "${guest_dir}/whetstone/whetstone_portme.c"
                    FLAGS -isystem "${PPC_RUNTIME}/efpu2/include" ${_wf}
                    LIBS "${PPC_RUNTIME}/efpu2/lib/libc.a"
                         "${PPC_RUNTIME}/lib/libbuiltins.a")
            endforeach()
        else()
            message(STATUS "No EFPU2 clang or no EFPU2 runtime at "
                           "${PPC_RUNTIME}/efpu2 (scripts/ppc-build-runtime.sh); "
                           "skipping ppc-whetstone")
        endif()
    endif()
endif()
