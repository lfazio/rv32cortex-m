/*
 * An instruction rewritten and run again, for CFG_SMC (fuzz.sh runs every
 * seed under it too): code in RAM, and the manual's sequence (11.15)
 * between the store and the fetch, so both backends must run the new
 * one. f is called through CTR and by bl, which is a chained exit, a
 * table entry (emu_jit_ibtc) and a block, each made before the rewrite
 * and wrong after it. Then an instruction the translator declines
 * (mfspr srr0) in f's place and back, so a refusal remembered for the pc
 * outlives the instruction refused.
 */
	.machine e500
	icbi	%r0, %r3		/* for core 1, which runs what core 0 */
	isync				/* rewrote */
	lis	%r9, f@h
	ori	%r9, %r9, f@l
	lwz	%r11, 0(%r9)		/* addi r20, r20, 1 */
	mr	%r16, %r11
	lis	%r14, forms@h
	ori	%r14, %r14, forms@l
	li	%r15, 6
1:	mtctr	%r9
	bctrl
	bl	f
	addi	%r11, %r11, 1		/* one more in its immediate */
	stw	%r11, 0(%r9)
	dcbf	%r0, %r9
	icbi	%r0, %r9
	msync
	isync
	bctrl
	lwz	%r12, 0(%r14)
	addi	%r14, %r14, 4
	stw	%r12, 0(%r9)
	dcbf	%r0, %r9
	icbi	%r0, %r9
	msync
	isync
	bl	f
	bctrl
	addic.	%r15, %r15, -1
	bne	1b
	stw	%r16, 0(%r9)		/* as core 1 should find it */
	.long	0x7C00007C		/* wait */
f:	addi	%r20, %r20, 1
	addi	%r21, %r21, 1
	blr
forms:	mfspr	%r20, 26
	xori	%r20, %r20, 5
	mfspr	%r20, 26
	addi	%r21, %r21, 7
	b	.+4
	blr
