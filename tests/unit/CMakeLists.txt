# SPDX-License-Identifier: Apache-2.0

add_executable(emu-unit
    test_main.c
    test_bus.c
    test_emupins.c
    test_dhcpd.c
    test_net_switch.c
    test_uart.c
    test_fb.c
    #
    # Built unconditionally and empty when virtio is off, rather than
    # conditionally added: a test file that disappears from the list is
    # a test nobody notices has stopped running.
    #
    test_virtio.c
    test_virtio_usbd.c
    test_ir.c
    test_vfp_shape.c
    #
    # The JIT framework, driven through a stub frontend: the negative
    # cache is bookkeeping that belongs to this layer, and a test written
    # against a real frontend would assert its lowering decisions too.
    #
    test_jit.c
    #
    # The firmware's clocks, as arithmetic: a 32-bit cycle counter read
    # past its wrap. The part that had the bug cannot run a unit test,
    # and the bug was not about the part.
    #
    test_cycles.c
    test_cpu.c
    #
    # The gdb stub through RSP packets: mixed register widths, and the
    # memory map it builds from the bus.
    #
    test_gdb.c
)

# Frontend tests follow the frontends: a build without one must not try to
# link tests for it. test_fpu.c is here rather than above because it drives
# rv_hart_fp directly -- the FP unit is shared, but the only way in is
# through an RV32 hart.
#
# test_aplic.c is here and not in the unconditional list above, which is
# where it sat for six days: the APLIC is `src/frontend/rv32/rv_aplic.c`,
# so a PowerPC-only build compiled the test and linked against a device
# that was not built -- ten undefined references, in exactly the
# configuration `docs/frontend/ppc.md` tells the reader to use.
#
# **This file already records the same lesson twice**, both times about
# tests being *queued* in a tree that cannot run them. This is the link
# step finding it instead, and it went unnoticed for the same reason:
# nobody builds the PowerPC-only configuration.
#
if(EMU_GUEST_ARCH_RV32)
    target_sources(emu-unit PRIVATE
        test_decode.c test_fpu.c test_ecall.c test_aplic.c test_rv_vec.c
        test_rv_csr.c test_rv_harts.c test_rv_fp.c
        test_rv_zfh.c)
endif()
if(EMU_GUEST_ARCH_G4MH)
    target_sources(emu-unit PRIVATE test_g4mh.c test_g4mh_ecm.c
                                            test_g4mh_clock.c test_g4mh_tptm.c test_g4mh_timers.c
                                            test_g4mh_port.c test_g4mh_hv.c)
endif()
if(EMU_GUEST_ARCH_PPC)
    target_sources(emu-unit PRIVATE test_ppc.c test_ppc_soc.c)
endif()
if(EMU_GUEST_ARCH_ARMV7M)
    target_sources(emu-unit PRIVATE test_armv7m.c test_armv7m_tu.c)
endif()
if(EMU_GUEST_ARCH_ARMV8M OR EMU_GUEST_ARCH_ARMV81M OR EMU_GUEST_ARCH_ARMV8M_TZ OR
   EMU_GUEST_ARCH_ARMV81M_TZ)
    target_sources(emu-unit PRIVATE test_armv8m_etm.c test_armv8m_dwt.c)
endif()
if(EMU_GUEST_ARCH_ARMV81M OR EMU_GUEST_ARCH_ARMV81M_TZ)
    target_sources(emu-unit PRIVATE test_armv81m_pmu.c test_armv81m_native.c)
endif()
if(EMU_GUEST_ARCH_ARMV7M OR EMU_GUEST_ARCH_ARMV8M OR EMU_GUEST_ARCH_ARMV81M OR
   EMU_GUEST_ARCH_ARMV8M_TZ OR EMU_GUEST_ARCH_ARMV81M_TZ OR EMU_GUEST_ARCH_ARMV6M)
    target_sources(emu-unit PRIVATE test_armv7m_cores.c test_armvm_window.c)
endif()
if(EMU_GUEST_ARCH_ARMV7M OR EMU_GUEST_ARCH_ARMV8M OR EMU_GUEST_ARCH_ARMV81M OR
   EMU_GUEST_ARCH_ARMV8M_TZ OR EMU_GUEST_ARCH_ARMV81M_TZ)
    target_sources(emu-unit PRIVATE test_armvm_debug.c)
endif()
if(EMU_GUEST_ARCH_ARMV6M)
    target_sources(emu-unit PRIVATE test_armv6m.c test_armv6m_mtb.c)
endif()
if(EMU_GUEST_ARCH_M68K)
    target_sources(emu-unit PRIVATE test_m68k.c test_m68k_fpu.c
                                           test_m68k_jit.c test_mc68901.c
                                           test_z85c30.c test_scsi.c test_ata.c
                                           test_dsp56001.c)
    if(M68K_020)
        target_sources(emu-unit PRIVATE test_m68020.c test_m68040.c
                                               test_m68040_fpu.c test_m68020_ir.c)
    endif()
    if(M68K_ATARI_ST)
        target_sources(emu-unit PRIVATE test_atarist.c)
        if(M68K_020)
            target_sources(emu-unit PRIVATE test_ataritt.c test_atarifalcon.c
                           test_falconvideo.c test_falconsound.c)
        endif()
    endif()
    if(M68K_AMIGA)
        target_sources(emu-unit PRIVATE test_mos8520.c test_nibblertc.c test_wd33c93.c
                       test_amigablit.c
                       test_amigaaudio.c test_amigadenise.c
                       test_amigaagnus.c test_amigaboard.c test_amigarun.c test_amiga.c)
    endif()
endif()

#
# The ARMv7-M frontend's first guest, run through the host runner.
#
# **This is the test that matters, and the unit test is not.** The
# length decoder's property test proves one function; this proves the
# frontend fetches, decodes, executes, stores to a device and takes a
# backward conditional branch. Every frontend in this tree has had
# defects that only a running program found -- G4MH three, PowerPC
# four -- and this one was no different: a prefix read two bits wide
# instead of three aliased MOVS onto LSL, and no unit test would have
# seen it.
#
# `OKAAA` asserts the loop ran the right number of times, not merely
# that something printed: a broken Z flag gives the wrong number of
# As, which names its own cause.
#
#
# The compiled-C guest, which is the one that matters: it found three
# decode defects the hand-written assembly could not, because a
# compiler reaches for MOVW/MOVT, the modified immediate and shifts by
# register without being asked.
#
# It asserts ARMV7M-ALU-OK, a line only a *completed* run prints, and
# its expected values are constants worked out independently of the
# implementation.
#
if(TARGET guest-armv7m-alu)
    add_test(NAME guest-armv7m-alu
             COMMAND emu-host --frontend armv7m --max-insn 200000
                     "${CMAKE_BINARY_DIR}/guest/armv7m-alu.bin")
    set_tests_properties(guest-armv7m-alu PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "ARMV7M-ALU-OK")
    #
    # The same program as an ELF, which is a different boot. Every
    # ARMv7-M ELF used to take its vector table from e_entry -- the
    # reset handler, Thumb bit and all -- and ran 0 to 2 instructions
    # from a garbage address, while every test here passed on the
    # `.bin`. gdb needs the ELF for its symbols, which is what found it.
    #
    add_test(NAME guest-armv7m-alu-elf
             COMMAND emu-host --max-insn 200000
                     "${CMAKE_BINARY_DIR}/guest/armv7m-alu.elf")
    set_tests_properties(guest-armv7m-alu-elf PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "ARMV7M-ALU-OK")
    #
    # The NMI pin (--nmi-at, emu_cpu_ops_t::set_nmi), which nothing drove
    # before: asserted at instruction 50 of a 190-instruction run, taken
    # on both backends -- the guest's unhandled vector stops it with IPSR
    # in r0 -- so the run never prints its OK line.
    #
    set(_nmi_modes "none")
    if(EMU_JIT)
        list(APPEND _nmi_modes "--jit")
    endif()
    foreach(_m IN LISTS _nmi_modes)
        string(REPLACE "none" "" _args "${_m}")
        string(REPLACE "--" "-" _sfx "${_m}")
        string(REPLACE "none" "" _sfx "${_sfx}")
        add_test(NAME "guest-armv7m-nmi-pin${_sfx}"
                 COMMAND emu-host ${_args} --dump --frontend armv7m
                         --nmi-at 50 --max-insn 200000
                         "${CMAKE_BINARY_DIR}/guest/armv7m-alu.bin")
        set_tests_properties("guest-armv7m-nmi-pin${_sfx}" PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "ipsr 00000002"
            FAIL_REGULAR_EXPRESSION "ARMV7M-ALU-OK")
    endforeach()
endif()

#
# The same pin on G4MH: FENC's NMIF, FENMI taken at its vector, which the
# shared crt0 reports as cause E0H at slot E0H. And a frontend without
# one says so rather than ignoring the option (RV32).
#
if(EMU_GUEST_ARCH_G4MH AND TARGET emu-host)
    set(_nmi_modes "none")
    if(EMU_JIT)
        list(APPEND _nmi_modes "--jit")
    endif()
    foreach(_m IN LISTS _nmi_modes)
        string(REPLACE "none" "" _args "${_m}")
        string(REPLACE "--" "-" _sfx "${_m}")
        string(REPLACE "none" "" _sfx "${_sfx}")
        add_test(NAME "g4mh-nmi-pin${_sfx}"
                 COMMAND emu-host ${_args} --frontend g4mh --load 0x80000000
                         --nmi-at 500 --max-insn 2000000
                         "${CMAKE_SOURCE_DIR}/tests/guest/g4mh/guest.bin")
        set_tests_properties("g4mh-nmi-pin${_sfx}" PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "!TRAP 000000E0 @[0-9A-F]+ #000000E0")
    endforeach()
endif()
if(EMU_GUEST_ARCH_RV32 AND TARGET emu-host AND EXISTS "${CMAKE_BINARY_DIR}/guest")
    add_test(NAME rv32-no-nmi-pin
             COMMAND emu-host --nmi-at 50 --max-insn 200000
                     "${CMAKE_BINARY_DIR}/guest/hello.bin")
    set_tests_properties(rv32-no-nmi-pin PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "has no NMI pin")
endif()

#
# E-Trace (docs/trace.md). The etrace guest drives the Trace Control
# Interface and checks its own traps (exit 0); on both backends, since
# under the JIT translated code reports its transfers and the encoder
# walks the image (stage 2), and sessions Sdtrig's trace actions start and
# stop (what mcontrol keeps of each action, acts=). Then the encoder
# against the specification's reference flow -- the same packets from the
# same rows, the reference decoder recovering every retired instruction,
# each trigger session starting and ending where the guest says -- and
# under the JIT the
# two stages against each other, the walked rows and the sink the same as
# with the interpreter feeding the encoder, the walks shown to have met
# an exception, an interrupt and a stop in translated code: **skipped, not
# passed, when the reference flow is not there**
# (scripts/fetch-etrace-ref.sh), as the probes are without Sail and Spike.
#
# The guest needs Sdtrig's triggers; without them the data trace's, below,
# has both backends' streams compared and no trigger's session.
#
if(EMU_GUEST_ARCH_RV32 AND RV32_EXT_SDTRIG AND TARGET emu-host AND TARGET guest-etrace)
    foreach(_j "" "--jit")
        if(_j STREQUAL "")
            set(_n guest-etrace)
        elseif(EMU_JIT)
            set(_n guest-etrace-jit)
        else()
            continue()
        endif()
        add_test(NAME ${_n}
                 COMMAND emu-host ${_j} --max-insn 2000000
                         "${CMAKE_BINARY_DIR}/guest/etrace.bin")
        set_tests_properties(${_n} PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "traps=00000007 irqs=00000003 .*acts=023400 .*ETRACE-END.*exit=0 ")
    endforeach()
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_FOUND)
        add_test(NAME etrace-reference
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_SOURCE_DIR}/tests/trace/etrace_check.py
                         --emu $<TARGET_FILE:emu-host>
                         --elf "${CMAKE_BINARY_DIR}/guest/etrace.elf"
                         --bin "${CMAKE_BINARY_DIR}/guest/etrace.bin"
                         --out "${CMAKE_BINARY_DIR}/etrace-check")
        set_tests_properties(etrace-reference PROPERTIES
            LABELS "fast;oracle"
            SKIP_RETURN_CODE 2
            PASS_REGULAR_EXPRESSION "ETRACE-CHECK PASS")
        if(EMU_JIT)
            add_test(NAME etrace-reference-jit
                     COMMAND ${Python3_EXECUTABLE}
                             ${CMAKE_SOURCE_DIR}/tests/trace/etrace_check.py
                             --emu $<TARGET_FILE:emu-host> --jit
                             --elf "${CMAKE_BINARY_DIR}/guest/etrace.elf"
                             --bin "${CMAKE_BINARY_DIR}/guest/etrace.bin"
                             --out "${CMAKE_BINARY_DIR}/etrace-check-jit")
            set_tests_properties(etrace-reference-jit PROPERTIES
                LABELS "fast;oracle"
                SKIP_RETURN_CODE 2
                PASS_REGULAR_EXPRESSION
                    "ended by [1-9][0-9]* exceptions, [1-9][0-9]* interrupts, [1-9][0-9]* stop.*ETRACE-CHECK PASS")
        endif()
        # Chapter 13's Standard Support Packet, whatever the build's
        # RV32_ETRACE_STD_SUPPORT: the check sets the runner's switch, and
        # the plain checks above clear it.
        if(EMU_JIT)
            set(_etrace_std_jit --jit)
        else()
            set(_etrace_std_jit)
        endif()
        add_test(NAME etrace-reference-std
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_SOURCE_DIR}/tests/trace/etrace_check.py
                         --emu $<TARGET_FILE:emu-host> ${_etrace_std_jit} --std-support
                         --elf "${CMAKE_BINARY_DIR}/guest/etrace.elf"
                         --bin "${CMAKE_BINARY_DIR}/guest/etrace.bin"
                         --out "${CMAKE_BINARY_DIR}/etrace-check-std")
        set_tests_properties(etrace-reference-std PROPERTIES
            LABELS "fast;oracle"
            SKIP_RETURN_CODE 2
            PASS_REGULAR_EXPRESSION
                "protocol 0.1, as expected.*standard support packets: [1-9][0-9]*, every field.*ETRACE-CHECK PASS")
        # The instruction trace with a data trace beside it: a type bit on
        # each packet, and the support packet's fields for it.
        add_test(NAME etrace-reference-data
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_SOURCE_DIR}/tests/trace/etrace_check.py
                         --emu $<TARGET_FILE:emu-host> ${_etrace_std_jit} --data
                         --elf "${CMAKE_BINARY_DIR}/guest/etrace.elf"
                         --bin "${CMAKE_BINARY_DIR}/guest/etrace.bin"
                         --out "${CMAKE_BINARY_DIR}/etrace-check-data")
        set_tests_properties(etrace-reference-data PROPERTIES
            LABELS "fast;oracle"
            SKIP_RETURN_CODE 2
            PASS_REGULAR_EXPRESSION "ETRACE-CHECK PASS")
    endif()
endif()

#
# E-Trace's data trace (docs/trace.md, stage 3), whatever the build's
# RV32_ETRACE_DATA: a host runner has the code, and EMU_ETRACE_DATA says
# whether the encoder does. The guest counts its traps and interrupts;
# what is in its sink is held to Spike's accesses, to every shorter form,
# to the reference encoder's where that is there, and to the other
# backend's bytes: **skipped, not passed, without Spike**
# (scripts/fetch-spike.sh, or SPIKE in the environment).
#
if(EMU_GUEST_ARCH_RV32 AND TARGET emu-host AND TARGET guest-etrace-data)
    foreach(_j "" "--jit")
        if(_j STREQUAL "")
            set(_n guest-etrace-data)
        elseif(EMU_JIT)
            set(_n guest-etrace-data-jit)
        else()
            continue()
        endif()
        add_test(NAME ${_n}
                 COMMAND emu-host ${_j} --max-insn 4000000
                         "${CMAKE_BINARY_DIR}/guest/etrace-data.bin")
        set_tests_properties(${_n} PROPERTIES
            LABELS fast
            ENVIRONMENT "EMU_ETRACE_DATA=1"
            PASS_REGULAR_EXPRESSION
                "DTRACE-BEGIN here=1 impl=[0-9a-f]+ data=00000001.*irqs=00000007.*DTRACE-REGS 00000000 00090007 000a0001 00000001 00000000 0001106f 0000000b 00010068 00000003 0000000b 0001006b 00000009 00000001 0001106f 00011069 0001006b 00000003.*exit=0 ")
    endforeach()
    # And with nothing in the environment, what the build was given.
    add_test(NAME guest-etrace-data-default
             COMMAND emu-host --max-insn 4000000
                     "${CMAKE_BINARY_DIR}/guest/etrace-data.bin")
    set_tests_properties(guest-etrace-data-default PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION
            "DTRACE-BEGIN here=1 impl=[0-9a-f]+ data=0000000$<BOOL:${RV32_ETRACE_DATA}>.*DTRACE-END.*exit=0 ")
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_FOUND)
        set(_dt_isa rv32ima)
        set(_dt_args)
        if(RV32_EXT_F)
            string(APPEND _dt_isa f)
        endif()
        if(RV32_EXT_D)
            string(APPEND _dt_isa d)
        endif()
        string(APPEND _dt_isa c_zicsr_zifencei_zicboz_zacas)
        if(RV32_EXT_ZVE32X)
            string(APPEND _dt_isa _zve32x_zvl128b)
        endif()
        if(NOT RV32_MISALIGNED)
            list(APPEND _dt_args --aligned)
        endif()
        if(NOT EMU_JIT)
            list(APPEND _dt_args --no-jit)
        endif()
        add_test(NAME etrace-data-spike
                 COMMAND ${Python3_EXECUTABLE} -B
                         ${CMAKE_SOURCE_DIR}/tests/trace/etrace_data_check.py
                         --emu $<TARGET_FILE:emu-host> --isa ${_dt_isa} ${_dt_args}
                         --elf "${CMAKE_BINARY_DIR}/guest/etrace-data.elf"
                         --bin "${CMAKE_BINARY_DIR}/guest/etrace-data.bin"
                         --out "${CMAKE_BINARY_DIR}/etrace-data-check")
        set_tests_properties(etrace-data-spike PROPERTIES
            LABELS "fast;oracle"
            SKIP_RETURN_CODE 77
            PASS_REGULAR_EXPRESSION
                "as Spike's: [1-9][0-9]* accesses of .*ETRACE-DATA PASS")
    endif()
endif()

#
# IT blocks: the only stateful thing in this decoder, and the one place
# a half-correct implementation is right for the first instruction of a
# block and wrong for the rest.
#
#
# SysTick and the exception model.
#
# **Only waiting for an interrupt can prove one works.** Every NVIC
# register can be written and read back by a controller that never
# signals -- which this project has already been caught by once, when
# the first virtio guest accepted every write and the device did
# nothing. So the guest asserts a handler that *ran*, a counter that
# moved, and a register value that survived the frame.
#
#
# **The Thumb-2 backend's emitters, executed.**
#
# This is the test that justifies the ARMv7-M frontend. The emitters
# could only be *run* on hardware until now -- three of the backend's
# defects were live for months because no host suite could reach them,
# and both of the ones this guest reproduces produced a working program
# that did something else rather than a wrong answer.
#
# scripts/t2-check-encodings.sh compares emitted bytes against
# arm-none-eabi-as, which catches a wrong encoding. It cannot catch a
# wrong *choice* of encoding. Executing them does.
#
# And the encodings themselves, wherever the assembler is: the vector
# lowering's DSP forms had been checked by hand, once, until this ran them.
find_program(EMU_ARM_AS arm-none-eabi-as)
if(EMU_ARM_AS)
    add_test(NAME t2-check-encodings
             COMMAND "${CMAKE_SOURCE_DIR}/scripts/t2-check-encodings.sh")
    set_tests_properties(t2-check-encodings PROPERTIES
        LABELS fast PASS_REGULAR_EXPRESSION "match the assembler")
endif()
# The corpus replay's firmware links: it is a script's and no build's.
find_program(EMU_ARM_GCC arm-none-eabi-gcc)
if(EMU_ARM_GCC)
    add_test(NAME ir-board-builds
             COMMAND "${CMAKE_SOURCE_DIR}/scripts/ir-board.sh"
                     "${CMAKE_SOURCE_DIR}/tests/fuzz/regressions/ir")
    set_tests_properties(ir-board-builds PROPERTIES
        ENVIRONMENT "IR_BOARD_BUILD=${CMAKE_BINARY_DIR}/ir-board"
        LABELS fast PASS_REGULAR_EXPRESSION "built, not run")

    # And that replay itself, as a guest of our own Cortex-Ms: the lowering
    # to Thumb-2, for the three cores it makes different code for, run by
    # both of the runner's backends, with side exits and vectors drawn.
    find_package(Python3 COMPONENTS Interpreter QUIET)
    foreach(core "m7;ARMV7M;200" "m33;ARMV8M;200" "m55;ARMV81M;200")
        list(GET core 0 cpu)
        list(GET core 1 arch)
        list(GET core 2 drawn)
        if(NOT EMU_GUEST_ARCH_${arch} OR NOT EMU_JIT OR NOT TARGET emu-host OR
           NOT Python3_EXECUTABLE)
            continue()
        endif()
        add_test(NAME ir-guest-${cpu}
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/scripts/ir-guest.py"
                         $<TARGET_FILE:emu-host>
                         "${CMAKE_SOURCE_DIR}/tests/fuzz/regressions/ir"
                         --cpu ${cpu} --both --draw ${drawn} --jobs 4
                         --out "${CMAKE_BINARY_DIR}/ir-guest-${cpu}")
        set_tests_properties(ir-guest-${cpu} PROPERTIES
            LABELS fast PROCESSORS 4 TIMEOUT 600
            PASS_REGULAR_EXPRESSION
            "${cpu}: [0-9]+ inputs .* clean.*${cpu} --jit: [0-9]+ inputs .* clean"
            FAIL_REGULAR_EXPRESSION "NOT CLEAN;does not")
    endforeach()
endif()

# MVE's decode table: the generated file is the script's, and what it
# decodes and prints is what binutils assembles, for every encoding.
if(EMU_GUEST_ARCH_ARMV81M OR EMU_GUEST_ARCH_ARMV81M_TZ)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_EXECUTABLE)
        add_test(NAME mve-table
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/scripts/mve-table.py" --check)
        set_tests_properties(mve-table PROPERTIES LABELS fast)
        if(EMU_ARM_AS)
            add_test(NAME mve-disasm
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/tests/armv7m-diff/mve-disasm-check.py"
                             $<TARGET_FILE:armv7m-dis> --words 30 --random 30000)
            set_tests_properties(mve-disasm PROPERTIES
                LABELS fast
                PASS_REGULAR_EXPRESSION "mve-disasm: [0-9]+ words.* 0 wrong"
                FAIL_REGULAR_EXPRESSION "no word assembled")
        endif()
    endif()
endif()

if(TARGET guest-armv7m-t2exec)
    add_test(NAME guest-armv7m-t2exec
             COMMAND emu-host --frontend armv7m --max-insn 2000000
                     "${CMAKE_BINARY_DIR}/guest/armv7m-t2exec.bin")
    set_tests_properties(guest-armv7m-t2exec PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "T2EXEC-OK")
endif()

if(TARGET guest-armv7m-nvic)
    add_test(NAME guest-armv7m-nvic
             COMMAND emu-host --frontend armv7m --max-insn 5000000
                     "${CMAKE_BINARY_DIR}/guest/armv7m-nvic.bin")
    set_tests_properties(guest-armv7m-nvic PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "ARMV7M-NVIC-OK")
endif()

if(TARGET guest-armv7m-itblock)
    add_test(NAME guest-armv7m-itblock
             COMMAND emu-host --frontend armv7m --max-insn 200000
                     "${CMAKE_BINARY_DIR}/guest/armv7m-itblock.bin")
    set_tests_properties(guest-armv7m-itblock PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "ARMV7M-IT-OK")
endif()

#
# A fault a handler resumes from, interpreted and translated: the same
# output and the same run total (same-on-both-backends.py). Every core's
# own count agreed while the total -- the budget's units, which the cap
# and an instruction clock read -- was one short under the JIT for each
# exception taken partway through a block, on all four frontends
# (emu_jit_hot_t::charged). G4MH's mmiobench is the guest that found it;
# on the host its window checks fail by design, the same way on both.
#
find_package(Python3 COMPONENTS Interpreter QUIET)
if(EMU_JIT AND Python3_EXECUTABLE)
    set(_both "${CMAKE_SOURCE_DIR}/tests/guest/same-on-both-backends.py")
    if(TARGET guest-stepover AND EMU_GUEST_ARCH_RV32)
        add_test(NAME guest-stepover-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/stepover.bin" STEPOVER-OK
                         --frontend rv32 --load 0x80000000 --max-insn 100000)
        set_tests_properties(guest-stepover-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    # The vector kernels (vecbench.c), where the vector unit is built: the
    # same checksum and count on both backends -- the JIT's lowerings
    # against rv_vec.c, which the probes hold to Spike.
    if(TARGET guest-vecbench AND RV32_EXT_ZVE32X AND EMU_GUEST_ARCH_RV32)
        add_test(NAME guest-vecbench-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/vecbench.bin" VECBENCH-END)
        set_tests_properties(guest-vecbench-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    # Every unmasked integer operation, width, group and vl edge (vecops.c).
    if(TARGET guest-vecops AND RV32_EXT_ZVE32X AND EMU_GUEST_ARCH_RV32)
        add_test(NAME guest-vecops-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/vecops.bin" VECOPS-END)
        set_tests_properties(guest-vecops-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    # Every integer compare, form and mask placement (veccmp.c).
    if(TARGET guest-veccmp AND RV32_EXT_ZVE32X AND EMU_GUEST_ARCH_RV32)
        add_test(NAME guest-veccmp-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/veccmp.bin" VECCMP-END)
        set_tests_properties(guest-veccmp-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    # The mask logicals, counts and indices, and the FP compares
    # (vecmaskop.c).
    if(TARGET guest-vecmaskop AND RV32_EXT_ZVE32X AND EMU_GUEST_ARCH_RV32)
        add_test(NAME guest-vecmaskop-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/vecmaskop.bin" VECMASKOP-END)
        set_tests_properties(guest-vecmaskop-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    if(TARGET guest-vecmaskop-f AND RV32_EXT_ZVE32F AND EMU_GUEST_ARCH_RV32)
        add_test(NAME guest-vecmaskop-f-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/vecmaskop-f.bin" VECMASKOP-END)
        set_tests_properties(guest-vecmaskop-f-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    # The ISA this build has, for Spike to run a vector guest under.
    set(_spike_isa "")
    if(RV32_EXT_F)
        set(_spike_isa "f")
        if(RV32_EXT_D)
            set(_spike_isa "fd")
        endif()
    endif()
    set(_spike_isa "rv32ima${_spike_isa}c")
    if(RV32_VECTOR_LEVEL STREQUAL "v")
        string(APPEND _spike_isa "v_zicsr_zifencei_zba_zbb_zbc_zbs")
    else()
        string(APPEND _spike_isa
               "_zicsr_zifencei_zba_zbb_zbc_zbs_${RV32_VECTOR_LEVEL}_zvl128b")
    endif()
    if(RV32_MISALIGNED)
        string(APPEND _spike_isa "_zicclsm") # Spike's word for it
    endif()
    # What compilers reach for, encodings made at run time (vecgen.c).
    foreach(_v "" "-f")
        if(TARGET guest-vecgen${_v} AND EMU_GUEST_ARCH_RV32 AND
           ((NOT _v AND RV32_EXT_ZVE32X) OR (_v AND RV32_EXT_ZVE32F)))
            add_test(NAME guest-vecgen${_v}-both
                     COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                             "${CMAKE_BINARY_DIR}/guest/vecgen${_v}.bin" VECGEN-END)
            set_tests_properties(guest-vecgen${_v}-both PROPERTIES
                LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
            # and against Spike, the oracle: two backends calling one C
            # function agree whatever it does. Skipped without one.
            add_test(NAME guest-vecgen${_v}-spike
                     COMMAND ${Python3_EXECUTABLE}
                             "${PROJECT_SOURCE_DIR}/tests/guest/same-as-spike.py"
                             $<TARGET_FILE:emu-host>
                             "${CMAKE_BINARY_DIR}/guest/vecgen${_v}.bin"
                             "${CMAKE_BINARY_DIR}/guest/vecgen${_v}.elf" VECGEN-END
                             ${_spike_isa})
            set_tests_properties(guest-vecgen${_v}-spike PROPERTIES
                LABELS "fast;oracle" SKIP_RETURN_CODE 77)
        endif()
    endforeach()
    # And every encoding there is, at the level there is (vecall.c).
    if(TARGET guest-vecall AND RV32_EXT_ZVE32X AND EMU_GUEST_ARCH_RV32)
        add_test(NAME guest-vecall-spike
                 COMMAND ${Python3_EXECUTABLE}
                         "${PROJECT_SOURCE_DIR}/tests/guest/same-as-spike.py"
                         $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/vecall.bin"
                         "${CMAKE_BINARY_DIR}/guest/vecall.elf" VECALL-END
                         ${_spike_isa})
        set_tests_properties(guest-vecall-spike PROPERTIES
            LABELS "fast;oracle" SKIP_RETURN_CODE 77)
    endif()
    # Loops a compiler vectorised (vloops.c), interpreted and translated,
    # against the same source built without the vector unit.
    if(TARGET guest-vloops AND TARGET guest-vloops-s AND RV32_EXT_ZVE32F
       AND EMU_GUEST_ARCH_RV32)
        add_test(NAME guest-vloops-check
                 COMMAND ${Python3_EXECUTABLE}
                         "${PROJECT_SOURCE_DIR}/tests/guest/vloops-check.py"
                         $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/vloops.bin"
                         "${CMAKE_BINARY_DIR}/guest/vloops-s.bin")
        set_tests_properties(guest-vloops-check PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS 39 loops")
    endif()
    if(TARGET guest-vloops64 AND TARGET guest-vloops64-s
       AND EMU_GUEST_ARCH_RV32)
        add_test(NAME guest-vloops64-check
                 COMMAND ${Python3_EXECUTABLE}
                         "${PROJECT_SOURCE_DIR}/tests/guest/vloops-check.py"
                         $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/vloops64.bin"
                         "${CMAKE_BINARY_DIR}/guest/vloops64-s.bin")
        set_tests_properties(guest-vloops64-check PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS 18 loops")
    endif()
    # Every rounding mode on ties (vecround.c): one checksum, both backends.
    if(TARGET guest-vecround AND RV32_EXT_ZVE32X AND EMU_GUEST_ARCH_RV32)
        add_test(NAME guest-vecround-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/vecround.bin" VECROUND-END)
        set_tests_properties(guest-vecround-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    # The dot-product kernels against a 64-bit reference (dotcheck.c), on
    # both backends: a difference prints FAIL, and the count must be 0.
    if(TARGET guest-dotcheck AND EMU_GUEST_ARCH_RV32)
        foreach(_j "" "--jit")
            add_test(NAME guest-dotcheck${_j}
                     COMMAND emu-host ${_j} "${CMAKE_BINARY_DIR}/guest/dotcheck.bin")
            set_tests_properties(guest-dotcheck${_j} PROPERTIES LABELS fast
                PASS_REGULAR_EXPRESSION "fails 00000000 .*DOTCHECK-END"
                FAIL_REGULAR_EXPRESSION "FAIL n ")
        endforeach()
    endif()
    # The underflow edge (fpedge.c): RISC-V's flags, interpreted and under
    # the JIT -- the fifth case NX alone, tiny before rounding and not after.
    if(TARGET guest-fpedge AND RV32_EXT_F AND EMU_GUEST_ARCH_RV32)
        set(_want "fmul.s 3f7ffffe 00800001 rm 00000000 -> 00800000 flags 00000001.*FPEDGE-END")
        add_test(NAME guest-fpedge
                 COMMAND emu-host "${CMAKE_BINARY_DIR}/guest/fpedge.bin")
        set_tests_properties(guest-fpedge PROPERTIES LABELS fast
            PASS_REGULAR_EXPRESSION "${_want}")
        add_test(NAME guest-fpedge-jit
                 COMMAND emu-host --jit "${CMAKE_BINARY_DIR}/guest/fpedge.bin")
        set_tests_properties(guest-fpedge-jit PROPERTIES LABELS fast
            PASS_REGULAR_EXPRESSION "${_want}")
    endif()
    # And the vector unit's, where it has single precision: vfmul.vv and
    # vfmacc.vv on the fifth case, NX alone.
    if(TARGET guest-fpedge-v AND RV32_EXT_ZVE32F AND EMU_GUEST_ARCH_RV32)
        set(_want "vfmul.vv 3f7ffffe 00800001 rm 00000000 -> 00800000 flags 00000001.*vfmacc.vv 3f7ffffe 00800001 rm 00000000 -> 00800000 flags 00000001.*FPEDGE-END")
        foreach(_j "" "--jit")
            add_test(NAME guest-fpedge-v${_j}
                     COMMAND emu-host ${_j} "${CMAKE_BINARY_DIR}/guest/fpedge-v.bin")
            set_tests_properties(guest-fpedge-v${_j} PROPERTIES LABELS fast
                PASS_REGULAR_EXPRESSION "${_want}")
        endforeach()
    endif()
    if(TARGET guest-vfbench AND RV32_EXT_ZVE32F AND EMU_GUEST_ARCH_RV32)
        add_test(NAME guest-vfbench-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/vfbench.bin" VFBENCH-END)
        set_tests_properties(guest-vfbench-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    if(TARGET guest-vecfp AND RV32_EXT_ZVE32F AND EMU_GUEST_ARCH_RV32)
        add_test(NAME guest-vecfp-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/vecfp.bin" VECFP-END)
        set_tests_properties(guest-vecfp-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    if(TARGET guest-vecmask AND RV32_EXT_ZVE32X AND EMU_GUEST_ARCH_RV32)
        add_test(NAME guest-vecmask-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/vecmask.bin" VECMASK-END)
        set_tests_properties(guest-vecmask-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    # CoreMark compiled for the vector unit: the same output, CRCs
    # included, interpreted and translated -- code a compiler wrote.
    # With its clock in seconds (--timer-hz 1000000), which reads 0 for a
    # run this short: on the wall clock the retired counts differed under
    # load -- 514,011 interpreted, 513,996 translated at ctest -j16 --
    # because a longer tick count takes more instructions to print.
    if(TARGET guest-coremark-v AND RV32_EXT_ZVE32X AND EMU_GUEST_ARCH_RV32)
        add_test(NAME guest-coremark-v-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/coremark-v.bin" crcfinal
                         --timer-hz 1000000)
        set_tests_properties(guest-coremark-v-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    if(TARGET guest-ppc-stepover AND EMU_GUEST_ARCH_PPC)
        add_test(NAME guest-ppc-stepover-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/tests/guest/ppc/stepover.bin"
                         STEPOVER-OK
                         --frontend ppc --load 0x80000000 --max-insn 100000)
        set_tests_properties(guest-ppc-stepover-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    if(TARGET guest-armv7m-stepover)
        add_test(NAME guest-armv7m-stepover-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/armv7m-stepover.bin"
                         STEPOVER-OK --frontend armv7m --max-insn 100000)
        set_tests_properties(guest-armv7m-stepover-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    # ARMv7-M charges a fault nothing, and ends in lockup when one cannot
    # be taken (emu_jit_ops_t::fault_not_charged): both, here.
    # The M7's map (armv7m_memmap.h): code copied into the ITCM and run
    # there, rewritten and run again, and the DTCM's edges.
    if(TARGET guest-armv7m-tcm)
        add_test(NAME guest-armv7m-tcm-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/armv7m-tcm.bin"
                         TCM-OK --frontend armv7m --max-insn 100000)
        set_tests_properties(guest-armv7m-tcm-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    # sp as the M7 writes it: bits [1:0] dropped, ADD/SUB sp with any
    # shift executed (spwrite.S).
    if(TARGET guest-armv7m-spwrite)
        add_test(NAME guest-armv7m-spwrite-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/armv7m-spwrite.bin"
                         SPWRITE-OK --frontend armv7m --max-insn 100000)
        set_tests_properties(guest-armv7m-spwrite-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    # Rows of floating-point instructions drawn for each Cortex-M that has a
    # unit (fpmix.py), an M33's on an M55 too: a sum a row, twice. And of vector
    # ones (vecmix.py).
    foreach(_g armv7m:fpmix-m7 armv8m:fpmix-m33 armv81m:fpmix-m33
            armv81m:fpmix-m55 armv81m:vecmix)
        string(REPLACE ":" ";" _g "${_g}")
        list(GET _g 0 _fe)
        list(GET _g 1 _n)
        string(TOUPPER "EMU_GUEST_ARCH_${_fe}" _on)
        if(TARGET guest-${_fe}-${_n} AND ${_on})
            add_test(NAME guest-${_fe}-${_n}-both
                     COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                             "${CMAKE_BINARY_DIR}/guest/${_fe}-${_n}.bin"
                             FPMIX-END --frontend ${_fe} --max-insn 100000000)
            set_tests_properties(guest-${_fe}-${_n}-both PROPERTIES
                LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
            add_test(NAME guest-${_fe}-${_n}-lowered
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/tests/guest/armv7m/fp-lowered.py"
                             $<TARGET_FILE:emu-host>
                             "${CMAKE_BINARY_DIR}/guest/${_fe}-${_n}.bin" ${_fe})
            set_tests_properties(guest-${_fe}-${_n}-lowered PROPERTIES
                LABELS fast PASS_REGULAR_EXPRESSION "^PASS lowered")
        endif()
    endforeach()
    # An ISB is where a pended exception is taken, under the JIT's
    # computed jumps' stub too (isbpend.S).
    if(TARGET guest-armv7m-isbpend)
        add_test(NAME guest-armv7m-isbpend-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/armv7m-isbpend.bin"
                         ISBPEND-OK --frontend armv7m --max-insn 100000)
        set_tests_properties(guest-armv7m-isbpend-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    if(TARGET guest-armv7m-execprio)
        add_test(NAME guest-armv7m-execprio-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/armv7m-execprio.bin"
                         EXECPRIO-OK --frontend armv7m --max-insn 100000)
        set_tests_properties(guest-armv7m-execprio-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    # A system reset and the next start, four times (again.c).
    if(TARGET guest-armv7m-again)
        set(_bes interp)
        if(EMU_JIT)
            list(APPEND _bes jit)
        endif()
        foreach(_be IN LISTS _bes)
            set(_jit "")
            if(_be STREQUAL "jit")
                set(_jit --jit)
            endif()
            add_test(NAME guest-armv7m-again-${_be}
                     COMMAND emu-host --frontend armv7m ${_jit} --max-insn 200000
                             "${CMAKE_BINARY_DIR}/guest/armv7m-again.bin")
            set_tests_properties(guest-armv7m-again-${_be} PROPERTIES
                LABELS fast PASS_REGULAR_EXPRESSION "AGAIN-OK 4 starts"
                FAIL_REGULAR_EXPRESSION "AGAIN-BAD;capped=1")
        endforeach()
    endif()
    if(TARGET guest-armv7m-faulthead)
        add_test(NAME guest-armv7m-faulthead-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/armv7m-faulthead.bin"
                         FAULTHEAD-OK --frontend armv7m --max-insn 100000)
        set_tests_properties(guest-armv7m-faulthead-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
    # What a real Cortex-M7 answered (tests/armv7m-diff/, 2026-12-24): its
    # system suite, 1,000 generated instructions and 1,000 raw encodings,
    # with every register, flag and fault, replayed with no board attached.
    if(EMU_GUEST_ARCH_ARMV7M)
        set(_m7 "${CMAKE_SOURCE_DIR}/tests/armv7m-diff")
        # And what left its trace pin, the DWT's and the ITM's (swo.c), and
        # with them the ETM's (etm.c), 2026-12-29.
        # What SYSRESETREQ leaves (reset.c), 2027-01-01.
        # And of its breakpoints, its watchpoints' events and its DebugMonitor
        # (dbg.c), 2027-01-02, here and of the two others below.
        foreach(_ans sys cases raw swo etm reset dbg)
            set(_suite cases)
            if(_ans MATCHES "^(sys|swo|etm|reset|dbg)$")
                set(_suite ${_ans})
            endif()
            foreach(_be "" -jit)
                set(_jit "")
                if(_be)
                    set(_jit --emu-args=--jit)
                endif()
                add_test(NAME armv7m-board-${_ans}${_be}
                         COMMAND ${Python3_EXECUTABLE} "${_m7}/run.py"
                                 --suite ${_suite} --emu $<TARGET_FILE:emu-host>
                                 --answers "${_m7}/answers/${_ans}.tar.xz"
                                 --out "${CMAKE_BINARY_DIR}/m7-answers${_be}-${_ans}"
                                 ${_jit})
                set_tests_properties(armv7m-board-${_ans}${_be} PROPERTIES
                    LABELS "fast;oracle"
                    PASS_REGULAR_EXPRESSION "differ 0,.* board ran (90|113|211|856|1000|2357)"
                    FAIL_REGULAR_EXPRESSION "missing from emulator [1-9]")
            endforeach()
        endforeach()
    endif()
    # And what a Cortex-M33 did (an RP2350's, Non-secure): the same three,
    # the system suite with what ARMv8-M changes and adds (sys8.h), and
    # every form the manual leaves to the core (forms.py).
    if(EMU_GUEST_ARCH_ARMV8M)
        set(_m7 "${CMAKE_SOURCE_DIR}/tests/armv7m-diff")
        foreach(_ans sys:332 cases:1000 raw:1000 forms:2107 swo:1812 dbg:91)
            string(REPLACE ":" ";" _ans "${_ans}")
            list(GET _ans 1 _count)
            list(GET _ans 0 _ans)
            set(_suite cases)
            set(_gate "")
            if(_ans MATCHES "^(sys|dbg)$")
                set(_suite ${_ans})
            elseif(_ans STREQUAL swo) # asked of the Secure state, as the ETM's
                set(_suite swo)
                set(_gate --frontend armv8m)
            endif()
            foreach(_be "" -jit)
                set(_jit "")
                if(_be)
                    set(_jit --emu-args=--jit)
                endif()
                add_test(NAME armv8m-board-${_ans}${_be}
                         COMMAND ${Python3_EXECUTABLE} "${_m7}/run.py"
                                 --suite ${_suite} --board rp2350 ${_gate}
                                 --emu $<TARGET_FILE:emu-host>
                                 --answers "${_m7}/answers/m33-${_ans}.tar.xz"
                                 --out "${CMAKE_BINARY_DIR}/m33-answers${_be}-${_ans}"
                                 ${_jit})
                set_tests_properties(armv8m-board-${_ans}${_be} PROPERTIES
                    LABELS "fast;oracle"
                    PASS_REGULAR_EXPRESSION "differ 0,.* board ran ${_count}"
                    FAIL_REGULAR_EXPRESSION "missing from emulator [1-9]")
            endforeach()
        endforeach()
    endif()
    # With the Security Extension: the same answers again, the harness made
    # the Non-secure half of a program by a Secure prologue in front of it
    # (tz_gate.S) -- and both halves asked at once, by a suite that is the
    # same image on the part and here (tz.c).
    if(EMU_GUEST_ARCH_ARMV8M_TZ)
        set(_m7 "${CMAKE_SOURCE_DIR}/tests/armv7m-diff")
        # And what left its ETM, both states' (etm8.S), 2026-12-30; its two
        # cores of each other (mp.c), 2026-12-31; and what its DWT had to say of
        # each access and each pc that it compares (swo8.c), and whose
        # DebugMonitor is, and how each state sees it (tz_dbg.c), 2027-01-02.
        set(_two "")
        if(ARMV7M_CORE_COUNT GREATER 1)
            set(_two mp:59)
        endif()
        foreach(_ans ${_two} tz:4699 etm:2851 swo:1812 sys:332 cases:1000 raw:1000
                     forms:2107 dbg:91 tzdbg:122)
            string(REPLACE ":" ";" _ans "${_ans}")
            list(GET _ans 1 _count)
            list(GET _ans 0 _ans)
            set(_suite cases)
            set(_gate --behind-gate --frontend armv8m-tz)
            if(_ans MATCHES "^(sys|dbg)$")
                set(_suite ${_ans})
            elseif(_ans MATCHES "^(tz|etm|mp|swo|tzdbg)$")
                set(_suite ${_ans})
                set(_gate "")
            endif()
            foreach(_be "" -jit)
                set(_jit "")
                if(_be)
                    set(_jit --emu-args=--jit)
                endif()
                add_test(NAME armv8m-tz-board-${_ans}${_be}
                         COMMAND ${Python3_EXECUTABLE} "${_m7}/run.py"
                                 --suite ${_suite} --board rp2350 ${_gate}
                                 --emu $<TARGET_FILE:emu-host>
                                 --answers "${_m7}/answers/m33-${_ans}.tar.xz"
                                 --out "${CMAKE_BINARY_DIR}/m33-tz-answers${_be}-${_ans}"
                                 ${_jit})
                set_tests_properties(armv8m-tz-board-${_ans}${_be} PROPERTIES
                    LABELS "fast;oracle"
                    PASS_REGULAR_EXPRESSION "differ 0,.* board ran ${_count}"
                    FAIL_REGULAR_EXPRESSION "missing from emulator [1-9]")
            endforeach()
        endforeach()
    endif()
    # And what a Cortex-M55 did (an STM32N6's, Non-secure): the system suite
    # with what ARMv8.1-M adds (sys81.h), ARMv7-M's cases and ARMv8-M's
    # forms on it, every form ARMv8.1-M adds (f81), and MVE's --
    # each row of the table many times over (mve), with one bit wrong that
    # should tell it from another (near), its accesses faulting partway
    # (mem), VIWDUP and VDWDUP given what the manual leaves open (ramps), the
    # scalar floating point the M33 has not (scalar), and what the performance
    # counters count (pmu).
    #
    # With the Security Extension, all of that again behind a gate, as the
    # M33's -- but for the four lines of `sys` that are when a frame's
    # imprecise error arrives, which with two states was measured apart (tz)
    # -- and what the M55 answered of both halves. What its DWT said (swo) is the
    # Secure state's, and a core of one state gives it too.
    foreach(_core armv81m armv81m-tz)
        string(TOUPPER "${_core}" _on)
        string(REPLACE "-" "_" _on "${_on}")
        if(NOT EMU_GUEST_ARCH_${_on})
            continue()
        endif()
        set(_m7 "${CMAKE_SOURCE_DIR}/tests/armv7m-diff")
        set(_all cases:2500 forms:2113 f81:2761 mve:2300 near:2173 mem:2300
                 scalar:2300 ramps:2500 pmu:1084 swo:2585 dbg:98)
        set(_gated "")
        if(_core STREQUAL "armv81m")
            list(APPEND _all sys:457)
        else()
            list(APPEND _all sys:453 tz:6306 etm:3230 tzdbg:122)
            set(_gated --behind-gate --frontend armv81m-tz)
        endif()
        foreach(_ans ${_all})
            string(REPLACE ":" ";" _ans "${_ans}")
            list(GET _ans 1 _count)
            list(GET _ans 0 _ans)
            set(_suite mve)
            set(_gate ${_gated})
            if(_ans STREQUAL sys)
                set(_suite sys)
                if(_gated)
                    foreach(_t svc pendsv straddle disabled)
                        list(APPEND _gate --not stk-bus-${_t})
                    endforeach()
                endif()
            elseif(_ans MATCHES "^(tz|etm|tzdbg)$")
                set(_suite ${_ans})
                set(_gate "")
            elseif(_ans STREQUAL swo)
                set(_suite swo)
                set(_gate --frontend ${_core})
            elseif(_ans MATCHES "^(pmu|dbg)$")
                set(_suite ${_ans})
            endif()
            foreach(_be "" -jit)
                set(_jit "")
                if(_be)
                    set(_jit --emu-args=--jit)
                endif()
                add_test(NAME ${_core}-board-${_ans}${_be}
                         COMMAND ${Python3_EXECUTABLE} "${_m7}/run.py"
                                 --suite ${_suite} --board n6 ${_gate}
                                 --emu $<TARGET_FILE:emu-host>
                                 --answers "${_m7}/answers/m55-${_ans}.tar.xz"
                                 --out "${CMAKE_BINARY_DIR}/${_core}-answers${_be}-${_ans}"
                                 ${_jit})
                set_tests_properties(${_core}-board-${_ans}${_be} PROPERTIES
                    LABELS "fast;oracle"
                    PASS_REGULAR_EXPRESSION "differ 0,.* board ran ${_count}"
                    FAIL_REGULAR_EXPRESSION "missing from emulator [1-9]")
            endforeach()
        endforeach()
    endforeach()
    # And what each left where no fault can be taken (lock.c, 2026-12-31): the
    # M7, and the two others in both of their states; then those in one of
    # them, for the core that has not got two.
    foreach(_lock armv7m:f746:m7:96 armv8m:rp2350:m33-one:100
                  armv8m-tz:rp2350:m33:657 armv81m:n6:m55-one:100
                  armv81m-tz:n6:m55:657)
        string(REPLACE ":" ";" _lock "${_lock}")
        list(GET _lock 0 _core)
        list(GET _lock 1 _board)
        list(GET _lock 2 _ans)
        list(GET _lock 3 _count)
        string(TOUPPER "${_core}" _on)
        string(REPLACE "-" "_" _on "${_on}")
        if(NOT EMU_GUEST_ARCH_${_on})
            continue()
        endif()
        set(_m7 "${CMAKE_SOURCE_DIR}/tests/armv7m-diff")
        set(_one "")
        if(_ans MATCHES "-one$")
            set(_one --one-state)
        endif()
        foreach(_be "" -jit)
            set(_jit "")
            if(_be)
                set(_jit --jit)
            endif()
            add_test(NAME ${_core}-board-lock${_be}
                     COMMAND ${Python3_EXECUTABLE} "${_m7}/lock.py"
                             --board ${_board} ${_one}
                             --emu $<TARGET_FILE:emu-host>
                             --answers "${_m7}/answers/${_ans}-lock.txt.xz"
                             --out "${CMAKE_BINARY_DIR}/lock${_be}-${_ans}"
                             ${_jit})
            set_tests_properties(${_core}-board-lock${_be} PROPERTIES
                LABELS "fast;oracle"
                PASS_REGULAR_EXPRESSION
                    "lock: ${_count} cases, .* 0 differ, 0 not asked")
        endforeach()
    endforeach()
    if(EMU_GUEST_ARCH_G4MH)
        add_test(NAME guest-g4mh-mmiobench-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_SOURCE_DIR}/tests/guest/g4mh/mmiobench.bin"
                         "MMIOBENCH-"
                         --frontend g4mh --load 0x80000000 --max-insn 4000000)
        set_tests_properties(guest-g4mh-mmiobench-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
        # A hypervisor and two guests, compiled: hyper.c's own checks, and
        # each guest's instructions counted the same by both backends.
        add_test(NAME guest-g4mh-hyper-both
                 COMMAND ${Python3_EXECUTABLE} "${_both}" $<TARGET_FILE:emu-host>
                         "${CMAKE_SOURCE_DIR}/tests/guest/g4mh/hyper.bin"
                         "HYPER-END checks 34 failures 0"
                         --frontend g4mh --load 0x80000000 --max-insn 4000000)
        set_tests_properties(guest-g4mh-hyper-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
endif()

# The same guests as a Cortex-M33 runs them, built for one, as a
# Cortex-M55 does, and as a Cortex-M0+.
foreach(_core armv8m armv8m-tz armv81m armv81m-tz armv6m)
    string(TOUPPER "${_core}" _on)
    string(REPLACE "-" "_" _on "${_on}")
    if(NOT EMU_GUEST_ARCH_${_on})
        continue()
    endif()
    # With the Security Extension, the core's without it: they never leave
    # the Secure state. And one that does, in two halves.
    string(REPLACE "-tz" "" _image "${_core}")
    foreach(_g alu:ARMV7M-ALU-OK:200000 itblock:ARMV7M-IT-OK:200000
               nvic:ARMV7M-NVIC-OK:5000000 t2exec:T2EXEC-OK:2000000
               hello:OKAAA:1000 isbpend:ISBPEND-OK:100000
               faulthead:FAULTHEAD-OK:100000
               execprio:EXECPRIO-OK:100000
               stklim:STKLIM-OK:1000000
               tzone:TZONE-OK:2000000
               v6m:V6M-OK:100000
               mtb:MTB-END:2000000
               again:AGAIN-OK\ 4\ starts:200000
               coremark:Correct\ operation\ validated:400000000
               dhrystone:Dhrystones\ per\ Second:400000000
               crypto:failures\ 0x00000000:400000000)
        string(REPLACE ":" ";" _p "${_g}")
        list(GET _p 0 _name)
        list(GET _p 1 _want)
        list(GET _p 2 _cap)
        if(_name STREQUAL "tzone" AND NOT _core MATCHES "-tz$")
            continue()
        endif()
        if(TARGET guest-${_image}-${_name})
            add_test(NAME guest-${_core}-${_name}
                     COMMAND emu-host --frontend ${_core} --max-insn ${_cap}
                             "${CMAKE_BINARY_DIR}/guest/${_image}-${_name}.bin")
            set_tests_properties(guest-${_core}-${_name} PROPERTIES
                LABELS fast
                PASS_REGULAR_EXPRESSION "${_want}")
            # And translated: line for line and to the instruction, but
            # for the two that print when a SysTick came, which is up to a
            # chain later there (a7_count), and the one that waits for it.
            if(EMU_JIT AND _name MATCHES "^(nvic|dhrystone|again)$")
                add_test(NAME guest-${_core}-${_name}-jit
                         COMMAND emu-host --frontend ${_core} --jit
                                 --max-insn ${_cap}
                                 "${CMAKE_BINARY_DIR}/guest/${_image}-${_name}.bin")
                set_tests_properties(guest-${_core}-${_name}-jit PROPERTIES
                    LABELS fast PASS_REGULAR_EXPRESSION "${_want}")
            elseif(EMU_JIT AND Python3_FOUND)
                add_test(NAME guest-${_core}-${_name}-both
                         COMMAND ${Python3_EXECUTABLE} "${_both}"
                                 $<TARGET_FILE:emu-host>
                                 "${CMAKE_BINARY_DIR}/guest/${_image}-${_name}.bin"
                                 ${_want} --frontend ${_core} --max-insn ${_cap})
                set_tests_properties(guest-${_core}-${_name}-both PROPERTIES
                    LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
                if(_name STREQUAL "coremark") # a block's length, A7_MAX_BLOCK_INSNS
                    set_tests_properties(guest-${_core}-${_name}-both PROPERTIES
                        ENVIRONMENT "SAME_NEAR=64 ^Total ticks")
                endif()
            endif()
        endif()
    endforeach()
endforeach()
# The two halves in RAM, in an RP2350, whose own attribution unit has nothing to
# say of it; and in flash, where it has.
if(TARGET guest-armv8m-tzone-sram)
    set(_bes interp)
    if(EMU_JIT)
        list(APPEND _bes jit)
    endif()
    foreach(_be IN LISTS _bes)
        set(_jit "")
        if(_be STREQUAL "jit")
            set(_jit --jit)
        endif()
        add_test(NAME guest-armv8m-tz-tzone-rp2350-${_be}
                 COMMAND emu-host --frontend armv8m-tz --part rp2350 ${_jit}
                         --load 0x20010000 --max-insn 2000000
                         "${CMAKE_BINARY_DIR}/guest/armv8m-tzone-sram.bin")
        set_tests_properties(guest-armv8m-tz-tzone-rp2350-${_be} PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "TZONE-OK")
    endforeach()
    # A part that is not this core's is refused and not ignored.
    set(_ps armv8m-tz:stm32)
    if(EMU_GUEST_ARCH_ARMV8M)
        list(APPEND _ps armv8m:rp2350)
    endif()
    foreach(_p IN LISTS _ps)
        string(REPLACE ":" ";" _p "${_p}")
        list(GET _p 0 _fe)
        list(GET _p 1 _part)
        add_test(NAME part-${_fe}-${_part}
                 COMMAND emu-host --frontend ${_fe} --part ${_part}
                         "${CMAKE_BINARY_DIR}/guest/armv8m-tzone-sram.bin")
        set_tests_properties(part-${_fe}-${_part} PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "nothing of it is ${_fe}'s")
    endforeach()
endif()
# How many blocks EMU_JIT_DIFF had an answer for: a reference that declines a
# block says nothing, and declined most of ARMv7-M's while its flag word was out
# of the state that was kept (106 checked of CoreMark's 520).
if(EMU_JIT_DIFF)
    foreach(_g rv32:coremark:1[3-9][0-9]
               ppc:ppc-coremark:1[7-9][0-9]
               armv7m:armv7m-coremark:2[5-9][0-9])
        string(REPLACE ":" ";" _p "${_g}")
        list(GET _p 0 _core)
        list(GET _p 1 _name)
        list(GET _p 2 _want)
        string(TOUPPER "${_core}" _on)
        if(EMU_GUEST_ARCH_${_on} AND TARGET guest-${_name})
            add_test(NAME jitdiff-checked-${_name}
                     COMMAND emu-host --frontend ${_core} --jit
                             "${CMAKE_BINARY_DIR}/guest/${_name}.elf")
            set_tests_properties(jitdiff-checked-${_name} PROPERTIES
                LABELS fast PASS_REGULAR_EXPRESSION "jit-diff checked ${_want} ")
        endif()
    endforeach()
endif()

# Loops two compilers vectorised for Helium (vloops.c), interpreted and
# translated, against the same source built without it.
foreach(_core armv81m armv81m-tz)
    string(TOUPPER "${_core}" _on)
    string(REPLACE "-" "_" _on "${_on}")
    foreach(_v vloops vloops-clang)
        if(EMU_GUEST_ARCH_${_on} AND EMU_JIT AND Python3_FOUND AND
           TARGET guest-armv81m-${_v})
            add_test(NAME guest-${_core}-${_v}-check
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/tests/guest/vloops-check.py"
                             $<TARGET_FILE:emu-host>
                             "${CMAKE_BINARY_DIR}/guest/armv81m-${_v}.bin"
                             "${CMAKE_BINARY_DIR}/guest/armv81m-vloops-s.bin"
                             --frontend ${_core})
            set_tests_properties(guest-${_core}-${_v}-check PROPERTIES
                LABELS fast PASS_REGULAR_EXPRESSION "^PASS 39 loops")
        endif()
    endforeach()
endforeach()

if(TARGET guest-armv7m-hello)
    add_test(NAME guest-armv7m-hello
             COMMAND emu-host --frontend armv7m --max-insn 1000
                     "${CMAKE_BINARY_DIR}/guest/armv7m-hello.bin")
    set_tests_properties(guest-armv7m-hello PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "OKAAA")
endif()

#
# The same guests through the JIT, and the JIT against the interpreter.
#
# Separate tests rather than a loop over the ones above, because they
# make a different claim. Interpreted, a guest checks the frontend;
# translated, it checks the translator -- and a translator that declined
# everything would pass the first kind unchanged, which is why the
# differential test below also requires that blocks were entered.
#
if(EMU_GUEST_ARCH_ARMV7M AND EMU_JIT)
    foreach(_g alu:ARMV7M-ALU-OK:200000 itblock:ARMV7M-IT-OK:200000
               nvic:ARMV7M-NVIC-OK:5000000 t2exec:T2EXEC-OK:2000000
               hello:OKAAA:1000)
        string(REPLACE ":" ";" _p "${_g}")
        list(GET _p 0 _name)
        list(GET _p 1 _want)
        list(GET _p 2 _cap)
        if(TARGET guest-armv7m-${_name})
            add_test(NAME guest-armv7m-${_name}-jit
                     COMMAND emu-host --frontend armv7m --jit --max-insn ${_cap}
                             "${CMAKE_BINARY_DIR}/guest/armv7m-${_name}.bin")
            set_tests_properties(guest-armv7m-${_name}-jit PROPERTIES
                LABELS fast
                PASS_REGULAR_EXPRESSION "${_want}")
        endif()
    endforeach()

    #
    # Generated instructions, interpreted and translated, compared line
    # by line. The interpreter's answers were checked against a
    # Cortex-M7; this carries that verdict to the translator without the
    # board being attached.
    #
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_FOUND AND TARGET guest-armv7m-alu)
        add_test(NAME armv7m-jit-vs-interp
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tests/armv7m-diff/run.py"
                         --self --seed 1 --count 3000
                         --emu $<TARGET_FILE:emu-host>
                         --out "${CMAKE_BINARY_DIR}/armv7m-self")
        set_tests_properties(armv7m-jit-vs-interp PROPERTIES LABELS fast)
    endif()
endif()

#
# CoreMark as an ARMv7-M guest, both ways. "Correct operation validated"
# is CoreMark's own verdict on its CRCs *and* on having run long enough,
# so the image is built with enough iterations for the second -- a run
# CoreMark calls invalid prints "Errors detected", which reads as a
# miscompile and is not.
#
if(TARGET guest-armv7m-coremark)
    add_test(NAME guest-armv7m-coremark
             COMMAND emu-host --frontend armv7m --max-insn 400000000
                     "${CMAKE_BINARY_DIR}/guest/armv7m-coremark.bin")
    set_tests_properties(guest-armv7m-coremark PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "Correct operation validated")
    if(EMU_JIT)
        add_test(NAME guest-armv7m-coremark-jit
                 COMMAND emu-host --frontend armv7m --jit --max-insn 400000000
                         "${CMAKE_BINARY_DIR}/guest/armv7m-coremark.bin")
        set_tests_properties(guest-armv7m-coremark-jit PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "Correct operation validated")
    endif()
endif()

#
# The 68000. The guests as a flat image and as an ELF, which start apart:
# the flat one's stack is the loader's, its first vector being zero. An
# unexpected exception prints its vector and exits 99, a check that failed
# prints FAIL, and only a completed run prints the OK line. `mfp` and
# `coremark` run off the board's MC68901, which has to have counted for the
# second to print a time and its checksums. (A dot for each colon there: a
# colon ends the name.)
#
# Then its decoder, disassembler and unit test held to binutils, and
# random C programs compiled for this machine and for the 68000, one seed
# a level of optimisation (tests/m68k-check).
#
foreach(_g sys:M68K-SYS-OK crypto:failures\ 0x00000000 mfp:M68K-MFP-OK
        "coremark:ticks +. [1-9].*crclist +. 0xe714.*crcmatrix +. 0x1fd7.*crcstate +. 0x8e3a")
    string(REPLACE ":" ";" _p "${_g}")
    list(GET _p 0 _name)
    list(GET _p 1 _want)
    if(TARGET guest-m68k-${_name} AND TARGET emu-host)
        add_test(NAME guest-m68k-${_name}
                 COMMAND emu-host --frontend m68k --max-insn 400000000
                         "${CMAKE_BINARY_DIR}/guest/m68k-${_name}.bin")
        add_test(NAME guest-m68k-${_name}-elf
                 COMMAND emu-host --max-insn 400000000
                         "${CMAKE_BINARY_DIR}/guest/m68k-${_name}.elf")
        set_tests_properties(guest-m68k-${_name} guest-m68k-${_name}-elf PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "${_want}")
        if(EMU_JIT)
            add_test(NAME guest-m68k-${_name}-jit
                     COMMAND emu-host --frontend m68k --jit --max-insn 400000000
                             "${CMAKE_BINARY_DIR}/guest/m68k-${_name}.bin")
            set_tests_properties(guest-m68k-${_name}-jit PROPERTIES
                LABELS fast PASS_REGULAR_EXPRESSION "${_want}")
        endif()
        # Both backends, the same output and run total. Not `mfp`, which
        # waits for the wall clock; CoreMark's reads seconds, so that the
        # ticks it prints are as many digits on both.
        if(EMU_JIT AND Python3_EXECUTABLE AND NOT _name STREQUAL "mfp")
            string(REPLACE "coremark" "crcfinal" _last "${_name}")
            string(REPLACE "sys" "M68K-SYS-OK" _last "${_last}")
            string(REPLACE "crypto" "failures 0x00000000" _last "${_last}")
            add_test(NAME guest-m68k-${_name}-both
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/tests/guest/same-on-both-backends.py"
                             $<TARGET_FILE:emu-host>
                             "${CMAKE_BINARY_DIR}/guest/m68k-${_name}.bin" "${_last}"
                             --frontend m68k --timer-hz 1000000 --max-insn 400000000)
            set_tests_properties(guest-m68k-${_name}-both PROPERTIES
                LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
        endif()
    endif()
endforeach()
# Not if(TARGET m68k-dis): the root CMakeLists adds it after this file.
if(EMU_GUEST_ARCH_M68K AND EMU_PLATFORM STREQUAL "host")
    find_package(Python3 COMPONENTS Interpreter QUIET)
    set(_m68k_hint "${CMAKE_SOURCE_DIR}/build/m68k-tools/bin")
    find_program(M68K_OBJDUMP NAMES m68k-linux-gnu-objdump m68k-elf-objdump
                 HINTS "${_m68k_hint}")
    find_program(M68K_AS NAMES m68k-linux-gnu-as m68k-elf-as HINTS "${_m68k_hint}")
    set(_m68k_check "${CMAKE_SOURCE_DIR}/tests/m68k-check")
    if(Python3_FOUND AND M68K_OBJDUMP)
        add_test(NAME m68k-decode
                 COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/check.py"
                         $<TARGET_FILE:m68k-dis> --objdump ${M68K_OBJDUMP})
        set_tests_properties(m68k-decode PROPERTIES LABELS fast)
        if(M68K_020)
            foreach(_part 68020 68030 68040)
                add_test(NAME m${_part}-decode
                         COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/check.py"
                                 $<TARGET_FILE:m68k-dis> --objdump ${M68K_OBJDUMP}
                                 --cpu ${_part})
                set_tests_properties(m${_part}-decode PROPERTIES LABELS fast)
            endforeach()
        endif()
    endif()
    if(Python3_FOUND AND M68K_AS)
        add_test(NAME m68k-unit-words
                 COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/words.py"
                         "${CMAKE_CURRENT_SOURCE_DIR}/test_m68k.c" --as ${M68K_AS})
        set_tests_properties(m68k-unit-words PROPERTIES LABELS fast)
        add_test(NAME m68020-unit-words
                 COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/words.py"
                         "${CMAKE_CURRENT_SOURCE_DIR}/test_m68020.c" --as ${M68K_AS}
                         --cpu 68030 --least 60)
        set_tests_properties(m68020-unit-words PROPERTIES LABELS fast)
        add_test(NAME m68040-unit-words
                 COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/words.py"
                         "${CMAKE_CURRENT_SOURCE_DIR}/test_m68040.c" --as ${M68K_AS}
                         --cpu 68040 --least 80)
        set_tests_properties(m68040-unit-words PROPERTIES LABELS fast)
        add_test(NAME m68040-fpu-unit-words
                 COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/words.py"
                         "${CMAKE_CURRENT_SOURCE_DIR}/test_m68040_fpu.c" --as ${M68K_AS}
                         --cpu 68040 --least 44)
        set_tests_properties(m68040-fpu-unit-words PROPERTIES LABELS fast)
        add_test(NAME m68020-ordinary-words
                 COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/words.py"
                         "${CMAKE_CURRENT_SOURCE_DIR}/m68020_ordinary.h" --as ${M68K_AS}
                         --cpu 68040 --least 385)
        set_tests_properties(m68020-ordinary-words PROPERTIES LABELS fast)
    endif()
    # SingleStepTests' cases: skipped, and said to be, until
    # scripts/fetch-m68000-tests.sh has fetched them.
    if(Python3_FOUND)
        set(_sst_jit "")
        if(EMU_JIT)
            set(_sst_jit --jit)
        endif()
        add_test(NAME m68k-single-step
                 COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/sst.py"
                         $<TARGET_FILE:m68k-sst> ${_sst_jit})
        set_tests_properties(m68k-single-step PROPERTIES
            LABELS "fast;oracle" SKIP_RETURN_CODE 77)
        if(M68K_020)
            foreach(_how "20:--cpu=68020" "30:--cpu=68030" "30-storm:--storm"
                         "40:--cpu=68040" "40-storm:--cpu=68040;--storm")
                string(REGEX MATCH "^[^:]*" _name "${_how}")
                string(REGEX REPLACE "^[^:]*:" "" _args "${_how}")
                add_test(NAME m680${_name}-instructions
                         COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/later.py"
                                 $<TARGET_FILE:m68k-later> ${_args})
                set_tests_properties(m680${_name}-instructions PROPERTIES LABELS fast)
                if(EMU_JIT) # each case again, by the translator
                    add_test(NAME m680${_name}-instructions-jit
                             COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/later.py"
                                     $<TARGET_FILE:m68k-later> ${_args} --jit)
                    set_tests_properties(m680${_name}-instructions-jit PROPERTIES LABELS fast)
                endif()
            endforeach()
            foreach(_part 68020 68030 68040)
                add_test(NAME m${_part}-single-step
                         COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/sst.py"
                                 $<TARGET_FILE:m68k-sst> --later ${_part} ${_sst_jit})
                set_tests_properties(m${_part}-single-step PROPERTIES
                    LABELS "fast;oracle" SKIP_RETURN_CODE 77)
            endforeach()
        endif()
        # The DSP56001's instructions against a second reading of its manual.
        add_test(NAME m68k-dsp
                 COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/dsp.py"
                         $<TARGET_FILE:m68k-dsp> --jobs 4)
        set_tests_properties(m68k-dsp PROPERTIES LABELS fast PROCESSORS 4)
        # The 68881's arithmetic against exact integers; its functions
        # against mpmath's, and the whole skipped without that.
        add_test(NAME m68k-fpu
                 COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/fpu.py"
                         $<TARGET_FILE:m68k-fpu> --need-mpmath)
        set_tests_properties(m68k-fpu PROPERTIES
            LABELS "fast;oracle" SKIP_RETURN_CODE 77 PROCESSORS 4)
        # A 68040 and Motorola's package for what it leaves to software: the
        # 68881's answers again. Skipped until scripts/fetch-fpsp.sh has
        # fetched it, and without a 68000 assembler.
        if(M68K_020)
            add_test(NAME m68040-fpsp
                     COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/fpsp.py"
                             $<TARGET_FILE:m68k-fpsp> --as "${M68K_AS}"
                             --out "${CMAKE_CURRENT_BINARY_DIR}/fpsp")
            set_tests_properties(m68040-fpsp PROPERTIES
                LABELS "fast;oracle" SKIP_RETURN_CODE 77 PROCESSORS 4)
        endif()
    endif()
    # The MPP viewer's routines on the Atari ST: skipped until
    # scripts/fetch-mpp.sh has fetched them.
    if(Python3_FOUND AND M68K_AS AND M68K_ATARI_ST AND TARGET emu-host)
        set(_mpp_jit "")
        if(EMU_JIT)
            set(_mpp_jit --jit)
        endif()
        add_test(NAME atari-st-colours-in-line
                 COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/mpp.py"
                         $<TARGET_FILE:emu-host> --as ${M68K_AS} ${_mpp_jit})
        set_tests_properties(atari-st-colours-in-line PROPERTIES
            LABELS "fast;oracle" SKIP_RETURN_CODE 77)
    endif()
    if(Python3_FOUND AND M68K_GCC AND TARGET emu-host)
        add_test(NAME m68k-compiled-c
                 COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/cdiff.py"
                         $<TARGET_FILE:emu-host> --cc ${M68K_GCC} --rounds 8)
        set_tests_properties(m68k-compiled-c PROPERTIES LABELS fast)
        if(M68K_020)
            foreach(_part 68020 68030 68040)
                add_test(NAME m${_part}-compiled-c
                         COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/cdiff.py"
                                 $<TARGET_FILE:emu-host> --cc ${M68K_GCC} --rounds 8
                                 --cpu ${_part} --seed ${_part})
                set_tests_properties(m${_part}-compiled-c PROPERTIES LABELS fast)
            endforeach()
        endif()
        if(EMU_JIT)
            add_test(NAME m68k-compiled-c-jit
                     COMMAND ${Python3_EXECUTABLE} "${_m68k_check}/cdiff.py"
                             $<TARGET_FILE:emu-host> --cc ${M68K_GCC} --rounds 8
                             --seed 101 --emu-args=--jit)
            set_tests_properties(m68k-compiled-c-jit PROPERTIES LABELS fast)
        endif()
    endif()
    # The Atari ST under EmuTOS: from the reset vector to a program in the
    # AUTO folder of a disk, whose own checks and whose file on that disk
    # are read here. Skipped, and said to be, without the ROM, which
    # scripts/fetch-emutos.sh fetches.
    if(TARGET guest-atarist-autotest AND TARGET emu-host)
        foreach(_m 256k:st 192k:st 256k:ste 256k:st,fpu)
            string(REPLACE ":" ";" _p "${_m}")
            list(GET _p 0 _rom)
            list(GET _p 1 _machine)
            string(REPLACE "," "-" _model "${_machine}")
            string(REPLACE "k" "" _kb "${_rom}")
            add_test(NAME atari-st-emutos-${_rom}-${_model}
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/tests/guest/atarist/boot-emutos.py"
                             $<TARGET_FILE:emu-host>
                             "${CMAKE_SOURCE_DIR}/build/emutos/emutos-${_rom}-1.4/etos${_kb}us.img"
                             "${CMAKE_BINARY_DIR}/guest/atarist-autotest.prg"
                             --machine model=${_machine})
            set_tests_properties(atari-st-emutos-${_rom}-${_model} PROPERTIES
                LABELS fast SKIP_RETURN_CODE 77)
            if(EMU_JIT)
                add_test(NAME atari-st-emutos-${_rom}-${_model}-jit
                         COMMAND ${Python3_EXECUTABLE}
                                 "${CMAKE_SOURCE_DIR}/tests/guest/atarist/boot-emutos.py"
                                 $<TARGET_FILE:emu-host>
                                 "${CMAKE_SOURCE_DIR}/build/emutos/emutos-${_rom}-1.4/etos${_kb}us.img"
                                 "${CMAKE_BINARY_DIR}/guest/atarist-autotest.prg"
                                 --machine model=${_machine} --jit)
                set_tests_properties(atari-st-emutos-${_rom}-${_model}-jit PROPERTIES
                    LABELS fast SKIP_RETURN_CODE 77)
            endif()
        endforeach()
        # An Atari TT, with a hard disk beside the floppy.
        if(M68K_020)
            foreach(_m "colour" "mono,port=modem2")
                string(REGEX REPLACE ",.*=" "-" _n "${_m}")
                add_test(NAME atari-tt-emutos-${_n}
                         COMMAND ${Python3_EXECUTABLE}
                                 "${CMAKE_SOURCE_DIR}/tests/guest/atarist/boot-emutos.py"
                                 $<TARGET_FILE:emu-host>
                                 "${CMAKE_SOURCE_DIR}/build/emutos/emutos-512k-1.4/etos512us.img"
                                 "${CMAKE_BINARY_DIR}/guest/atarist-autotest.prg"
                                 --tt --machine monitor=${_m})
                set_tests_properties(atari-tt-emutos-${_n} PROPERTIES
                    LABELS fast SKIP_RETURN_CODE 77)
            endforeach()
        endif()
        # An Atari Falcon, by each monitor and with its disk on each cable: the
        # same program, and one that goes through XBIOS for what is its own.
        if(M68K_020)
            foreach(_m "vga" "colour" "mono" "vga,disk=scsi")
                string(REGEX REPLACE ",.*=" "-" _n "${_m}")
                foreach(_p autotest falcon)
                    add_test(NAME atari-falcon-emutos-${_n}-${_p}
                             COMMAND ${Python3_EXECUTABLE}
                                     "${CMAKE_SOURCE_DIR}/tests/guest/atarist/boot-emutos.py"
                                     $<TARGET_FILE:emu-host>
                                     "${CMAKE_SOURCE_DIR}/build/emutos/emutos-512k-1.4/etos512us.img"
                                     "${CMAKE_BINARY_DIR}/guest/atarist-${_p}.prg"
                                     --falcon --machine monitor=${_m})
                    set_tests_properties(atari-falcon-emutos-${_n}-${_p} PROPERTIES
                        LABELS fast SKIP_RETURN_CODE 77)
                endforeach()
            endforeach()
        endif()
        # And with that disk in the files that are not written on.
        foreach(_d msa stx "msa,left" "stx,left" "stx,nowhere")
            string(REPLACE "," "-" _n "${_d}")
            add_test(NAME atari-st-disk-${_n}
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/tests/guest/atarist/boot-emutos.py"
                             $<TARGET_FILE:emu-host>
                             "${CMAKE_SOURCE_DIR}/build/emutos/emutos-256k-1.4/etos256us.img"
                             "${CMAKE_BINARY_DIR}/guest/atarist-autotest.prg"
                             --disk=${_d})
            set_tests_properties(atari-st-disk-${_n} PROPERTIES
                LABELS fast SKIP_RETURN_CODE 77)
        endforeach()
    endif()
    # An Amiga: a ROM of this project's own, that asks the machine what the
    # manual says of it, and EmuTOS's, used by its mouse and its keyboard.
    # Both on both backends.
    set(_no_jit "")
    if(NOT EMU_JIT)
        set(_no_jit --no-jit)
    endif()
    if(TARGET guest-amiga-romtest AND TARGET emu-host AND Python3_FOUND)
        # A 1000 has no memory beside its chips' unless it is given some.
        set(_later "")
        if(M68K_020)
            set(_later 1200 3000 4000 4000/040)
        endif()
        foreach(_m 500 500+ 600 1000,slow=512 2000 ${_later})
            string(REGEX REPLACE ",.*" "" _n "${_m}")
            string(REPLACE "/" "-" _n "${_n}")
            add_test(NAME amiga-rom-${_n}
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/tests/guest/amiga/romtest.py"
                             $<TARGET_FILE:emu-host>
                             "${CMAKE_BINARY_DIR}/guest/amiga-romtest.rom"
                             ${_m} ${_no_jit})
            set_tests_properties(amiga-rom-${_n} PROPERTIES LABELS fast)
        endforeach()
    endif()
    # The ROM of ours that starts a Linux (docs/linux.md).
    if(TARGET guest-amiga-linux AND TARGET emu-host AND Python3_FOUND)
        add_test(NAME amiga-linux-rom
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tests/guest/amiga/linux-rom.py"
                         $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/amiga-linux.rom"
                         "${CMAKE_BINARY_DIR}/guest/amiga-bootinfo.elf" ${_no_jit})
        set_tests_properties(amiga-linux-rom PROPERTIES LABELS fast)
    endif()
    if(M68K_AMIGA AND TARGET emu-host AND Python3_FOUND)
        set(_em_models 500 600)
        if(M68K_020)
            list(APPEND _em_models 1200 3000 4000 4000/040)
        endif()
        foreach(_m ${_em_models})
            set(_prg "") # where EmuTOS knows the hard disk's port
            if(_m MATCHES "600|1200" AND TARGET guest-atarist-copyfile)
                set(_prg "${CMAKE_BINARY_DIR}/guest/atarist-copyfile.prg")
            endif()
            string(REPLACE "/" "-" _n "${_m}")
            add_test(NAME amiga-emutos-${_n}
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/tests/guest/amiga/boot-emutos.py"
                             $<TARGET_FILE:emu-host>
                             "${CMAKE_SOURCE_DIR}/build/emutos/emutos-amiga-rom-1.4/emutos-amiga.rom"
                             ${_m} ${_prg} ${_no_jit})
            set_tests_properties(amiga-emutos-${_n} PROPERTIES
                LABELS fast SKIP_RETURN_CODE 77)
        endforeach()
        if(M68K_020) # and Commodore's own, for whoever has them
            add_test(NAME amiga-kickstarts
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/tests/guest/amiga/boot-kickstart.py"
                             $<TARGET_FILE:emu-host> "${M68K_KICKSTARTS}" ${_no_jit})
            add_test(NAME amiga-workbenches
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/tests/guest/amiga/workbench.py"
                             $<TARGET_FILE:emu-host> "${M68K_KICKSTARTS}"
                             "${M68K_WORKBENCHES}" ${_no_jit})
            set_tests_properties(amiga-kickstarts amiga-workbenches PROPERTIES
                SKIP_RETURN_CODE 77 PROCESSORS 8)
        endif()
    endif()
    # What --floppy makes of a directory.
    if(M68K_ATARI_ST AND TARGET emu-host AND Python3_FOUND)
        add_test(NAME atari-st-disk-directory
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tests/guest/atarist/disk-directory.py"
                         $<TARGET_FILE:emu-host>)
        set_tests_properties(atari-st-disk-directory PROPERTIES LABELS fast)
    endif()
    # A TT's largest picture, in a file and in a window.
    if(M68K_ATARI_ST AND M68K_020 AND TARGET emu-host AND Python3_FOUND)
        add_test(NAME atari-tt-high-resolution
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tests/guest/atarist/high-resolution.py"
                         $<TARGET_FILE:emu-host> $<$<BOOL:${EMU_SDL}>:--window>
                 COMMAND_EXPAND_LISTS)
        set_tests_properties(atari-tt-high-resolution PROPERTIES LABELS fast)
    endif()
    # A window that can be left: Ctrl-C, SIGTERM and its close button.
    if(EMU_SDL AND M68K_ATARI_ST AND TARGET emu-host AND Python3_FOUND)
        add_test(NAME window-ends
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tests/guest/atarist/window-ends.py"
                         $<TARGET_FILE:emu-host>)
        set_tests_properties(window-ends PROPERTIES LABELS fast)
        # Its corner, which says when a floppy drive is at work.
        add_test(NAME window-drive-lights
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tests/guest/atarist/drive-lights.py"
                         $<TARGET_FILE:emu-host>)
    endif()
endif()

# --timer-hz divides the guest's clock. It was parsed and read by nothing
# from 4d69448 on, so these ask CoreMark's own tick count: nonzero on the
# wall clock, 0 with the clock in seconds for a run this short.
if(TARGET guest-coremark AND EMU_GUEST_ARCH_RV32)
    add_test(NAME guest-timer-hz-wall
             COMMAND emu-host "${CMAKE_BINARY_DIR}/guest/coremark.bin")
    set_tests_properties(guest-timer-hz-wall PROPERTIES
        LABELS fast PASS_REGULAR_EXPRESSION "Total ticks +: [1-9]")
    add_test(NAME guest-timer-hz-divided
             COMMAND emu-host --timer-hz 1000000
                     "${CMAKE_BINARY_DIR}/guest/coremark.bin")
    set_tests_properties(guest-timer-hz-divided PROPERTIES
        LABELS fast PASS_REGULAR_EXPRESSION "Total ticks +: 0[^0-9]")
endif()

# AES and SHA-256 against their FIPS vectors, and Dhrystone, the same
# two ways. Dhrystone prints no verdict of its own, so its test is the
# last line it prints -- which a run that stopped early never reaches.
foreach(_g crypto:failures\ 0x00000000 dhrystone:Dhrystones\ per\ Second)
    string(REPLACE ":" ";" _p "${_g}")
    list(GET _p 0 _name)
    list(GET _p 1 _want)
    if(TARGET guest-armv7m-${_name})
        add_test(NAME guest-armv7m-${_name}
                 COMMAND emu-host --frontend armv7m --max-insn 400000000
                         "${CMAKE_BINARY_DIR}/guest/armv7m-${_name}.bin")
        set_tests_properties(guest-armv7m-${_name} PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "${_want}")
        if(EMU_JIT)
            add_test(NAME guest-armv7m-${_name}-jit
                     COMMAND emu-host --frontend armv7m --jit --max-insn 400000000
                             "${CMAKE_BINARY_DIR}/guest/armv7m-${_name}.bin")
            set_tests_properties(guest-armv7m-${_name}-jit PROPERTIES
                LABELS fast PASS_REGULAR_EXPRESSION "${_want}")
        endif()
    endif()
endforeach()

target_link_libraries(emu-unit PRIVATE emucore m)
# Each frontend's share of the bus's region table (the root CMakeLists),
# which test_cpu holds it to.
target_compile_definitions(emu-unit PRIVATE
    EMU_REGIONS_RV32=${_regions_rv32} EMU_REGIONS_G4MH=${_regions_g4mh}
    EMU_REGIONS_PPC=${_regions_ppc} EMU_REGIONS_ARMV7M=${_regions_armv7m}
    EMU_REGIONS_M68K=${_regions_m68k} EMU_REGIONS_ARMV8M=${_regions_armv8m}
    EMU_REGIONS_ARMV8M_TZ=${_regions_armv8m_tz}
    EMU_REGIONS_ARMV81M=${_regions_armv81m}
    EMU_REGIONS_ARMV81M_TZ=${_regions_armv81m_tz}
    EMU_REGIONS_ARMV6M=${_regions_armv6m})
target_include_directories(emu-unit PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# -Wundef with the rest, and it earns its place here rather than being
# tidiness: it is the warning that catches a capability macro read
# without including what defines it, which #if silently treats as 0.
# emucore has had it for a while; the platform targets did not, and the
# JIT statistics block in main.c stopped printing entirely the moment an
# unrelated include was removed. Nothing failed and no test could see it.
target_compile_options(emu-unit PRIVATE -Wall -Wextra -Wundef)

add_test(NAME unit COMMAND emu-unit)
set_tests_properties(unit PROPERTIES LABELS fast)

# The guest ISA self-test, run through the host runner. This is the check
# that actually exercises the RV32 interpreter end to end.
#
# `TARGET guest-isatest` alone is not the right condition and used to be:
# the guest images are built whenever the RISC-V toolchain is present,
# which is independent of which frontends were compiled in. So a
# PowerPC-only build declared this test, handed an RV32 image to an
# emulator that decodes VLE, and -- with no instruction cap -- ran until
# something killed it. The image existing and the emulator being able to
# run it are two different questions.
#
# The probes (tests/arch-test/probes): one bare-metal program each, run on
# the emulator and on whichever reference models it names and are
# installed -- Sail from scripts/run-arch-test.sh, Spike from
# scripts/fetch-spike.sh -- with the registers compared by
# scripts/run-probe.py. They hold what the architecture suite has no
# directory for. **Skipped, not passed, when no model is present**: a
# probe with nothing to compare against has said nothing, and a green
# tick would read as if it had.
# emu_crypto.c's SM4 affine tables against their derivation from the
# definitions (scripts/sm4-affine.py): x86-64's lowering of EMU_IR_SM4SB
# reads them, and test_ir checks that lowering only on a CPU with AES-NI
# and SSSE3, so the tables are held here on every host.
# build-matrix.sh's table is one single-quoted string, and an apostrophe
# in a row's description ends it: the rest ran as shell and every row
# after it vanished -- twice in one round (host-evict's "stubs' first",
# then host-nozk's "JIT's"). --list must print the table's last row.
add_test(NAME build-matrix-table
         COMMAND sh ${CMAKE_SOURCE_DIR}/scripts/build-matrix.sh --list)
set_tests_properties(build-matrix-table PROPERTIES
    LABELS fast PASS_REGULAR_EXPRESSION "f746-v +stm32f746")

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_FOUND)
    add_test(NAME sm4-affine
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_SOURCE_DIR}/scripts/sm4-affine.py --check)
    set_tests_properties(sm4-affine PROPERTIES LABELS "fast")
    # Every console format's widest output fits the console's buffer:
    # vsnprintf cuts the rest, its last newline with it.
    add_test(NAME console-width
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_SOURCE_DIR}/scripts/check-console-width.py)
    set_tests_properties(console-width PROPERTIES LABELS "fast"
        PASS_REGULAR_EXPRESSION ", 0 over [0-9]+")
endif()

#
# Not without PMP: a probe that enters S-mode programs a PMP entry first,
# because both models deny S-mode everything without one.
if(EMU_GUEST_ARCH_RV32 AND RV32_EXT_PMP AND TARGET emu-host)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_FOUND)
        file(GLOB _probes "${CMAKE_SOURCE_DIR}/tests/arch-test/probes/*.S")
        # A probe of instructions the build leaves out says nothing.
        if(NOT RV32_EXT_ZK)
            list(FILTER _probes EXCLUDE REGEX "kcrypto\\.S$")
        endif()
        if(NOT RV32_EXT_ZKR)
            list(FILTER _probes EXCLUDE REGEX "zkr\\.S$")
        endif()
        if(NOT RV32_EXT_ZVE32X)
            list(FILTER _probes EXCLUDE REGEX "/vec-[a-z0-9-]+\\.S$")
        endif()
        if(NOT RV32_EXT_D)
            list(FILTER _probes EXCLUDE REGEX
                 "/(fmanv|fp-words|fsdirty|misaligned|pmpstraddle)\\.S$")
        endif()
        if(NOT RV32_MISALIGNED)
            list(FILTER _probes EXCLUDE REGEX "/misaligned\\.S$")
        endif()
        if(NOT RV32_EXT_F OR NOT RV32_EXT_SDTRIG)
            list(FILTER _probes EXCLUDE REGEX "/warl\\.S$")
        endif()
        if(NOT RV32_EXT_SDTRIG)
            list(FILTER _probes EXCLUDE REGEX
                 "/(sdtrig[a-z0-9-]*|sstvala)\\.S$")
        endif()
        if(NOT RV32_EXT_ZVE32F)
            list(FILTER _probes EXCLUDE REGEX "/vec-fp[a-z0-9-]*\\.S$")
        endif()
        if(NOT RV32_EXT_ZVE64X)
            list(FILTER _probes EXCLUDE REGEX "/vec-e64[a-z0-9-]*\\.S$")
        endif()
        if(NOT RV32_EXT_ZVE64D)
            list(FILTER _probes EXCLUDE REGEX "/vec-fp-e64\\.S$")
        endif()
        # The others are Zve32x's and Zve32f's; past those, Spike is told
        # what this build has.
        set(_vector "")
        if(RV32_EXT_ZVE64X)
            set(_vector --vector ${RV32_VECTOR_LEVEL})
        endif()
        foreach(_p IN LISTS _probes)
            get_filename_component(_n "${_p}" NAME_WE)
            add_test(NAME probe-${_n}
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/scripts/run-probe.py"
                             --emu $<TARGET_FILE:emu-host> ${_vector} "${_p}")
            set_tests_properties(probe-${_n} PROPERTIES
                LABELS "fast;probe" SKIP_RETURN_CODE 77)
            if(EMU_JIT)
                add_test(NAME probe-${_n}-jit
                         COMMAND ${Python3_EXECUTABLE}
                                 "${CMAKE_SOURCE_DIR}/scripts/run-probe.py"
                                 --emu $<TARGET_FILE:emu-host> --emu-arg=--jit
                                 ${_vector} "${_p}")
                set_tests_properties(probe-${_n}-jit PROPERTIES
                    LABELS "fast;probe" SKIP_RETURN_CODE 77)
            endif()
        endforeach()
    endif()
endif()

#
# The test finisher, which a powered-off Linux run ends through: a pass,
# a failure with its code, and a reset. Each must stop the run before
# the guest's next line, which says FAIL -- so that line is a failure
# pattern, and the pass pattern only asks for the stop after the
# guest's first line. Requiring the two to be *adjacent* said the same
# thing until the trace build printed every instruction in between.
#
if(TARGET guest-finisher-pass AND EMU_GUEST_ARCH_RV32)
    # A trace build traces the first 64 instructions, and this guest's
    # line is inside them, split a byte per trace line. No trace here.
    set(_notrace "")
    if(EMU_ENABLE_TRACE)
        set(_notrace --trace-count 0)
    endif()
    foreach(_f "pass:FINISHER-WRITE.*emu-result exit=0 exited=1"
               "fail:FINISHER-WRITE.*emu-result exit=7 exited=1"
               "reset:FINISHER-WRITE.*emu: core 0 stopped: system reset by test finisher")
        string(FIND "${_f}" ":" _at)
        string(SUBSTRING "${_f}" 0 ${_at} _name)
        math(EXPR _at "${_at} + 1")
        string(SUBSTRING "${_f}" ${_at} -1 _want)
        add_test(NAME guest-finisher-${_name}
                 COMMAND emu-host ${_notrace} --max-insn 1000000
                         "${CMAKE_BINARY_DIR}/guest/finisher-${_name}.bin")
        set_tests_properties(guest-finisher-${_name} PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "${_want}"
            FAIL_REGULAR_EXPRESSION "still running")
    endforeach()
endif()

if(TARGET guest-isatest AND EMU_GUEST_ARCH_RV32)
    #
    # The PASS line, not just the exit status. The status is the failure
    # count, so zero is also what a guest that ran *nothing* returns --
    # which is not hypothetical: the PowerPC case below passed for three
    # commits while its guest stopped after 212 instructions.
    add_test(NAME guest-isatest
             COMMAND emu-host "${CMAKE_BINARY_DIR}/guest/isatest.bin")
    set_tests_properties(guest-isatest PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "PASS")

    # A virtio queue, driven to completion by guest code.
    #
    # **This is the only test that proves an interrupt reaches a guest.**
    # Everything else about virtio can be checked by reading registers,
    # and registers read correctly in exactly the state where the
    # interesting part is broken -- a device that never signals, or
    # signals at a privilege the guest is not running at, is
    # indistinguishable from one that works until something waits for it.
    #
    # Asserting VIRTIOTEST-PASS rather than the exit status, because the
    # status is a failure count and zero is also what a guest that ran
    # nothing returns.
    #
    if(EMU_VIRTIO)
        add_test(NAME guest-virtiotest
                 COMMAND emu-host --virtio-console --ram 0x400000
                         "${CMAKE_BINARY_DIR}/guest/virtiotest.bin")
        set_tests_properties(guest-virtiotest PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "VIRTIOTEST-PASS")

        # A guest that is a USB device, and a PC that asks it everything over
        # USB/IP, at both speeds: scripts/vusb-check.py starts the runner, on a
        # port that nobody has. Translated only where there is a translator:
        # the runner of an -DEMU_JIT=OFF build refuses --jit.
        set(_usb_backends interp)
        if(EMU_JIT)
            list(APPEND _usb_backends jit)
        endif()
        foreach(_usb_as IN LISTS _usb_backends)
            foreach(_usb_at high full)
                set(_usb_args)
                if(_usb_at STREQUAL "full")
                    list(APPEND _usb_args --full)
                endif()
                if(_usb_as STREQUAL "jit")
                    list(APPEND _usb_args --jit)
                    set(_usb_name guest-vusb-${_usb_at}-jit)
                else()
                    set(_usb_name guest-vusb-${_usb_at})
                endif()
                add_test(NAME ${_usb_name}
                         COMMAND "${CMAKE_SOURCE_DIR}/scripts/vusb-check.py" run
                                 $<TARGET_FILE:emu-host>
                                 "${CMAKE_BINARY_DIR}/guest/vusb.bin"
                                 ${_usb_args})
                set_tests_properties(${_usb_name} PROPERTIES
                    LABELS fast TIMEOUT 120
                    PASS_REGULAR_EXPRESSION "vusb-check: 58 of 58")
            endforeach()
        endforeach()

        # The same, against a disk.
        #
        # Worth its own test rather than folding into the one above,
        # because the two reach the device by different routes: the
        # console's queue is fed by the *host* and completes when the
        # emulator has somewhere to put the bytes, while the block
        # device's is fed by the guest and completes only when a backend
        # has read a file. A console that works says nothing about
        # whether a request ever reaches storage.
        #
        # The image is generated here, and its first sector is the
        # string the guest compares against -- so the test asserts
        # *content*, not merely that a completion arrived. A device that
        # signalled and filled nothing would pass every other check in
        # the guest.
        string(REPEAT "-" 492 _virtio_disk_pad)
        file(WRITE "${CMAKE_BINARY_DIR}/guest/disk.img"
             "VIRTIO-DISK-SECTOR-0${_virtio_disk_pad}")
        unset(_virtio_disk_pad)

        add_test(NAME guest-virtiotest-blk
                 COMMAND emu-host --disk
                         "${CMAKE_BINARY_DIR}/guest/disk.img"
                         --ram 0x400000
                         "${CMAKE_BINARY_DIR}/guest/virtiotest.bin")
        set_tests_properties(guest-virtiotest-blk PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "VIRTIOTEST-PASS")

        # And against a network interface.
        #
        # The loopback backend, which is why it can be a test at all: a
        # tap needs a device node, a persistent interface and an address
        # on it, none of which a suite can assume. What this covers that
        # the other two do not is **two queues at once** -- a frame is
        # transmitted on queue 1 and arrives on queue 0, and the receive
        # buffer has to be posted before the transmit or there is
        # nowhere for it to land.
        #
        # It asserts the frame's *bytes*, not the interrupt. The
        # interrupt is raised by the transmit completing, so a device
        # that delivered nothing to the guest still takes one -- checked
        # by breaking it, and "net interrupt taken" passed while the
        # three checks about the frame failed.
        add_test(NAME guest-virtiotest-net
                 COMMAND emu-host --net loop --ram 0x400000
                         "${CMAKE_BINARY_DIR}/guest/virtiotest.bin")
        set_tests_properties(guest-virtiotest-net PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "VIRTIOTEST-PASS")
    endif()

    # The same self-test through the JIT.
    #
    # This is the check the Thumb-2 backend can never have: every JIT bug
    # this project has found needed a board, a flash cycle and a UART, and
    # three of them were live for months first. On a host with a JIT
    # backend, translated code is covered by `ctest -L fast`.
    if(EMU_JIT)
        add_test(NAME guest-isatest-jit
                 COMMAND emu-host --jit
                         "${CMAKE_BINARY_DIR}/guest/isatest.bin")
        set_tests_properties(guest-isatest-jit PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "PASS")
    endif()

    #
    # A translated block running in S-mode, under Sv32 and with a PMP
    # entry armed -- which nothing else here covers.
    #
    # isatest used to exercise Sv32 and PMP on the interpreter only: it
    # arms a PMP entry early, and `blocked` pointed at fetch_guard. It
    # points at Sdtrig alone now, and isatest --jit interprets 436 of
    # 45,799 instructions -- its jit-ctx-* checks depend on that. This
    # guest is still the one that runs a memory-bound kernel below
    # M-mode, which is the configuration every operating system uses
    # and the one the inlined memory path declines.
    #
    # It asserts SV32BENCH-END, the line only a completed run prints --
    # not the absence of a failure. A trap in S-mode prints
    # SV32BENCH-TRAP with its cause and returns 1, and the first version
    # of this guest needed exactly that: it read `minstret`, which is
    # illegal below M-mode, and printed both markers with no kernel
    # between them.
    add_test(NAME guest-sv32bench
             COMMAND emu-host --ram 0x800000
                     "${CMAKE_BINARY_DIR}/guest/sv32bench-paged.bin")
    set_tests_properties(guest-sv32bench PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "SV32BENCH-END")

    if(EMU_JIT)
        add_test(NAME guest-sv32bench-jit
                 COMMAND emu-host --jit --ram 0x800000
                         "${CMAKE_BINARY_DIR}/guest/sv32bench-paged.bin")
        set_tests_properties(guest-sv32bench-jit PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "SV32BENCH-END")
    endif()

    if(TARGET guest-remap AND EMU_JIT AND Python3_FOUND)
        add_test(NAME guest-remap-both
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tests/guest/same-on-both-backends.py"
                         $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/remap.bin" REMAP-OK)
        set_tests_properties(guest-remap-both PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
    endif()
endif()

#
# TinyCrypt: AES-128 and SHA-256 against their published vectors.
#
# **A different question from isatest.** That one checks the instructions
# an ISA test thought to write; this runs a real library that was not
# written with an emulator in mind, and checks the answer against FIPS
# rather than against itself. Crypto fails catastrophically -- one wrong
# bit in a rotation changes every byte after it -- so the vectors are a
# far stronger assertion than a checksum.
#
# It is also the only guest here that executes rotations at all, which is
# what the Zbb lowerings need in order to be measurable.
#
# CRYPTO-END rather than a failure count, for the reason the PowerPC test
# above records: an exit status of zero is also what a guest that ran
# nothing returns.
if(TARGET guest-crypto AND EMU_GUEST_ARCH_RV32)
    add_test(NAME guest-crypto
             COMMAND emu-host "${CMAKE_BINARY_DIR}/guest/crypto.bin")
    set_tests_properties(guest-crypto PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "failures 0x00000000")

    if(EMU_JIT)
        add_test(NAME guest-crypto-jit
                 COMMAND emu-host --jit
                         "${CMAKE_BINARY_DIR}/guest/crypto.bin")
        set_tests_properties(guest-crypto-jit PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "failures 0x00000000")
    endif()
endif()

# The framebuffer, from the guest's side.
#
# The unit test drives the device's ops table directly; this goes through
# the bus at the addresses a real guest uses, with pixels written as
# ordinary stores. "The device works" and "the device is reachable" are
# different claims, and this tree has been caught by the gap between them
# more than once -- a capability nothing exercises is not a capability.
#
# FBTEST-END rather than a failure count, for the reason recorded above:
# an exit status of zero is also what a guest that ran nothing returns.
if(TARGET guest-fbtest AND EMU_GUEST_ARCH_RV32)
    add_test(NAME guest-fbtest
             COMMAND emu-host "${CMAKE_BINARY_DIR}/guest/fbtest.bin")
    set_tests_properties(guest-fbtest PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "FBTEST-END"
        FAIL_REGULAR_EXPRESSION "FAIL")

    # The same, in a mode that is not the default.
    #
    # --fb only moves the mode the device *starts* in, and everything
    # downstream reads the geometry from the device -- so a build that
    # ignored the option entirely would still pass guest-fbtest above.
    # 800x600 is 61% of 1024x768's pixels and the guest touches every
    # one, which is why this is worth a run: the count it retires says
    # whether the option reached the device.
    add_test(NAME guest-fbtest-800x600
             COMMAND emu-host --fb 800x600
                     "${CMAKE_BINARY_DIR}/guest/fbtest.bin")
    set_tests_properties(guest-fbtest-800x600 PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "FBTEST-END"
        FAIL_REGULAR_EXPRESSION "FAIL")

    # And that a geometry the device does not have is refused rather
    # than started. Accepting it would leave the device reporting a size
    # no mode in its table produces.
    add_test(NAME fb-mode-rejected
             COMMAND emu-host --fb 1280x1024
                     "${CMAKE_BINARY_DIR}/guest/fbtest.bin")
    set_tests_properties(fb-mode-rejected PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "is not a mode this device has")

    # --fb-dump, which is how a run with no window shows its picture.
    # The count is the guest's own -- it presents exactly FBTEST_FRAMES
    # times -- and the geometry the non-default mode, so a dump that saw
    # no presents, or took its size from anywhere but the frame, fails.
    add_test(NAME guest-fbtest-dump
             COMMAND emu-host --fb 800x600
                     --fb-dump "${CMAKE_CURRENT_BINARY_DIR}/fbtest-dump.ppm"
                     "${CMAKE_BINARY_DIR}/guest/fbtest.bin")
    set_tests_properties(guest-fbtest-dump PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION
            "--fb-dump: ${FBTEST_FRAMES} frames presented; the last, 800x600")

    # A driver that never asks: the device shows the pixels by itself, --keys
    # counts by the frames it has shown, and the picture written is as it was
    # at the end.
    add_test(NAME guest-fbscan
             COMMAND emu-host --fb 640x480x32@50 --keys 20:a,40:click
                     --fb-dump "${CMAKE_CURRENT_BINARY_DIR}/fbscan.ppm"
                     "${CMAKE_BINARY_DIR}/guest/fbscan.bin")
    set_tests_properties(guest-fbscan PROPERTIES
        LABELS fast
        FIXTURES_SETUP fbscan-picture
        PASS_REGULAR_EXPRESSION "FBSCAN-PASS"
        FAIL_REGULAR_EXPRESSION "FAIL")
    add_test(NAME guest-fbscan-picture
             COMMAND "${Python3_EXECUTABLE}"
                     "${CMAKE_SOURCE_DIR}/tests/guest/ppm-has.py"
                     "${CMAKE_CURRENT_BINARY_DIR}/fbscan.ppm" 640x480
                     0,0=123456 1,0=404040 639,239=404040 0,240=ff0000
                     199,479=ff0000 200,240=00ff00 399,479=00ff00
                     400,240=0000ff 639,479=0000ff)
    set_tests_properties(guest-fbscan-picture PROPERTIES
        LABELS fast
        FIXTURES_REQUIRED fbscan-picture
        PASS_REGULAR_EXPRESSION "9 pixels are as they should be")

    # What --fb refuses, and says why: bits it has not, a size it has only in
    # eight of them, none a second, more than it can, and half of one.
    foreach(bad 640x480x16 320x200x32 640x480@0 640x480@241 640x480x32@ 640)
        string(MAKE_C_IDENTIFIER "${bad}" name)
        add_test(NAME fb-refused-${name}
                 COMMAND emu-host --fb ${bad}
                         "${CMAKE_BINARY_DIR}/guest/fbscan.bin")
        set_tests_properties(fb-refused-${name} PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "emu: --fb is WxH"
            FAIL_REGULAR_EXPRESSION "FBSCAN")
    endforeach()
    add_test(NAME keys-refused
             COMMAND emu-host --keys 20:nokey
                     "${CMAKE_BINARY_DIR}/guest/fbscan.bin")
    set_tests_properties(keys-refused PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "emu: --keys is FRAME:WHAT"
        FAIL_REGULAR_EXPRESSION "FBSCAN")

    if(EMU_JIT)
        add_test(NAME guest-fbtest-jit
                 COMMAND emu-host --jit
                         "${CMAKE_BINARY_DIR}/guest/fbtest.bin")
        set_tests_properties(guest-fbtest-jit PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "FBTEST-END"
            FAIL_REGULAR_EXPRESSION "FAIL")
    endif()
endif()

# The A extension.
#
# Two different questions, and they need two different assertions.
#
# **Correctness cannot guard the lowering.** Both backends call the same
# rv_hart_amo, so an atomic that stops being translated still computes the
# right answer -- it just ends the block and interprets. Measured, not
# argued: with the lowering removed this guest still reports
# `failures 0x00000000`, and only the `declined` counter moves, from 1 to
# 6017. A test that checked the answers alone would have passed against
# the very regression it was written for -- which is this project's
# most-repeated mistake.
#
# So the JIT run is checked twice: once for the answers, once for the
# coverage. The bound comes from the guest's own design rather than from
# a number the implementation produced -- it issues 3 * ATOMIC_ROUNDS
# atomics, so a translator that declined them again cannot come in under
# a thousand. The 1 that remains is the ecall the guest exits through,
# which the translator declines deliberately.
if(TARGET guest-atomics AND EMU_GUEST_ARCH_RV32)
    add_test(NAME guest-atomics
             COMMAND emu-host "${CMAKE_BINARY_DIR}/guest/atomics.bin")
    set_tests_properties(guest-atomics PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "failures 0x00000000")

    if(EMU_JIT)
        add_test(NAME guest-atomics-jit
                 COMMAND emu-host --jit
                         "${CMAKE_BINARY_DIR}/guest/atomics.bin")
        set_tests_properties(guest-atomics-jit PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "failures 0x00000000")

        add_test(NAME guest-atomics-jit-lowered
                 COMMAND emu-host --jit
                         "${CMAKE_BINARY_DIR}/guest/atomics.bin")
        set_tests_properties(guest-atomics-jit-lowered PROPERTIES
            LABELS fast
            # The stats line gained a `(cached N)` between the count and
            # `overflow` when the negative cache was added. The bound is
            # what this test is about -- three digits, i.e. the AMOs are
            # being lowered rather than declined -- so it is the shape
            # around it that had to move, not the assertion.
            PASS_REGULAR_EXPRESSION
                "declined [0-9][0-9]?[0-9]? \\(cached [0-9]+\\) overflow")
    endif()
endif()

#
# Two Cortex-Ms (docs/frontend/armv7m.md, "Two cores"), on each of the six
# there are: in turns at slices down to an instruction and, where the build
# has them, as threads; and work shared out, whose sum is the RV32 guest's.
#
if(ARMV7M_CORE_COUNT GREATER 1)
    function(add_arm_smp_test fe image sfx checks)
        string(REPLACE "-tz" "" _arch "${fe}")
        add_test(NAME guest-${fe}-smp${sfx}
                 COMMAND emu-host --frontend ${fe} --cores 2 ${ARGN}
                         --max-insn 1500000000
                         "${CMAKE_BINARY_DIR}/guest/${_arch}-${image}.bin")
        set_tests_properties(guest-${fe}-smp${sfx} PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION
                "ARM-SMP-END checks=${checks} fails=00000000"
            FAIL_REGULAR_EXPRESSION "FAIL;capped=1")
    endfunction()
    function(add_arm_smpwork_test fe sfx)
        string(REPLACE "-tz" "" _arch "${fe}")
        add_test(NAME guest-${fe}-smpwork${sfx}
                 COMMAND emu-host --frontend ${fe} --cores 2 ${ARGN}
                         --max-insn 1500000000
                         "${CMAKE_BINARY_DIR}/guest/${_arch}-smpwork.bin")
        set_tests_properties(guest-${fe}-smpwork${sfx} PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION
                "SMPWORK harts=2 jobs=240 sum=6de094fb .*SMPWORK-END"
            FAIL_REGULAR_EXPRESSION "capped=1")
    endfunction()
    # One of the two resets the system, and the other has stopped with it.
    function(add_arm_again_test fe sfx)
        string(REPLACE "-tz" "" _arch "${fe}")
        add_test(NAME guest-${fe}-again-smp${sfx}
                 COMMAND emu-host --frontend ${fe} --cores 2 ${ARGN}
                         --max-insn 20000000
                         "${CMAKE_BINARY_DIR}/guest/${_arch}-again-smp.bin")
        set_tests_properties(guest-${fe}-again-smp${sfx} PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "AGAIN-OK 5 starts"
            FAIL_REGULAR_EXPRESSION "AGAIN-BAD;capped=1")
    endfunction()
    foreach(_fe armv7m armv8m armv8m_tz armv81m armv81m_tz armv6m)
        string(TOUPPER "EMU_GUEST_ARCH_${_fe}" _on)
        string(REPLACE "_tz" "" _arch "${_fe}")
        string(REPLACE "_" "-" _fe "${_fe}")
        if(NOT ${_on} OR NOT TARGET guest-${_arch}-smp)
            continue()
        endif()
        set(_n 0000001e)
        if(_fe STREQUAL "armv6m")
            set(_n 00000016) # it has no exclusives
        endif()
        add_arm_smp_test(${_fe} smp "" ${_n})
        add_arm_smp_test(${_fe} smp-short -q1 ${_n} --serial --quantum 1)
        add_arm_again_test(${_fe} "")
        add_arm_again_test(${_fe} -q1 --serial --quantum 1)
        if(EMU_JIT)
            add_arm_again_test(${_fe} -jit --jit)
            add_arm_smp_test(${_fe} smp -jit ${_n} --jit)
            add_arm_smp_test(${_fe} smp-short -q1-jit ${_n} --jit --serial
                             --quantum 1)
            add_arm_smp_test(${_fe} smp -q64-jit ${_n} --jit --serial
                             --quantum 64)
        endif()
        if(EMU_OS_SMP)
            add_arm_smp_test(${_fe} smp-long -long ${_n})
            if(EMU_JIT)
                add_arm_smp_test(${_fe} smp-long -long-jit ${_n} --jit)
            endif()
        endif()
        if(SMPWORK_JOBS EQUAL 240)
            if(EMU_JIT)
                add_arm_smpwork_test(${_fe} -jit --jit)
            else()
                add_arm_smpwork_test(${_fe} "")
            endif()
        endif()
    endforeach()
endif()

#
# Several harts (docs/frontend/rv32.md, "More than one hart"): the checks
# are counted, and a run that ends any other way has not passed. As threads
# where the build has them and in turns, at quanta down to an instruction;
# one hart finds no other and says so. The guest uses Zacas, PMP and Sv32,
# which some builds leave out.
#
if(TARGET guest-smp AND EMU_GUEST_ARCH_RV32 AND RV32_HART_COUNT GREATER 3 AND
   RV32_EXT_PMP AND RV32_EXT_D)
    function(add_rv32_smp_test sfx harts checks)
        set(_image smp)
        if(sfx STREQUAL "-q1")
            set(_image smp-short)
        elseif(sfx MATCHES "-long")
            set(_image smp-long)
        endif()
        add_test(NAME guest-rv32-smp${sfx}
                 COMMAND emu-host --cores ${harts} ${ARGN} --max-insn 1500000000
                         "${CMAKE_BINARY_DIR}/guest/${_image}.elf")
        set_tests_properties(guest-rv32-smp${sfx} PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION
                "RV-SMP-END harts=0000000${harts} checks=${checks} fails=00000000"
            FAIL_REGULAR_EXPRESSION "FAIL;capped=1")
    endfunction()
    add_rv32_smp_test("" 4 000000a3)
    add_rv32_smp_test(-1 1 00000010)
    add_rv32_smp_test(-2 2 00000041)
    add_rv32_smp_test(-serial 4 000000a3 --serial)
    add_rv32_smp_test(-q1 4 000000a3 --serial --quantum 1)
    add_rv32_smp_test(-q64 4 000000a3 --serial --quantum 64)
    if(EMU_JIT)
        add_rv32_smp_test(-jit 4 000000a3 --jit)
        add_rv32_smp_test(-serial-jit 4 000000a3 --serial --jit)
        add_rv32_smp_test(-q4-jit 4 000000a3 --serial --jit --quantum 4)
        add_rv32_smp_test(-q64-jit 4 000000a3 --serial --jit --quantum 64)
    endif()
    # Where harts are threads, for long enough that they meet: a FENCE left
    # out shows once in 200 meetings interpreted, in four translated.
    if(EMU_OS_SMP)
        add_rv32_smp_test(-long 4 000000a3)
        if(EMU_JIT)
            add_rv32_smp_test(-long-jit 4 000000a3 --jit)
        endif()
    endif()
    # Work shared out: 6de094fb is Python's sum of the same jobs, whoever did
    # them and however many there were.
    if(TARGET guest-smpwork AND SMPWORK_JOBS EQUAL 240)
        function(add_smpwork_test sfx harts)
            add_test(NAME guest-rv32-smpwork${sfx}
                     COMMAND emu-host --cores ${harts} ${ARGN} --max-insn 1500000000
                             "${CMAKE_BINARY_DIR}/guest/smpwork.elf")
            set_tests_properties(guest-rv32-smpwork${sfx} PROPERTIES
                LABELS fast
                PASS_REGULAR_EXPRESSION
                    "SMPWORK harts=${harts} jobs=240 sum=6de094fb .*SMPWORK-END"
                FAIL_REGULAR_EXPRESSION "capped=1")
        endfunction()
        add_smpwork_test(-1 1)
        add_smpwork_test(-4 4)
        if(EMU_JIT)
            add_smpwork_test(-1-jit 1 --jit)
            add_smpwork_test(-2-jit 2 --jit)
            add_smpwork_test(-4-jit 4 --jit)
        endif()
    endif()
    # Asking for more than there are says so, and runs nothing.
    add_test(NAME cores-refused
             COMMAND emu-host --cores 5 "${CMAKE_BINARY_DIR}/guest/smp.elf")
    set_tests_properties(cores-refused PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "--cores 5: rv32 has [1-4] at most in this build")
endif()

# The e200z7 guest, which is the only thing that runs this frontend as a
# program rather than as hand-assembled arrays.
#
# The exit status is the number of failed checks, and 99 means the guest
# took an unexpected trap -- so a decode gap fails this test by name
# rather than by running to the instruction cap. That distinction is the
# whole reason the guest carries a vector table; without one an
# unimplemented encoding vectors to address 0, restarts the program, and
# presents as a hang that no exit status can describe.
#
# Gated on the frontend, not only on the image, for the reason spelled out
# above -- and --load because this guest is *not* execute-in-place: its
# link script puts it at 0x80000000 and it writes to its own image, so the
# runner's default flash window would map it read-only.
#
# PASS_REGULAR_EXPRESSION and not the exit status alone. The status is the
# number of failed checks, so zero means "nothing failed" -- which is also
# what "nothing ran" looks like, and that is exactly what happened when the
# load address moved: the guest stopped after 212 instructions, printed no
# marker, and the test passed for three commits. Requiring the line the
# guest prints when it reaches the end makes running a precondition of
# passing. And a FAIL a precondition of failing: the
# marker is printed whatever the checks found, and with CR's fields in
# the wrong order the guest printed "FAIL cr7 field numbering" and "FAIL
# stmv cr first" above it, and the test passed (2026-11-20).
if(TARGET guest-ppc-isatest AND EMU_GUEST_ARCH_PPC)
    add_test(NAME guest-ppc-isatest
             COMMAND emu-host --frontend ppc --load 0x80000000 --max-insn 200000
                     "${CMAKE_BINARY_DIR}/tests/guest/ppc/isatest.bin")
    set_tests_properties(guest-ppc-isatest PROPERTIES
        LABELS fast
        PASS_REGULAR_EXPRESSION "PPC-ISATEST-END"
        FAIL_REGULAR_EXPRESSION "FAIL")
endif()

#
# The compiled e200z7 guests: classic Book E, as ELF, because that is
# where the image says which of the core's two encodings it is in.
#
# Each expression is something only a completed run prints -- for swt,
# the reset its watchdog makes after its last line, and a reset that
# comes late lets the guest print "still running" first, which is a
# failure pattern below: a first version that allowed anything between
# the two passed against exactly that. For alu that
# includes the *number* of checks, so a run that skipped half of them is
# not a pass, and "ticked", so the decrementer interrupt really did land
# in the middle of it.
#
if(EMU_GUEST_ARCH_PPC)
    foreach(_g "alu:PPC-ALU-END checks=00000044 fails=00000000 ticked"
               "efpu2:PPC-EFPU2-END checks=000009ab fails=00000000"
               "sys:PPC-SYS-END checks=000000b8 fails=00000000"
               "mmu:PPC-MMU-END checks=000000ef fails=00000000"
               "intc:PPC-INTC-END checks=00000031 fails=00000000"
               "swt:PPC-SWT-END checks=0000000f fails=00000000.*emu: core 0 stopped: system reset by SWT_0 timeout"
               "coremark:Correct operation validated"
               "coremark-tlb:Correct operation validated"
               "coremark-tlbmiss:Correct operation validated"
               "crypto:failures 0x00000000"
               "spebench:SPEBENCH-END checks=[0-9a-f]+ fails=00000000"
               "spedsp:SPEDSP-END checks=[0-9a-f]+ fails=00000000"
               "spe2dsp:SPE2DSP-END checks=00003e2f fails=00000000"
               "dhrystone:Dhrystones per Second"
               "whetstone:Single Precision Whetstones")
        string(FIND "${_g}" ":" _at)
        string(SUBSTRING "${_g}" 0 ${_at} _name)
        math(EXPR _at "${_at} + 1")
        string(SUBSTRING "${_g}" ${_at} -1 _want)
        if(TARGET guest-ppc-${_name})
            add_test(NAME guest-ppc-${_name}
                     COMMAND emu-host --max-insn 400000000
                             "${CMAKE_BINARY_DIR}/guest/ppc-${_name}.elf")
            set_tests_properties(guest-ppc-${_name} PROPERTIES
                LABELS fast
                PASS_REGULAR_EXPRESSION "${_want}"
                FAIL_REGULAR_EXPRESSION "still running")
            #
            # And translated. A separate test because it is a separate
            # claim: interpreted, a guest checks the frontend; through
            # --jit it checks the translator.
            #
            if(EMU_JIT)
                add_test(NAME guest-ppc-${_name}-jit
                         COMMAND emu-host --jit --max-insn 400000000
                                 "${CMAKE_BINARY_DIR}/guest/ppc-${_name}.elf")
                set_tests_properties(guest-ppc-${_name}-jit PROPERTIES
                    LABELS fast
                    PASS_REGULAR_EXPRESSION "${_want}"
                    FAIL_REGULAR_EXPRESSION "still running")
            endif()
        endif()
    endforeach()
    #
    # The SPE inline, and not through its helper: spebench's SPE
    # instructions are translated as IR where MSR[SPE] is on, and only
    # the lazy test's SPE-off copy stays in ppc_ir_spe -- 4 translations.
    # A translator that stopped inlining would still pass every check, at
    # twice the time on the F746, so the helper's count is the assertion:
    # 20 or more fails. spedsp the same, for the rest of the SPE.
    #
    if(EMU_JIT AND TARGET guest-ppc-spebench)
        add_test(NAME guest-ppc-spebench-inline
                 COMMAND emu-host --jit --max-insn 400000000
                         "${CMAKE_BINARY_DIR}/guest/ppc-spebench.elf")
        set_tests_properties(guest-ppc-spebench-inline PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "SPEBENCH-END checks=[0-9a-f]+ fails=00000000.*helper +EV:[0-9]+"
            FAIL_REGULAR_EXPRESSION "EV:[2-9][0-9]|EV:[0-9][0-9][0-9]")
    endif()
    if(EMU_JIT AND TARGET guest-ppc-spedsp)
        add_test(NAME guest-ppc-spedsp-inline
                 COMMAND emu-host --jit --max-insn 400000000
                         "${CMAKE_BINARY_DIR}/guest/ppc-spedsp.elf")
        set_tests_properties(guest-ppc-spedsp-inline PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "SPEDSP-END checks=[0-9a-f]+ fails=00000000.*lowered"
            FAIL_REGULAR_EXPRESSION "EV:[2-9][0-9]|EV:[0-9][0-9][0-9]")
    endif()
    #
    # The SoC's timers count the processor clock, so a guest using them
    # must give the same run at any quantum -- a property, because the
    # defect it guards (a timer reprogrammed earlier mid-stretch, noticed
    # only when the stretch ran out) lands wherever the slicing puts it,
    # and a latency window caught it only by luck. See the script.
    #
    find_package(Python3 COMPONENTS Interpreter QUIET)
    foreach(_g intc swt)
        if(TARGET guest-ppc-${_g} AND Python3_EXECUTABLE)
            add_test(NAME guest-ppc-${_g}-quanta
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/tests/guest/same-at-any-quantum.py"
                             $<TARGET_FILE:emu-host>
                             "${CMAKE_BINARY_DIR}/guest/ppc-${_g}.elf"
                             --max-insn 400000000)
            set_tests_properties(guest-ppc-${_g}-quanta PROPERTIES
                LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
            if(EMU_JIT)
                add_test(NAME guest-ppc-${_g}-quanta-jit
                         COMMAND ${Python3_EXECUTABLE}
                                 "${CMAKE_SOURCE_DIR}/tests/guest/same-at-any-quantum.py"
                                 $<TARGET_FILE:emu-host>
                                 "${CMAKE_BINARY_DIR}/guest/ppc-${_g}.elf"
                                 --max-insn 400000000 --jit)
                set_tests_properties(guest-ppc-${_g}-quanta-jit PROPERTIES
                    LABELS fast PASS_REGULAR_EXPRESSION "^PASS retired")
            endif()
        endif()
    endforeach()
    #
    # Whetstone's digest, the same on RV32's F and the e200z7's EFPU2 and
    # on both backends of each -- see compare-digest.py for what four
    # digits can and cannot show.
    #
    if(TARGET guest-ppc-whetstone-digest AND TARGET guest-whetstone-digest AND
       EMU_GUEST_ARCH_RV32 AND EMU_JIT)
        add_test(NAME whetstone-digest-rv32-ppc
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tests/guest/whetstone/compare-digest.py"
                         $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/whetstone-digest.bin"
                         "${CMAKE_BINARY_DIR}/guest/ppc-whetstone-digest.elf")
        set_tests_properties(whetstone-digest-rv32-ppc PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "PASS 4 runs agree")
    endif()
    # And on each Cortex-M with an FPU that is here, all against each other.
    set(_digests "")
    foreach(_fe armv7m armv8m armv81m)
        string(TOUPPER "EMU_GUEST_ARCH_${_fe}" _on)
        if(TARGET guest-${_fe}-whetstone-digest AND ${_on})
            list(APPEND _digests
                 "${_fe}:${CMAKE_BINARY_DIR}/guest/${_fe}-whetstone-digest.bin")
        endif()
    endforeach()
    if(_digests AND EMU_JIT)
        if(TARGET guest-whetstone-digest AND EMU_GUEST_ARCH_RV32)
            list(APPEND _digests
                 "rv32:${CMAKE_BINARY_DIR}/guest/whetstone-digest.bin")
        endif()
        list(LENGTH _digests _n)
        math(EXPR _n "2 * ${_n}")
        add_test(NAME whetstone-digest-cortex-m
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tests/guest/whetstone/compare-digest.py"
                         $<TARGET_FILE:emu-host> ${_digests})
        set_tests_properties(whetstone-digest-cortex-m PROPERTIES
            LABELS fast PASS_REGULAR_EXPRESSION "PASS ${_n} runs agree")
    endif()
    #
    # CoreMark under a programmed TLB, translated -- and *translated* is
    # the claim, so the stats line is part of the pass: fewer than 10,000
    # instructions interpreted. Its output alone was produced just as well
    # when the JIT stood aside from the first tlbwe and interpreted all
    # 12,170,424 of them.
    #
    if(TARGET guest-ppc-coremark-tlb AND EMU_JIT)
        add_test(NAME guest-ppc-coremark-tlb-translated
                 COMMAND emu-host --jit --max-insn 400000000
                         "${CMAKE_BINARY_DIR}/guest/ppc-coremark-tlb.elf")
        set_tests_properties(guest-ppc-coremark-tlb-translated PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION
            "Correct operation validated.*interp +[0-9][0-9]?[0-9]?[0-9]? instructions fell back")
    endif()
    #
    # CoreMark with its TLB refilled from a miss handler -- 26,652 tlbwe in
    # a run -- translated, and the claim is in the flush count: a TLB
    # write retires the blocks under the entry it changed, not all of them.
    # When every write discarded everything this read 26652.
    #
    if(TARGET guest-ppc-coremark-tlbmiss AND EMU_JIT)
        add_test(NAME guest-ppc-coremark-tlbmiss-retires
                 COMMAND emu-host --jit --max-insn 400000000
                         "${CMAKE_BINARY_DIR}/guest/ppc-coremark-tlbmiss.elf")
        set_tests_properties(guest-ppc-coremark-tlbmiss-retires PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION
            "Correct operation validated.*flushes +[0-9][^0-9]")
    endif()
    #
    # The MPC5675K's second core (smp.c): held until the SSCM's key
    # sequence releases it, then atomics, reservations and a TLB each. Every mode, because
    # each puts the cores somewhere else: in parallel, where only a
    # compare-and-swap stops a store being lost; one after another on one
    # thread, where the two share a block table and only the core in a
    # block's context keeps core 1 out of core 0's block; and at quanta
    # down to one instruction, where the interleaving is finest. A
    # multicore test that does not pass at every quantum is testing the
    # scheduler.
    #
    if(TARGET guest-ppc-smp AND PPC_CORE_COUNT GREATER 1)
        function(add_ppc_smp_test sfx)
            add_test(NAME guest-ppc-smp${sfx}
                     COMMAND emu-host ${ARGN} --max-insn 600000000
                             "${CMAKE_BINARY_DIR}/guest/ppc-smp.elf")
            set_tests_properties(guest-ppc-smp${sfx} PROPERTIES
                LABELS fast
                PASS_REGULAR_EXPRESSION "PPC-SMP-END checks=0000002a fails=00000000"
                # crt0's message, not a bare TRAP: EMU_JIT_BYTE_STATS lists
                # IR operations by name, and HELPER_TRAP failed the test
                # once it was among the sixteen largest
                FAIL_REGULAR_EXPRESSION "TRAP ivor=;FAIL")
        endfunction()
        add_ppc_smp_test("")
        add_ppc_smp_test(-serial --serial)
        add_ppc_smp_test(-q1 --serial --quantum 1)
        if(EMU_JIT)
            add_ppc_smp_test(-jit --jit)
            add_ppc_smp_test(-serial-jit --serial --jit)
            add_ppc_smp_test(-q4-jit --serial --jit --quantum 4)
            add_ppc_smp_test(-q64-jit --serial --jit --quantum 64)
        endif()
        #
        # And started in VLE, which DPMBOOT[DVLE] chooses once per reset.
        #
        foreach(_m "" "--jit")
            if(_m STREQUAL "" OR EMU_JIT)
                string(REPLACE "--" "-" _sfx "${_m}")
                add_test(NAME guest-ppc-smp-vle${_sfx}
                         COMMAND emu-host ${_m} --max-insn 50000000
                                 "${CMAKE_BINARY_DIR}/guest/ppc-smp-vle.elf")
                set_tests_properties(guest-ppc-smp-vle${_sfx} PROPERTIES
                    LABELS fast
                    PASS_REGULAR_EXPRESSION "PPC-SMP-END checks=00000001 fails=00000000"
                    FAIL_REGULAR_EXPRESSION "TRAP ivor=;FAIL")
            endif()
        endforeach()
    endif()
    #
    # A wait with interrupts masked, which nothing may end. The pass is
    # the line before it; the failure is the line after it, or running
    # to the instruction cap, which is what a core that never parked
    # does. Both backends, because each has its own wake path.
    #
    if(TARGET guest-ppc-park)
        foreach(_m "" "--jit")
            if(_m STREQUAL "" OR EMU_JIT)
                string(REPLACE "--" "-" _sfx "${_m}")
                add_test(NAME guest-ppc-park${_sfx}
                         COMMAND emu-host ${_m} --max-insn 5000000
                                 "${CMAKE_BINARY_DIR}/guest/ppc-park.elf")
                set_tests_properties(guest-ppc-park${_sfx} PROPERTIES
                    LABELS fast
                    PASS_REGULAR_EXPRESSION "PARK-BEFORE"
                    FAIL_REGULAR_EXPRESSION "PARK-AFTER;capped=1;TRAP ivor=")
            endif()
        endforeach()
    endif()
    if(TARGET guest-ppc-isatest AND EMU_JIT)
        add_test(NAME guest-ppc-isatest-jit
                 COMMAND emu-host --frontend ppc --jit --load 0x80000000 --max-insn 200000
                         "${CMAKE_BINARY_DIR}/tests/guest/ppc/isatest.bin")
        set_tests_properties(guest-ppc-isatest-jit PROPERTIES
            LABELS fast
            PASS_REGULAR_EXPRESSION "PPC-ISATEST-END"
            FAIL_REGULAR_EXPRESSION "FAIL")
    endif()

    #
    # The decoder and the disassembler against binutils: the 16-bit VLE
    # space exhaustively and random 32-bit words in both encodings, and
    # then every instruction the compiler put in the guests above, none
    # of which may be one this core does not have. The full sweeps
    # (--sets vle32,booke: four million encodings, a minute) are run by
    # hand; see tests/ppc-check/check.py.
    #
    find_package(Python3 COMPONENTS Interpreter QUIET)
    find_program(PPC_CHECK_AS NAMES powerpc-linux-gnu-as powerpc64-linux-gnu-as)
    #
    # Not `if(TARGET ppc-dis)`: that target is defined after this
    # directory is read, and if(TARGET) only sees what already exists --
    # the answer would always be no, and nothing would say so. The
    # generator expression below is resolved later, when it does exist.
    #
    if(Python3_FOUND AND PPC_CHECK_AS AND EMU_PLATFORM STREQUAL "host")
        add_test(NAME ppc-decode-vs-binutils
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tests/ppc-check/check.py"
                         --dis $<TARGET_FILE:ppc-dis> --sets vle16,random)
        set_tests_properties(ppc-decode-vs-binutils PROPERTIES LABELS fast)
        #
        # Generated instructions, three ways: a Python model of the
        # integer semantics, the interpreter, and the translator, in both
        # encodings. The model is the only opinion here that is not this
        # tree's C, and "block entries" in the tool's own verdict is what
        # says the translated run was translated.
        #
        # 44 deliberate defects -- 34 in the translator, 10 in the
        # interpreter -- each fail it; see docs/frontend/ppc.md.
        #
        #
        # The embedded FP unit against exact rational arithmetic: every
        # pair of special operands for the operations the manual gives
        # tables for, relations random operands never meet, then random
        # ones, with each interrupt enabled in turn. 30 deliberate
        # defects in ppc_fpu.c: 28 fail it and the other two cannot
        # change an answer for single-precision operands. 10 more in the
        # integer fast path: 8 fail it, and the other two cannot either
        # (docs/frontend/ppc.md, "What uses it").
        #
        add_test(NAME ppc-efpu-vs-exact
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tests/ppc-check/efpu.py"
                         --tool $<TARGET_FILE:ppc-fpu> --seed 1 --count 20000)
        set_tests_properties(ppc-efpu-vs-exact PROPERTIES LABELS fast)
        if(EMU_JIT)
            add_test(NAME ppc-model-interp-jit
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/tests/ppc-check/cases.py"
                             --emu $<TARGET_FILE:emu-host>
                             --seed 1 --count 3000
                             --out "${CMAKE_BINARY_DIR}/ppc-cases")
            set_tests_properties(ppc-model-interp-jit PROPERTIES LABELS fast)
            #
            # The SPE APU 1.1 the same way: every instruction against a
            # model written from its page's RTL, in both encodings and
            # through a little-endian page (tests/ppc-check/spe.py). The
            # JIT translates the SPE inline where MSR[SPE] is on and runs
            # the evfs* and every access under a TLB through ppc_ir_spe,
            # so its column checks the lowering. A second run of the
            # arithmetic alone gives the multiplies' corners the volume a
            # mixed run spreads thin (evmwhssf's -1.0 squared, in the
            # high lane, was met by none of 8,000 mixed cases).
            #
            add_test(NAME ppc-spe-model
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/tests/ppc-check/spe.py"
                             --emu $<TARGET_FILE:emu-host>
                             --seed 1 --count 4000
                             --out "${CMAKE_BINARY_DIR}/ppc-spe")
            set_tests_properties(ppc-spe-model PROPERTIES LABELS fast)
            add_test(NAME ppc-spe-model-alu
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/tests/ppc-check/spe.py"
                             --emu $<TARGET_FILE:emu-host>
                             --seed 2 --count 4000 --only alu --mode b,v
                             --out "${CMAKE_BINARY_DIR}/ppc-spe-alu")
            set_tests_properties(ppc-spe-model-alu PROPERTIES LABELS fast)
        endif()
        #
        # SPE 2.1, in a build that has it. Its model is the manual's own
        # pseudo-code: spe2.py reads each instruction's page out of the PDF
        # and runs it, so it needs pdftohtml (poppler) and is skipped where
        # there is none. And which words are SPE 2.1's, and with what
        # operands, against binutils' disassembler, which has them all: a
        # different question, since a word the table has not is one that
        # spe2.py's names would have to know to ask for.
        #
        if(PPC_SPE2)
            if(EMU_JIT)
                add_test(NAME ppc-spe2-manual
                         COMMAND ${Python3_EXECUTABLE}
                                 "${CMAKE_SOURCE_DIR}/tests/ppc-check/spe2.py"
                                 --emu $<TARGET_FILE:emu-host>
                                 --seed 1 --each 3
                                 --cache "${CMAKE_BINARY_DIR}/ppc-spe2-pages.json"
                                 --out "${CMAKE_BINARY_DIR}/ppc-spe2")
                set_tests_properties(ppc-spe2-manual PROPERTIES
                    LABELS fast SKIP_RETURN_CODE 77)
            endif()
            add_test(NAME ppc-spe2-encodings
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/tests/ppc-check/spe2enc.py"
                             --dis $<TARGET_FILE:ppc-dis>)
            set_tests_properties(ppc-spe2-encodings PROPERTIES
                LABELS fast SKIP_RETURN_CODE 77)
        endif()
        if(TARGET guest-ppc-alu AND TARGET guest-ppc-coremark AND
           TARGET guest-ppc-crypto)
            add_test(NAME ppc-decode-compiled
                     COMMAND ${Python3_EXECUTABLE}
                             "${CMAKE_SOURCE_DIR}/tests/ppc-check/check.py"
                             --dis $<TARGET_FILE:ppc-dis>
                             --elf "${CMAKE_BINARY_DIR}/guest/ppc-alu.elf"
                                   "${CMAKE_BINARY_DIR}/guest/ppc-coremark.elf"
                                   "${CMAKE_BINARY_DIR}/guest/ppc-crypto.elf")
            set_tests_properties(ppc-decode-compiled PROPERTIES LABELS fast)
        endif()
    endif()
endif()

#
# A real gdb against the stub, once per frontend in this build that has
# a guest to attach to. scripts/gdb-check.sh says what it compares and
# why each comparison can fail; it found the stub encoding every
# register little-endian, the stop reply sending the pc under the
# number of whatever register came last, and every ARMv7-M ELF booting
# from a garbage address. Skipped (77) where gdb-multiarch is absent.
#
find_program(GDB_MULTIARCH NAMES gdb-multiarch)
if(GDB_MULTIARCH AND TARGET emu-host)
    add_test(NAME gdb-check
             COMMAND "${CMAKE_SOURCE_DIR}/scripts/gdb-check.sh"
                     "${CMAKE_BINARY_DIR}")
    set_tests_properties(gdb-check PROPERTIES
        LABELS gdb
        SKIP_RETURN_CODE 77
        ENVIRONMENT "GDB=${GDB_MULTIARCH}"
        # The exit status is the verdict: 0 only when at least one
        # frontend ran and every one passed, 77 when none could run.
        FAIL_REGULAR_EXPRESSION "    FAIL ")
endif()

# The Cortex-M7's trace pin, set up and read by GdbTrace as a board's would be:
# its text, its interrupts, a variable's values and a profile, live and from a
# file. Skipped (77) where GdbTrace has no virtualenv.
if(Python3_FOUND AND TARGET guest-armv7m-swotrace)
    foreach(_be "" -jit)
        if(_be AND NOT EMU_JIT)
            continue()
        endif()
        string(REPLACE "-jit" "--jit" _jit "${_be}")
        add_test(NAME armv7m-swo-gdbtrace${_be}
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tests/armv7m-swo/check.py"
                         $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/armv7m-swotrace.elf" ${_jit})
        set_tests_properties(armv7m-swo-gdbtrace${_be} PROPERTIES
            LABELS gdb SKIP_RETURN_CODE 77)
    endforeach()
endif()

# The Cortex-M0+'s trace buffer, found, set up, emptied and decoded by GdbTrace.
if(Python3_FOUND AND TARGET guest-armv6m-mtb-tool)
    foreach(_be "" -jit)
        if(_be AND NOT EMU_JIT)
            continue()
        endif()
        string(REPLACE "-jit" "--jit" _jit "${_be}")
        add_test(NAME armv6m-mtb-gdbtrace${_be}
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tests/armv6m-mtb/check.py"
                         $<TARGET_FILE:emu-host>
                         "${CMAKE_BINARY_DIR}/guest/armv6m-mtb-tool.elf" ${_jit})
        set_tests_properties(armv6m-mtb-gdbtrace${_be} PROPERTIES
            LABELS gdb SKIP_RETURN_CODE 77)
    endforeach()
endif()

#
# The multicore G4MH guests, which until these existed no test ran: every
# multicore check drove emu_system_step directly, beneath the runner and
# its tasks. Prebuilt with CC-RH (scripts/g4mh-build-guest.sh), linked at
# 0x80000000 -- without --load the code runs and every string it prints
# reads as nothing, which is how barrier3 printed "0711072207" for a while.
#
# smp.bin contends -- a CAXI lock, LL/SC, NOT1 on one byte -- and then
# works alone, and prints a line that is the same at any interleaving, so
# one expectation holds the serial round-robin and an SMP host alike. The
# line is tests/guest/g4mh/smp_want.py's, and g4mh-smp-want checks that
# the copy below is still what the script computes.
#
if(EMU_GUEST_ARCH_G4MH)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_FOUND)
        # The ports, from a guest, and what of them --pins-udp reports.
        add_test(NAME guest-g4mh-pins
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tests/guest/g4mh/pins-check.py"
                         $<TARGET_FILE:emu-host>
                         "${CMAKE_SOURCE_DIR}/tests/guest/g4mh/pins.bin"
                         $<IF:$<BOOL:${EMU_JIT}>,both,interp>)
        set_tests_properties(guest-g4mh-pins PROPERTIES LABELS fast TIMEOUT 60
            PASS_REGULAR_EXPRESSION "PINS-CHECK PASS")
    endif()
endif()
if(EMU_GUEST_ARCH_G4MH AND G4MH_PE_COUNT GREATER 1)
    # And two, which is what the RP2350 has cores for (docs/os.md).
    set(_g4 "${CMAKE_SOURCE_DIR}/tests/guest/g4mh")
    foreach(_m "" "-jit")
        string(REPLACE "-jit" "--jit" _args "${_m}")
        if(_m AND NOT EMU_JIT)
            continue()
        endif()
        add_test(NAME g4mh-smp2${_m}
                 COMMAND emu-host ${_args} --frontend g4mh --load 0x80000000
                         --cores 2 --max-insn 300000000 "${_g4}/smp2.bin")
        set_tests_properties(g4mh-smp2${_m} PROPERTIES LABELS fast TIMEOUT 120
            PASS_REGULAR_EXPRESSION
            "g4mh smp: lock=40000 llsc=40000 bits=3,3 sum=00af4a57,d87dee1e\nG4MH-SMP-END")
    endforeach()
endif()
if(EMU_GUEST_ARCH_G4MH AND G4MH_PE_COUNT EQUAL 3)
    set(_g4 "${CMAKE_SOURCE_DIR}/tests/guest/g4mh")
    set(_smp_want "g4mh smp: lock=60000 llsc=60000 bits=7,7 sum=00af4a57,d87dee1e,b82ba4d7")
    add_test(NAME g4mh-barrier3
             COMMAND emu-host --frontend g4mh --load 0x80000000
                     --max-insn 50000000 "${_g4}/barrier3.bin")
    set_tests_properties(g4mh-barrier3 PROPERTIES LABELS fast
        PASS_REGULAR_EXPRESSION "past the barrier: PE0=7 PE1=107 PE2=207")
    # A mode with two options is written with a comma: a CMake list
    # element cannot hold the semicolon.
    set(_modes "none" "--serial")
    if(EMU_JIT)
        list(APPEND _modes "--jit" "--jit,--serial")
    endif()
    foreach(_m IN LISTS _modes)
        string(REPLACE "," "" _n "g4mh-smp${_m}")
        string(REPLACE "--" "-" _n "${_n}")
        string(REPLACE "g4mh-smpnone" "g4mh-smp" _n "${_n}")
        string(REPLACE "," ";" _args "${_m}")
        string(REPLACE "none" "" _args "${_args}")
        add_test(NAME "${_n}"
                 COMMAND emu-host ${_args} --frontend g4mh --load 0x80000000
                         --quantum 4096 --max-insn 300000000
                         "${_g4}/smp.bin")
        # A broken lock does not fail, it spins: the timeout is the
        # verdict then (see docs/os.md, the CAXI mutant).
        set_tests_properties("${_n}" PROPERTIES LABELS fast TIMEOUT 120
            PASS_REGULAR_EXPRESSION "${_smp_want}\nG4MH-SMP-END")
    endforeach()
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_FOUND)
        add_test(NAME g4mh-smp-want
                 COMMAND ${Python3_EXECUTABLE} "${_g4}/smp_want.py")
        set_tests_properties(g4mh-smp-want PROPERTIES LABELS fast
            PASS_REGULAR_EXPRESSION "^${_smp_want}\n$")
    endif()
endif()

# A runner with a window has one that nobody sees: the tests ran in the
# desktop's own, open to its keyboard and its close button.
get_property(_every_test DIRECTORY PROPERTY TESTS)
foreach(_t IN LISTS _every_test)
    set_property(TEST "${_t}" APPEND PROPERTY ENVIRONMENT
        "SDL_VIDEO_DRIVER=dummy" "SDL_AUDIO_DRIVER=dummy")
endforeach()
