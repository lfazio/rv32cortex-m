/* The modify modes in a loop, so that the pair of accesses is translated
 * and its index goes round: a ring, backwards by two halfwords, a
 * bit-reversed index, and a linear one that becomes an address; and then
 * a mode that there is not, in the same block as the ones that are. */
	li	%r3, 6
	mtctr	%r3
	lis	%r4, 0x8008
	ori	%r4, %r4, 47		/* round 48 bytes, on by 8 */
	li	%r5, 40
	evmergelo %r4, %r4, %r5
	lis	%r6, 0x80FC
	ori	%r6, %r6, 31		/* round 32, back by 4 */
	li	%r5, 0
	evmergelo %r6, %r6, %r5
	lis	%r7, 0xA000
	ori	%r7, %r7, 0x78		/* sixteen doublewords, bit-reversed */
	evmergelo %r7, %r7, %r5
1:	evlddmx	%r8, %r4, %r20
	evstddmx %r8, %r7, %r21
	evldhmx	%r9, %r6, %r20
	evstwbemx %r9, %r6, %r22
	evdotp4hgasmiaa %r10, %r8, %r9
	bdnz	1b
	li	%r11, 0
	evmergelo %r12, %r11, %r24
	li	%r13, 16
	evldbmx	%r14, %r12, %r13	/* linear: r12 is r24 + 16 after it */
	evmergelo %r12, %r4, %r4
	evlddmx	%r11, %r12, %r20
	.long	0x7C00007C		/* wait */
