/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rom.ld - a whole ROM for an Amiga: 256 KB, the last below 0x1000000, and at
 * zero as well until CIA A says no. Its variables are in chip memory, past the
 * vectors, and start as noughts.
 */

ENTRY(_start)

MEMORY {
    ROM (rx)  : ORIGIN = 0xFC0000, LENGTH = 256K
    RAM (rwx) : ORIGIN = 0x000400, LENGTH = 128K - 0x400
}

SECTIONS {
    .reset   : { KEEP(*(.reset)) } > ROM
    .text    : { *(.text*) *(.rodata*) } > ROM

    /* Where a program that starts the machine again reads the ROM's size. */
    .size 0xFFFFEC : { LONG(0x40000) FILL(0) . = 20; } > ROM

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss*) *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > RAM
    __stack_top = 0x20000;
    ASSERT(__bss_end + 0x1000 <= __stack_top, "no room for the stack")

    .data : { *(.data*) }
    ASSERT(SIZEOF(.data) == 0, "a variable that starts as something")
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
