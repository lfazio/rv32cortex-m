/* The compares' record form and the branch on it, in a loop; sums that
 * saturate, whose overflow the next one reads out of SPEFSCR; and the
 * accumulator from one block to the next. */
	li	%r3, 5
	mtctr	%r3
	evsplati %r4, -1
	evsplatib %r5, 3
	evmra	%r5, %r5
1:	evsetgtbu. %r6, %r4, %r5
	beq	2f
	evsubfbss %r4, %r5, %r4
	evaddhss %r7, %r4, %r7
	evdotphassfaaw %r8, %r4, %r7
	mfspr	%r9, 512		/* SPEFSCR */
2:	evsetltwu. %r10, %r8, %r4
	bge	3f
	evdotpwcssfraaw3 %r8, %r4, %r7
	evselbitm0 %r11, %r8, %r6
3:	bdnz	1b
	evcmpgtds %cr3, %r8, %r4
	evmar	%r12
	mfcr	%r13
	evdotpwgasmfaa %r14, %r8, %r11
	mfspr	%r15, 512
	.long	0x7C00007C
