/* SPDX-License-Identifier: Apache-2.0 */
/*
 * n6_s.ld - n6.ld for a harness that stays in the Secure state (DIFF_SECURE): linked
 * where it is loaded, at the memory's Secure addresses, and what the trace unit writes
 * with its data (n6_pin.c) in AXISRAM2 behind the code, since it does not reach the DTCM.
 */
ENTRY(Secure_Start)

MEMORY {
    SECURE (rwx) : ORIGIN = 0x34180400, LENGTH = 3K
    CODE   (rwx) : ORIGIN = 0x34190000, LENGTH = 448K
    RAM    (rwx) : ORIGIN = 0x30000000, LENGTH = 128K
}

__secure_stack = ORIGIN(SECURE) + LENGTH(SECURE);
__ns_offset = 0; /* n6_start.S names it */
__stack_top = ORIGIN(RAM) + LENGTH(RAM);
__ram_start = ORIGIN(RAM);
__ram_end = ORIGIN(RAM) + LENGTH(RAM);

SECTIONS {
    .secure  : { KEEP(*(.secure)) } > SECURE
    .vectors : { KEEP(*(.vectors)) } > CODE
    /* The trace, at a place that is the same however large the program is: n6_pin.c. */
    .took 0x34194000 (NOLOAD) : { *(.bss.took) } > CODE
    .text    : { *(.text*) *(.rodata*) } > CODE
    /* sys.c executes from this under an MPU region. */
    .sram1 (NOLOAD) : { . = ALIGN(1024); *(.sram1) *(.sram1_more) } > RAM
    .data : {
        __data_start = .;
        *(.data*)
        . = ALIGN(4);
        __data_end = .;
    } > RAM AT> CODE
    __data_lma = LOADADDR(.data);
    .bss (NOLOAD) : {
        . = ALIGN(16);
        __bss_start = .;
        *(.bss.diff_mem)
        *(.bss*)
        *(COMMON)
        *(.con_bss*)
        . = ALIGN(4);
        __bss_end = .;
    } > RAM
}
