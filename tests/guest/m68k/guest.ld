/* SPDX-License-Identifier: Apache-2.0 */
/*
 * guest.ld - a 68000 guest: ROM at zero, where the part reads its stack
 * pointer and pc, and RAM in the upper half of its 16 MB
 * (include/m68k/m68k_memmap.h).
 *
 * RAM's length here is the most a platform can give. What it does give is
 * the loader's stack pointer, and start.S checks the image fits under it.
 */

ENTRY(_start)

MEMORY {
    ROM (rx)  : ORIGIN = 0x000000, LENGTH = 8M
    RAM (rwx) : ORIGIN = 0x800000, LENGTH = 0x7F0000
}

SECTIONS {
    .vectors : { KEEP(*(.vectors)) } > ROM
    .text    : { *(.text*) *(.rodata*) *(.eh_frame*) . = ALIGN(4); } > ROM

    .data : {
        __data_start = .;
        *(.data*)
        *(.got*)    /* a compiler that defaults to -fPIE has one */
        . = ALIGN(4);
        __data_end = .;
    } > RAM AT> ROM
    __data_lma = LOADADDR(.data);

    .bss (NOLOAD) : {
        . = ALIGN(4);
        __bss_start = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > RAM

    /DISCARD/ : { *(.comment) *(.note*) }
}
