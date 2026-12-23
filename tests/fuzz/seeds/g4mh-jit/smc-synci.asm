; An instruction rewritten and run again, for CFG_SMC (fuzz.sh runs every
; seed under it too): code in RAM, and a sync between the store and the
; fetch, so both backends must run the new one. f is called by a computed
; jump and by a direct one, which is a chained exit, a table entry
; (emu_jit_ibtc) and a block, each made before the rewrite and wrong
; after it. SYNCI, CACHE CHBII and CACHE CIBII each stand alone between
; two forms the translator takes, and r20 sums what ran: a sync that
; discards nothing leaves it short. Then an instruction the translator
; declines (stsr, to r22: into r20 it wiped out the sum, and the seed
; agreed with SYNCI doing nothing) and back, so a refusal remembered for
; the pc outlives the instruction refused.
    .section ".text", text
    synci                       ; for PE1, which runs what PE0 rewrote
    mov     #f, r10
    mov     3, r15
    ld.w    0[r10], r11         ; addi 1, r20, r20
    mov     0x00010000, r12     ; one more in its immediate
    mov     #alt, r13
    ld.w    0[r13], r13         ; stsr eipc, r22
l1: jarl    [r10], lp
    jarl    f, lp
    add     r12, r11
    st.w    r11, 0[r10]
    syncm
    synci
    jarl    [r10], lp
    jarl    f, lp
    add     r12, r11
    st.w    r11, 0[r10]
    syncm
    cache   0x00, [r10]
    jarl    f, lp
    jarl    [r10], lp
    add     r12, r11
    st.w    r11, 0[r10]
    syncm
    cache   0x20, [r10]
    jarl    [r10], lp
    st.w    r13, 0[r10]
    syncm
    synci
    jarl    f, lp
    st.w    r11, 0[r10]
    syncm
    cache   0x20, [r10]
    jarl    [r10], lp
    add     -1, r15
    bnz     l1
    halt
    .align  4
f:  addi    1, r20, r20
    add     1, r21
    jmp     [lp]
    .align  4
alt:
    stsr    0, r22, 0
