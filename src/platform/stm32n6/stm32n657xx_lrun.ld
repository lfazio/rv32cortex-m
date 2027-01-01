/* SPDX-License-Identifier: Apache-2.0 */
/*
 * stm32n657xx_lrun.ld - the Nucleo-N657X0-Q, load-and-run from AXISRAM.
 *
 * Started from ST's own STM32N657XX_LRUN.ld and given a .guest_ram
 * section, exactly as the F446 and F746 scripts are.
 *
 * **Why LRUN and not the AXISRAM2 FSBL shape.** The N6 has no internal
 * user flash at all, so every arrangement here is about where in AXISRAM
 * the image lands and who puts it there. ST ships three:
 *
 *   AXISRAM2 FSBL   ROM 0x34180400 255K + RAM 0x341C0000 256K
 *   LRUN            ROM 0x34000400 511K + RAM 0x34080000 1536K
 *   XIP             ROM in external OSPI + RAM 0x34000000 2048K
 *
 * All three are loaded by the boot ROM; LRUN gives the guest **1536 KiB**
 * against the FSBL shape's 256, which is six times what the F746 has, and
 * costs nothing extra -- there is no XIP driver to write because the code
 * is copied to RAM before it runs. The XIP shape would need the Octo-SPI
 * flash brought up before the first instruction, which is a bring-up
 * problem to solve when 1.5 MB stops being enough.
 *
 * **The +0x400 on ORIGIN is the boot ROM's header, not slack.** Getting
 * it wrong means the ROM refuses the image rather than the image
 * misbehaving, which is at least a loud failure.
 *
 * Everything the F746 does with internal flash has no equivalent here:
 * the guest image is still embedded in the firmware image (and so still
 * ends up in AXISRAM), and there is no sector-erasable arena, so this
 * board takes no TFTP uploads -- board_flash_arena_size() returns 0,
 * which is how a platform declines. Giving it a RAM-backed arena is a
 * later change and a small one.
 */

ENTRY(Reset_Handler)

/* Highest address of the user mode stack */
_estack = ORIGIN(RAM) + LENGTH(RAM); /* end of "RAM" Ram type memory */

/* The first FreeRTOS task's stack, reserved beside the main one -- see
 * the F746's script for why it is not a .bss array. */
_task_stack_size = 8K;
_sstack = _estack - _Min_Stack_Size;

/*
 * 8 KiB of stack, not ST's 2. This firmware runs an lwIP stack and a JIT
 * translator on the same stack a template blinks an LED on, and the F746
 * has needed 8 for exactly that. A stack that overflows here runs into
 * guest RAM, where it corrupts the guest rather than faulting -- so the
 * guest misbehaves and the firmware looks fine.
 */
_Min_Heap_Size = 0x200;   /* picolibc's vsnprintf wants a little */
_Min_Stack_Size = 0x2000;

/* Memories definition */
/*
 * **This is an FSBL, so it links where the boot ROM puts an FSBL.**
 *
 * The pack ships two scripts and the names do not say which is which:
 * STM32N657XX_LRUN.ld is for the *application* a first-stage loader
 * copies out of external flash, and STM32N657XX_AXISRAM2_fsbl.ld is for
 * the loader itself. ST's own Template_FSBL_LRUN uses the second for its
 * Boot project and the first for its AppS project -- Boot at 0x34180400,
 * AppS at 0x34000400.
 *
 * This firmware is the whole thing: there is no second stage, so it is
 * the FSBL and belongs at 0x34180400 in AXISRAM2. Linked at the
 * application's address instead, everything works right up to the point
 * of running -- the image downloads, reads back correctly, and the
 * signing tool finds the right entry point -- and the ROM simply never
 * jumps there, because in development boot it runs an FSBL and nothing
 * else. No error anywhere; the core just keeps doing what it was doing.
 *
 * Guest RAM moves to AXISRAM1, which the FSBL would otherwise have
 * copied an application into and which is free here for the same reason.
 * The guest ends up with much the same space from a different bank.
 *
 * **AXISRAM1 starts at 0x34000400, not 0x34000000**, for the same reason
 * the FSBL does: the first kilobyte is a header area. ST's AppS script
 * leaves it alone and so must this. Put .data there and it reads back as
 * "STM2" -- the ROM's own signature sitting where a pointer should be,
 * which looks exactly like a .data copy that half worked.
 */
/*
 * **3.8 MB of contiguous AXISRAM, and this used to use 511 KB of it.**
 *
 * RM0486's memory map, which is worth writing down because the bank
 * numbering does not match the addresses in the obvious way:
 *
 *   AXISRAM1  0x34000000..0x340FFFFF  1024 KB
 *   AXISRAM2  0x34100000..0x341FFFFF  1024 KB
 *   AXISRAM3  0x34200000..0x3426FFFF   448 KB
 *   AXISRAM4  0x34270000..0x342DFFFF   448 KB
 *   AXISRAM5  0x342E0000..0x3434FFFF   448 KB
 *   AXISRAM6  0x34350000..0x343BFFFF   448 KB
 *
 * The port began by dividing AXISRAM2 in half -- ROM at 0x34180400 and
 * RAM above it -- on the assumption that the bank was 511 KB, which is
 * what ST's Template FSBL linker script declares. That script is sized
 * for a blinky. The G4MH build then would not fit a JIT cache above
 * 64 KB, and the constraint was entirely self-imposed.
 *
 * **The firmware stays inside AXISRAM2, and AXISRAM3..6 are not for it.**
 *
 * The banks are powered down at reset and this port turns them on in its
 * own system_stm32n6xx_fsbl.c -- but that enable is code, and code needs
 * a stack and .bss before it can run. Putting the firmware's own .bss
 * there is a bootstrap that cannot close, and no amount of moving the
 * enable earlier in SystemInit fixes it: measured both ways, MEMENR
 * reads 0x17FF from one position and 0x13F0 from the other, and the
 * board is silent either way.
 *
 * Reading ST's code rather than permuting placements is what settled it.
 * *Every* example that enables AXISRAM3..6 -- the four VENC ones and
 * NUCLEO-N657X0-Q's SYSCFG_WritePostingErrors -- keeps its own FSBL in
 * AXISRAM2 at exactly 255K/256K. The banks are enabled for the
 * *application's* buffers, never for the loader's runtime.
 *
 * So: ROM and RAM divide AXISRAM2, the guest gets AXISRAM1 plus the
 * lower half of it, and AXISRAM3..6 stay available for a guest that
 * wants them -- which is what the enable in SystemInit is now for.
 *
 * 220K/291K rather than ST's 255K/256K because their split is sized for
 * a blinky: the G4MH build overflows `RAM` by 3144 bytes at 256K. It was
 * 191K/320K until the RV32 build with `isatest` -- the guest image is in
 * ROM -- overflowed it by 1120 bytes; at 191K/320K the RV32 build had
 * 125 KB of RAM free and the G4MH one 59 KB of ROM. At 207K/304K, RV32
 * had about 15 KB of ROM and 106 KB of RAM to spare and G4MH about 39 KB
 * of RAM; the JIT's chain search and RV32's stop before a known entry
 * then overflowed ROM by 672 bytes. At 212K/299K RV32 had about 4.4 KB
 * of ROM to spare and G4MH about 41 KB of RAM, until RV32's scalar
 * crypto overflowed ROM by 800 bytes. At 216K/295K RV32 had about 4.4 KB
 * of ROM to spare, and about 1.1 KB once Zkr's RNG driver came in, with
 * 95 KB of RAM; G4MH about 37 KB of RAM -- and 160 bytes once the JIT's
 * computed jumps' stub came in, 32 with four chain slots. At 220K/291K
 * RV32 has about 4 KB of ROM and 87 KB of RAM. Moving
 * the line is free; the two halves are one bank, and RAM still ends at
 * 0x3420_0000.
 *
 * **ROM must still start at 0x34180400.** The boot ROM loads an FSBL
 * there and nowhere else; it is not a choice this script makes. So ROM
 * stays where it was and only its length grows, into the rest of
 * AXISRAM2 and onward.
 */
/*
 * ITCM, and why the JIT wants it
 * ------------------------------
 * RM0486 table 2: the Cortex-M55's instruction TCM is 64 KiB of
 * "baseline" at 0x1000_0000 secure, with a FLEXMEM extension carved out
 * of FLEXRAM reaching to 0x1003_FFFF. Only the baseline is used here --
 * the extension needs RAMCFG_CR_ITCMCFG set and takes the memory away
 * from something else, and 64 KiB is already twice the JIT's default.
 *
 * The **secure** alias is the one to name. This firmware is built
 * -mcmse and runs in the secure state, which is also why stm32n657xx.h
 * resolves USART1 to its secure alias; the non-secure 0x0000_0000 view
 * of the same memory would be the wrong window from here.
 *
 * Two things go in it, for two different reasons:
 *
 *   .jitcode  the translator's output buffer. It is fetched as
 *             instructions on every block entry, and ITCM is the only
 *             memory this core fetches from without crossing a bus. It
 *             is NOLOAD because nothing in it survives a reset -- every
 *             byte is written by the translator before it is branched
 *             to -- so the image does not grow by a single byte.
 *
 *   .itcm     the emulator's own hot path, copied from ROM at boot the
 *             way the F746 already does it. This one *is* loaded.
 *
 * They are ordered .jitcode last so that overflowing it is a link
 * error naming ITCM rather than silently pushing hot code out.
 */
/*
 * The line between ROM and RAM is the build's, in KiB (`EMU_N6_ROM_KIB`,
 * passed as __emu_rom_k): 220K by default, and 272K for a build with the
 * vector unit, whose code overflowed 220K by 32,256 bytes while RAM had
 * some 87 KB to spare. G4MH's RAM could not give as much, which is why
 * it is a setting and not one line for every build.
 */
MEMORY
{
  ROM    (xrw)    : ORIGIN = 0x34180400,
                    LENGTH = DEFINED(__emu_rom_k) ? __emu_rom_k * 1K : 220K
  RAM    (xrw)    : ORIGIN = 0x34180400 + (DEFINED(__emu_rom_k) ? __emu_rom_k * 1K : 220K),
                    LENGTH = 511K - (DEFINED(__emu_rom_k) ? __emu_rom_k * 1K : 220K)
  /*
   * The JIT's code buffer, when it is larger than ITCM takes (`.jitram`,
   * __emu_jit_k KiB from the build): the top of what was the guest's, just
   * below the image. In AXISRAM2's RAM it was 128 of its 271 KiB -- the
   * network build did not fit at all, 549,096 bytes against the 511 KiB
   * the boot ROM loads -- and the guest had 1,535 KiB it does not use.
   *
   * With the network, its buffers beside it (`.netram`, __emu_net_k): the
   * two shares are __emu_top_k, always given by the build.
   */
  JITRAM (xrw)    : ORIGIN = 0x34180000 - __emu_top_k * 1K,
                    LENGTH = __emu_top_k * 1K
  GUEST  (xrw)    : ORIGIN = 0x34000400,
                    LENGTH = 1535K - __emu_top_k * 1K
  ITCM   (rwx)    : ORIGIN = 0x10000000,   LENGTH = 64K
}

/* Sections */
SECTIONS
{
  /* The startup code into "RAM" Ram type memory */
  .isr_vector :
  {
    . = ALIGN(4);
    KEEP(*(.isr_vector)) /* Startup code */
    . = ALIGN(4);
  } >ROM

  /* The program code and other data into "RAM" Ram type memory */
  .text :
  {
    . = ALIGN(4);
    *(.text)           /* .text sections (code) */
    *(.text*)          /* .text* sections (code) */
    *(.glue_7)         /* glue arm to thumb code */
    *(.glue_7t)        /* glue thumb to arm code */
    *(.eh_frame)
    *(.RamFunc)        /* .RamFunc sections */
    *(.RamFunc*)       /* .RamFunc* sections */

    KEEP (*(.init))
    KEEP (*(.fini))

    . = ALIGN(4);
    _etext = .;        /* define a global symbols at end of code */
  } >ROM

  /* Constant data into "RAM" Ram type memory */
  .rodata :
  {
    . = ALIGN(4);
    *(.rodata)         /* .rodata sections (constants, strings, etc.) */
    *(.rodata*)        /* .rodata* sections (constants, strings, etc.) */
    . = ALIGN(4);
  } >ROM

  .ARM.extab   : {
    . = ALIGN(4);
    *(.ARM.extab* .gnu.linkonce.armextab.*)
    . = ALIGN(4);
  } >ROM

  .ARM : {
    . = ALIGN(4);
    __exidx_start = .;
    *(.ARM.exidx*)
    __exidx_end = .;
    . = ALIGN(4);
  } >ROM

  .preinit_array     :
  {
    . = ALIGN(4);
    PROVIDE_HIDDEN (__preinit_array_start = .);
    KEEP (*(.preinit_array*))
    PROVIDE_HIDDEN (__preinit_array_end = .);
    . = ALIGN(4);
  } >ROM

  .init_array :
  {
    . = ALIGN(4);
    PROVIDE_HIDDEN (__init_array_start = .);
    KEEP (*(SORT(.init_array.*)))
    KEEP (*(.init_array*))
    PROVIDE_HIDDEN (__init_array_end = .);
    . = ALIGN(4);
  } >ROM

  .fini_array :
  {
    . = ALIGN(4);
    PROVIDE_HIDDEN (__fini_array_start = .);
    KEEP (*(SORT(.fini_array.*)))
    KEEP (*(.fini_array*))
    PROVIDE_HIDDEN (__fini_array_end = .);
    . = ALIGN(4);
  } >ROM

  /* Used by the startup to initialize data */
  _sidata = LOADADDR(.data);

  /* Initialized data sections into "RAM" Ram type memory */
  .data :
  {
    . = ALIGN(4);
    _sdata = .;        /* create a global symbol at data start */
    *(.data)           /* .data sections */
    *(.data*)          /* .data* sections */

    . = ALIGN(4);
    _edata = .;        /* define a global symbol at data end */

  } >RAM AT> ROM

  /*
   * Thread-local storage, the way picolibc's own linker script lays it
   * out -- because picolibc keeps errno thread-local and reads it through
   * __tls. Nothing set __tls on these boards, so it stayed 0 and every
   * errno store went to address 8: ITCM on the N6 (and on the F746),
   * where it zeroed the `sub sp` at the head of emu_jit_run. board.c's
   * board_tls_init() copies and zeroes this block and points __tls at it
   * before anything else runs. Separate output sections, not input
   * sections inside .data/.bss: ld takes the TLS segment, and every
   * thread-pointer offset, from output sections it can see are TLS.
   */
  .tdata : ALIGN(8)
  {
    __tls_base = .;
    *(.tdata .tdata.* .gnu.linkonce.td.*)
  } > RAM AT> ROM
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

  /* Both ALIGN(8): ld drops an empty .tdata, and .tbss must then start
     where __tls_base says the block does. board_tls_init() checks it. */
  /* .tbss occupies no address space of its own; reserve it. */
  .tbss_space (NOLOAD) :
  {
    . = ADDR(.tbss) + SIZEOF(.tbss);
  } > RAM

  /*
   * The hot path, copied into ITCM at boot by board_itcm_init().
   *
   * ST's startup copies .data and knows nothing about this, so the copy
   * is the board's -- same arrangement as the F746, and it has to happen
   * before anything calls into a function that lives here.
   *
   * The section is emitted unconditionally, so __itcm_start and
   * __itcm_end are equal when nothing claims it and the copy is a no-op.
   * That matters: it makes "put nothing in ITCM" a build that still
   * links, which is the A/B this change has to be measured against.
   */
  .itcm :
  {
    . = ALIGN(8);
    __itcm_start = .;
    *(.itcm)
    /* Then what only some runs make hot (EMU_HOT_TEXT_LATE): E-Trace's
       walk, after everything an untraced run fetches from here. */
    *(.itcm.late)
    *(.itcm*)
    . = ALIGN(8);
    __itcm_end = .;
  } >ITCM AT> ROM
  __itcm_load = LOADADDR(.itcm);

  /*
   * The translator's output buffer. NOLOAD: the translator writes every
   * byte before branching to it, so there is nothing to carry in the
   * image, and marking it otherwise would put 32 KiB of zeros in the
   * .bin the boot ROM has to load.
   *
   * Overflowing ITCM here is a link error naming the region, which is
   * the failure this wants -- silently landing the buffer elsewhere
   * would read as "TCM made no difference".
   */
  .jitcode (NOLOAD) :
  {
    . = ALIGN(8);
    __jitcode_start = .;
    *(.jitcode)
    . = ALIGN(8);
    __jitcode_end = .;
  } >ITCM

  .noncacheable :
  {
    . = ALIGN(8);
    __snoncacheable = .;/* create symbol for start of section */
    KEEP(*(.noncacheable))
    . = ALIGN(8);
    __enoncacheable = .;  /* create symbol for end of section */
  } > RAM

  .gnu.sgstubs :
  {
    _sNSCVeneer = .;
    . = ALIGN(4);
    *(.gnu.sgstubs*)   /* Secure Gateway stubs */
    . = ALIGN(4);
  } >ROM
  _eNSCVeneer = .;

  /*
   * The table of the JIT's blocks, 18 KiB at 256 of them, below its buffer.
   * Nothing zeroes it: an entry is written whole when a block is made, and
   * none is read past their count, which is in .bss (emu_jit.c,
   * g_block_count).
   */
  .jittab (NOLOAD) :
  {
    . = ALIGN(8);
    *(.bss.g_blocks .bss.g_blocks.lto_priv*)
    . = ALIGN(8);
  } >JITRAM

  /*
   * Before .bss, whose wildcard would otherwise take the buffer first.
   * By name as well as by section: a build directory whose cache still
   * says EMU_JIT_CODE_SECTION="" puts it in .bss.g_static_code. NOLOAD:
   * the translator writes every byte before it branches to it.
   */
  .jitram (NOLOAD) :
  {
    . = ALIGN(4096);
    *(.jitram)
    *(.bss.g_static_code*)
    . = ALIGN(8);
  } >JITRAM

  /*
   * What the network keeps bytes in: lwIP's heap and pools, two rings and
   * its task's stack. By name, and before .bss for the same reason. Nothing
   * zeroes them: a ring is read where it was written, FreeRTOS lays out a
   * stack, and lwIP clears its pools itself (MEMP_MEM_INIT, which is for
   * this and which the build sets).
   */
  .netram (NOLOAD) :
  {
    . = ALIGN(8);
    *(.bss.ram_heap)
    *(.bss.memp_memory_*)
    *(.bss.g_net_stack .bss.g_net_stack.lto_priv*)
    *(.bss.g_tx .bss.g_tx.lto_priv*)
    *(.bss.g_txq .bss.g_txq.lto_priv*)
    . = ALIGN(8);
  } >JITRAM

  /* Uninitialized data section into "RAM" Ram type memory */
  . = ALIGN(4);
  .bss :
  {
    /* This is used by the startup in order to initialize the .bss section */
    _sbss = .;         /* define a global symbol at bss start */
    __bss_start__ = _sbss;
    *(.bss)
    *(.bss*)
    *(COMMON)

    . = ALIGN(4);
    _ebss = .;         /* define a global symbol at bss end */
    __bss_end__ = _ebss;
  } >RAM

  /*
   * Guest RAM: everything between the firmware's .bss and the stack.
   *
   * NOLOAD because it is the guest's and the firmware clears it at start
   * -- putting it in the image would make the boot ROM copy 1.5 MB of
   * nothing over the link every reset.
   */
  /*
   * The guest gets AXISRAM1 whole, as its own region.
   *
   * It used to be carved out of the end of >RAM, which is what the F4/F7
   * ports do -- there the firmware and the guest share one bank and the
   * guest takes what is left. Here they are different banks, and sharing
   * the *region* had a consequence that took ST's own template to see:
   * _estack is ORIGIN(RAM) + LENGTH(RAM), so putting RAM in AXISRAM1
   * *below* the code in AXISRAM2 put the initial stack pointer at
   * 0x34180000 -- underneath this image's own first byte. Reset_Handler
   * sets that as SP in its first two instructions, before anything else,
   * so nothing ever ran and no diagnostic could say why.
   */
  .guest_ram (NOLOAD) :
  {
    . = ALIGN(8);
    __guest_ram_start = .;
    . = ORIGIN(GUEST) + LENGTH(GUEST);
    __guest_ram_end = .;
  } >GUEST

  /*
   * Reserved after it, so the link fails loudly rather than silently
   * overlapping guest RAM at run time.
   */
  ._user_heap_stack (NOLOAD) :
  {
    . = ALIGN(8);
    PROVIDE ( end = . );
    PROVIDE ( _end = . );
    __task_stack_start = .;
    . = . + _task_stack_size;
    __task_stack_end = .;
    . = . + _Min_Heap_Size;
    . = . + _Min_Stack_Size;
    . = ALIGN(8);
  } >RAM

  /* A guest that starts, not one byte of room: the F446 linked with 760. */
  ASSERT(__guest_ram_end >= __guest_ram_start + 8K,
         "less than 8 KiB of AXISRAM left for the guest: the firmware filled it")

  /* Remove information from the compiler libraries */
  /DISCARD/ :
  {
    libc.a ( * )
    libm.a ( * )
    libgcc.a ( * )
  }

  .ARM.attributes 0 : { *(.ARM.attributes) }
}
