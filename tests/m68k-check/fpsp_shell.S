| SPDX-License-Identifier: Apache-2.0
|
| fpsp_shell.S - what a kernel has round Motorola's 68040 floating-point
| package: the vectors, the package's exits and its way to a user's memory.
|
| It is linked at 0, where the vectors are. An exit that would be a user's
| handler puts the vector's number in `seen` and stops there, with the
| processor as that handler would find it; m68k-fpsp (tests/tools/m68k_fpsp.c)
| looks at it. TRAP #0 ends a case.

	.text
	.globl	vectors
vectors:
	.long	0, 0
	.long	bad, bad, bad, bad, bad, bad, bad, bad	| 2 to 9
	.long	bad, fpsp_fline				| 10, 11
	.rept	32 - 12
	.long	bad
	.endr
	.long	done					| 32, TRAP #0
	.rept	48 - 33
	.long	bad
	.endr
	.long	fpsp_bsun, real_inex, real_dz, fpsp_unfl
	.long	fpsp_operr, fpsp_ovfl, fpsp_snan, fpsp_unsupp
	.rept	256 - 56
	.long	bad
	.endr

	.globl	seen
seen:	.long	0

	.macro	seeing name, number
	.globl	\name
\name:	move.l	#\number, seen
	bra	stopped
	.endm

	seeing	real_bsun, 48
	seeing	real_inex, 49
	seeing	real_dz, 50
	seeing	real_unfl, 51
	seeing	real_operr, 52
	seeing	real_ovfl, 53
	seeing	real_snan, 54
	seeing	real_fline, 11
	seeing	real_trace, 9
	seeing	fpsp_fmt_error, 14
	seeing	done, 255
	seeing	bad, 254
stopped:
	stop	#0x2700
	bra	stopped

	.globl	fpsp_done
fpsp_done:
	rte

| D0 bytes, twelve at most, from the supervisor's A0 to the user's A1, and
| from the user's A0 to the supervisor's A1. The user is the program the
| exception came from, whose SR is above A6; it may be a supervisor's.
	.equ	EXC_SR, 4

	.globl	mem_write, mem_read
mem_write:
	movel	%d1, -(%sp)
	bsr	space
	movec	%d1, %dfc
1:	moveb	(%a0)+, %d1
	movesb	%d1, (%a1)+
	subql	#1, %d0
	bne	1b
	movel	(%sp)+, %d1
	rts

mem_read:
	movel	%d1, -(%sp)
	bsr	space
	movec	%d1, %sfc
1:	movesb	(%a0)+, %d1
	moveb	%d1, (%a1)+
	subql	#1, %d0
	bne	1b
	movel	(%sp)+, %d1
	rts

space:
	moveq	#1, %d1
	btst	#5, EXC_SR(%a6)
	beq	1f
	moveq	#5, %d1
1:	rts
