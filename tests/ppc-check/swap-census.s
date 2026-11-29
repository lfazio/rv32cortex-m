# SPDX-License-Identifier: Apache-2.0
#
# swap-census.s - the swap census's own check: a guest whose byte swaps
# are known from its construction (scripts/loop-census.py, a runner
# built -DEMU_JIT_LOOP_CENSUS=ON). Assembled as tests/ppc-check does:
#
#   powerpc64-linux-gnu-as -a32 -mbig -me500 -many -o s.o swap-census.s
#   powerpc64-linux-gnu-ld -m elf32ppc --build-id=none -T L.ld -o s.elf s.o
#
# with L.ld cases.py's LDS (.text at 0x80000000). 1,000 iterations, the
# loop translated from the first, print exactly:
#
#   load  put    16   1000      store const  32   1001  (one before the loop)
#   load  put    32   1000      store pair   16   2000
#   load  need   16   1000      store pair   32   1000
#   load  need   32   1000      store need   32   1000
#
# The first run read the `li` store as `need`: `li` is CONST 0 and an
# ADDI, which nothing folds into one CONST, so the census follows
# constant expressions now.
	.text
	.globl _start
_start:
	lis 3, buf@ha
	addi 3, 3, buf@l
	li 4, 1000
	mtctr 4
	li 5, 0x1234
	stw 5, 0(3)
loop:
	lwz 5, 0(3)       # load put 32: a register and its store's swap
	stw 5, 4(3)       # store pair 32
	li 6, 7
	stw 6, 8(3)       # store const 32
	lhz 7, 12(3)      # load put 16
	sth 7, 14(3)      # store pair 16
	lha 8, 16(3)      # load need 16: the extension reads it
	sth 8, 18(3)      # store pair 16, through the extension
	lwz 9, 20(3)      # load need 32: an add reads it
	add 10, 9, 9
	stw 10, 24(3)     # store need 32
	bdnz loop
	li 3, 0
	li 0, 93
	sc
	.balign 4096
buf:	.space 4096
