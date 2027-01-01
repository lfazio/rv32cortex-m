/* SPDX-License-Identifier: Apache-2.0 */
/* ns.ld - the Non-secure half: the 32 KB after the Secure half's (s.ld),
 * and 16 KB of RAM, its stack at the top of it. */
ENTRY(_start)

MEMORY {
    ROM (rx)  : ORIGIN = TZONE_ROM + 0x8000, LENGTH = 32K
    RAM (rwx) : ORIGIN = 0x20004000, LENGTH = 16K
}

SECTIONS {
    .vectors : { KEEP(*(.vectors)) } > ROM
    .text    : { *(.text*) *(.rodata*) } > ROM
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
