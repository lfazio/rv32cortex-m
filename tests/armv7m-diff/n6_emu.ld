/* SPDX-License-Identifier: Apache-2.0 */
/*
 * n6_emu.ld - emu.ld for the emulator's half of an STM32N6 run: the
 * image read-only at the guest map's flash, as every Cortex-M guest's is,
 * and RAM where n6.ld puts the board's, so that an address of the
 * harness's is the same number on both. The emulator is given all of the
 * part's DTCM (run.py), and the stack starts at the end of it.
 */

ENTRY(_start)

MEMORY {
    ROM (rx)  : ORIGIN = 0x08000000, LENGTH = 1M
    RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 128K
}

__ram_end = ORIGIN(RAM) + LENGTH(RAM);

SECTIONS {
    /* sys.c executes from this under an MPU region; RAM is executable here. */
    .sram1 (NOLOAD) : { . = ALIGN(1024); *(.sram1) *(.sram1_more) } > RAM
    .vectors : { KEEP(*(.vectors)) } > ROM
    .text    : { *(.text*) *(.rodata*) } > ROM

    /* Copied by start.S from where the image has it: emu.ld. */
    .data : {
        __data_start = .;
        *(.data*)
        __data_end = .;
    } > RAM AT> ROM
    __data_lma = LOADADDR(.data);

    .bss (NOLOAD) : {
        . = ALIGN(16);
        __bss_start = .;
        *(.bss.diff_mem)
        *(.bss*)
        *(COMMON)
        *(.con_bss*)
        __bss_end = .;
    } > RAM
}
