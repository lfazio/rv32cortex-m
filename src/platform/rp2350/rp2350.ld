/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Linker script for the RP2350 with 4 MB of QSPI flash (RP2350-Zero).
 *
 * Flash is executed in place at 0x10000000, through a 16 KB cache. The
 * SRAM is ten banks: eight of 64 KB, interleaved word by word from
 * 0x20000000, and two of 4 KB after them that are not. Interleaving is
 * what lets the core and the DMA (or the debugger reading the console)
 * use the memory at once without waiting for each other, so everything
 * the emulator and the guest use lies there; the two small banks take
 * the stacks, which nothing else then competes for.
 *
 * The section and symbol names are the F746's script's, so that the
 * tools that read a map or an ELF find the same things in both.
 */

ENTRY(Reset_Handler)

MEMORY
{
    FLASH     (rx)  : ORIGIN = 0x10000000, LENGTH = 4096K
    RAM       (rwx) : ORIGIN = 0x20000000, LENGTH = 512K
    SCRATCH_X (rwx) : ORIGIN = 0x20080000, LENGTH = 4K
    SCRATCH_Y (rwx) : ORIGIN = 0x20081000, LENGTH = 4K
}

/* The main stack: start-up, then interrupts alone (emu_os.c). */
_estack = ORIGIN(SCRATCH_Y) + LENGTH(SCRATCH_Y);
_main_stack_limit = ORIGIN(SCRATCH_Y);

SECTIONS
{
    /* The table first: with no other instruction the boot ROM takes the
       start of the image for one. Its IMAGE_DEF block next, and it must
       be in the first 4 KB. */
    .isr_vector :
    {
        KEEP(*(.isr_vector))
        . = ALIGN(4);
        KEEP(*(.image_def))
        . = ALIGN(4);
        __image_def_end = .;
    } > FLASH
    ASSERT(__image_def_end <= ORIGIN(FLASH) + 4K,
           "the IMAGE_DEF is past the 4 KB the boot ROM searches")

    .text :
    {
        . = ALIGN(4);
        /* An instrument, 0 unless -DEMU_LAYOUT_PAD=N: every function in
           flash N bytes further, and nothing else changed. */
        . = . + (DEFINED(EMU_LAYOUT_PAD) ? EMU_LAYOUT_PAD : 0);
        *(.text)
        *(.text*)
        *(.glue_7)
        *(.glue_7t)
        *(.eh_frame)
        KEEP(*(.init))
        KEEP(*(.fini))
        . = ALIGN(4);
        _etext = .;
    } > FLASH

    .rodata :
    {
        . = ALIGN(4);
        *(.rodata)
        *(.rodata*)
        /* The embedded guest image lives here; see guest_image.S. */
        . = ALIGN(4);
        *(.rodata.guest)
        . = ALIGN(4);
    } > FLASH

    .ARM.extab : {
        . = ALIGN(4);
        *(.ARM.extab* .gnu.linkonce.armextab.*)
        . = ALIGN(4);
    } > FLASH

    .ARM : {
        . = ALIGN(4);
        __exidx_start = .;
        *(.ARM.exidx*)
        __exidx_end = .;
        . = ALIGN(4);
    } > FLASH

    .preinit_array :
    {
        . = ALIGN(4);
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array*))
        PROVIDE_HIDDEN(__preinit_array_end = .);
        . = ALIGN(4);
    } > FLASH

    .init_array :
    {
        . = ALIGN(4);
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array*))
        PROVIDE_HIDDEN(__init_array_end = .);
        . = ALIGN(4);
    } > FLASH

    .fini_array :
    {
        . = ALIGN(4);
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT(.fini_array.*)))
        KEEP(*(.fini_array*))
        PROVIDE_HIDDEN(__fini_array_end = .);
        . = ALIGN(4);
    } > FLASH

    /* Initialised data, and with it the code that runs from SRAM: both
       copied from flash by startup.c. */
    _sidata = LOADADDR(.data);
    .data :
    {
        . = ALIGN(8);
        _sdata = .;
        *(.data)
        *(.data*)

        /* What cannot run from the flash: the code that changes how the
           flash is read (board.c). */
        *(.ramfunc*)

        /*
         * What EMU_HOT_TEXT_SECTION and EMU_INTERP_TEXT_SECTION name, when
         * a build asks for it: .hot, in the order the F746's ITCM has.
         */
        . = ALIGN(8);
        __hot_start = .;
        . = . + (DEFINED(EMU_LAYOUT_PAD_HOT) ? EMU_LAYOUT_PAD_HOT : 0);
        *(.hot.0helper)
        *(.hot)
        *(.hot.late)
        *(.hot*)
        . = ALIGN(8);
        __hot_end = .;
        _edata = .;
    } > RAM AT> FLASH

    /* Thread-local storage as picolibc lays it out; the F746's script
       has why each of these symbols is needed (board_tls_init). */
    .tdata : ALIGN(8)
    {
        __tls_base = .;
        *(.tdata .tdata.* .gnu.linkonce.td.*)
    } > RAM AT> FLASH
    __tdata_source = LOADADDR(.tdata);
    __tdata_size = SIZEOF(.tdata);

    .tbss (NOLOAD) : ALIGN(8)
    {
        *(.tbss .tbss.* .gnu.linkonce.tb.*)
        *(.tcommon)
    } > RAM
    __tbss_offset = ADDR(.tbss) - __tls_base;
    __tbss_size = SIZEOF(.tbss);
    __tls_align = MAX(ALIGNOF(.tdata), ALIGNOF(.tbss));
    __arm32_tls_tcb_offset = MAX(8, __tls_align);
    .tbss_space (NOLOAD) :
    {
        . = ADDR(.tbss) + SIZEOF(.tbss);
    } > RAM

    /* And core 1's, where both cores run (smp.c): as long as the two above,
       and nothing for a firmware that uses one. */
    ASSERT(__tls_align <= 32, "the second core's block is aligned to 32")
    .tls1 (NOLOAD) :
    {
        . = ALIGN(32);
        __tls1_base = .;
        . = . + (DEFINED(EMU_TLS_CORE1) ? __tbss_offset + __tbss_size : 0);
    } > RAM

    .bss (NOLOAD) :
    {
        . = ALIGN(8);
        _sbss = .;
        __bss_start__ = _sbss;
        . = . + (DEFINED(EMU_LAYOUT_PAD_BSS) ? EMU_LAYOUT_PAD_BSS : 0);
        *(.bss)
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        _ebss = .;
        __bss_end__ = _ebss;
    } > RAM

    /* Guest RAM: every striped byte the firmware leaves. */
    .guest_ram (NOLOAD) :
    {
        . = ALIGN(8);
        . = . + (DEFINED(EMU_LAYOUT_PAD_RAM) ? EMU_LAYOUT_PAD_RAM : 0);
        __guest_ram_start = .;
        . = ORIGIN(RAM) + LENGTH(RAM);
        __guest_ram_end = .;
        PROVIDE(end = .); /* no heap: sbrk has nowhere to grow into */
        PROVIDE(_end = .);
    } > RAM

    /* The first FreeRTOS task's stack, which runs everything (emu_os.c). */
    .task_stack (NOLOAD) :
    {
        __task_stack_start = .;
        . = . + LENGTH(SCRATCH_X);
        __task_stack_end = .;
    } > SCRATCH_X

    .main_stack (NOLOAD) :
    {
        . = . + LENGTH(SCRATCH_Y);
    } > SCRATCH_Y

    /* A guest that starts, not one byte of room: the F446 linked with 760. */
    ASSERT(__guest_ram_end >= __guest_ram_start + 8K,
           "less than 8 KiB of RAM left for the guest: reduce the firmware's static data")

    .ARM.attributes 0 : { *(.ARM.attributes) }
}
