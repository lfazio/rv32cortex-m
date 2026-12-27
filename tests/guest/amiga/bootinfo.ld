/* SPDX-License-Identifier: Apache-2.0 */
/* Where an m68k Linux is linked, and in as many segments. */
ENTRY(_start)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS {
    . = 0x1000;
    .text : { *(.text.start) *(.text*) *(.rodata*) } :text
    . = ALIGN(0x2000);
    .data : { *(.data*) } :data
    _filled = ALIGN(4);
    .bss : { *(.bss*) *(COMMON) } :data
    _end = .;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
