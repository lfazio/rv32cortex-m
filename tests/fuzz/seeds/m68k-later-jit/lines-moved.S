/* A 68040's own: lines of sixteen bytes, its caches, its tables' registers;
 * and a store over the loop itself. */
    .cpu    68040
    lea     0x11900, %a0
    lea     0x12C00, %a2
    lea     3f, %a1
    moveq   #6, %d7
1:  move16  %a0@+, %a2@+
    add.l   %a2@(-4), %d1
    move.w  #0x5282, %a1@
    cpushl  %bc, %a1@
3:  nop
    nop
    movec   %tc, %d0
    movec   %d0, %tc
    pflushn %a2@
    ptestw  %a2@
    movec   %mmusr, %d3
    pflusha
    fsmove.d #0r1.5, %fp1
    fdadd.x %fp1, %fp2
    cinva   %dc
    dbf     %d7, 1b
