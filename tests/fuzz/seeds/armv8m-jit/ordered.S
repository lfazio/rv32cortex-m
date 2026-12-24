/*
 * The ordered loads and stores, exclusive and not, their bytes and
 * halfwords, in a loop; then one that is not aligned, which faults.
 */
    .syntax unified
    .thumb
    movs    r4, #12
1:  lda     r5, [r0]
    ldab    r6, [r0]
    ldah    r7, [r0]
    adds    r5, r5, r6
    stl     r5, [r1]
    stlb    r7, [r1]
    stlh    r6, [r1]
    ldaex   r5, [r2]
    adds    r5, r5, #1
    stlex   r6, r5, [r2]
    ldaexb  r5, [r2]
    stlexb  r6, r5, [r2]
    ldaexh  r5, [r2]
    stlexh  r6, r5, [r2]
    itt     mi
    ldami   r7, [r3]
    stlmi   r7, [r3]
    adds    r0, r0, #4
    subs    r4, #1
    bne     1b
    adds    r0, r0, #1
    ldah    r5, [r0]
    bkpt    #0
