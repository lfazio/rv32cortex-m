/* SPDX-License-Identifier: Apache-2.0 */
/*
 * spe_kernels.S - six SPE kernels, the shapes DSP code takes on an
 * e200 (spebench.c says why these and checks each against C).
 *
 * No compiler here emits SPE's vector instructions -- GCC dropped SPE in
 * 9, and clang's SPE is the scalar FP -- so the kernels are written
 * out. They use r0 and r3-r12 only, whose upper halves are volatile in
 * the e500 ABI, and ACC, which nothing else in the guest touches.
 */

	.text

/* MSR[SPE] on: every SPE instruction but brinc is unavailable without it. */
	.globl	spe_enable
spe_enable:
	mfmsr	%r3
	oris	%r3, %r3, 0x0200
	mtmsr	%r3
	isync
	blr

	.globl	spe_spefscr
spe_spefscr:
	mfspr	%r3, 512
	blr

	.globl	spe_spefscr_set
spe_spefscr_set:
	mtspr	512, %r3
	blr

/*
 * spe_dot16(a, b, groups, out): a Q15 dot product, four halfwords a
 * group, both arrays 8-byte aligned. ACC starts at zero; the even and
 * odd halfwords accumulate into each word lane, saturating at every
 * step; out[0..1] are the two lanes.
 */
	.globl	spe_dot16
spe_dot16:
	evxor	%r7, %r7, %r7
	evmra	%r7, %r7
	mtctr	%r5
1:	evldd	%r8, 0(%r3)
	evldd	%r9, 0(%r4)
	addi	%r3, %r3, 8
	addi	%r4, %r4, 8
	evmhessfaaw %r7, %r8, %r9
	evmhossfaaw %r7, %r8, %r9
	bdnz	1b
	evstdd	%r7, 0(%r6)
	blr

/* spe_vadd(d, a, b, pairs): d = a + b, word by word, indexed forms. */
	.globl	spe_vadd
spe_vadd:
	mtctr	%r6
	li	%r10, 0
1:	evlddx	%r7, %r4, %r10
	evlddx	%r8, %r5, %r10
	evaddw	%r9, %r7, %r8
	evstddx	%r9, %r3, %r10
	addi	%r10, %r10, 8
	bdnz	1b
	blr

/* spe_vmax(d, a, b, pairs): d = max(a, b) signed, by compare and select. */
	.globl	spe_vmax
spe_vmax:
	mtctr	%r6
	li	%r10, 0
1:	evlddx	%r7, %r4, %r10
	evlddx	%r8, %r5, %r10
	evcmpgts %cr1, %r7, %r8
	evsel	%r9, %r7, %r8, %cr1
	evstddx	%r9, %r3, %r10
	addi	%r10, %r10, 8
	bdnz	1b
	blr

/*
 * spe_mix(d, a, pairs): d = ((a >>s 3) ^ (a << 5)) + (rotl(a, 7) & -9),
 * a lane at a time -- shifts, a rotate, logic and a splat.
 */
	.globl	spe_mix
spe_mix:
	mtctr	%r5
	evsplati %r10, -9
1:	evldd	%r7, 0(%r4)
	evsrwis	%r8, %r7, 3
	evslwi	%r9, %r7, 5
	evxor	%r8, %r8, %r9
	evrlwi	%r9, %r7, 7
	evand	%r9, %r9, %r10
	evaddw	%r8, %r8, %r9
	evstdd	%r8, 0(%r3)
	addi	%r3, %r3, 8
	addi	%r4, %r4, 8
	bdnz	1b
	blr

/*
 * spe_dot32(a, b, pairs, out): the 64-bit sum of a[i] * b[i], signed,
 * in ACC: the low words multiplied, then the high words merged down.
 */
	.globl	spe_dot32
spe_dot32:
	evxor	%r7, %r7, %r7
	evmra	%r7, %r7
	mtctr	%r5
1:	evldd	%r8, 0(%r3)
	evldd	%r9, 0(%r4)
	addi	%r3, %r3, 8
	addi	%r4, %r4, 8
	evmwsmiaa %r7, %r8, %r9
	evmergehi %r8, %r8, %r8
	evmergehi %r9, %r9, %r9
	evmwsmiaa %r7, %r8, %r9
	bdnz	1b
	evstdd	%r7, 0(%r6)
	blr

/*
 * spe_norm(y, s, x, pairs): each word shifted left until its top two
 * bits differ -- s the shift, the leading sign bits less one.
 */
	.globl	spe_norm
spe_norm:
	mtctr	%r6
1:	evldd	%r7, 0(%r5)
	evcntlsw %r8, %r7
	evsubifw %r8, 1, %r8
	evslw	%r9, %r7, %r8
	evstdd	%r9, 0(%r3)
	evstdd	%r8, 0(%r4)
	addi	%r3, %r3, 8
	addi	%r4, %r4, 8
	addi	%r5, %r5, 8
	bdnz	1b
	blr

/*
 * **SPE unavailable, taken as an OS's lazy context switch takes it**:
 * the handler counts it, sets MSR[SPE] in SRR1 and returns to the
 * instruction, which runs. A translation that outlived MSR[SPE] going
 * off -- a block built with it on, found again -- would take none.
 */
	.section .bss
	.balign	4
	.globl	spe_traps
spe_traps:
	.space	4

	.text
	.balign	16
spe_unavail:
	stwu	%r1, -16(%r1)
	stw	%r3, 8(%r1)
	stw	%r4, 12(%r1)
	lis	%r3, spe_traps@ha
	lwz	%r4, spe_traps@l(%r3)
	addi	%r4, %r4, 1
	stw	%r4, spe_traps@l(%r3)
	mfspr	%r3, 27			/* SRR1 */
	oris	%r3, %r3, 0x0200	/* MSR[SPE] on the way back */
	mtspr	27, %r3
	lwz	%r4, 12(%r1)
	lwz	%r3, 8(%r1)
	addi	%r1, %r1, 16
	rfi

/* IVOR32 at spe_unavail: an offset from IVPR's 64 KB. */
	.globl	spe_lazy_on
spe_lazy_on:
	lis	%r3, spe_unavail@ha
	addi	%r3, %r3, spe_unavail@l
	mfspr	%r4, 63			/* IVPR */
	subf	%r3, %r4, %r3
	mtspr	528, %r3		/* IVOR32 */
	isync
	blr

	.globl	spe_disable
spe_disable:
	mfmsr	%r3
	rlwinm	%r3, %r3, 0, 7, 5	/* MSR[SPE], bit 6, clear */
	mtmsr	%r3
	isync
	blr

/*
 * **The alignment interrupt from an SPE access**, which is the whole
 * access's width (7.7.6): the handler keeps SRR0, DEAR and ESR and
 * returns past the instruction. spebench calls these aligned first, so
 * they are translated, and then off by 4, 2 and 1 -- where a translated
 * doubleword must not have moved a byte.
 */
	.section .bss
	.balign	4
	.globl	spe_align_seen
spe_align_seen:
	.space	16			/* count, SRR0, DEAR, ESR */

	.text
	.balign	16
spe_align:
	stwu	%r1, -16(%r1)
	stw	%r3, 8(%r1)
	stw	%r4, 12(%r1)
	lis	%r3, spe_align_seen@ha
	addi	%r3, %r3, spe_align_seen@l
	lwz	%r4, 0(%r3)
	addi	%r4, %r4, 1
	stw	%r4, 0(%r3)
	mfspr	%r4, 26			/* SRR0 */
	stw	%r4, 4(%r3)
	addi	%r4, %r4, 4
	mtspr	26, %r4			/* past the instruction */
	mfspr	%r4, 61			/* DEAR */
	stw	%r4, 8(%r3)
	mfspr	%r4, 62			/* ESR */
	stw	%r4, 12(%r3)
	lwz	%r4, 12(%r1)
	lwz	%r3, 8(%r1)
	addi	%r1, %r1, 16
	rfi

/* IVOR5 at spe_align. */
	.globl	spe_align_on
spe_align_on:
	lis	%r3, spe_align@ha
	addi	%r3, %r3, spe_align@l
	mfspr	%r4, 63
	subf	%r3, %r4, %r3
	mtspr	405, %r3		/* IVOR5 */
	isync
	blr

/* spe_ldd_at(p, out): out = evldd at p, over a marker of all ones. */
	.globl	spe_ldd_at
spe_ldd_at:
	evsplati %r5, -1
	.globl	spe_ldd_pc
spe_ldd_pc:
	evldd	%r5, 0(%r3)
	evstdd	%r5, 0(%r4)
	blr

/* spe_std_at(p, v): evstdd at p of the doubleword at v (aligned). */
	.globl	spe_std_at
spe_std_at:
	evldd	%r5, 0(%r4)
	.globl	spe_std_pc
spe_std_pc:
	evstdd	%r5, 0(%r3)
	blr
