/* SPDX-License-Identifier: Apache-2.0 */
/*
 * s.ld - the Secure half of a guest in two: guest.ld's map, less what the
 * attribution unit gives away (tzone_s.c). The veneers GCC makes for the
 * entry functions go to a page of their own, the only Secure memory the
 * Non-secure state may branch to; and the stack is the loader's, at the
 * top of the RAM, past the Non-secure half's. TZONE_ROM is where the two of
 * them are (tests/guest/CMakeLists.txt).
 */
ENTRY(_start)

MEMORY {
    ROM (rx)  : ORIGIN = TZONE_ROM, LENGTH = 28K
    NSC (rx)  : ORIGIN = TZONE_ROM + 0x7000, LENGTH = 4K
    RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 16K
}

SECTIONS {
    .vectors : { KEEP(*(.vectors)) } > ROM
    .text    : { *(.text*) *(.rodata*) } > ROM
    /* At an address, or ld has none to size the veneers with. */
    .gnu.sgstubs ORIGIN(NSC) : { . = ALIGN(32); *(.gnu.sgstubs*) } > NSC
    .data : {
        __data_start = .;
        *(.data*)
        __data_end = .;
    } > RAM AT> ROM
    __data_lma = LOADADDR(.data);
    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss*)
        *(COMMON)
        __bss_end = .;
    } > RAM
}
