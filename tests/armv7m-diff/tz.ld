/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tz.ld - the Security Extension's suite, in RAM and the same on both
 * sides: loaded into the RP2350's SRAM by the probe and into the
 * emulator's RAM by its loader. The console, which is what the two do not
 * have in common, comes after everything whose address is ever printed.
 */
ENTRY(Secure_Start)

MEMORY {
    SECURE  (rwx) : ORIGIN = 0x20000000, LENGTH = 48K
    NSC     (rwx) : ORIGIN = 0x2000C000, LENGTH = 1K
    NONSEC  (rwx) : ORIGIN = 0x20010000, LENGTH = 32K
    CONSOLE (rwx) : ORIGIN = 0x20018000, LENGTH = 32K
}

__secure_stack = ORIGIN(SECURE) + LENGTH(SECURE);

SECTIONS {
    .console : { *con.o(.text* .rodata* .data* .bss* .con_bss* COMMON) } > CONSOLE
    .nonsec  : {
        KEEP(*(.ns_vectors))
        *(.ns_text)
        ns_code = .; /* C, whose addresses are not logged: tz.h, place() */
        *tz_ns.o(.text*)
        ns_code_end = .;
        *tz_ns.o(.rodata* .data* .bss* COMMON)
        . = ALIGN(32);
    } > NONSEC
    .nsc     : { KEEP(*(.nsc)) } > NSC
    .secure  : {
        KEEP(*(.s_vectors))
        *tz.o(.text*)
        s_code = .;
        *(.scode)
        *(.text*)
        s_code_end = .;
        *(.rodata* .data*)
        . = ALIGN(4);
    } > SECURE
    .bss (NOLOAD) : {
        . = ALIGN(8);
        __bss_start = .;
        *(.bss* COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > SECURE
}
