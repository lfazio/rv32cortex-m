/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tz.ld - the Security Extension's suite, in RAM and the same on both
 * sides: loaded into the board's by the probe and into the emulator's by
 * its loader. The console, which is what the two do not have in common,
 * comes after everything whose address is ever printed.
 *
 * run.py gives TZ_RAM, where that RAM is, and TZ_LOAD, how far from there
 * the probe is to write it: the STM32N6's has two addresses, and what is in
 * front of the suite there is apart (n6_tz.S).
 */
ENTRY(Secure_Start)

MEMORY {
    SECURE  (rwx) : ORIGIN = TZ_RAM, LENGTH = 48K
    NSC     (rwx) : ORIGIN = TZ_RAM + 0xC000, LENGTH = 1K
    NONSEC  (rwx) : ORIGIN = TZ_RAM + 0x10000, LENGTH = 32K
    CONSOLE (rwx) : ORIGIN = TZ_RAM + 0x18000, LENGTH = 32K
    PART    (rwx) : ORIGIN = 0x34180400, LENGTH = 16K
}

__secure_stack = ORIGIN(SECURE) + LENGTH(SECURE);

SECTIONS {
    .part    : { KEEP(*(.part)) } > PART
    .v81     : AT(ADDR(.v81) + TZ_LOAD) {
        *tz_v81_c.o(.text* .rodata* .data* .bss*)
        *tz_idau_c.o(.text* .rodata* .data* .bss*)
    } > CONSOLE
    .console : AT(ADDR(.console) + TZ_LOAD) {
        *con_c.o(.text* .rodata* .data* .bss* .con_bss* COMMON)
    } > CONSOLE
    .nonsec  : AT(ADDR(.nonsec) + TZ_LOAD) {
        KEEP(*(.ns_vectors))
        *(.ns_text)
        ns_code = .; /* C, whose addresses are not logged: tz.h, place() */
        *(.ns_code)
        *tz_ns_c.o(.text*)
        ns_code_end = .;
        *tz_ns_c.o(.rodata* .data* .bss* COMMON)
        *lock_ns_c.o(.text* .rodata* .data* .bss* COMMON)
        . = ALIGN(32);
    } > NONSEC
    .nsc     : AT(ADDR(.nsc) + TZ_LOAD) { KEEP(*(.nsc)) } > NSC
    .secure  : AT(ADDR(.secure) + TZ_LOAD) {
        KEEP(*(.s_vectors))
        *tz_S.o(.text*)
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
