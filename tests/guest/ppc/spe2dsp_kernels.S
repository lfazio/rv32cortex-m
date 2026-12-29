/* SPDX-License-Identifier: Apache-2.0 */
/*
 * spe2dsp_kernels.S - nine kernels in SPE 2.1, the e200z760n3's
 * (spe2dsp.c says why these, and checks each against C).
 *
 * As in spe_kernels.S: r0 and r3-r12 only, whose upper halves are
 * volatile in the e500 ABI, and ACC, which nothing else touches.
 */

	.text

/*
 * s2_cfir(ring, h, ctl, start, n, out): the sum over 4 * n Q0 halfwords of
 * h and of a ring, read a doubleword at a time in the circular modify
 * mode: ctl is the control word, its offset and its length less one, and
 * start the byte the reading begins at. 64 bits.
 */
	.globl	s2_cfir
s2_cfir:
	evmergelo %r6, %r5, %r6
	evxor	%r9, %r9, %r9
	evmra	%r9, %r9
	mtctr	%r7
	addi	%r4, %r4, -8
1:	evldhmx	%r10, %r6, %r3
	evldhu	%r11, 8(%r4)
	evdotp4hgasmiaa %r9, %r10, %r11
	bdnz	1b
	evstdd	%r9, 0(%r8)
	blr

/*
 * s2_sad(cur, ref, stride): the sum of absolute differences of 8 by 8
 * bytes, cur packed and ref a picture of `stride`, at any byte of it.
 */
	.globl	s2_sad
s2_sad:
	evxor	%r7, %r7, %r7
	evmra	%r7, %r7
	li	%r8, 8
	mtctr	%r8
1:	evldb	%r9, 0(%r3)
	evldb	%r10, 0(%r4)
	addi	%r3, %r3, 8
	add	%r4, %r4, %r5
	evsad4ubaaw %r7, %r9, %r10
	bdnz	1b
	evmergehi %r8, %r7, %r7
	add	%r3, %r7, %r8
	blr

/*
 * s2_grey(y, rgbx, n, coef): eight pixels of four bytes to eight of one,
 * (77 r + 150 g + 29 b + 128) >> 8, n times. coef is the four weights,
 * twice.
 */
	.globl	s2_grey
s2_grey:
	evldb	%r12, 0(%r6)
	li	%r0, 128
	evmergelo %r0, %r0, %r0
	mtctr	%r5
	addi	%r3, %r3, -8
1:	evldb	%r7, 0(%r4)
	evldb	%r8, 8(%r4)
	evldb	%r9, 16(%r4)
	evldb	%r10, 24(%r4)
	addi	%r4, %r4, 32
	evdotpbaumi %r7, %r7, %r12
	evdotpbaumi %r8, %r8, %r12
	evdotpbaumi %r9, %r9, %r12
	evdotpbaumi %r10, %r10, %r12
	evaddw	%r7, %r7, %r0
	evaddw	%r8, %r8, %r0
	evaddw	%r9, %r9, %r0
	evaddw	%r10, %r10, %r0
	evsrwiu	%r7, %r7, 8
	evsrwiu	%r8, %r8, 8
	evsrwiu	%r9, %r9, 8
	evsrwiu	%r10, %r10, 8
	evpkuwuhs %r7, %r7, %r8
	evpkuwuhs %r9, %r9, %r10
	evpkuhubs %r7, %r7, %r9
	evstdbu	%r7, 8(%r3)
	bdnz	1b
	blr

/*
 * s2_bright(y, x, n, k): n doublewords of bytes, y the x with k[0] added
 * and k[1] taken away, each saturating, and then between k[2] and k[3];
 * k is a byte splatted over a doubleword, four times.
 */
	.globl	s2_bright
s2_bright:
	evldb	%r7, 0(%r6)
	evldb	%r8, 8(%r6)
	evldb	%r9, 16(%r6)
	evldb	%r10, 24(%r6)
	mtctr	%r5
	addi	%r3, %r3, -8
1:	evldb	%r11, 0(%r4)
	addi	%r4, %r4, 8
	evaddbus %r11, %r11, %r7
	evsubfbus %r11, %r8, %r11
	evmaxbu	%r11, %r11, %r9
	evminbu	%r11, %r11, %r10
	evstdbu	%r11, 8(%r3)
	bdnz	1b
	blr

/*
 * s2_cmul(y, x, w, n): 2 * n complex products of Q15 halfwords, each part
 * shifted down 15 and saturated.
 */
	.globl	s2_cmul
s2_cmul:
	mtctr	%r6
	addi	%r3, %r3, -8
	addi	%r4, %r4, -8
	addi	%r5, %r5, -8
1:	evldhu	%r7, 8(%r4)
	evldhu	%r8, 8(%r5)
	evdotphihcsmi %r9, %r7, %r8
	evdotplohcsmi %r10, %r7, %r8
	evsrwis	%r9, %r9, 15
	evsrwis	%r10, %r10, 15
	evpkswshs %r9, %r9, %r10
	evstdhu	%r9, 8(%r3)
	bdnz	1b
	blr

/* s2_dot32(a, b, n, out): the 64-bit sum of 2 * n products of words. */
	.globl	s2_dot32
s2_dot32:
	evxor	%r7, %r7, %r7
	evmra	%r7, %r7
	mtctr	%r5
	addi	%r3, %r3, -8
	addi	%r4, %r4, -8
1:	evlddu	%r8, 8(%r3)
	evlddu	%r9, 8(%r4)
	evdotpwasmiaa %r7, %r8, %r9
	bdnz	1b
	evstdd	%r7, 0(%r6)
	blr

/*
 * s2_above(x, n, threshold): the first of n doublewords with a byte above
 * *threshold, or n: the compares' record form, whose CR0[2] is "any".
 */
	.globl	s2_above
s2_above:
	evlbbsplatb %r5, 0(%r5)
	mtctr	%r4
	li	%r6, 0
1:	evldb	%r7, 0(%r3)
	evsetgtbu. %r8, %r7, %r5
	beq	2f
	addi	%r3, %r3, 8
	addi	%r6, %r6, 1
	bdnz	1b
2:	mr	%r3, %r6
	blr

/*
 * s2_bitrev(y, x, n, ctl): the n doublewords of x in the order of their
 * index's bits reversed, by the modify mode for it.
 */
	.globl	s2_bitrev
s2_bitrev:
	li	%r7, 0
	evmergelo %r7, %r6, %r7
	mtctr	%r5
	addi	%r3, %r3, -8
1:	evldwmx	%r8, %r7, %r4
	evstdwu	%r8, 8(%r3)
	bdnz	1b
	blr

/* s2_perm(y, x, n, by): evperm of n doublewords by the selectors at by. */
	.globl	s2_perm
s2_perm:
	evldb	%r7, 0(%r6)
	mtctr	%r5
	addi	%r3, %r3, -8
	addi	%r4, %r4, -8
1:	evldbu	%r8, 8(%r4)
	evperm	%r8, %r8, %r7
	evstdbu	%r8, 8(%r3)
	bdnz	1b
	blr

/*
 * What is refused. s2_mx_ld(base, ctl, index, out) and s2_mx_st the same:
 * a halfword load over ones, or a store of them, whose rA is ctl and
 * index; out[0] the register and out[1] rA after it.
 */
	.globl	s2_mx_ld
s2_mx_ld:
	evmergelo %r7, %r4, %r5
	evsplati %r8, -1
	.globl	s2_mx_ld_pc
s2_mx_ld_pc:
	evldhmx	%r8, %r7, %r3
	evstdd	%r8, 0(%r6)
	evstdd	%r7, 8(%r6)
	blr

	.globl	s2_mx_st
s2_mx_st:
	evmergelo %r7, %r4, %r5
	evsplati %r8, -1
	.globl	s2_mx_st_pc
s2_mx_st_pc:
	evstdhmx %r8, %r7, %r3
	evstdd	%r8, 0(%r6)
	evstdd	%r7, 8(%r6)
	blr

/*
 * Eight bytes at 8(at), by every form that has an offset: rD over ones
 * into out[0:1], and rA after it into out[2]; or out[0:1] to memory.
 */
	.macro	EDGE op
	.globl	s2_ld_\op, s2_st_\op
s2_ld_\op:
	evsplati %r8, -1
	evld\op	%r8, 8(%r3)
	evstdd	%r8, 0(%r4)
	stw	%r3, 8(%r4)
	blr
s2_st_\op:
	evldd	%r8, 0(%r4)
	evstd\op	%r8, 8(%r3)
	stw	%r3, 8(%r4)
	blr
	.endm

	EDGE	d
	EDGE	w
	EDGE	h
	EDGE	b
	EDGE	du
	EDGE	wu
	EDGE	hu
	EDGE	bu

/* The program interrupt where spe_align_on put the alignment one: the
 * handler notes SRR0, DEAR and ESR and goes on past the instruction. */
	.globl	s2_program_on
s2_program_on:
	mfspr	%r3, 405		/* IVOR5 */
	mtspr	406, %r3		/* IVOR6 */
	mtspr	402, %r3		/* IVOR2: past the end of the RAM */
	isync
	blr
