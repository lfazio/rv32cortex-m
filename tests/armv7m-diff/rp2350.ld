/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rp2350.ld - the harness in the RP2350's SRAM, all 520 KB of it: loaded
 * there by the probe, so .data needs no copy. RAM ends where the part's
 * does, which sys.c's accesses past the end depend on, and starts where
 * rp2350_emu.ld's does, with the same things first: a register that held
 * an address of the harness's differed between the two by where each had
 * put it, in 60 of 28,000 random encodings, beside the ones that mattered.
 */
ENTRY(Secure_Start)

MEMORY {
    SECURE (rwx) : ORIGIN = 0x20000000, LENGTH = 2K
    CODE   (rwx) : ORIGIN = 0x20000800, LENGTH = 382K
    RAM    (rwx) : ORIGIN = 0x20060000, LENGTH = 136K
}

__secure_end = ORIGIN(SECURE) + LENGTH(SECURE);
__secure_stack = __secure_end;
__stack_top = ORIGIN(RAM) + LENGTH(RAM);
__ram_end = ORIGIN(RAM) + LENGTH(RAM);

SECTIONS {
    .secure  : { KEEP(*(.secure)) } > SECURE
    .vectors : { KEEP(*(.vectors)) } > CODE
    .text    : { *(.text*) *(.rodata*) } > CODE
    /* The console's, which the emulator's image does not have. */
    .console (NOLOAD) : { . = ALIGN(4); *(.bss._SEGGER_RTT) *(.bss.g_up)
                                          *(.bss.took) } > CODE
    /* sys.c executes from this under an MPU region. */
    .sram1 (NOLOAD) : { . = ALIGN(1024); *(.sram1) *(.sram1_more) } > RAM
    .data : { *(.data*) } > RAM
    .bss (NOLOAD) : {
        . = ALIGN(16);
        __bss_start = .;
        *(.bss.diff_mem)
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > RAM
}
