/*
 * The accesses of 64 bits, each with a neighbour: unit-stride at a whole
 * group, at part of one and at a fraction, whole registers by eight bytes,
 * strided backwards, indexed by halfwords, a segment of two, masked -- and
 * last one whose elements leave RAM, which has written those before.
 */
    lui     s0, 0x80000
    addi    s1, s0, 256
    li      t0, 8
    vsetvli zero, t0, e64, m4, ta, ma
    vle64.v v8, (s0)
    vadd.vi v8, v8, 1
    vse64.v v8, (s1)
    vsetivli zero, 3, e64, m2, tu, mu
    vle64.v v12, (s1)
    vse64.v v12, (s0)
    vsetivli zero, 1, e32, mf2, ta, ma
    vle64.v v14, (s0)                    /* EMUL 1 */
    vl2re64.v v16, (s0)
    vs2r.v  v16, (s1)
    li      t1, -8
    addi    a0, s0, 120
    vsetivli zero, 4, e64, m2, ta, ma
    vlse64.v v18, (a0), t1
    vid.v   v20
    vsetvli zero, zero, e16, mf2, ta, ma
    vid.v   v22
    vsll.vi v22, v22, 4
    vsetvli zero, zero, e64, m2, ta, ma
    vluxei16.v v24, (s0), v22
    vsuxei16.v v24, (s1), v22
    vlseg2e64.v v26, (s0)
    vmsne.vi v0, v20, 2
    vsseg2e64.v v26, (s1), v0.t
    vle64.v v4, (s0), v0.t
    lui     a1, 0x80004
    addi    a1, a1, -16                  /* where the RAM of the fuzzer ends */
    vse64.v v8, (a1)
    ecall
