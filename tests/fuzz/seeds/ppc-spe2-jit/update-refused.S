/* Update forms, and the last refused off its word: rA is where it was,
 * the loads and stores before it are made, and the block that they are in
 * is left in its middle. rD is rA in one of the loads. */
	li	%r3, 4
	mtctr	%r3
1:	evlddu	%r8, 8(%r20)
	evldwu	%r9, 16(%r20)
	evstdhu	%r8, 24(%r21)
	evlwhou	%r10, 4(%r22)
	evlhhesplatu %r11, 2(%r23)
	evstwbeu %r11, 4(%r24)
	evlddu	%r25, 8(%r25)
	mr	%r25, %r21
	bdnz	1b
	addi	%r20, %r20, 2
	evaddw	%r12, %r8, %r9
	evlddu	%r13, 8(%r20)
	evaddw	%r12, %r12, %r9
	.long	0x7C00007C
