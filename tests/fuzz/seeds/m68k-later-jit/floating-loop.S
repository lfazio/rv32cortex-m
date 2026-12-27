/* A sum of products, registers to memory and back, a branch by the
 * coprocessor's condition. */
    lea     0x11900, %a0
    moveq   #10, %d7
    fmove.l %d7, %fp0
    fmove.d #0r0.1, %fp1
    fmove.d %fp1, %a0@
1:  fmove.d %a0@, %fp2
    fmul.x  %fp0, %fp2
    fadd.x  %fp2, %fp1
    fmove.s %fp1, %a0@(8)
    fmovem.x %fp0-%fp2, %a0@(16)
    fdiv.s  #0r3.0, %fp1
    fmovem.x %a0@(16), %fp0-%fp1
    fsub.w  #1, %fp0
    fcmp.b  #3, %fp0
    fbgt    1b
    fmove.l %fp1, %d3
    fsgt    %d4
    fdbeq   %d7, 1b
