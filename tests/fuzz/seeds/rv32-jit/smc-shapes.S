/*
 * Rewrites that change what the translator does with the place, for
 * CFG_SMC: a translated instruction to one it declines (csrr) and back,
 * so a refusal remembered for the pc outlives the instruction refused;
 * one 32-bit instruction to two of 16, so the boundary moves; an ADDI to
 * a jump out, so the block's end moves; and the loop's own first
 * instruction, rewritten from inside the loop.
 */
    .option norvc
    la      s0, slot
    li      s1, 6
    la      s2, forms
    li      a6, 0
top:
    addi    a6, a6, 1           /* its immediate grows by one a lap */
    lw      t3, 0(s2)
    sw      t3, 0(s0)
    lw      t4, top
    lui     t5, 0x100
    add     t4, t4, t5
    la      t6, top
    sw      t4, 0(t6)
    fence.i
    call    f
    call    f
    addi    s2, s2, 4
    addi    s1, s1, -1
    bnez    s1, top
    ecall
f:  addi    a7, a7, 1
slot:
    addi    a5, a5, 1
    addi    a4, a4, 1
out:
    ret
    .balign 4
forms:
    csrr    a5, mcause
    addi    a5, a5, 2
    .option rvc
    c.addi  a5, 3
    c.addi  a5, 4
    .option norvc
    j       2f                  /* 8 bytes on, as from slot to out */
    csrr    a5, mepc
2:  xori    a5, a5, 5
