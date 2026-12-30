#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""in-it.py - etm8.h's words for "what may not be in an IT block": some of each row of the
vector table, by mvegen.py, and the scalars that the manual keeps out of one.

  in-it.py > in-it.inc

ARM leaves all of them UNPREDICTABLE there; a part refuses some, and does so where the
condition does not hold too, which is how they are asked: none is made."""
import os
import random
import subprocess
import tempfile

import mvegen

BOTH = """vsel{ge,eq,gt,vs}.f32 s0, s1, s2
{vmaxnm,vminnm}.f32 s0, s1, s2
vrint{a,n,p,m,z,x,r}.f32 s0, s1
vcvt{a,n,p,m}.{s32,u32}.f32 s0, s1
{vcvtb,vcvtt}.f32.f16 s0, s1
{vcvtb,vcvtt}.f16.f32 s0, s1
vadd.f32 s0, s1, s2
vfma.f32 s0, s1, s2
vmov.f32 s0, #1.0
vmov r0, s0
vlldm r0
vlstm r0
sg
csdb
tt r0, r1"""
V81 = """{vadd,vsub,vmul,vnmul,vdiv,vmla,vmls,vnmla,vnmls,vfma,vfms,vfnma,vfnms}.f16 s0, s1, s2
{vabs,vneg,vsqrt,vcmp,vcmpe}.f16 s0, s1
vcmp.f16 s0, #0.0
vmov.f16 s0, #1.0
vmov.f16 s0, r0
vmov.f16 r0, s0
vsel{ge,eq,gt,vs}.f16 s0, s1, s2
{vmaxnm,vminnm}.f16 s0, s1, s2
vrint{a,n,p,m,z,x,r}.f16 s0, s1
vcvt{a,n,p,m}.{s32,u32}.f16 s0, s1
{vcvt,vcvtr}.{s32,u32}.f16 s0, s1
vcvt.f16.{s32,u32} s0, s1
vcvt.f16.{s32,u32} s0, s0, #4
vcvt.{s32,u32}.f16 s0, s0, #4
{vins,vmovx}.f16 s0, s1
{vldr,vstr}.16 s0, [r0]
vsel{ge,eq,gt,vs}.f64 d0, d1, d2
{vmaxnm,vminnm}.f64 d0, d1, d2
vrint{a,n,p,m,z,x,r}.f64 d0, d1
vcvt{a,n,p,m}.{s32,u32}.f64 s0, d1
vadd.f64 d0, d1, d2
{csel,csinc,csinv,csneg} r0, r1, r2, eq
vctp.{8,16,32,64} r0
clrm {{r0, r1}}
vscclrm {{s0, vpr}}
{asrl,lsll,lsrl,sqshll,srshrl,uqshll,urshrl} r0, r1, #3
{asrl,lsll} r0, r1, r2
{sqshl,srshr,uqshl,urshr} r0, #3
{sqrshr,uqrshl} r0, r1
dls lr, r1
dlstp.32 lr, r1
.inst.w 0xf041c001
.inst.w 0xf021c001
.inst.w 0xf00fc003
.inst.w 0xf01fc003
.inst.w 0xf0c0e001
.inst.w 0xf0e1e001
lctp
{vmsr} p0, r0
{vmrs} r0, vpr"""


def every(line):
    """What the braces stand for; "{{" is one that is the assembler's."""
    i = line.replace("{{", "\0\0").find("{")
    if i < 0:
        return [line.replace("{{", "{").replace("}}", "}")]
    j = line.index("}", i)
    return [x for a in line[i + 1:j].split(",")
            for x in every(line[:i] + a + line[j + 1:])]


def words(arch, text):
    lines = [x for l in text.splitlines() for x in every(l)]
    with tempfile.TemporaryDirectory() as d:
        s, o, b = (os.path.join(d, n) for n in ("a.s", "a.o", "a.bin"))
        with open(s, "w") as f:
            f.write(".syntax unified\n.thumb\n" +
                    "".join("\t%s\n\t.balign 4\n" % l for l in lines))
        subprocess.check_call(["arm-none-eabi-as", "-march=" + arch, s, "-o", o])
        subprocess.check_call(["arm-none-eabi-objcopy", "-O", "binary", o, b])
        with open(b, "rb") as f:
            data = f.read()
    assert len(data) == 4 * len(lines), (len(data), len(lines))
    return [((data[i + 1] << 8 | data[i]) << 16 | data[i + 3] << 8 | data[i + 2], l)
            for l, i in zip(lines, range(0, len(data), 4))]


def main():
    rng = random.Random(1)
    print("/* Made by in-it.py. */")
    for w, l in words("armv8-m.main+fp", BOTH):
        print("0x%08Xu, /* %s */" % (w, l))
    print("#ifdef DIFF_V81M")
    for w, l in words("armv8.1-m.main+mve.fp+fp.dp", V81):
        print("0x%08Xu, /* %s */" % (w, l))
    for row in mvegen.mve.TABLE:
        some = {mvegen.word(rng, row) for _ in range(3)} - {None}
        for w in sorted(some):
            print("0x%08Xu, /* %s */" % (w, row.op))
    print("#endif")


main()
