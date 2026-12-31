/* SPDX-License-Identifier: Apache-2.0 */
/*
 * start.S - Reset entry for RV32 guest test images.
 *
 * The emulator jumps here with nothing initialised, so this sets up the
 * stack and global pointer, clears .bss, and calls main(). On return it
 * issues the newlib exit syscall, which the host runner intercepts.
 */

    .section .text.init, "ax"
    .globl _start
    .type _start, @function
_start:
    /*
     * gp is set up with relaxation disabled: the linker would otherwise
     * rewrite `la gp, __global_pointer$` into a gp-relative load, which
     * cannot work while gp is still undefined.
     */
.option push
.option norelax
    la      gp, __global_pointer$

    /*
     * tp, the thread pointer, which every thread-local access is
     * relative to. A single-threaded guest still has TLS: **picolibc
     * puts errno and the random-number state there**, so leaving tp
     * zero sends those accesses to address 0 -- a fault, and on a guest
     * with no trap handler a silent spin rather than a message. Quake
     * hit it twice in one run, on rand() and on srand().
     *
     * __tls_base is the start of .tdata, which the linker script keeps
     * immediately ahead of .tbss for exactly this. Inside the same
     * norelax block as gp, for the same reason.
     */
    la      tp, __tls_base
.option pop

    /*
     * One hart starts the program. Every hart is here at reset, a0 its
     * number, and the others wait for a word from the first (`--cores`).
     */
    bnez    a0, hart_park

    /*
     * The emulator hands us a stack pointer in sp and the size of guest
     * RAM in a1, because only the platform knows how much memory it could
     * spare. Fall back to the link script's _stack_top only if sp is zero,
     * which is what a loader that does not implement the boot protocol
     * leaves behind.
     */
    bnez    sp, 1f
    la      sp, _stack_top
1:

    /*
     * Does the guest fit? sp is the top of the RAM this emulator gave,
     * and .data and .bss sit at its base; if they and 256 bytes of
     * stack do not fit below sp, say so on the console and exit with
     * status 224, before writing a byte of RAM.
     *
     * The link script's RAM region is a ceiling for every guest, not
     * this one's need, and a board leaves the guest whatever its
     * firmware does not use -- 33.7 KiB on the F446, 5.4 with its IP
     * stack. Without this a guest too big for the board faults while
     * clearing its own .bss, with no trap handler yet, and spins:
     * isatest did on the F446, printing nothing, until it was packed.
     * The UART takes a byte per store, unpolled, as every guest here
     * writes it.
     */
    la      t0, __bss_end
    addi    t0, t0, 256
    bgeu    sp, t0, 9f
    la      t1, start_too_small
    li      t2, 0x10000000          /* EMU_GUEST_UART_BASE */
8:  lbu     t3, 0(t1)
    beqz    t3, 7f
    sb      t3, 0(t2)
    addi    t1, t1, 1
    j       8b
7:  li      a0, 224
    li      a7, 93
    ecall
6:  j       6b
9:

    /*
     * Copy .data from its load address to its run address.
     *
     * **The guest's job, not the emulator's.** This used to be done by
     * the firmware, which memcpy'd the writable half of a pre-split
     * image into the base of guest RAM before entry -- so a guest could
     * not be loaded as a single blob and run, and the split it required
     * had already lost three bytes wherever .rodata ended unaligned.
     *
     * __data_lma is in the ROM window (the whole image, read-only, at
     * EMU_GUEST_ROM_BASE); __data_start is in guest RAM. When the two
     * coincide -- a loader that mapped the image writable in place --
     * the loop copies a region onto itself, which is why it compares
     * first rather than assuming a copy is needed.
     */
    la      t0, __data_lma
    la      t1, __data_start
    la      t2, __data_end
    beq     t0, t1, 2f
1:  bgeu    t1, t2, 2f
    lw      t3, 0(t0)
    sw      t3, 0(t1)
    addi    t0, t0, 4
    addi    t1, t1, 4
    j       1b
2:

    /* Clear .bss. */
    la      t0, __bss_start
    la      t1, __bss_end
1:  bgeu    t0, t1, 2f
    sw      zero, 0(t0)
    addi    t0, t0, 4
    j       1b
2:

    /* a0 = hartid, a1 = guest RAM size, both set by the emulator. */
    call    main

    /* exit(main()) */
    li      a7, 93
    ecall

    /* The host halts us at the ecall; spin if it ever returns. */
3:  j       3b
    .size _start, . - _start

    /*
     * Harts 1 and up: asleep until hart k's msip is written, then
     * hart_main(k), and asleep again when it returns. Nothing in memory is
     * touched before that, .bss being cleared meanwhile, and the interrupt
     * is not taken, mstatus.MIE being clear: WFI ends for one that waits.
     *
     * sp is the emulator's, 4 KB below the hart before; tp is hart 0's, so
     * a hart_main that needs errno gives itself its own.
     */
    .type hart_park, @function
hart_park:
    mv      s0, a0
.option push
.option arch, +zicsr
1:  li      t0, 8                   /* MSIE, and MSIP in mip */
    csrw    mie, t0
2:  wfi
    csrr    t0, mip
    andi    t0, t0, 8
    beqz    t0, 2b
    csrw    mie, zero
.option pop
    slli    t1, s0, 2
    li      t0, 0x02000000          /* the CLINT's msip[k] */
    add     t0, t0, t1
    sw      zero, 0(t0)
    mv      a0, s0
    call    hart_main
    j       1b
    .size hart_park, . - hart_park

    /* A program for one hart has none, and the others go on sleeping. */
    .weak   hart_main
    .type hart_main, @function
hart_main:
    ret
    .size hart_main, . - hart_main

    .section .rodata.start, "a"
start_too_small:
    .asciz  "guest: .data, .bss and 256 bytes of stack do not fit the RAM this emulator gave\n"
