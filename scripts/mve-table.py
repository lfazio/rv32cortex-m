#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
The MVE instructions of ARMv8.1-M, as a table: one row an encoding.

Writes src/frontend/armv7m/armv81m_mve.inc, which the decoder, the
interpreter's switch and the disassembler are built from; --check says
whether the committed one is this script's (ctest mve-table). The Cortex-M
harness (tests/armv7m-diff) imports it to make its cases, so what is asked
of the board is what is decoded.

A pattern is the two halfwords, spaces and '|' ignored: 0 and 1 are fixed,
'-' and '+' are should-be bits, 0 and 1, which the Cortex-M55 does not look
at, and a letter is a field. The fourth bit of a Q register, D, N and M in the manual, is
written 0: with it set there is no such register, and UNDEFINED.

The first row that matches is the instruction, so an encoding inside
another's space comes before it. What a row says of its size:

  zz    the lane, 8 << zz, wherever the two bits are
  f     1 for 16 bits, 0 for 32       s   1 for 32 bits, 0 for 16
  B H W the lane is fixed             P   by bit 28, 8 or 16
  SH SN SL   in the immediate: a shift's imm6, a narrowing's imm5, VSHLL's
  N0 to N3   and that size is not this instruction
"""

import argparse
import os
import random
import re
import sys

ROWS = []


def R(op, flags, pat, fmt):
    ROWS.append((op, flags.split(), pat, fmt))


# ---- 111x 1111 0: three vectors, the size in 21:20 ----
I, X, U = '1110 1111 0', '1111 1111 0', '111u 1111 0'


def Q3(op, hi, lo, fmt):
    R(op, 'N3', f'{hi} 0zz nnn0|ddd {lo}', fmt)


Q3('VADD', I, '01000 0100mmm0', 'vadd.i%z %d, %n, %m')
Q3('VSUB', X, '01000 0100mmm0', 'vsub.i%z %d, %n, %m')
Q3('VMUL', I, '01001 0101mmm0', 'vmul.i%z %d, %n, %m')
Q3('VQDMULH', I, '01011 0100mmm0', 'vqdmulh.s%z %d, %n, %m')
Q3('VQRDMULH', X, '01011 0100mmm0', 'vqrdmulh.s%z %d, %n, %m')
Q3('VHADD', U, '00000 0100mmm0', 'vhadd.%u%z %d, %n, %m')
Q3('VRHADD', U, '00001 0100mmm0', 'vrhadd.%u%z %d, %n, %m')
Q3('VHSUB', U, '00010 0100mmm0', 'vhsub.%u%z %d, %n, %m')
Q3('VQADD', U, '00000 0101mmm0', 'vqadd.%u%z %d, %n, %m')
Q3('VQSUB', U, '00010 0101mmm0', 'vqsub.%u%z %d, %n, %m')
Q3('VMAX', U, '00110 0100mmm0', 'vmax.%u%z %d, %n, %m')
Q3('VMIN', U, '00110 0101mmm0', 'vmin.%u%z %d, %n, %m')
Q3('VABD', U, '00111 0100mmm0', 'vabd.%u%z %d, %n, %m')
Q3('VSHLV', U, '00100 0100mmm0', 'vshl.%u%z %d, %m, %n')
Q3('VRSHLV', U, '00101 0100mmm0', 'vrshl.%u%z %d, %m, %n')
Q3('VQSHLV', U, '00100 0101mmm0', 'vqshl.%u%z %d, %m, %n')
Q3('VQRSHLV', U, '00101 0101mmm0', 'vqrshl.%u%z %d, %m, %n')


def L3(op, hi, ss, fmt):
    R(op, 'B', f'{hi} 0{ss} nnn0|ddd 00001 0101mmm0', fmt)


L3('VAND', I, '00', 'vand %d, %n, %m')
L3('VBIC', I, '01', 'vbic %d, %n, %m')
L3('VORR', I, '10', 'vorr %d, %n, %m')
L3('VORN', I, '11', 'vorn %d, %n, %m')
L3('VEOR', X, '00', 'veor %d, %n, %m')


def F3(op, hi, h, lo, fmt):
    R(op, '', f'{hi} 0{h}f nnn0|ddd {lo}', fmt)


F3('VADDF', I, '0', '01101 0100mmm0', 'vadd.f%z %d, %n, %m')
F3('VSUBF', I, '1', '01101 0100mmm0', 'vsub.f%z %d, %n, %m')
F3('VMULF', X, '0', '01101 0101mmm0', 'vmul.f%z %d, %n, %m')
F3('VABDF', X, '1', '01101 0100mmm0', 'vabd.f%z %d, %n, %m')
F3('VFMA', I, '0', '01100 0101mmm0', 'vfma.f%z %d, %n, %m')
F3('VFMS', I, '1', '01100 0101mmm0', 'vfms.f%z %d, %n, %m')
F3('VMAXNM', X, '0', '01111 0101mmm0', 'vmaxnm.f%z %d, %n, %m')
F3('VMINNM', X, '1', '01111 0101mmm0', 'vminnm.f%z %d, %n, %m')
R('VCADDF', '', '1111 110r 1 00s nnn0|ddd 01000 0100mmm0',
  'vcadd.f%z %d, %n, %m, #%a')
R('VCMLA', '', '1111 110r r 01s nnn0|ddd 01000 0100mmm0',
  'vcmla.f%z %d, %n, %m, #%A')


# ---- 1111 1111 1 .. 11: two vectors, the size in 19:18 ----
def Q2(op, sel, lo, fmt, fl='N3'):
    R(op, fl, f'1111 1111 1011 zz{sel}|ddd {lo}', fmt)


Q2('VREV64', '00', '00000 0100mmm0', 'vrev64.%z %d, %m')
Q2('VREV32', '00', '00000 1100mmm0', 'vrev32.%z %d, %m', 'N2 N3')
Q2('VREV16', '00', '00001 0100mmm0', 'vrev16.%z %d, %m', 'N1 N2 N3')
Q2('VCLS', '00', '00100 0100mmm0', 'vcls.s%z %d, %m')
Q2('VCLZ', '00', '00100 1100mmm0', 'vclz.i%z %d, %m')
R('VMVN', 'B', '1111 1111 1011 0000|ddd 00101 1100mmm0', 'vmvn %d, %m')
Q2('VQABS', '00', '00111 0100mmm0', 'vqabs.s%z %d, %m')
Q2('VQNEG', '00', '00111 1100mmm0', 'vqneg.s%z %d, %m')
Q2('VABS', '01', '00011 0100mmm0', 'vabs.s%z %d, %m')
Q2('VNEG', '01', '00011 1100mmm0', 'vneg.s%z %d, %m')
Q2('VABSF', '01', '00111 0100mmm0', 'vabs.f%z %d, %m', 'N3 N0')
Q2('VNEGF', '01', '00111 1100mmm0', 'vneg.f%z %d, %m', 'N3 N0')
for o, c in (('000', 'n'), ('001', 'x'), ('010', 'a'), ('011', 'z'),
             ('101', 'm'), ('111', 'p')):
    Q2('VRINT', '10', f'001{o} 100mmm0', f'vrint{c}.f%z %d, %m', 'N3 N0')
Q2('VCVTI', '11', '0011oo 100mmm0', 'vcvt.%q %d, %m', 'N3 N0')
Q2('VCVTD', '11', '000ooo 100mmm0', 'vcvt%Q.f%z %d, %m', 'N3 N0')


# ---- 111x 1111 1: an immediate ----
def IM(op, cm, o, fmt, size='W'):
    R(op, size, f'111i 1111 1000 0iii|ddd 0 {cm} 01{o}1 iiii', fmt)


IM('VORRI', '0cc1', '0', 'vorr.i32 %d, #%I')
IM('VORRI', '10c1', '0', 'vorr.i16 %d, #%I', 'H')
IM('VBICI', '0cc1', '1', 'vbic.i32 %d, #%I')
IM('VBICI', '10c1', '1', 'vbic.i16 %d, #%I', 'H')
IM('VMOVI', '0cc0', '0', 'vmov.i32 %d, #%I')
IM('VMOVI', '10c0', '0', 'vmov.i16 %d, #%I', 'H')
IM('VMOVI', '110c', '0', 'vmov.i32 %d, #%I')
IM('VMOVI', '1110', '0', 'vmov.i8 %d, #%I', 'B')
IM('VMOVI', '1111', '0', 'vmov.f32 %d, #%I')
IM('VMOVI', '1110', '1', 'vmov.i64 %d, #%I')
IM('VMVNI', '0cc0', '1', 'vmvn.i32 %d, #%I')
IM('VMVNI', '10c0', '1', 'vmvn.i16 %d, #%I', 'H')
IM('VMVNI', '110c', '1', 'vmvn.i32 %d, #%I')


def SHI(op, hi, lo, fmt):
    R(op, 'SH', f'{hi} 1 0ii iiii|ddd {lo}', fmt)


SHI('VSHR', '111u 1111', '00000 0101mmm0', 'vshr.%u%z %d, %m, #%x')
SHI('VRSHR', '111u 1111', '00010 0101mmm0', 'vrshr.%u%z %d, %m, #%x')
SHI('VSRI', '1111 1111', '00100 0101mmm0', 'vsri.%z %d, %m, #%x')
SHI('VSHLI', '1110 1111', '00101 0101mmm0', 'vshl.i%z %d, %m, #%X')
SHI('VSLI', '1111 1111', '00101 0101mmm0', 'vsli.%z %d, %m, #%X')
SHI('VQSHLU', '1111 1111', '00110 0101mmm0', 'vqshlu.s%z %d, %m, #%X')
SHI('VQSHLI', '111u 1111', '00111 0101mmm0', 'vqshl.%u%z %d, %m, #%X')
R('VCVTFX', '', '111u 1111 1 01i iiii|ddd 011so 0101mmm0', 'vcvt.%V %d, %m, #%c')


# ---- 111x 1110 1: long, narrow, and by lane ----
def NA(op, hi, lo, fmt):
    R(op, 'SN', f'{hi} 1 00i iiii|ddd t {lo}', fmt)


NA('VSHRN', '1110 1110', '1111 1100mmm1', 'vshrn%T.i%y %d, %m, #%x')
NA('VRSHRN', '1111 1110', '1111 1100mmm1', 'vrshrn%T.i%y %d, %m, #%x')
NA('VQSHRN', '111u 1110', '1111 0100mmm0', 'vqshrn%T.%u%y %d, %m, #%x')
NA('VQRSHRN', '111u 1110', '1111 0100mmm1', 'vqrshrn%T.%u%y %d, %m, #%x')
NA('VQSHRUN', '1110 1110', '1111 1100mmm0', 'vqshrun%T.s%y %d, %m, #%x')
NA('VQRSHRUN', '1111 1110', '1111 1100mmm0', 'vqrshrun%T.s%y %d, %m, #%x')
R('VSHLLI', 'SL', '111u 1110 1 01i iiii|ddd t 1111 0100mmm0', '%h')
R('VSHLC', 'W', '1110 1110 1 01i iiii|ddd 0 1111 1100rrrr', 'vshlc %d, %r, #%S')
R('VDUP', 'B', '1110 1110 1b10 ddd0|tttt 1011 00e1 ----', 'vdup.%B %n, %t')

# ---- 111x 1110 0 .. 11: the size in bit 28 or in 19:18 ----
R('VADC', 'W', '1110 1110 0011 nnn0|ddd i 1111 0000mmm0', 'vadc%i.i32 %d, %n, %m')
R('VSBC', 'W', '1111 1110 0011 nnn0|ddd i 1111 0000mmm0', 'vsbc%i.i32 %d, %n, %m')
R('VQDMULL', '', '111s 1110 0011 nnn0|ddd t 1111 0000mmm1',
  'vqdmull%T.s%z %d, %n, %m')
R('VQDMULL', 'SC', '111s 1110 0011 nnn0|ddd t 1111 0110rrrr',
  'vqdmull%T.s%z %d, %n, %r')
R('VCMUL', '', '111s 1110 0011 nnn0|ddd r 1110 0000mmmr',
  'vcmul.f%z %d, %n, %m, #%E')
R('VADDF', 'SC', '111f 1110 0011 nnn0|ddd 0 1111 0100rrrr', 'vadd.f%z %d, %n, %r')
R('VSUBF', 'SC', '111f 1110 0011 nnn0|ddd 1 1111 0100rrrr', 'vsub.f%z %d, %n, %r')
R('VMULLP', 'P', '111p 1110 0011 nnn1|ddd t 1110 0000mmm0',
  'vmull%T.p%z %d, %n, %m')
R('VFMAR', 'SC', '111f 1110 0011 nnn1|ddd 0 1110 0100rrrr', 'vfma.f%z %d, %n, %r')
R('VFMASR', 'SC', '111f 1110 0011 nnn1|ddd 1 1110 0100rrrr',
  'vfmas.f%z %d, %n, %r')
R('VMULF', 'SC', '111f 1110 0011 nnn1|ddd 0 1110 0110rrrr', 'vmul.f%z %d, %n, %r')


def W2(op, fl, hi, sel, lo, fmt):
    R(op, fl, f'{hi} 0011 zz{sel}|ddd {lo}', fmt)


R('VCVTSH', 'H', '1110 1110 0011 1111|ddd t 1110 0000mmm1', 'vcvt%T.f16.f32 %d, %m')
R('VCVTHS', 'H', '1111 1110 0011 1111|ddd t 1110 0000mmm1', 'vcvt%T.f32.f16 %d, %m')
W2('VSHLLT', 'N3 N2', '111u 1110', '01', 't 1110 0000mmm1',
   'vshll%T.%w%z %d, %m, #%z')
W2('VMOVN', 'N3 N2', '1111 1110', '01', 't 1110 1000mmm1', 'vmovn%T.i%y %d, %m')
W2('VQMOVUN', 'N3 N2', '1110 1110', '01', 't 1110 1000mmm1',
   'vqmovun%T.s%y %d, %m')
W2('VQMOVN', 'N3 N2', '111u 1110', '11', 't 1110 0000mmm1',
   'vqmovn%T.%u%y %d, %m')
R('VMAXNMA', '', '111f 1110 0011 1111|ddd 0 1110 1000mmm1', 'vmaxnma.f%z %d, %m')
R('VMINNMA', '', '111f 1110 0011 1111|ddd 1 1110 1000mmm1', 'vminnma.f%z %d, %m')
W2('VMAXA', 'N3', '111- 1110', '11', '0 1110 1000mmm1', 'vmaxa.s%z %d, %m')
W2('VMINA', 'N3', '111- 1110', '11', '1 1110 1000mmm1', 'vmina.s%z %d, %m')
W2('VSHLR', 'N3 SC', '111u 1110', '01', '1 1110 0110rrrr', 'vshl.%u%z %d, %r')
W2('VRSHLR', 'N3 SC', '111u 1110', '11', '1 1110 0110rrrr', 'vrshl.%u%z %d, %r')
W2('VQSHLR', 'N3 SC', '111u 1110', '01', '1 1110 1110rrrr', 'vqshl.%u%z %d, %r')
W2('VQRSHLR', 'N3 SC', '111u 1110', '11', '1 1110 1110rrrr',
   'vqrshl.%u%z %d, %r')


# ---- 111x 1110 0 zz: the size in 21:20 ----
def M3(op, hi, n0, lo, fmt, fl='N3'):
    R(op, fl, f'{hi} 0zz nnn{n0}|ddd {lo}', fmt)


M3('VCADD', '1111 1110 0', '0', 'r 1111 0000mmm0', 'vcadd.i%z %d, %n, %m, #%b')
M3('VHCADD', '1110 1110 0', '0', 'r 1111 0000mmm0', 'vhcadd.s%z %d, %n, %m, #%b')
M3('VQDMLADH', '1110 1110 0', '0', 'x 1110 0000mmm0',
   'vqdmladh%Y.s%z %d, %n, %m')
M3('VQRDMLADH', '1110 1110 0', '0', 'x 1110 0000mmm1',
   'vqrdmladh%Y.s%z %d, %n, %m')
M3('VQDMLSDH', '1111 1110 0', '0', 'x 1110 0000mmm0',
   'vqdmlsdh%Y.s%z %d, %n, %m')
M3('VQRDMLSDH', '1111 1110 0', '0', 'x 1110 0000mmm1',
   'vqrdmlsdh%Y.s%z %d, %n, %m')
M3('VMULL', '111u 1110 0', '1', 't 1110 0000mmm0', 'vmull%T.%u%z %d, %n, %m')
M3('VMULH', '111u 1110 0', '1', '0 1110 0000mmm1', 'vmulh.%u%z %d, %n, %m')
M3('VRMULH', '111u 1110 0', '1', '1 1110 0000mmm1', 'vrmulh.%u%z %d, %n, %m')
SC = 'N3 SC'
M3('VADD', '1110 1110 0', '1', '0 1111 0100rrrr', 'vadd.i%z %d, %n, %r', SC)
M3('VSUB', '1110 1110 0', '1', '1 1111 0100rrrr', 'vsub.i%z %d, %n, %r', SC)
M3('VHADD', '111u 1110 0', '0', '0 1111 0100rrrr', 'vhadd.%u%z %d, %n, %r', SC)
M3('VHSUB', '111u 1110 0', '0', '1 1111 0100rrrr', 'vhsub.%u%z %d, %n, %r', SC)
M3('VQADD', '111u 1110 0', '0', '0 1111 0110rrrr', 'vqadd.%u%z %d, %n, %r', SC)
M3('VQSUB', '111u 1110 0', '0', '1 1111 0110rrrr', 'vqsub.%u%z %d, %n, %r', SC)
M3('VBRSR', '1111 1110 0', '1', '1 1110 0110rrrr', 'vbrsr.%z %d, %n, %r', SC)
M3('VMUL', '1110 1110 0', '1', '1 1110 0110rrrr', 'vmul.i%z %d, %n, %r', SC)
M3('VQDMULH', '1110 1110 0', '1', '0 1110 0110rrrr', 'vqdmulh.s%z %d, %n, %r', SC)
M3('VQRDMULH', '1111 1110 0', '1', '0 1110 0110rrrr', 'vqrdmulh.s%z %d, %n, %r',
   SC)
M3('VMLA', '111u 1110 0', '1', '0 1110 0100rrrr', 'vmla.%u%z %d, %n, %r', SC)
M3('VMLAS', '111u 1110 0', '1', '1 1110 0100rrrr', 'vmlas.%u%z %d, %n, %r', SC)
M3('VQDMLAH', '111- 1110 0', '0', '0 1110 0110rrrr', 'vqdmlah.s%z %d, %n, %r', SC)
M3('VQRDMLAH', '111- 1110 0', '0', '0 1110 0100rrrr', 'vqrdmlah.s%z %d, %n, %r',
   SC)
M3('VQDMLASH', '111- 1110 0', '0', '1 1110 0110rrrr', 'vqdmlash.s%z %d, %n, %r',
   SC)
M3('VQRDMLASH', '111- 1110 0', '0', '1 1110 0100rrrr',
   'vqrdmlash.s%z %d, %n, %r', SC)

# ---- comparisons and predicates ----
R('VPNOT', 'B', '1111 1110 0011 ---1|000-1111 -1-0 1101', 'vpnot')
R('VPST', 'B', '1111 1110 0m11 ---1|mmm-1111 -1-0 1101', 'vpst%M')
R('VPSEL', 'B', '1111 1110 0011 nnn1|ddd 0 1111 0000mmm1', 'vpsel %d, %n, %m')


def VC(lo, ty, last, fl):
    R('VCMP', fl, f'1111 1110 0kzz nnn1|kkk {lo}', f'%W.{ty}%z %K, %n, %{last}')


VC('0 1111 c000mmm0', 'i', 'm', 'N3')
VC('0 1111 c000mmm1', 'u', 'm', 'N3')
VC('1 1111 c000mmmc', 's', 'm', 'N3')
VC('0 1111 c100rrrr', 'i', 'r', 'N3 SC')
VC('0 1111 c110rrrr', 'u', 'r', 'N3 SC')
VC('1 1111 c1c0rrrr', 's', 'r', 'N3 SC')
R('VCMPF', '', '111f 1110 0k11 nnn1|kkk 1 1111 c000mmmc', '%W.f%z %K, %n, %m')
R('VCMPF', '', '111f 1110 0k11 nnn1|kkk 0 1111 c000mmm0', '%W.f%z %K, %n, %m')
R('VCMPF', 'SC RD', '111f 1110 0k11 nnn1|kkk c 1111 c1c0rrrr',
  '%W.f%z %K, %n, %r')
R('VCTP', 'RN', '1111 0000 00zz nnnn|1110 1----------1', 'vctp.%z %N')

# ---- into general registers ----
R('VADDV', 'N3 RA', '111u 1110 1111 zz01|ddd-1111 00a0mmm0', 'vaddv%Z.%u%z %D, %m')
R('VADDLV', 'W', '111u 1110 1hhh +-01|ddd-1111 00a0mmm0',
  'vaddlv%Z.%u32 %D, %g, %m')
R('VABAV', 'N3 RA', '111u 1110 10zz nnn0|dddd 1111 0000mmm1', 'vabav.%u%z %t, %n, %m')


def RV(op, fl, hi, lo, fmt):
    R(op, fl, f'{hi}|dddd 1111 {lo}000mmm0', fmt)


RV('VMAXNMV', 'RA', '111f 1110 1110 1110', '0', 'vmaxnmv.f%z %t, %m')
RV('VMAXNMAV', 'RA', '111f 1110 1110 1100', '0', 'vmaxnmav.f%z %t, %m')
RV('VMINNMV', 'RA', '111f 1110 1110 1110', '1', 'vminnmv.f%z %t, %m')
RV('VMINNMAV', 'RA', '111f 1110 1110 1100', '1', 'vminnmav.f%z %t, %m')
RV('VMAXV', 'N3 RA', '111u 1110 1110 zz10', '0', 'vmaxv.%u%z %t, %m')
RV('VMAXAV', 'N3 RA', '111- 1110 1110 zz00', '0', 'vmaxav.s%z %t, %m')
RV('VMINV', 'N3 RA', '111u 1110 1110 zz10', '1', 'vminv.%u%z %t, %m')
RV('VMINAV', 'N3 RA', '111- 1110 1110 zz00', '1', 'vminav.s%z %t, %m')
# Accumulating across: the exchanged form has no unsigned one (UX).
R('VMLADAV', 'UX RA', '111u 1110 1111 nnns|ddd x 1110 00a0mmm0',
  'vmladav%Z%Y.%u%z %D, %n, %m')
R('VMLADAV', 'UX B RA', '111u 1110 1111 nnn0|ddd x 1111 00a0mmm0',
  'vmladav%Z%Y.%u%z %D, %n, %m')
R('VMLADAV', 'RA', '1110 1110 1111 nnns|ddd x 1110 00a0mmm1',
  'vmlsdav%Z%Y.s%z %D, %n, %m')
R('VMLADAV', 'B RA', '1111 1110 1111 nnn0|ddd x 1110 00a0mmm1',
  'vmlsdav%Z%Y.s%z %D, %n, %m')
R('VMLALDAV', 'UX', '111u 1110 1hhh nnns|ddd x 1110 00a0mmm0',
  'vmlaldav%Z%Y.%u%z %D, %g, %n, %m')
R('VRMLALDAVH', 'UX W', '111u 1110 1hhh nnn0|ddd x 1111 00a0mmm0',
  'vrmlaldavh%Z%Y.%u%z %D, %g, %n, %m')
R('VMLALDAV', '', '1110 1110 1hhh nnns|ddd x 1110 00a0mmm1',
  'vmlsldav%Z%Y.s%z %D, %g, %n, %m')
R('VRMLALDAVH', 'W', '1111 1110 1hhh nnn0|ddd x 1110 00a0mmm1',
  'vrmlsldavh%Z%Y.s%z %D, %g, %n, %m')
R('VMOVGQ', 'LN', '1110 1110 0oo0 nnnh|tttt 1011 0oo1 ----', 'vmov.%e %L, %t')
R('VMOVQG', 'LN', '1110 1110 uoo1 nnnh|tttt 1011 0oo1 ----', 'vmov.%e %t, %L')
R('VMOVRR', 'W', '1110 1100 0000 tttt|ddd 0 1111 ---irrrr', 'vmov %r, %N, %P')
R('VMOVQQ', 'W', '1110 1100 0001 tttt|ddd 0 1111 ---irrrr', 'vmov %P, %r, %N')
for op, k in (('VIDUP', '0'), ('VDDUP', '1')):
    n = op.lower()
    R(op, 'N3', f'1110 1110 0 0zz nnn1|ddd {k} 1111 i110 111i',
      f'{n}.u%z %d, %f, #%j')
    R(op, 'N3', f'1110 1110 0 0zz nnn1|ddd {k} 1111 i110 rrri',
      f'{n[:2]}w{n[2:]}.u%z %d, %f, %k, #%j')

# ---- memory: interleaved, then contiguous, then gather and scatter ----
for l, n in (('1', 'VLD'), ('0', 'VST')):
    R(n + '2', 'N3', f'1111 1100 10w{l} nnnn|ddd 1111 zz-p ----0',
      n.lower() + '2%p.%z %l')
    R(n + '4', 'N3', f'1111 1100 10w{l} nnnn|ddd 1111 zzpp ----1',
      n.lower() + '4%p.%z %l')
for l, n, u, s in (('1', 'VLDR', '111u', '%v'), ('0', 'VSTR', '111-', '')):
    m = n.lower()
    # Widening from, narrowing to, bytes (WB) and halfwords (WH).
    R(n + 'X', 'WB N0 N3 PW', f'{u} 110p a0w{l} 0nnn|ddd 0 111 zz iiiiiii',
      f'{m}b.{s}%z %d, %o')
    R(n + 'X', 'WH N0 N1 N3 PW', f'{u} 110p a0w{l} 1nnn|ddd 0 111 zz iiiiiii',
      f'{m}h.{s}%z %d, %o')
    for k, z, c in (('00', 'B', 'b'), ('01', 'H', 'h'), ('10', 'W', 'w')):
        R(n + 'C', f'{z} PW', f'1110 110p a0w{l} nnnn|ddd 1 111 {k} iiiiiii',
          f'{m}{c}.{"u" if l == "1" else ""}%z %d, %O')
    # An offset in every lane, shifted by the width moved where o is set.
    sg = 'SG' if l == '1' else ''
    R(n + 'G', f'WB N3 {sg}', f'{u} 1100 100{l} nnnn|ddd 0 111 zz 000mmmo',
      f'{m}b.{s}%z %d, %G')
    R(n + 'G', f'WH N0 N3 {sg}', f'{u} 1100 100{l} nnnn|ddd 0 111 zz 001mmmo',
      f'{m}h.{s}%z %d, %G')
    R(n + 'G', f'WW N0 N1 N3 {sg}', f'{u} 1100 100{l} nnnn|ddd 0 111 zz 100mmmo',
      f'{m}w.{s}%z %d, %G')
    R(n + 'D', f'{sg}', f'{u} 1100 100{l} nnnn|ddd 0 111 11 101mmmo',
      f'{m}d.{s}64 %d, %G')
    R(n + 'VW', 'W', f'1111 1101 a0w{l} mmm-|ddd 1 111 0 0 iiiiiii',
      f'{m}w.{"u" if l == "1" else ""}32 %d, %H')
    R(n + 'VD', 'W', f'1111 1101 a0w{l} mmm-|ddd 1 111 1 0 iiiiiii',
      f'{m}d.{"u" if l == "1" else ""}64 %d, %H')

SIZES = ['B', 'H', 'W', 'Z20', 'Z18', 'Z7', 'F20', 'F28', 'S20', 'S28', 'S16',
         'S9', 'P', 'SH', 'SN', 'SL']
FLAGS = ['N0', 'N1', 'N2', 'N3', 'SC', 'UX', 'RD', 'RN', 'LN', 'PW', 'SG',
         'WB', 'WH', 'WW', 'RA']
# Where a row's format has a general register that sp and pc may not be:
# M, D and N the word's 3:0, 15:12 and 19:16; K and G the odd numbers of
# 3:1 and 22:20; B a base, which sp may be unless it is written back.
CORE = {'r': 'M', 't': 'D', 'N': 'N', 'k': 'K', 'g': 'G', 'l': 'B', 'O': 'B'}
CORES = ['0', 'M', 'D', 'N', 'MN', 'K', 'G', 'B']


class Row:
    """An encoding: its mask and value, its fields by letter, its size."""

    def __init__(self, op, flags, pat, fmt):
        bits = pat.replace(' ', '').replace('|', '')
        assert len(bits) == 32, (op, pat, len(bits))
        self.op, self.fmt, self.pat = op, fmt, pat
        self.mask = self.value = self.should = self.ones = 0
        self.fields = {}
        for i, ch in enumerate(bits):
            b = 31 - i
            if ch in '01':
                self.mask |= 1 << b
                self.value |= int(ch) << b
            elif ch in '-+':
                self.should |= 1 << b
                self.ones |= int(ch == '+') << b
            else:
                self.fields.setdefault(ch, []).append(b)
        self.flags = [f for f in flags if f in FLAGS]
        size = [f for f in flags if f in SIZES]
        assert len(size) + len(self.flags) == len(flags), (op, flags)
        if 'z' in self.fields:
            size.append(f'Z{self.fields["z"][1]}')
        for ch in 'fs':
            if ch in self.fields:
                size.append(f'{ch.upper()}{self.fields[ch][0]}')
        assert len(size) <= 1, (op, size)
        self.size = size[0] if size else 'W'
        assert self.size in SIZES, (op, self.size)
        core = {CORE[c] for c in re.findall('%([rtNgklO])', fmt)
                if op not in ('VCMP', 'VCMPF')}  # whose pc is a zero
        self.core = ''.join(sorted(core)) or '0'
        assert self.core in CORES, (op, self.core)

    def lane(self, w):
        """log2 of the lane's bytes, or None where the size is reserved."""
        b = lambda n: w >> n & 1
        s = self.size
        if s in 'BHW':
            return 'BHW'.index(s)
        if s[0] == 'Z':
            z = w >> int(s[1:]) & 3
            return None if f'N{z}' in self.flags else z
        if s[0] == 'F':
            return 1 if b(int(s[1:])) else 2
        if s in ('S20', 'S28', 'S16', 'S9'):
            return 2 if b(int(s[1:])) else 1
        if s == 'P':
            return b(28)
        i = w >> 16
        if s == 'SH':
            return 2 if i & 32 else 1 if i & 16 else 0 if i & 8 else None
        # SN: the narrow lane; SL: the narrow lane again
        return 1 if i & 16 else 0 if i & 8 else None

    def matches(self, w):
        if w & self.mask != self.value or self.lane(w) is None:
            return False
        f = self.flags
        if 'RD' in f and w & 15 == 13:
            return False
        if 'RN' in f and w >> 16 & 15 == 15:
            return False
        if 'PW' in f and not (w >> 24 & 1 or w >> 21 & 1):
            return False
        if 'UX' in f and w >> 28 & 1 and w >> 12 & 1:
            return False
        if 'LN' in f and not (w >> 22 & 1) and w >> 5 & 3 == 2:
            return False
        if 'LN' in f and self.op == 'VMOVQG' and w >> 23 & 1 and \
                not (w >> 22 & 1) and w >> 5 & 3 == 0:
            return False
        # A load that widens nothing has no signed form.
        if 'SG' in f and not (w >> 28 & 1):
            if self.op.endswith('D') or 'WW' in f or \
                    self.lane(w) == (1 if 'WH' in f else 0):
                return False
        if self.op == 'VCVTFX' and not w >> 9 & 1 and not w >> 20 & 1:
            return False
        if self.op == 'VDUP' and w >> 22 & 1 and w >> 5 & 1:
            return False
        return True

    def random(self, rnd, should=False):
        """A word of this encoding; `should`: its should-be bits at random."""
        while True:
            w = self.value | (rnd.getrandbits(32) & ~self.mask & 0xFFFFFFFF)
            if not should:
                w = w & ~self.should | self.ones
            if self.matches(w):
                return w


TABLE = [Row(*r) for r in ROWS]


def decode(w):
    for r in TABLE:
        if r.matches(w):
            return r
    return None


# Which rows a word can be, by five of its bits: those that split the table
# best, asked of 1,600 words of its own and 1,600 of the scalar unit's, which
# none of it is -- 8 rows to look at and 3, for 71 and 198.
KEY = (4, 6, 8, 10, 23)


def buckets():
    """For each value of KEY's bits, the rows that allow it, in order."""
    care = sum(1 << b for b in KEY)
    out = []
    for k in range(1 << len(KEY)):
        want = sum((k >> i & 1) << b for i, b in enumerate(KEY))
        out.append([i for i, r in enumerate(TABLE)
                    if not (r.value ^ want) & r.mask & care])
    return out


# What a host with the same unit runs as it is (EMU_IR_NATIVE_V): whatever has
# vectors and at most the general register of the low four bits to name, and of
# its operations what the format does not say -- whether it reads Qd as well, and
# whether it asks FPSCR anything. test_mve_native asks the interpreter both.
READS_QD = set('''VMLA VMLAS VFMA VFMS VFMAR VFMASR VCMLA VSRI VSLI VSHLR VRSHLR
    VQSHLR VQRSHLR VQDMLAH VQRDMLAH VQDMLASH VQRDMLASH VQDMLADH VQRDMLADH VQDMLSDH
    VQRDMLSDH VMAXA VMINA VMAXNMA VMINNMA VORRI VBICI VCVTSH VSHRN VRSHRN VQSHRUN
    VQRSHRUN VQSHRN VQRSHRN VMOVN VQMOVUN VQMOVN'''.split())
NOT_NATIVE = set('otDgNLMSOGHlfkjPRet')


def native():
    """For each operation in order, EMU_IR_NATIVE_V's bits for it, and 2 for one
    that has any; a general register in Qm's place is the row's to say."""
    out, seen = [], {}
    for r in TABLE:
        f = r.fmt
        at = {f[i + 1] for i in range(len(f) - 1) if f[i] == '%'}
        v = 0
        rda = 'RA' in r.flags
        if not at & NOT_NATIVE and 'd' in at or 'K' in at or rda:
            v = 2 | ('n' in at) * 4 | bool(at & set('mr')) * 8 | \
                (r.op in READS_QD) * 16 | ('K' in at) * 128 | \
                rda * 0x90 | (r.op == 'VPSEL')
            if r.op.startswith(('VQ', 'VCVT')) or r.op in ('VADC', 'VSBC') or \
                    '.f' in f and r.op not in ('VABSF', 'VNEGF', 'VMOVI'):
                v |= 64
        if r.op == 'VSHLLI':
            v = 2 | 8
        if r.op == 'VDUP':
            v = 2 | 0xB0
        if r.op not in seen:
            out.append(r.op)
            seen[r.op] = v
        elif seen[r.op] != v:
            raise SystemExit(f'{r.op}: two rows, two shapes')
    return [seen[o] for o in out]


def numbers(vals):
    """Rows of C initialisers, within 79 columns."""
    out, line = [], '   '
    for v in vals:
        if len(line) + len(f' {v},') > 79:
            out.append(line)
            line = '   '
        line += f' {v},'
    return out + [line]


def generate():
    ops = []
    for r in TABLE:
        if r.op not in ops:
            ops.append(r.op)
    out = ['/* SPDX-License-Identifier: Apache-2.0 */',
           '/* Written by scripts/mve-table.py: edit that, not this. */', '',
           '#ifdef MVE_OP']
    out += [f'MVE_OP({o})' for o in ops]
    out += ['#endif', '', '#ifdef MVE_ROW']
    for r in TABLE:
        fl = ' | '.join('F_' + f for f in r.flags) or '0'
        out.append(f'MVE_ROW(0x{r.mask:08X}u, 0x{r.value:08X}u, {r.op}, '
                   f'SZ_{r.size}, CORE_{r.core}, {fl},\n        "{r.fmt}")')
    out += ['#endif', '', '#ifdef MVE_KEYS',
            '/* The rows a word may be are k_rows[k_order[i]] for i from',
            ' * k_first[MVE_KEY(w)] up to the next one\'s. */',
            '#define MVE_KEY(w) \\',
            '    (' + ' | \\\n     '.join(
                f'((w) >> {b - i} & {1 << i}u)' for i, b in enumerate(KEY))
            + ')']
    b = buckets()
    first = [sum(len(x) for x in b[:i]) for i in range(len(b) + 1)]
    out += [f'static const uint16_t k_first[{len(first)}] = {{'] + \
        numbers(first) + ['};']
    order = [i for x in b for i in x]
    out += [f'static const uint8_t k_order[{len(order)}] = {{'] + \
        numbers(order) + ['};']
    out += ['#endif', '', '#ifdef MVE_NATIVE',
            '/* EMU_IR_NATIVE_V\'s aux of an operation, and 2 where there is one. */',
            'static const uint8_t k_native[MVE_NOPS] = {'] + \
        numbers(native()) + ['};']
    out += ['#endif', '']
    return '\n'.join(out)


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    path = os.path.join(here, '..', 'src', 'frontend', 'armv7m',
                        'armv81m_mve.inc')
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--check', action='store_true',
                    help='say whether the committed file is this one')
    ap.add_argument('--words', type=int, metavar='N',
                    help='print N random words of every row, for a test')
    ap.add_argument('--seed', type=int, default=1)
    a = ap.parse_args()
    if a.words:
        rnd = random.Random(a.seed)
        for r in TABLE:
            for _ in range(a.words):
                w = r.random(rnd)
                if decode(w) is r:
                    print(f'{w:08x} {r.op}')
        return 0
    text = generate()
    if a.check:
        with open(path, encoding='ascii') as f:
            if f.read() != text:
                print('armv81m_mve.inc is not what mve-table.py writes')
                return 1
        # A word's bucket finds the row the whole table would.
        rnd = random.Random(a.seed)
        b = buckets()
        words = [r.random(rnd) for r in TABLE for _ in range(50)]
        words += [0xEC000000 | rnd.getrandbits(28) for _ in range(20000)]
        for w in words:
            k = sum((w >> bit & 1) << i for i, bit in enumerate(KEY))
            got = next((TABLE[i] for i in b[k] if TABLE[i].matches(w)), None)
            if got is not decode(w):
                print(f'{w:08x}: the bucket finds another row')
                return 1
        print(f'mve-table: {len(TABLE)} encodings, '
              f'{len({r.op for r in TABLE})} operations')
        return 0
    with open(path, 'w', encoding='ascii') as f:
        f.write(text)
    return 0


if __name__ == '__main__':
    sys.exit(main())
