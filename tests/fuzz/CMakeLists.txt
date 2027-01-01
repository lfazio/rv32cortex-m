# SPDX-License-Identifier: Apache-2.0
#
# libFuzzer targets. Configured only with -DEMU_FUZZ=ON, which also
# builds the rest of the tree with ASan, UBSan and coverage
# instrumentation (see the top-level CMakeLists). scripts/fuzz.sh is
# the way in; docs/fuzzing.md says what each target compares.

if(NOT EMU_JIT)
    message(FATAL_ERROR "the fuzz targets compare against the JIT: EMU_JIT=ON")
endif()

#
# One interpreter-against-JIT target per frontend: fuzz-<isa>-jit, from
# fuzz_<isa>_jit.c and fuzz_harness.h, with two tests.
#
# A smoke run, so ctest in a fuzz tree proves the target runs, compares
# and translates -- not that it finds anything. It must say it compared
# runs and translated blocks: a harness whose JIT declined everything,
# or whose runs never finished, passes every input and tests nothing.
#
# And every input that has ever made the two backends disagree, or hung
# them, replayed, from regressions/<isa>-jit/. Each file is named for
# what it found; docs/fuzzing.md has the list.
#
# Both with a ten-second limit on any one input: libFuzzer's default is
# twenty minutes, and a hang is a finding to report, not a wait.
#
# And the dictionary's claim, where it has one (dict/<isa>-jit.dict,
# which scripts/fuzz.sh passes to every run): its `#!` tokens, in that
# order, must reach a device and take an interrupt the two backends
# compare. A harness change that moves an initial register or a device
# would leave every token valid and the dictionary meaning nothing.
#
find_package(Python3 COMPONENTS Interpreter QUIET)

function(emu_fuzz_jit_target isa)
    set(t fuzz-${isa}-jit)
    string(REPLACE "-" "_" src ${isa})
    add_executable(${t} fuzz_${src}_jit.c)
    target_link_libraries(${t} PRIVATE emucore)
    target_link_options(${t} PRIVATE -fsanitize=fuzzer)
    target_compile_options(${t} PRIVATE -Wall -Wextra -Wundef)

    add_test(NAME ${t}-smoke
             COMMAND ${CMAKE_COMMAND} -E env FUZZ_STATS=1
                     $<TARGET_FILE:${t}> -runs=3000 -seed=1 -max_len=512
                     -timeout=10)
    set_tests_properties(${t}-smoke PROPERTIES
        PASS_REGULAR_EXPRESSION
            "[1-9][0-9]* compared.*[1-9][0-9]* translations"
        LABELS fuzz)

    set(dir ${CMAKE_CURRENT_SOURCE_DIR}/regressions/${isa}-jit)
    file(GLOB saved ${dir}/*)
    if(saved)
        add_test(NAME ${t}-regressions
                 COMMAND $<TARGET_FILE:${t}> -runs=0 -timeout=10 ${dir})
        set_tests_properties(${t}-regressions PROPERTIES
            PASS_REGULAR_EXPRESSION "Done [0-9]+ runs"
            LABELS fuzz)
    endif()

    set(dict ${CMAKE_CURRENT_SOURCE_DIR}/dict/${isa}-jit.dict)
    set(in ${CMAKE_CURRENT_BINARY_DIR}/dict-${isa})
    if(EXISTS ${dict} AND Python3_FOUND)
        add_test(NAME ${t}-dict
                 COMMAND sh -c "\"$1\" \"$2\" --compose \"$3\" ${isa} && FUZZ_STATS=1 exec \"$4\" -runs=0 -timeout=10 \"$3/${isa}-jit-taken\""
                         sh ${Python3_EXECUTABLE}
                         ${PROJECT_SOURCE_DIR}/scripts/fuzz-dict.py ${in}
                         $<TARGET_FILE:${t}>)
        set_tests_properties(${t}-dict PROPERTIES
            PASS_REGULAR_EXPRESSION
                "1 inputs, 1 compared \\(1 touched a device, 1 took an interrupt\\)"
            LABELS fuzz)
        # And the frontends whose program may rewrite itself up to a sync
        # instruction (CFG_SMC, fz_smc_t): that the harness still lets one
        # do it and compares the run. ARMv7-M needs no sync, and has no
        # such count; its smc-* regressions are the test.
        file(STRINGS ${dict} smc REGEX "^#!smc ")
        if(smc)
            add_test(NAME ${t}-smc
                     COMMAND sh -c "\"$1\" \"$2\" --compose \"$3\" ${isa} && FUZZ_STATS=1 exec \"$4\" -runs=0 -timeout=10 \"$3/${isa}-jit-smc\""
                             sh ${Python3_EXECUTABLE}
                             ${PROJECT_SOURCE_DIR}/scripts/fuzz-dict.py ${in}-smc
                             $<TARGET_FILE:${t}>)
            set_tests_properties(${t}-smc PROPERTIES
                PASS_REGULAR_EXPRESSION
                    "1 inputs, 1 compared .* 1 ran code they had rewritten"
                LABELS fuzz)
        endif()
    endif()
endfunction()

if(EMU_GUEST_ARCH_RV32)
    emu_fuzz_jit_target(rv32)
endif()

#
# The third side: RV32's interpreter beside a hart of Spike's, by the same
# inputs (fuzz_rv32_jit.c with FZ_SPIKE, rv32_spike.h). Where Spike's
# library is: EMU_SPIKE, the prefix that scripts/fetch-spike.sh installs to,
# or what SPIKE in the environment is the program of. Without it there is no
# target, and that is said.
#
# The library is C++, and so is spike_side.cc, by the clang of the C.
#
set(_spike "${PROJECT_SOURCE_DIR}/build/spike")
if(DEFINED ENV{SPIKE})
    get_filename_component(_spike "$ENV{SPIKE}" REALPATH)
    get_filename_component(_spike "${_spike}" DIRECTORY)
    get_filename_component(_spike "${_spike}" DIRECTORY)
endif()
set(EMU_SPIKE "${_spike}" CACHE PATH "Spike's prefix, for fuzz-rv32-spike")
if(EMU_GUEST_ARCH_RV32 AND EXISTS "${EMU_SPIKE}/lib/libriscv.so")
    if(NOT CMAKE_CXX_COMPILER AND NOT DEFINED ENV{CXX})
        get_filename_component(_cc "${CMAKE_C_COMPILER}" REALPATH)
        get_filename_component(_cc "${_cc}" DIRECTORY)
        find_program(EMU_FUZZ_CXX clang++ HINTS "${_cc}" REQUIRED)
        set(CMAKE_CXX_COMPILER "${EMU_FUZZ_CXX}")
    endif()
    enable_language(CXX)

    # The hart both sides are, as Spike's --isa names it: the levels of the
    # vector unit and what the options leave out. Zicclsm is its word for
    # misaligned accesses; Zihintntl, Zkt and the like say nothing it runs.
    set(_isa "rv32ima")
    if(RV32_EXT_F)
        string(APPEND _isa "f")
    endif()
    if(RV32_EXT_D)
        string(APPEND _isa "d")
    endif()
    string(APPEND _isa "cb")
    if(RV32_EXT_V)
        string(APPEND _isa "v")
    endif()
    string(APPEND _isa "_zicbom_zicboz_zicntr_zicond_zicsr_zifencei_zihpm"
                       "_zacas_zalasr_zawrs_zfh_zcb_zbc_zbkb_zbkc_zbkx"
                       "_zknd_zkne_zknh_zkr_zksed_zksh_sscofpmf_sstc_svinval")
    if(RV32_MISALIGNED)
        string(APPEND _isa "_zicclsm")
    endif()
    foreach(_z ZVE32X ZVE32F ZVE64X ZVE64D)
        if(RV32_EXT_${_z})
            string(TOLOWER "_${_z}" _z)
            string(APPEND _isa "${_z}")
        endif()
    endforeach()
    if(RV32_EXT_ZVE32X)
        string(APPEND _isa "_zvl128b")
    endif()

    add_library(spike-side STATIC spike_side.cc)
    target_include_directories(spike-side PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_include_directories(spike-side SYSTEM PRIVATE
        "${EMU_SPIKE}/include" "${EMU_SPIKE}/include/riscv")
    target_compile_features(spike-side PRIVATE cxx_std_20)
    # Its classes' type information is in the library.
    target_compile_options(spike-side PRIVATE -Wall -Wextra
                           -fno-sanitize=vptr)

    # Berkeley's SoftFloat is in the emulator and in Spike, by the same names:
    # exported, the emulator's would do Spike's arithmetic too, and the two
    # agree on whatever it says.
    macro(emu_fuzz_spike_target t src)
        add_executable(${t} ${src})
        target_compile_definitions(${t} PRIVATE FZ_SPIKE=1
                                   "FZ_SPIKE_ISA=\"${_isa}\"")
        target_link_libraries(${t} PRIVATE emucore spike-side
                              "${EMU_SPIKE}/lib/libriscv.so"
                              "${EMU_SPIKE}/lib/libsoftfloat.so"
                              "${EMU_SPIKE}/lib/libdisasm.a")
        set_target_properties(${t} PROPERTIES LINKER_LANGUAGE CXX
                              BUILD_RPATH "${EMU_SPIKE}/lib")
        target_link_options(${t} PRIVATE -fsanitize=fuzzer
                            "LINKER:--exclude-libs,libemucore.a")
        target_compile_options(${t} PRIVATE -Wall -Wextra -Wundef)
    endmacro()
    emu_fuzz_spike_target(fuzz-rv32-spike fuzz_rv32_jit.c)
    if(EMU_JIT AND RV32_EXT_PMP)
        emu_fuzz_spike_target(fuzz-rv32-vm-spike fuzz_rv32_vm.c)
    endif()

    # A smoke test that compared something; every input saved, for the JIT's
    # fuzzer or for this one; and the arithmetic Spike's own.
    set(_saved ${CMAKE_CURRENT_SOURCE_DIR}/regressions)
    add_test(NAME fuzz-rv32-spike-smoke
             COMMAND ${CMAKE_COMMAND} -E env FUZZ_STATS=1
                     $<TARGET_FILE:fuzz-rv32-spike> -runs=3000 -seed=1
                     -max_len=512 -timeout=10)
    set_tests_properties(fuzz-rv32-spike-smoke PROPERTIES
        PASS_REGULAR_EXPRESSION
            "[1-9][0-9]+ instructions compared with Spike's"
        LABELS "fuzz;spike")
    add_test(NAME fuzz-rv32-spike-regressions
             COMMAND ${CMAKE_COMMAND} -E env FUZZ_STATS=1
                     $<TARGET_FILE:fuzz-rv32-spike> -runs=0 -timeout=10
                     ${_saved}/rv32-spike ${_saved}/rv32-jit)
    set_tests_properties(fuzz-rv32-spike-regressions PROPERTIES
        PASS_REGULAR_EXPRESSION "[1-9][0-9]+ instructions compared"
        FAIL_REGULAR_EXPRESSION "disagree" LABELS "fuzz;spike")
    add_test(NAME fuzz-rv32-spike-softfloat
             COMMAND sh -c "nm -D --defined-only \"$1\" >\"$2\" && ! grep -E ' (f(16|32|64|128)_|softfloat_)' \"$2\""
                     sh $<TARGET_FILE:fuzz-rv32-spike>
                     ${CMAKE_CURRENT_BINARY_DIR}/fuzz-rv32-spike.nm)
    set_tests_properties(fuzz-rv32-spike-softfloat PROPERTIES
        LABELS "fuzz;spike")
    if(TARGET fuzz-rv32-vm-spike)
        # Apart: given a directory, a run writes what it finds in it.
        add_test(NAME fuzz-rv32-vm-spike-smoke
                 COMMAND ${CMAKE_COMMAND} -E env FUZZ_STATS=1
                         $<TARGET_FILE:fuzz-rv32-vm-spike> -runs=20000 -seed=1
                         -max_len=512 -timeout=10)
        add_test(NAME fuzz-rv32-vm-spike-regressions
                 COMMAND ${CMAKE_COMMAND} -E env FUZZ_STATS=1
                         $<TARGET_FILE:fuzz-rv32-vm-spike> -runs=0 -timeout=10
                         ${_saved}/rv32-vm)
        set_tests_properties(fuzz-rv32-vm-spike-smoke
                             fuzz-rv32-vm-spike-regressions PROPERTIES
            PASS_REGULAR_EXPRESSION "[1-9][0-9]* runs by Spike too"
            FAIL_REGULAR_EXPRESSION "disagree" LABELS "fuzz;spike")
    endif()
elseif(EMU_GUEST_ARCH_RV32)
    message(STATUS "fuzz-rv32-spike: no Spike in ${EMU_SPIKE} "
                   "(scripts/fetch-spike.sh)")
endif()
if(EMU_GUEST_ARCH_ARMV7M)
    emu_fuzz_jit_target(armv7m)
endif()
if(EMU_GUEST_ARCH_ARMV6M)
    emu_fuzz_jit_target(armv6m)
endif()
if(EMU_GUEST_ARCH_ARMV8M)
    emu_fuzz_jit_target(armv8m)
endif()
if(EMU_GUEST_ARCH_ARMV8M_TZ)
    emu_fuzz_jit_target(armv8m-tz)
    emu_fuzz_jit_target(armv8m-tz-etm)
endif()
if(EMU_GUEST_ARCH_ARMV81M)
    emu_fuzz_jit_target(armv81m)
endif()
if(EMU_GUEST_ARCH_ARMV81M_TZ)
    emu_fuzz_jit_target(armv81m-tz)
    emu_fuzz_jit_target(armv81m-tz-etm)
endif()
if(EMU_GUEST_ARCH_G4MH)
    emu_fuzz_jit_target(g4mh)
endif()
if(EMU_GUEST_ARCH_PPC)
    emu_fuzz_jit_target(ppc)
endif()
if(EMU_GUEST_ARCH_M68K AND M68K_ATARI_ST) # which has the deadlines
    emu_fuzz_jit_target(m68k)
    if(M68K_020)
        emu_fuzz_jit_target(m68k-later)
    endif()
endif()

#
# The IR itself, with no frontend: random blocks through the passes and
# the x86-64 lowering, against the IR interpreter on the block as built
# (fuzz_ir.c). The smoke test must show blocks compared *and* the passes
# doing something to them -- a generator whose blocks no pass touched
# would compare two copies of one program. Not `mac`: x86-64 lowers no
# multiply-accumulate, so pass_mac forms none here.
#
add_executable(fuzz-ir fuzz_ir.c)
target_link_libraries(fuzz-ir PRIVATE emucore)
target_link_options(fuzz-ir PRIVATE -fsanitize=fuzzer)
target_compile_options(fuzz-ir PRIVATE -Wall -Wextra -Wundef)
# From a copy of the regressions, as scripts/fuzz.sh starts: from nothing,
# three thousand runs never grow past the inputs that build one-line
# blocks. A copy, because libFuzzer writes what it finds into the first
# corpus directory it is given.
add_test(NAME fuzz-ir-smoke
         COMMAND sh -c "rm -rf ir-smoke && mkdir ir-smoke && cp \"$1\"/* ir-smoke/ && FUZZ_STATS=1 exec \"$2\" -runs=3000 -seed=1 -max_len=512 -timeout=10 ir-smoke"
                 sh ${CMAKE_CURRENT_SOURCE_DIR}/regressions/ir
                 $<TARGET_FILE:fuzz-ir>)
set_tests_properties(fuzz-ir-smoke PROPERTIES
    PASS_REGULAR_EXPRESSION
        "[1-9][0-9]* compared.*[1-9][0-9]* looped.*[1-9][0-9]* trapped.*\n.*puts [1-9][0-9]* .*folded [1-9][0-9]* addr [1-9][0-9]* .*retires [1-9]"
    LABELS fuzz)
file(GLOB _ir_saved ${CMAKE_CURRENT_SOURCE_DIR}/regressions/ir/*)
if(_ir_saved)
    add_test(NAME fuzz-ir-regressions
             COMMAND $<TARGET_FILE:fuzz-ir> -runs=0 -timeout=10
                     ${CMAKE_CURRENT_SOURCE_DIR}/regressions/ir)
    set_tests_properties(fuzz-ir-regressions PROPERTIES
        PASS_REGULAR_EXPRESSION "Done [0-9]+ runs"
        LABELS fuzz)
endif()

#
# RV32's translation and protection -- Sv32, PMP and the data TLB in front
# of both -- against a walk written from the privileged spec, which shares
# nothing with rv_mmu.c or rv_pmp.c (fuzz_rv32_mmu.c). The smoke test must
# show loads and stores done *and* refused, and data TLB entries checked:
# a run that never filled one asked the cache nothing.
#
if(EMU_GUEST_ARCH_RV32)
    add_executable(fuzz-rv32-mmu fuzz_rv32_mmu.c)
    target_link_libraries(fuzz-rv32-mmu PRIVATE emucore)
    target_link_options(fuzz-rv32-mmu PRIVATE -fsanitize=fuzzer)
    target_compile_options(fuzz-rv32-mmu PRIVATE -Wall -Wextra -Wundef)
    add_test(NAME fuzz-rv32-mmu-smoke
             COMMAND ${CMAKE_COMMAND} -E env FUZZ_STATS=1
                     $<TARGET_FILE:fuzz-rv32-mmu> -runs=20000 -seed=1
                     -max_len=512 -timeout=10)
    set_tests_properties(fuzz-rv32-mmu-smoke PROPERTIES
        PASS_REGULAR_EXPRESSION
            "[1-9][0-9]* loads and [1-9][0-9]* stores done, [1-9][0-9]* faults\\), [1-9][0-9]* data TLB entries checked"
        LABELS fuzz)
    file(GLOB _mmu_saved ${CMAKE_CURRENT_SOURCE_DIR}/regressions/rv32-mmu/*)
    if(_mmu_saved)
        add_test(NAME fuzz-rv32-mmu-regressions
                 COMMAND $<TARGET_FILE:fuzz-rv32-mmu> -runs=0 -timeout=10
                         ${CMAKE_CURRENT_SOURCE_DIR}/regressions/rv32-mmu)
        set_tests_properties(fuzz-rv32-mmu-regressions PROPERTIES
            PASS_REGULAR_EXPRESSION "Done [0-9]+ runs"
            LABELS fuzz)
    endif()
endif()

#
# The e200z7's TLB against chapter 10 and the interrupt tables of its
# manual, with the JIT's blocks kept across TLB, MSR and PID changes
# (fuzz_ppc_tlb.c). The smoke test must show runs completed and every
# kind of refusal, a translated access, and blocks found again.
#
if(EMU_GUEST_ARCH_PPC)
    add_executable(fuzz-ppc-tlb fuzz_ppc_tlb.c)
    target_link_libraries(fuzz-ppc-tlb PRIVATE emucore)
    target_link_options(fuzz-ppc-tlb PRIVATE -fsanitize=fuzzer)
    target_compile_options(fuzz-ppc-tlb PRIVATE -Wall -Wextra -Wundef)
    # -seed=1 is not the same run each time: 20,000 had 4 to 17 of its ISIs,
    # and none once.
    add_test(NAME fuzz-ppc-tlb-smoke
             COMMAND ${CMAKE_COMMAND} -E env FUZZ_STATS=1
                     $<TARGET_FILE:fuzz-ppc-tlb> -runs=60000 -seed=1
                     -max_len=512 -timeout=10)
    set_tests_properties(fuzz-ppc-tlb-smoke PROPERTIES
        PASS_REGULAR_EXPRESSION
            "[1-9][0-9]* completed, [1-9][0-9]* DTLB, [1-9][0-9]* ITLB, [1-9][0-9]* DSI, [1-9][0-9]* ISI.*[1-9][0-9]* accesses through a mapping.*jit [1-9][0-9]* translations, [1-9][0-9]* block entries"
        LABELS fuzz)
    file(GLOB _ppctlb_saved ${CMAKE_CURRENT_SOURCE_DIR}/regressions/ppc-tlb/*)
    if(_ppctlb_saved)
        add_test(NAME fuzz-ppc-tlb-regressions
                 COMMAND $<TARGET_FILE:fuzz-ppc-tlb> -runs=0 -timeout=10
                         ${CMAKE_CURRENT_SOURCE_DIR}/regressions/ppc-tlb)
        set_tests_properties(fuzz-ppc-tlb-regressions PROPERTIES
            PASS_REGULAR_EXPRESSION "Done [0-9]+ runs"
            LABELS fuzz)
    endif()
endif()

#
# ARMv7-M's MPU against ValidateAddress(), CheckPermission() and MemU[]
# from the architecture manual, ARMv6-M's against the same of its own, and
# ARMv8-M's against MPUCheck(), with what the board answered where they
# leave room (fuzz_armv7m_mpu.c); with the Security Extension, whose an
# address is and which of two MPUs answers (fuzz_armv8m_tz_mpu.c). The smoke test must show instructions
# completed, refused on fetch and on data, a fault escalated, an
# unaligned access across a region's end, and blocks translated.
#
foreach(_m armv6m armv7m armv8m armv8m-tz armv8m-tz-idau armv81m armv81m-tz)
    string(REPLACE -idau "" _M ${_m}) # a part's unit beside the core's
    string(TOUPPER ${_M} _M)
    string(REPLACE - _ _M ${_M})
    string(REPLACE - _ _f ${_m})
    if(NOT EMU_GUEST_ARCH_${_M})
        continue()
    endif()
    add_executable(fuzz-${_m}-mpu fuzz_${_f}_mpu.c)
    target_link_libraries(fuzz-${_m}-mpu PRIVATE emucore)
    target_link_options(fuzz-${_m}-mpu PRIVATE -fsanitize=fuzzer)
    target_compile_options(fuzz-${_m}-mpu PRIVATE -Wall -Wextra -Wundef)
    add_test(NAME fuzz-${_m}-mpu-smoke
             COMMAND ${CMAKE_COMMAND} -E env FUZZ_STATS=1
                     $<TARGET_FILE:fuzz-${_m}-mpu> -runs=20000 -seed=1
                     -max_len=512 -timeout=10)
    set(_mm "[1-9][0-9]*")
    if(_m STREQUAL armv6m) # every one of them a HardFault
        set(_mm 0)
    endif()
    set_tests_properties(fuzz-${_m}-mpu-smoke PROPERTIES
        PASS_REGULAR_EXPRESSION
            "[1-9][0-9]* completed, ${_mm} MemManage \\([1-9][0-9]* IACCVIOL, [1-9][0-9]* DACCVIOL\\).*[1-9][0-9]* forced\\); [1-9][0-9]* unaligned.*jit [1-9][0-9]* translations"
        LABELS fuzz)
    file(GLOB _mpu_saved ${CMAKE_CURRENT_SOURCE_DIR}/regressions/${_m}-mpu/*)
    if(_mpu_saved)
        add_test(NAME fuzz-${_m}-mpu-regressions
                 COMMAND $<TARGET_FILE:fuzz-${_m}-mpu> -runs=0 -timeout=10
                         ${CMAKE_CURRENT_SOURCE_DIR}/regressions/${_m}-mpu)
        set_tests_properties(fuzz-${_m}-mpu-regressions PROPERTIES
            PASS_REGULAR_EXPRESSION "Done [0-9]+ runs"
            LABELS fuzz)
    endif()
endforeach()

#
# RV32 code running in S and U under Sv32 and PMP, on both backends,
# against rv32_ref.h: the fetch side and the JIT's inline data TLB
# probe, which fuzz-rv32-mmu cannot reach (fuzz_rv32_vm.c). The smoke
# test must show runs held to the spec, completed and refused on fetch
# and on data, and blocks found again.
#
if(EMU_GUEST_ARCH_RV32)
    add_executable(fuzz-rv32-vm fuzz_rv32_vm.c)
    target_link_libraries(fuzz-rv32-vm PRIVATE emucore)
    target_link_options(fuzz-rv32-vm PRIVATE -fsanitize=fuzzer)
    target_compile_options(fuzz-rv32-vm PRIVATE -Wall -Wextra -Wundef)
    add_test(NAME fuzz-rv32-vm-smoke
             COMMAND ${CMAKE_COMMAND} -E env FUZZ_STATS=1
                     $<TARGET_FILE:fuzz-rv32-vm> -runs=20000 -seed=1
                     -max_len=512 -timeout=10)
    set_tests_properties(fuzz-rv32-vm-smoke PROPERTIES
        PASS_REGULAR_EXPRESSION
            "[1-9][0-9]* against the spec \\([1-9][0-9]* completed, [1-9][0-9]* fetch faults.*[1-9][0-9]* data faults\\).*jit [1-9][0-9]* translations, [1-9][0-9]* block entries"
        LABELS fuzz)
    file(GLOB _rv32vm_saved ${CMAKE_CURRENT_SOURCE_DIR}/regressions/rv32-vm/*)
    if(_rv32vm_saved)
        add_test(NAME fuzz-rv32-vm-regressions
                 COMMAND $<TARGET_FILE:fuzz-rv32-vm> -runs=0 -timeout=10
                         ${CMAKE_CURRENT_SOURCE_DIR}/regressions/rv32-vm)
        set_tests_properties(fuzz-rv32-vm-regressions PROPERTIES
            PASS_REGULAR_EXPRESSION "Done [0-9]+ runs"
            LABELS fuzz)
    endif()
endif()

#
# G4MH's memory protection against a reference written from the U2B
# manual, sharing nothing with g4mh_mpu.c (fuzz_g4mh_mpu.c): one
# instruction a step, under both backends. The smoke test must show
# instructions completed *and* refused by fetch and by data protection,
# the setting check run, and blocks translated.
#
if(EMU_GUEST_ARCH_G4MH)
    add_executable(fuzz-g4mh-mpu fuzz_g4mh_mpu.c)
    target_link_libraries(fuzz-g4mh-mpu PRIVATE emucore)
    target_link_options(fuzz-g4mh-mpu PRIVATE -fsanitize=fuzzer)
    target_compile_options(fuzz-g4mh-mpu PRIVATE -Wall -Wextra -Wundef)
    add_test(NAME fuzz-g4mh-mpu-smoke
             COMMAND ${CMAKE_COMMAND} -E env FUZZ_STATS=1
                     $<TARGET_FILE:fuzz-g4mh-mpu> -runs=20000 -seed=1
                     -max_len=512 -timeout=10)
    set_tests_properties(fuzz-g4mh-mpu-smoke PROPERTIES
        PASS_REGULAR_EXPRESSION
            "[1-9][0-9]* completed, [1-9][0-9]* MIP, [1-9][0-9]* MDP, .*[1-9][0-9]* setting checks.*jit [1-9][0-9]* translations"
        LABELS fuzz)
    file(GLOB _g4mpu_saved ${CMAKE_CURRENT_SOURCE_DIR}/regressions/g4mh-mpu/*)
    if(_g4mpu_saved)
        add_test(NAME fuzz-g4mh-mpu-regressions
                 COMMAND $<TARGET_FILE:fuzz-g4mh-mpu> -runs=0 -timeout=10
                         ${CMAKE_CURRENT_SOURCE_DIR}/regressions/g4mh-mpu)
        set_tests_properties(fuzz-g4mh-mpu-regressions PROPERTIES
            PASS_REGULAR_EXPRESSION "Done [0-9]+ runs"
            LABELS fuzz)
    endif()
endif()

#
# What arrives from outside the guest. No frontend's semantics here: each
# of these takes bytes a person or a program sends -- an image, a
# debugger's packets, an upload, a guest's virtio rings -- and is held to
# a reference written beside it. The smoke tests must show both outcomes
# reached, so a generator that only ever produced garbage, or only ever
# produced the happy path, cannot pass.
#
# fuzz-elf: emu_elf_load and emu_elf_map against an ELF32 reference, on a
# bus with memory at both ends of the address space (fuzz_elf.c).
#
add_executable(fuzz-elf fuzz_elf.c)
target_link_libraries(fuzz-elf PRIVATE emucore)
target_link_options(fuzz-elf PRIVATE -fsanitize=fuzzer)
target_compile_options(fuzz-elf PRIVATE -Wall -Wextra -Wundef)
add_test(NAME fuzz-elf-smoke
         COMMAND ${CMAKE_COMMAND} -E env FUZZ_STATS=1
                 $<TARGET_FILE:fuzz-elf> -runs=20000 -seed=1 -max_len=512
                 -timeout=10)
set_tests_properties(fuzz-elf-smoke PROPERTIES
    PASS_REGULAR_EXPRESSION
        "load [1-9][0-9]* accepted, [1-9][0-9]* refused; map [1-9][0-9]* accepted, [1-9][0-9]* refused; [1-9][0-9]* segments mapped, [1-9][0-9]* .bss tails, [1-9][0-9]* near 4 GB"
    LABELS fuzz)
file(GLOB _elf_saved ${CMAKE_CURRENT_SOURCE_DIR}/regressions/elf/*)
if(_elf_saved)
    add_test(NAME fuzz-elf-regressions
             COMMAND $<TARGET_FILE:fuzz-elf> -runs=0 -timeout=10
                     ${CMAKE_CURRENT_SOURCE_DIR}/regressions/elf)
    set_tests_properties(fuzz-elf-regressions PROPERTIES
        PASS_REGULAR_EXPRESSION "Done [0-9]+ runs"
        LABELS fuzz)
endif()

#
# fuzz-upload: an image arriving at run time -- TFTP through net_tftp.c's
# callbacks, gdb's vFlash* through emu_image_gdb_flash -- into an arena
# that behaves as the F746's, held to what a completed upload should run
# (fuzz_upload.c). Both sources are #included, so that their statics can
# be reset per input; lwIP's headers are stood in for (lwip-stub/).
#
add_executable(fuzz-upload fuzz_upload.c)
target_link_libraries(fuzz-upload PRIVATE emucore)
target_link_options(fuzz-upload PRIVATE -fsanitize=fuzzer)
target_compile_options(fuzz-upload PRIVATE -Wall -Wextra -Wundef)
target_compile_definitions(fuzz-upload PRIVATE EMU_NET=1)
target_include_directories(fuzz-upload PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lwip-stub
    ${PROJECT_SOURCE_DIR}/src/platform/common
    ${PROJECT_SOURCE_DIR}/src/net)
add_test(NAME fuzz-upload-smoke
         COMMAND ${CMAKE_COMMAND} -E env FUZZ_STATS=1
                 $<TARGET_FILE:fuzz-upload> -runs=20000 -seed=1 -max_len=1024
                 -timeout=10)
set_tests_properties(fuzz-upload-smoke PROPERTIES
    PASS_REGULAR_EXPRESSION
        "[1-9][0-9]* completed, [1-9][0-9]* failed, [1-9][0-9]* abandoned.*gdb [1-9][0-9]* erases, [1-9][0-9]* writes.*[1-9][0-9]* done; [1-9][0-9]* reloads, [1-9][0-9]* checked byte for byte"
    LABELS fuzz)
#
# fuzz-floppy: a disk's image -- the host runner's .MSA unpacker, and the
# Atari ST's controller reading and writing a .ST or a .STX -- against what
# the format says of one made here (fuzz_floppy.c). Both #included.
#
if(EMU_GUEST_ARCH_M68K AND M68K_ATARI_ST)
    add_executable(fuzz-floppy fuzz_floppy.c)
    target_link_libraries(fuzz-floppy PRIVATE emucore)
    target_link_options(fuzz-floppy PRIVATE -fsanitize=fuzzer)
    target_compile_options(fuzz-floppy PRIVATE -Wall -Wextra -Wundef)
    target_include_directories(fuzz-floppy PRIVATE
        ${PROJECT_SOURCE_DIR}/src/frontend/m68k
        ${PROJECT_SOURCE_DIR}/src/frontend/m68k/st)
    add_test(NAME fuzz-floppy-smoke
             COMMAND ${CMAKE_COMMAND} -E env FUZZ_STATS=1
                     $<TARGET_FILE:fuzz-floppy> -runs=20000 -seed=1
                     -max_len=512 -timeout=10)
    set_tests_properties(fuzz-floppy-smoke PROPERTIES
        PASS_REGULAR_EXPRESSION
            "[1-9][0-9]* of them disks; [1-9][0-9]* .ST, [1-9][0-9]* .STX, [1-9][0-9]* damaged, [1-9][0-9]* raw; .* [1-9][0-9]* sectors read, [1-9][0-9]* written, [1-9][0-9]* IDs, [1-9][0-9]* tracks; [1-9][0-9]* lost, [1-9][0-9]* bad CRCs, [1-9][0-9]* not found, [1-9][0-9]* fuzzy, [1-9][0-9]* uneven, [1-9][0-9]* cut"
        LABELS fuzz)
    # And the seeds, each the smallest input that shows one mutant.
    add_test(NAME fuzz-floppy-regressions
             COMMAND $<TARGET_FILE:fuzz-floppy> -runs=0 -timeout=10
                     ${CMAKE_CURRENT_SOURCE_DIR}/regressions/floppy
                     ${CMAKE_CURRENT_SOURCE_DIR}/seeds/floppy)
    set_tests_properties(fuzz-floppy-regressions PROPERTIES
        PASS_REGULAR_EXPRESSION "Done 5[0-9] runs"
        LABELS fuzz)
endif()
#
# fuzz-telnet: the console's byte stream through net_telnet.c's
# callbacks, against RFC 854 (fuzz_telnet.c); lwIP stood in for as for
# fuzz-upload.
#
add_executable(fuzz-telnet fuzz_telnet.c)
target_link_options(fuzz-telnet PRIVATE -fsanitize=fuzzer)
target_compile_options(fuzz-telnet PRIVATE -Wall -Wextra -Wundef)
target_include_directories(fuzz-telnet PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lwip-stub
    ${PROJECT_SOURCE_DIR}/src/net)
add_test(NAME fuzz-telnet-smoke
         COMMAND $<TARGET_FILE:fuzz-telnet> -runs=50000 -seed=1 -max_len=2048
                 -timeout=10)
set_tests_properties(fuzz-telnet-smoke PROPERTIES
    PASS_REGULAR_EXPRESSION "Done 50000 runs" LABELS fuzz)
add_test(NAME fuzz-telnet-regressions
         COMMAND $<TARGET_FILE:fuzz-telnet> -runs=0 -timeout=10
                 ${CMAKE_CURRENT_SOURCE_DIR}/regressions/telnet)
set_tests_properties(fuzz-telnet-regressions PROPERTIES
    PASS_REGULAR_EXPRESSION "Done [0-9]+ runs" LABELS fuzz)

#
# fuzz-dhcpd: what the PC at the other end of the board's USB cable asks of its
# DHCP server, against RFC 2131 (fuzz_dhcpd.c).
#
add_executable(fuzz-dhcpd fuzz_dhcpd.c)
target_link_options(fuzz-dhcpd PRIVATE -fsanitize=fuzzer)
target_compile_options(fuzz-dhcpd PRIVATE -Wall -Wextra -Wundef)
add_test(NAME fuzz-dhcpd-smoke
         COMMAND ${CMAKE_COMMAND} -E env FUZZ_STATS=1
                 $<TARGET_FILE:fuzz-dhcpd> -runs=50000 -seed=1 -max_len=700
                 -timeout=10)
set_tests_properties(fuzz-dhcpd-smoke PROPERTIES
    PASS_REGULAR_EXPRESSION
        "[1-9][0-9]* offers, [1-9][0-9]* acks, [1-9][0-9]* naks, [1-9][0-9]* informs, [1-9][0-9]* to one address, [1-9][0-9]* not answered"
    LABELS fuzz)

file(GLOB _upload_saved ${CMAKE_CURRENT_SOURCE_DIR}/regressions/upload/*)
if(_upload_saved)
    add_test(NAME fuzz-upload-regressions
             COMMAND $<TARGET_FILE:fuzz-upload> -runs=0 -timeout=10
                     ${CMAKE_CURRENT_SOURCE_DIR}/regressions/upload)
    set_tests_properties(fuzz-upload-regressions PROPERTIES
        PASS_REGULAR_EXPRESSION "Done [0-9]+ runs"
        LABELS fuzz)
endif()

#
# fuzz-gdb: the gdb stub, as a TCP peer can drive it -- packets framed or
# not, escaped or not, past the buffer, ^C between -- configured as a
# board's is, with a real frontend's description and flash ops
# (fuzz_gdb.c). Replies must be framed, and a packet may write no more
# memory than it carried.
#
add_executable(fuzz-gdb fuzz_gdb.c)
target_link_libraries(fuzz-gdb PRIVATE emucore)
target_link_options(fuzz-gdb PRIVATE -fsanitize=fuzzer)
target_compile_options(fuzz-gdb PRIVATE -Wall -Wextra -Wundef)
add_test(NAME fuzz-gdb-smoke
         COMMAND ${CMAKE_COMMAND} -E env FUZZ_STATS=1
                 $<TARGET_FILE:fuzz-gdb> -runs=20000 -seed=1 -max_len=1024
                 -timeout=10)
set_tests_properties(fuzz-gdb-smoke PROPERTIES
    PASS_REGULAR_EXPRESSION
        "[1-9][0-9]* packets \\([1-9][0-9]* bad checksums, [1-9][0-9]* past the buffer, [1-9][0-9]* \\^C\\), [1-9][0-9]* replies; [1-9][0-9]* runs \\([1-9][0-9]* stepping\\); [1-9][0-9]* packets wrote memory"
    LABELS fuzz)
file(GLOB _gdb_saved ${CMAKE_CURRENT_SOURCE_DIR}/regressions/gdb/*)
if(_gdb_saved)
    add_test(NAME fuzz-gdb-regressions
             COMMAND $<TARGET_FILE:fuzz-gdb> -runs=0 -timeout=10
                     ${CMAKE_CURRENT_SOURCE_DIR}/regressions/gdb)
    set_tests_properties(fuzz-gdb-regressions PROPERTIES
        PASS_REGULAR_EXPRESSION "Done [0-9]+ runs"
        LABELS fuzz)
endif()

#
# fuzz-virtio: TinyEMU's virtio devices following descriptors and rings a
# guest wrote -- console, read-only disk, loopback network, keyboard,
# mouse -- in a guest RAM that ends on no page boundary (fuzz_virtio.c).
# Host builds only: virtio is.
#
if(EMU_VIRTIO_BUILT)
    add_executable(fuzz-virtio fuzz_virtio.c)
    target_link_libraries(fuzz-virtio PRIVATE emucore)
    target_link_options(fuzz-virtio PRIVATE -fsanitize=fuzzer)
    target_compile_options(fuzz-virtio PRIVATE -Wall -Wextra -Wundef)
    # From the seeds and the regressions, as fuzz-ir's starts: from
    # nothing, 20,000 runs never complete a request, and no interrupt is
    # raised to count.
    add_test(NAME fuzz-virtio-smoke
             COMMAND sh -c "rm -rf virtio-smoke && mkdir virtio-smoke && cp \"$1\"/* \"$2\"/* virtio-smoke/ && FUZZ_STATS=1 exec \"$3\" -runs=20000 -seed=1 -max_len=1024 -timeout=10 virtio-smoke"
                     sh ${CMAKE_CURRENT_SOURCE_DIR}/seeds/virtio
                     ${CMAKE_CURRENT_SOURCE_DIR}/regressions/virtio
                     $<TARGET_FILE:fuzz-virtio>)
    set_tests_properties(fuzz-virtio-smoke PROPERTIES
        PASS_REGULAR_EXPRESSION
            "[1-9][0-9]* queues set up, [1-9][0-9]* buffers posted \\([1-9][0-9]* with a chain\\), [1-9][0-9]* input events, [1-9][0-9]* interrupts raised"
        LABELS fuzz)
    file(GLOB _virtio_saved ${CMAKE_CURRENT_SOURCE_DIR}/regressions/virtio/*)
    if(_virtio_saved)
        add_test(NAME fuzz-virtio-regressions
                 COMMAND $<TARGET_FILE:fuzz-virtio> -runs=0 -timeout=10
                         ${CMAKE_CURRENT_SOURCE_DIR}/regressions/virtio)
        set_tests_properties(fuzz-virtio-regressions PROPERTIES
            PASS_REGULAR_EXPRESSION "Done [0-9]+ runs"
            LABELS fuzz)
    endif()

    # fuzz-virtio-board: the two that a board has, the network over its own link
    # and the USB device over its controller, both played by the fuzzer.
    add_executable(fuzz-virtio-board fuzz_virtio.c)
    target_compile_definitions(fuzz-virtio-board PRIVATE FUZZ_BOARD=1)
    target_link_libraries(fuzz-virtio-board PRIVATE emucore)
    target_link_options(fuzz-virtio-board PRIVATE -fsanitize=fuzzer)
    target_compile_options(fuzz-virtio-board PRIVATE -Wall -Wextra -Wundef)
    add_test(NAME fuzz-virtio-board-smoke
             COMMAND sh -c "rm -rf virtio-board-smoke && mkdir virtio-board-smoke && cp \"$1\"/* virtio-board-smoke/ && FUZZ_STATS=1 exec \"$2\" -runs=20000 -seed=1 -max_len=1024 -timeout=10 virtio-board-smoke"
                     sh ${CMAKE_CURRENT_SOURCE_DIR}/seeds/virtio-board
                     $<TARGET_FILE:fuzz-virtio-board>)
    set_tests_properties(fuzz-virtio-board-smoke PROPERTIES
        PASS_REGULAR_EXPRESSION
            "[1-9][0-9]* frames out, [1-9][0-9]* things on the bus, [1-9][0-9]* endpoints opened, [1-9][0-9]* pieces of transfers, [1-9][0-9]* ended"
        LABELS fuzz)
endif()
