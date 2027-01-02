/* SPDX-License-Identifier: Apache-2.0 */
/*
 * n6.ld - the harness in the STM32N6's AXISRAM2, its data in the DTCM.
 *
 * The Secure stub is where the boot ROM's image would be. The rest is
 * linked at AXISRAM2's Non-secure address and loaded at its Secure one,
 * the only one open when the probe writes it. RAM is all of the DTCM, and
 * starts where n6_emu.ld's does: an address of the harness's is one number
 * on both (rp2350.ld says what that was for).
 */
ENTRY(Secure_Start)

MEMORY {
    SECURE (rwx) : ORIGIN = 0x34180400, LENGTH = 3K
    CODE   (rwx) : ORIGIN = 0x24190000, LENGTH = 448K
    LOAD   (rwx) : ORIGIN = 0x34190000, LENGTH = 448K
    RAM    (rwx) : ORIGIN = 0x20000000, LENGTH = 128K
}

__secure_stack = ORIGIN(SECURE) + LENGTH(SECURE);
__ns_offset = ORIGIN(CODE) - 0x24100000;
__stack_top = ORIGIN(RAM) + LENGTH(RAM);
__ram_start = ORIGIN(RAM);
__ram_end = ORIGIN(RAM) + LENGTH(RAM);

SECTIONS {
    .secure  : { KEEP(*(.secure)) } > SECURE
    .vectors : { KEEP(*(.vectors)) } > CODE AT> LOAD
    .text    : ALIGN_WITH_INPUT { *(.text*) *(.rodata*) } > CODE AT> LOAD
    /* sys.c executes from this under an MPU region. */
    .sram1 (NOLOAD) : { . = ALIGN(1024); *(.sram1) *(.sram1_more) } > RAM
    .data : {
        __data_start = .;
        *(.data*)
        . = ALIGN(4);
        __data_end = .;
    } > RAM AT> LOAD
    __data_lma = LOADADDR(.data) - 0x10000000;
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
