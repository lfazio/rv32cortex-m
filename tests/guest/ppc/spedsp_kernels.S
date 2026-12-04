/* SPDX-License-Identifier: Apache-2.0 */
/*
 * spedsp_kernels.S - seven SPE kernels over the half spebench does not
 * reach (spedsp.c says why these, and checks each against C).
 *
 * As in spe_kernels.S: r0 and r3-r12 only, whose upper halves are
 * volatile in the e500 ABI, and ACC, which nothing else touches. Every
 * array is 8-byte aligned.
 */

	.text

/*
 * dsp_fir(x, h, g, taps, out): sum of x[k] * h[k] - x[k] * g[k], Q15 by
 * Q15, k < taps (even), in the 64-bit accumulator through the guarded
 * fractional forms: a word of two halfwords at a time, the even by
 * evmhegsmf*, the odd by evmhogsmf*. out the 64-bit sum.
 */
	.globl	dsp_fir
dsp_fir:
	evxor	%r8, %r8, %r8
	evmra	%r8, %r8
	srwi	%r6, %r6, 1
	mtctr	%r6
1:	lwz	%r9, 0(%r3)
	lwz	%r10, 0(%r4)
	lwz	%r11, 0(%r5)
	addi	%r3, %r3, 4
	addi	%r4, %r4, 4
	addi	%r5, %r5, 4
	evmhegsmfaa %r8, %r9, %r10
	evmhogsmfaa %r8, %r9, %r10
	evmhegsmfan %r8, %r9, %r11
	evmhogsmfan %r8, %r9, %r11
	bdnz	1b
	evstdd	%r8, 0(%r7)
	blr

/*
 * dsp_energy(x, h, n, out): the guarded integer forms, the same way:
 * sum of x*x - h*h unsigned, plus x*h - h*h signed, n words of two
 * halfwords.
 */
	.globl	dsp_energy
dsp_energy:
	evxor	%r7, %r7, %r7
	evmra	%r7, %r7
	mtctr	%r5
1:	lwz	%r8, 0(%r3)
	lwz	%r9, 0(%r4)
	addi	%r3, %r3, 4
	addi	%r4, %r4, 4
	evmhegumiaa %r7, %r8, %r8
	evmhogumiaa %r7, %r8, %r8
	evmhegumian %r7, %r9, %r9
	evmhogumian %r7, %r9, %r9
	evmhegsmiaa %r7, %r8, %r9
	evmhogsmiaa %r7, %r8, %r9
	evmhegsmian %r7, %r9, %r9
	evmhogsmian %r7, %r9, %r9
	bdnz	1b
	evstdd	%r7, 0(%r6)
	blr

/*
 * dsp_gain(y, x, g, pairs, sum): y = x * g in Q31, each word's high
 * fractional product saturated (evmwhssf), and ACC the saturating
 * running sum of y (evaddssiaaw); sum the last of it.
 */
	.globl	dsp_gain
dsp_gain:
	evxor	%r8, %r8, %r8
	evmra	%r8, %r8
	mtctr	%r6
1:	evldd	%r9, 0(%r4)
	evldd	%r10, 0(%r5)
	addi	%r4, %r4, 8
	addi	%r5, %r5, 8
	evmwhssf %r11, %r9, %r10
	evaddssiaaw %r12, %r11
	evstdd	%r11, 0(%r3)
	addi	%r3, %r3, 8
	bdnz	1b
	evstdd	%r12, 0(%r7)
	blr

/*
 * dsp_mac32(a, b, pairs, out): the integer multiply-accumulate in words,
 * saturating (evmwlssiaaw): each lane the sum of the low words of its
 * products.
 */
	.globl	dsp_mac32
dsp_mac32:
	evxor	%r7, %r7, %r7
	evmra	%r7, %r7
	mtctr	%r5
1:	evldd	%r8, 0(%r3)
	evldd	%r9, 0(%r4)
	addi	%r3, %r3, 8
	addi	%r4, %r4, 8
	evmwlssiaaw %r7, %r8, %r9
	bdnz	1b
	evstdd	%r7, 0(%r6)
	blr

/*
 * dsp_dotq31(a, b, pairs, out): the 64-bit Q31 dot product, saturating
 * (evmwssfaa): each doubleword's low word, then its high word merged
 * down.
 */
	.globl	dsp_dotq31
dsp_dotq31:
	evxor	%r7, %r7, %r7
	evmra	%r7, %r7
	mtctr	%r5
1:	evldd	%r8, 0(%r3)
	evldd	%r9, 0(%r4)
	addi	%r3, %r3, 8
	addi	%r4, %r4, 8
	evmwssfaa %r7, %r8, %r9
	evmergehi %r8, %r8, %r8
	evmergehi %r9, %r9, %r9
	evmwssfaa %r7, %r8, %r9
	bdnz	1b
	evstdd	%r7, 0(%r6)
	blr

/*
 * dsp_scale16(y, x, pairs, gain, bias): y[k] = (x[k] * gain >> 15) +
 * bias, Q15 halfwords two at a time: unpacked sign-extended into words
 * (evlwhos), the gain and bias splatted (evlwwsplat, evlhhossplat), the
 * low words of the products (evmwlumi), and packed back from the odd
 * halfwords (evstwho).
 */
	.globl	dsp_scale16
dsp_scale16:
	evlwwsplat %r9, 0(%r6)
	evlhhossplat %r10, 0(%r7)
	mtctr	%r5
1:	evlwhos	%r8, 0(%r4)
	addi	%r4, %r4, 4
	evmwlumi %r11, %r8, %r9
	evsrwis	%r11, %r11, 15
	evaddw	%r11, %r11, %r10
	evstwho	%r11, 0(%r3)
	addi	%r3, %r3, 4
	bdnz	1b
	blr

/*
 * dsp_bitrev(y, x, n, mask): y[i] = x[bit-reversed i], n words: the
 * index stepped by brinc under mask, (n - 1) << 2 for words.
 */
	.globl	dsp_bitrev
dsp_bitrev:
	li	%r7, 0
	mtctr	%r5
1:	lwzx	%r8, %r4, %r7
	stw	%r8, 0(%r3)
	addi	%r3, %r3, 4
	brinc	%r7, %r7, %r6
	bdnz	1b
	blr

/* dsp_div(q, a, b, pairs): q = a / b, signed, word by word (evdivws). */
	.globl	dsp_div
dsp_div:
	mtctr	%r6
1:	evldd	%r8, 0(%r4)
	evldd	%r9, 0(%r5)
	addi	%r4, %r4, 8
	addi	%r5, %r5, 8
	evdivws	%r10, %r8, %r9
	evstdd	%r10, 0(%r3)
	addi	%r3, %r3, 8
	bdnz	1b
	blr

/*
 * The word and halfword forms' alignment (spe_align in spe_kernels.S
 * is the handler): each reached aligned first, so translated, then off.
 * A load's register starts as all ones and must stay so.
 */
	.globl	dsp_lwhe_at
dsp_lwhe_at:
	evsplati %r5, -1
	.globl	dsp_lwhe_pc
dsp_lwhe_pc:
	evlwhe	%r5, 0(%r3)
	evstdd	%r5, 0(%r4)
	blr

	.globl	dsp_lhhe_at
dsp_lhhe_at:
	evsplati %r5, -1
	.globl	dsp_lhhe_pc
dsp_lhhe_pc:
	evlhhesplat %r5, 0(%r3)
	evstdd	%r5, 0(%r4)
	blr

	.globl	dsp_stwwe_at
dsp_stwwe_at:
	evldd	%r5, 0(%r4)
	.globl	dsp_stwwe_pc
dsp_stwwe_pc:
	evstwwe	%r5, 0(%r3)
	blr

	.globl	dsp_stwho_at
dsp_stwho_at:
	evldd	%r5, 0(%r4)
	.globl	dsp_stwho_pc
dsp_stwho_pc:
	evstwho	%r5, 0(%r3)
	blr
