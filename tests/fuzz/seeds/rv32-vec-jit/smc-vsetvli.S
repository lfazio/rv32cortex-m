/*
 * A vector instruction rewritten and run again, for CFG_SMC: code in
 * RAM, FENCE.I between the store and the fetch. A block takes vtype
 * from its own vsetvli, so what is rewritten here is that vsetvli, e8
 * to e16 to e32 by its immediate, and the operation under it, vadd.vv to
 * vsub.vv and back: the width, VLMAX and the operation are each
 * constants of the block before. a6 ends as 16 + 8 + 4, each lap's vl.
 */
    li      t0, 0x200
    csrs    mstatus, t0         /* VS on */
    la      s0, set
    la      s1, op
    li      s2, 3               /* laps: a fourth would be e64, vill */
    lui     s3, 0x800           /* vsew + 1, in vsetvli's immediate */
    lui     s4, 0x8000          /* funct6 0 to 2: vadd to vsub */
    li      s5, 0x80000000      /* the data RAM */
    vsetvli t1, zero, e8, m1, ta, ma
    vid.v   v2
    vmv.v.i v4, 3
    .option push
    .option norvc
    li      a6, 0
1:  fence.i
    li      a7, 100
set:
    vsetvli t1, a7, e8, m1, ta, ma
op: vadd.vv v8, v2, v4
    vse8.v  v8, (s5)
    add     a6, a6, t1
    addi    s5, s5, 32
    lw      t3, 0(s1)
    xor     t3, t3, s4
    sw      t3, 0(s1)
    lw      t3, 0(s0)
    add     t3, t3, s3
    sw      t3, 0(s0)
    addi    s2, s2, -1
    bnez    s2, 1b
    ecall
    .option pop
