/* SPDX-License-Identifier: Apache-2.0 */
/*
 * sys.S - the pieces of the system-level suite that must be exact
 * instructions rather than whatever the compiler chooses.
 *
 * One entry stub serves every exception: it finds the frame on whichever
 * stack the interrupted code was using, and hands frame, EXC_RETURN and
 * IPSR to C. It returns by popping EXC_RETURN into the pc, which is the
 * architecture's only way back.
 */
    .syntax unified
    .thumb

    .text
    /* A line of its own, and sys_stacking as well: on the M55 where they
     * fall in one decides whether an imprecise error of the frame beats the
     * handler's first instruction (sys.c `stk-bus-*`). */
    .balign 32
    .thumb_func
    .global sys_exc_entry
sys_exc_entry:
    tst     lr, #4
    ite     eq
    mrseq   r0, msp
    mrsne   r0, psp
    mov     r1, lr
    mrs     r2, ipsr
    push    {r4, lr}
    bl      sys_handler
    pop     {r4, pc}

/*
 * The same, with r0-r3, r12 and xPSR as the core left them in
 * sys_regs_out first; and it leaves through its EXC_RETURN with
 * sys_ret_flip's bits the other way, once: 0x10 makes a frame of what is
 * at sp with an FP half, or without.
 */
    .thumb_func
    .global sys_regs_entry
sys_regs_entry:
    push    {r0-r3, r12, lr}
    ldr     r1, =sys_regs_out
    mrs     r0, xpsr
    str     r0, [r1, #20]
    pop     {r0, r2, r3}
    stmia   r1!, {r0, r2, r3}
    pop     {r0, r2, lr}
    stmia   r1!, {r0, r2}
    tst     lr, #4
    ite     eq
    mrseq   r0, msp
    mrsne   r0, psp
    mov     r1, lr
    mrs     r2, ipsr
    push    {r4, lr}
    bl      sys_handler
    pop     {r4, lr}
    ldr     r0, =sys_ret_flip
    ldr     r1, [r0]
    movs    r2, #0
    str     r2, [r0]
    eor     lr, lr, r1
    ldr     r0, =0x28000000     /* C and Q, and markers in the registers */
    msr     apsr_nzcvq, r0
    ldr     r0, =0xB0B0B0B0
    mov     r1, r0
    mov     r2, r0
    mov     r3, r0
    mov     r12, r0
    bx      lr
    .ltorg

/*
 * Instructions a test needs at a known address, each followed by the
 * label the fault handler resumes at. The handler is told where by the
 * test, never by guessing the instruction's length.
 */
    .thumb_func
    .global sys_do_udf
sys_do_udf:
    udf     #7
    .global sys_after_udf
sys_after_udf:
    bx      lr

    .thumb_func
    .global sys_do_svc
sys_do_svc:
    svc     #0x42
    .global sys_after_svc
sys_after_svc:
    bx      lr

    /* r0 = address; loads a word from it. */
    .thumb_func
    .global sys_do_load
sys_do_load:
    .global sys_load_insn
sys_load_insn:
    ldr     r0, [r0]
    .global sys_after_load
sys_after_load:
    bx      lr

    /* r0 = address, r1 = value; stores a word. */
    .thumb_func
    .global sys_do_store
sys_do_store:
    .global sys_store_insn
sys_store_insn:
    str     r1, [r0]
    .global sys_after_store
sys_after_store:
    bx      lr

    /* r0 = address; loads a halfword from it. */
    .thumb_func
    .global sys_do_loadh
sys_do_loadh:
    .global sys_loadh_insn
sys_loadh_insn:
    ldrh    r0, [r0]
    .global sys_after_loadh
sys_after_loadh:
    bx      lr

    /* r0 = address, r1 = value; stores a halfword. */
    .thumb_func
    .global sys_do_storeh
sys_do_storeh:
    .global sys_storeh_insn
sys_storeh_insn:
    strh    r1, [r0]
    .global sys_after_storeh
sys_after_storeh:
    bx      lr

    /* r0 = address; LDRD from it, which must be word aligned. */
    .thumb_func
    .global sys_do_ldrd
sys_do_ldrd:
    .global sys_ldrd_insn
sys_ldrd_insn:
    ldrd    r2, r3, [r0]
    .global sys_after_ldrd
sys_after_ldrd:
    bx      lr

    /* r0 / r1, signed. */
    .thumb_func
    .global sys_do_sdiv
sys_do_sdiv:
    .global sys_sdiv_insn
sys_sdiv_insn:
    sdiv    r0, r0, r1
    .global sys_after_sdiv
sys_after_sdiv:
    bx      lr

    /* Branch to r0 exactly as given: bit 0 is the Thumb bit. */
    .thumb_func
    .global sys_do_bx
sys_do_bx:
    bx      r0

    /*
     * LDREX, then SVC, then STREX to the same address: does taking an
     * exception clear the monitor? Returns the STREX status.
     */
    .thumb_func
    .global sys_excl_across_svc
sys_excl_across_svc:
    push    {r4, lr}
    mov     r4, r0
    ldrex   r1, [r4]
    svc     #0x43
    strex   r0, r1, [r4]
    pop     {r4, pc}

    /*
     * Run fn (r0) on the process stack whose top is r2, unprivileged if
     * r1 says so. The process stack has to be its own memory: a handler
     * pushes onto the *main* stack, and if the two started at the same
     * address the handler's frames would land on the thread's locals.
     */
    .thumb_func
    .global sys_thread_on_psp
sys_thread_on_psp:
    push    {r4-r7, lr}
    mov     r4, r0
    mrs     r5, control
    msr     psp, r2
    orr     r2, r5, #2          /* SPSEL */
    orr     r2, r2, r1          /* nPRIV, if asked */
    msr     control, r2
    isb
    blx     r4
    /* Back to privileged: only an exception can do that. */
    svc     #0x44
    msr     control, r5
    isb
    pop     {r4-r7, pc}

    /* Read the current sp and CONTROL, for a test running on the PSP. */
    .thumb_func
    .global sys_read_sp
sys_read_sp:
    mov     r0, sp
    bx      lr

    /* Misalign sp by 4, pend PendSV, take it, restore: r0 = ICSR addr. */
    .thumb_func
    .global sys_pendsv_misaligned
sys_pendsv_misaligned:
    push    {r4, lr}
    mov     r4, sp
    sub     sp, sp, #4
    mov     r1, #(1 << 28)
    str     r1, [r0]
    dsb
    isb
    mov     r0, sp
    sub     r0, r4, r0          /* 4 if sp came back exactly */
    add     sp, sp, #4
    pop     {r4, pc}

/*
 * SVCall handlers that each return by one pc-writer, the value being
 * lr's EXC_RETURN: does that instruction make an exception return in
 * Handler mode? The manual names BX, LDR, POP and LDM; MOV and ADD to the
 * pc go through ALUWritePC, a plain branch that clears bit 0, and BLX
 * through BLXWritePC. Each keeps EXC_RETURN in r1, so that a fault
 * handler can send it on to sys_excret_resume, which returns as a
 * handler should whatever the instruction did to lr.
 */
    .thumb_func
    .global sys_svc_ret_bx
sys_svc_ret_bx:
    mov     r1, lr
    bx      lr

    .thumb_func
    .global sys_svc_ret_ldr
sys_svc_ret_ldr:
    mov     r1, lr
    str     lr, [sp, #-8]!
    ldr     pc, [sp], #8

    .thumb_func
    .global sys_svc_ret_pop
sys_svc_ret_pop:
    mov     r1, lr
    push    {r0, lr}
    pop     {r0, pc}

    .thumb_func
    .global sys_svc_ret_mov
sys_svc_ret_mov:
    mov     r1, lr
    mov     pc, lr

    /* ADD pc, Rm: pc reads as this add's address + 4. */
    .thumb_func
    .global sys_svc_ret_add
sys_svc_ret_add:
    mov     r1, lr
    mov     r2, pc              /* r2 = (address of this mov) + 4      */
    sub.w   r0, lr, r2
    subs    r0, #8              /* the add is 8 bytes past that mov    */
    add     pc, r0              /* pc = (mov + 8) + 4 + r0 = lr        */

    .thumb_func
    .global sys_svc_ret_blx
sys_svc_ret_blx:
    mov     r1, lr
    blx     r1

    .thumb_func
    .global sys_excret_resume
sys_excret_resume:
    bx      r1

/* As sys_svc_ret_mov, to the address in sys_mov_target instead of lr. */
    .thumb_func
    .global sys_svc_mov_target
sys_svc_mov_target:
    mov     r1, lr
    ldr     r0, =sys_mov_target
    ldr     r0, [r0]
    mov     pc, r0
    .ltorg

/*
 * An exception entry onto a process stack the test chose, to see what
 * a stacking fault does. r0 = the value for the PSP; r1 = 0 to enter by
 * SVC, else ICSR's address, and PendSV is pended; r2 = 1 to run the
 * entry unprivileged. Thread mode on the PSP with FPCA clear, so the
 * frame is the basic eight words, and r0-r3, r12 and lr hold markers so
 * the words that landed can be told apart. Whatever handler takes the
 * fault leaves a frame of its own on the PSP whose pc is
 * sys_after_stacking, and privilege back; this puts CONTROL and the PSP
 * back as they were.
 */
    .balign 32
    .thumb_func
    .global sys_stacking
sys_stacking:
    push    {r4-r7, lr}
    mov     r4, r1
    mrs     r5, control
    mrs     r6, psp
    msr     psp, r0
    bic     r3, r5, #5          /* FPCA off: a basic frame; nPRIV off */
    orr     r3, r3, #2          /* SPSEL: the PSP */
    orr     r3, r3, r2          /* nPRIV, if asked */
    msr     control, r3
    isb
    mov     r7, #(1 << 28)      /* ICSR.PENDSVSET */
    ldr     r0, =0xA0A0A0A0
    ldr     r1, =0xA1A1A1A1
    ldr     r2, =0xA2A2A2A2
    ldr     r3, =0xA3A3A3A3
    ldr     r12, =0xACACACAC
    ldr     lr, =0xAEAEAEAE
    cbz     r4, 1f
    str     r7, [r4]
    dsb
    isb
    b       2f
1:  svc     #0x45
    .thumb_func
    .global sys_after_stacking
sys_after_stacking:
2:
    msr     control, r5
    isb
    msr     psp, r6
    pop     {r4-r7, pc}
    .ltorg

/*
 * Where a frame sys_stacking's handler built resumes when the return
 * that pops it leaves the thread unprivileged: a stack that is the
 * thread's own, then SVC #0x46 for privilege back, then the way out.
 */
    .thumb_func
    .global sys_unpriv_land
sys_unpriv_land:
    ldr     r0, =sys_land_sp
    ldr     r0, [r0]
    mov     sp, r0
    svc     #0x46
    .global sys_land_after
sys_land_after:
    b       sys_after_stacking
    .ltorg

/*
 * Lazy FP state preservation where it can fail. A thread on the PSP
 * that has used the FPU takes SVC #0x47; its frame reserves the FP half
 * wherever r0 puts it, and the handler's first FP instruction
 * (sys_lazy_insn) saves the thread's registers into it. r0 = the PSP,
 * r1 = 1 to run the thread unprivileged, r2 = the top of a main stack
 * of the test's own for the handlers. s0-s15 and FPSCR come from
 * sys_lazy_regs.
 *
 * The 64 bytes at the end of RAM -- where the bus cases put a frame,
 * and where the main stack starts -- are kept in sys_lazy_keep and zero
 * during the case; what the case left there is copied to sys_lazy_seen
 * before they are put back. Nothing between uses the main stack.
 * Returns s0 as the thread has it after the return; s15 and FPSCR go to
 * sys_lazy_out.
 */
    .thumb_func
    .global sys_lazy
sys_lazy:
    push    {r4-r7, lr}
    mov     r7, sp
    ldr     r4, =__ram_end
    sub     r4, r4, #64
    ldr     r3, =sys_lazy_keep
    movs    r6, #0
1:  ldr     r5, [r4, r6]
    str     r5, [r3, r6]
    movs    r5, #0
    str     r5, [r4, r6]
    adds    r6, #4
    cmp     r6, #64
    bne     1b
    mrs     r5, control
    mrs     r6, psp
    msr     msp, r2             /* the handlers' stack, from here on */
    msr     psp, r0
    bic     r3, r5, #5          /* FPCA off, nPRIV off */
    orr     r3, r3, #2          /* SPSEL: the PSP */
    orr     r3, r3, r1          /* nPRIV, if asked */
    msr     control, r3
    isb
    ldr     r3, =sys_lazy_regs
    vldmia  r3!, {s0-s15}       /* the thread's first FP instruction */
    ldr     r3, [r3]
    vmsr    fpscr, r3
    svc     #0x47
    .global sys_lazy_after
sys_lazy_after:
    ldr     r3, =sys_lazy_out
    vmov    r0, s0
    vstr    s15, [r3]
    vmrs    r1, fpscr
    str     r1, [r3, #4]
    msr     msp, r7             /* the handler made the thread privileged */
    msr     control, r5
    isb
    msr     psp, r6
    ldr     r4, =__ram_end
    sub     r4, r4, #64
    ldr     r3, =sys_lazy_seen
    ldr     r2, =sys_lazy_keep
    movs    r6, #0
2:  ldr     r1, [r4, r6]
    str     r1, [r3, r6]
    ldr     r1, [r2, r6]
    str     r1, [r4, r6]
    adds    r6, #4
    cmp     r6, #64
    bne     2b
    pop     {r4-r7, pc}
    .ltorg

    /* The handler's first FP instruction, and what follows it. */
    .thumb_func
    .global sys_lazy_touch
sys_lazy_touch:
    .global sys_lazy_insn
sys_lazy_insn:
    vmov    s0, r0
    dsb
    isb
    bx      lr

#if defined(__ARM_ARCH_8M_MAIN__)
/*
 * ARMv8-M alone (sys8.h). sys8_run executes the one instruction in
 * sys8_stub on a process stack and under a limit the test chose, with
 * every register but r11 loaded from sys8_in, and stores what it left in
 * sys8_out: r0-r10, r12, lr, then the PSP. A fault handler resumes at
 * sys8_after, as the stub's own last instruction does.
 *
 * r0 = the PSP, r1 = PSPLIM, r2 = 1 to run it with FAULTMASK set.
 */
    .thumb_func
    .global sys8_run
sys8_run:
    push    {r4-r11, lr}
    mrs     r4, control
    ldr     r5, =sys8_control
    str     r4, [r5]
    msr     psplim, r1
    msr     psp, r0
    bic     r4, r4, #5          /* FPCA off */
    orr     r4, r4, #2          /* SPSEL: the PSP */
    msr     control, r4
    isb
    cbz     r2, 1f
    cpsid   f
1:  ldr     r11, =sys8_in
    ldmia   r11!, {r0-r10, r12, lr}
    ldr     r11, =sys8_stub + 1
    bx      r11
    .thumb_func
    .global sys8_after
sys8_after:
    ldr     r11, =sys8_out
    stmia   r11!, {r0-r10, r12, lr}
    mrs     r0, psp
    str     r0, [r11]
    movs    r0, #0
    msr     psplim, r0
    cpsie   f
    ldr     r0, =sys8_control
    ldr     r0, [r0]
    msr     control, r0
    isb
    pop     {r4-r11, pc}
    .ltorg

/*
 * The fault handlers' entry while a test has a limit on the main stack:
 * the limit goes first, or sys_exc_entry's own push is the next to break
 * it. What it was is in sys8_msplim.
 */
    .thumb_func
    .global sys8_exc_entry
sys8_exc_entry:
    mrs     r0, msplim
    ldr     r1, =sys8_msplim
    str     r0, [r1]
    movs    r0, #0
    msr     msplim, r0
    b       sys_exc_entry

/* In a handler: a limit r0 bytes below the main stack, and sp r1 bytes
 * down from where it was. Returns how far it went. */
    .thumb_func
    .global sys8_msp_down
sys8_msp_down:
    push    {r4, r5, r6, lr}
    mov     r4, sp
    sub     r0, r4, r0
    msr     msplim, r0
    .global sys8_msp_insn
sys8_msp_insn:
    sub     sp, sp, r1
    .global sys8_msp_after
sys8_msp_after:
    mov     r0, sp
    sub     r0, r4, r0
    movs    r1, #0
    msr     msplim, r1
    mov     sp, r4
    pop     {r4, r5, r6, pc}

/*
 * What a handler finds in the registers its entry stacked: markers and
 * every flag set, SVC, and sys8_regs_entry stores r0-r3, r12 and xPSR as
 * the core left them, before a single instruction has used them. It can
 * only do that through registers nothing stacks: r7 is sys8_out, r6
 * ICSR's address (r0). The SVC's puts markers of its own in them and
 * returns with PendSV pending, whose entry is the same: a tail-chain's.
 */
    .thumb_func
    .global sys8_regs
sys8_regs:
    push    {r4-r7, lr}
    mov     r6, r0
    ldr     r7, =sys8_out
    ldr     r0, =0xF80F0000     /* N Z C V Q, GE */
    msr     apsr_nzcvqg, r0
    ldr     r0, =0xA0A0A0A0
    ldr     r1, =0xA1A1A1A1
    ldr     r2, =0xA2A2A2A2
    ldr     r3, =0xA3A3A3A3
    ldr     r12, =0xACACACAC
    svc     #0x48
    pop     {r4-r7, pc}

    .thumb_func
    .global sys8_regs_entry
sys8_regs_entry:
    stmia   r7!, {r0-r3}
    str     r12, [r7], #4
    mrs     r0, xpsr
    str     r0, [r7], #4
    uxtb    r0, r0
    cmp     r0, #11
    it      ne
    bxne    lr
    mov     r0, #(1 << 28)      /* PENDSVSET: it tail-chains */
    str     r0, [r6]
    ldr     r0, =0xF80F0000
    msr     apsr_nzcvqg, r0
    ldr     r0, =0xB0B0B0B0
    mov     r1, r0
    mov     r2, r0
    mov     r3, r0
    mov     r12, r0
    bx      lr
    .ltorg

/* Thread mode with the FPU unused: r0 = ICSR's address, PendSV pended;
 * then s0, s15, s16 and FPSCR as the handler and the return left them. */
    .thumb_func
    .global sys8_clronret
sys8_clronret:
    push    {r4, lr}
    mrs     r4, control
    bic     r3, r4, #4
    msr     control, r3
    isb
    mov     r3, #(1 << 28)
    str     r3, [r0]
    dsb
    isb
    ldr     r1, =sys8_out
    mrs     r2, control
    str     r2, [r1, #16]
    ldr     r0, =0xE000EF34     /* FPCCR.ASPEN off, or the read below */
    ldr     r3, [r0]            /* starts a new context with FPDSCR */
    bic     r2, r3, #(1 << 31)
    str     r2, [r0]
    dsb
    isb
    vstr    s0, [r1]
    vstr    s15, [r1, #4]
    vstr    s16, [r1, #8]
    vmrs    r2, fpscr
    str     r2, [r1, #12]
    str     r3, [r0]
    dsb
    isb
    msr     control, r4
    isb
    pop     {r4, pc}
    .ltorg

    .bss
    .align  3
    .global sys8_in, sys8_out, sys8_stub, sys8_control, sys8_msplim
sys8_in:
    .space  64
sys8_out:
    .space  64
sys8_stub:
    .space  16
sys8_control:
    .space  4
sys8_msplim:
    .space  4
    .text
#endif
