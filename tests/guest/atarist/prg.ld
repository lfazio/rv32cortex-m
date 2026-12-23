/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A program for GEMDOS: linked at zero, and moved to where it is loaded by
 * the list of addresses elf2prg.py makes of --emit-relocs.
 */
OUTPUT_ARCH(m68k)
ENTRY(_start)
SECTIONS
{
    . = 0;
    .text : { *(.text.start) *(.text .text.*) *(.rodata .rodata.*) . = ALIGN(4); }
    .data : { *(.data .data.*) . = ALIGN(4); }
    .bss (NOLOAD) : { *(.bss .bss.* COMMON) . = ALIGN(4); }
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
