/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rom.ld - a program that is an Amiga's whole ROM: 256 KB that end where the
 * address space of a 68000 does, and at zero as well until CIA A says no. Its
 * variables are in chip memory, past the vectors.
 */

ENTRY(_start)

MEMORY {
    ROM (rx)  : ORIGIN = 0xFC0000, LENGTH = 256K
    RAM (rwx) : ORIGIN = 0x000400, LENGTH = 512K - 0x400
}

SECTIONS {
    .reset   : { KEEP(*(.reset)) } > ROM
    .text    : { *(.text*) *(.rodata*) *(.eh_frame*) . = ALIGN(4); } > ROM

    .data : {
        __data_start = .;
        *(.data*)
        *(.got*)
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

    vectors = 0;
    __stack_top = 0x80000;
    ASSERT(__bss_end + 0x1000 <= __stack_top, "no room for the stack")
    /DISCARD/ : { *(.comment) *(.note*) }
}
