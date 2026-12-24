/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rp2350.ld - the harness in the RP2350's SRAM, all 520 KB of it: loaded
 * there by the probe, so .data needs no copy. RAM ends where the part's
 * does, which sys.c's accesses past the end depend on.
 */
ENTRY(Secure_Start)

MEMORY {
    SECURE (rwx) : ORIGIN = 0x20000000, LENGTH = 2K
    RAM    (rwx) : ORIGIN = 0x20000800, LENGTH = 518K
}

__secure_end = ORIGIN(SECURE) + LENGTH(SECURE);
__secure_stack = __secure_end;
__stack_top = ORIGIN(RAM) + LENGTH(RAM);
__ram_end = ORIGIN(RAM) + LENGTH(RAM);

SECTIONS {
    .secure  : { KEEP(*(.secure)) } > SECURE
    .vectors : { KEEP(*(.vectors)) } > RAM
    .text    : { *(.text*) *(.rodata*) } > RAM
    .data    : { . = ALIGN(4); *(.data*) } > RAM
    /* sys.c executes from this under an MPU region. */
    .sram1 (NOLOAD) : { . = ALIGN(1024); *(.sram1*) } > RAM
    .bss (NOLOAD) : {
        . = ALIGN(16);
        __bss_start = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > RAM
}
