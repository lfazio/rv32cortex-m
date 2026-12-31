/* SPDX-License-Identifier: Apache-2.0 */
/* lock7.ld - lock.c in a part's RAM, its flash left alone: lock.py has where,
 * and what is added to load it. */
ENTRY(Secure_Start)

MEMORY {
    RAM (rwx) : ORIGIN = LOCK_RAM, LENGTH = 64K
}

__secure_stack = ORIGIN(RAM) + LENGTH(RAM);

SECTIONS {
    .image : AT(LOCK_RAM + LOCK_LOAD) {
        KEEP(*(.s_vectors))
        *(.text*) *(.rodata*) *(.data*)
        . = ALIGN(4);
    } > RAM
    .bss (NOLOAD) : {
        . = ALIGN(32);
        __bss_start = .;
        *(.bss* COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > RAM
}
