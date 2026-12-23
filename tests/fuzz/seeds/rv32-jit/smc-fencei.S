/*
 * An instruction rewritten and run again, for CFG_SMC (fuzz.sh runs every
 * seed under it too): code in RAM, and FENCE.I between the store and the
 * fetch, so both backends must run the new one. f is called by a computed
 * jump and by a direct one, which is a chained exit, a table entry
 * (emu_jit_ibtc) and a block, each made before the rewrite and wrong
 * after it. Then a rewrite of what follows the FENCE.I itself.
 */
    la      s0, f
    lw      t3, 0(s0)           /* addi a6, a6, 1 */
    lui     t4, 0x100           /* one more in its immediate */
    li      s1, 6
1:  jalr    s0
    jal     f
    add     t3, t3, t4
    sw      t3, 0(s0)
    fence.i
    jalr    s0
    addi    s1, s1, -1
    bnez    s1, 1b
    la      t5, 2f
    lw      t6, 0(t5)
    add     t6, t6, t4
    sw      t6, 0(t5)
    fence.i
    .option push
    .option norvc
2:  addi    a7, a7, 1           /* runs as addi a7, a7, 2 */
    ecall
f:  addi    a6, a6, 1
    ret
    .option pop
