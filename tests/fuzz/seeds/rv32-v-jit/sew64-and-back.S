/*
 * SEW 64 between narrower ones in one block, which is where a translator
 * that knows vtype has to change its mind: words widened to doublewords
 * and added up, the high halves of products, a double from an integer and
 * back, a sum of doubles into f, and the narrowing that ends it -- with
 * the fractions of a register that only ELEN 64 has, e8 at mf8, e16 at
 * mf4 and e32 at mf2, lowered inline beside them.
 */
    li      t0, 0x2000                   /* FS Initial */
    csrs    mstatus, t0
    li      t0, 14                       /* twice round */
    li      a5, 0x80000001
    li      a3, 33
1:  vsetvli t1, t0, e32, m2, ta, ma
    vid.v   v2
    vadd.vx v2, v2, a5
    vwmul.vv v4, v2, v2                  /* 64 bits a product */
    vsetvli zero, zero, e64, m4, tu, mu
    vadd.vv v8, v4, v4
    vsra.vx v12, v8, a3                  /* past 31 */
    vmulh.vv v16, v8, v4                 /* V's alone */
    vmslt.vx v0, v12, zero
    vsub.vv v12, v8, v4, v0.t
    vfcvt.f.x.v v20, v12
    vfadd.vv v20, v20, v20
    vfredusum.vs v24, v20, v20
    vfmv.f.s ft2, v24
    vfcvt.x.f.v v28, v20
    vmv.x.s a0, v28
    vsetvli zero, zero, e32, m2, ta, ma
    vnsrl.wi v2, v28, 1
    vfncvt.f.f.w v6, v20
    vadd.vv v2, v2, v6
    vsetivli zero, 1, e8, mf8, ta, ma
    vadd.vv v30, v2, v6
    vsetivli zero, 1, e16, mf4, ta, ma
    vsll.vv v31, v2, v6
    vsetivli zero, 1, e32, mf2, ta, ma
    vadd.vv v29, v2, v6
    vwadd.vv v26, v2, v6
    sub     t0, t0, t1
    bnez    t0, 1b
    csrr    a4, fflags
    ecall
