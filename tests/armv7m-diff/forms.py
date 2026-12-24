#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""forms.py - the choices the manual leaves to the core, asked one by one.

rawgen.py finds a should-be bit or an UNPREDICTABLE pair of registers by
chance; this writes every one down. Each line of FORMS is an instruction
as a 32-bit word, the mask of its should-be bits, where its register
fields are, and the register to point at memory. For each it prints, for
`run.py --suite raw --enc-file`:

  the instruction itself
  each should-be bit the other way, and all of them
  sp and pc in each register field, the base's excepted
  the same register in each pair of fields

    forms.py [NAME...] > encodings       (--stops: the ones left out)
    run.py --suite raw --board rp2350 --count 0 --enc-file encodings ...

A Cortex-M7 refuses nearly all of them (UNDEFINSTR) and a Cortex-M33 runs
nearly all of them, which is why there are two lists of answers.
"""

import sys

N, T, D, M = 16, 12, 8, 0       # the usual places of Rn, Rt, Rd and Rm

# name, encoding, should-be bits, register fields, base register or None
FORMS = [
    # Exclusives. The bare STREX fails: there is no reservation.
    ("ldrex", 0xE8512F02, 0x00000F00, {"t": T}, 1),
    ("strex", 0xE8412300, 0, {"t": T, "d": D}, 1),
    ("ldrexb", 0xE8D12F4F, 0x00000F0F, {"t": T}, 1),
    ("ldrexh", 0xE8D12F5F, 0x00000F0F, {"t": T}, 1),
    ("strexb", 0xE8C12F43, 0x00000F00, {"t": T, "d": M}, 1),
    ("strexh", 0xE8C12F53, 0x00000F00, {"t": T, "d": M}, 1),
    ("lda", 0xE8D12FAF, 0x00000F0F, {"t": T}, 1),
    ("ldab", 0xE8D12F8F, 0x00000F0F, {"t": T}, 1),
    ("ldah", 0xE8D12F9F, 0x00000F0F, {"t": T}, 1),
    ("ldaex", 0xE8D12FEF, 0x00000F0F, {"t": T}, 1),
    ("ldaexb", 0xE8D12FCF, 0x00000F0F, {"t": T}, 1),
    ("ldaexh", 0xE8D12FDF, 0x00000F0F, {"t": T}, 1),
    ("stl", 0xE8C12FAF, 0x00000F0F, {"t": T}, 1),
    ("stlb", 0xE8C12F8F, 0x00000F0F, {"t": T}, 1),
    ("stlh", 0xE8C12F9F, 0x00000F0F, {"t": T}, 1),
    ("stlex", 0xE8C12FE3, 0x00000F00, {"t": T, "d": M}, 1),
    ("stlexb", 0xE8C12FC3, 0x00000F00, {"t": T, "d": M}, 1),
    ("stlexh", 0xE8C12FD3, 0x00000F00, {"t": T, "d": M}, 1),
    ("tt", 0xE841F200, 0x0000003F, {"d": D}, 1),
    ("ttt", 0xE841F240, 0x0000003F, {"d": D}, 1),
    # Two words, and the base among them.
    ("ldrd", 0xE9D12302, 0, {"t": T, "u": D}, 1),
    ("strd", 0xE9C12302, 0, {"t": T, "u": D}, 1),
    ("ldrd-pre", 0xE9F12302, 0, {"t": T, "u": D}, 1),
    ("strd-pre", 0xE9E12302, 0, {"t": T, "u": D}, 1),
    ("ldrd-post", 0xE8F12302, 0, {"t": T, "u": D}, 1),
    ("strd-post", 0xE8E12302, 0, {"t": T, "u": D}, 1),
    # One, with writeback: `n == t` is the pair.
    ("ldr-pre", 0xF8512F04, 0, {"t": T}, 1),
    ("ldr-post", 0xF8512B04, 0, {"t": T}, 1),
    ("ldrb-pre", 0xF8112F04, 0, {"t": T}, 1),
    ("ldrb-post", 0xF8112B04, 0, {"t": T}, 1),
    ("ldrh-pre", 0xF8312F04, 0, {"t": T}, 1),
    ("ldrh-post", 0xF8312B04, 0, {"t": T}, 1),
    ("ldrsb-pre", 0xF9112F04, 0, {"t": T}, 1),
    ("ldrsh-post", 0xF9312B04, 0, {"t": T}, 1),
    ("str-pre", 0xF8412F04, 0, {"t": T}, 1),
    ("str-post", 0xF8412B04, 0, {"t": T}, 1),
    ("strb-pre", 0xF8012F04, 0, {"t": T}, 1),
    ("strh-post", 0xF8212B04, 0, {"t": T}, 1),
    # The unprivileged ones, and the hole where P and W are both clear.
    ("ldrt", 0xF8512E04, 0, {"t": T}, 1),
    ("strt", 0xF8412E04, 0, {"t": T}, 1),
    ("ldr-p0w0", 0xF8512A04, 0, {}, 1),
    ("str-p0w0", 0xF8412A04, 0, {}, 1),
    ("ldr-reg-bit6", 0xF8512040, 0, {}, 1),
    # Lists: bits 13 and 15 of a store's should be zero, and the base in
    # its own list, lowest and not.
    ("ldm", 0xE891000C, 1 << 13, {}, 1),
    ("ldm-wb-base-low", 0xE8B1000E, 0, {}, 1),
    ("ldm-wb-base-mid", 0xE8B1000D, 0x00000002, {}, 1),
    ("ldmdb-wb-base", 0xE931000E, 0, {}, 1),
    ("stm", 0xE881000C, (1 << 13) | (1 << 15), {}, 1),
    ("stm-wb-base-low", 0xE8A1000E, 0, {}, 1),
    ("stm-wb-base-mid", 0xE8A1000D, 0x00000002, {}, 1),
    ("stmdb-wb-base", 0xE921000E, 0, {}, 1),
    ("stmdb-wb-base-mid", 0xE921000D, 0x00000002, {}, 1),
    ("ldm-empty", 0xE8B10000, 0, {}, 1),
    ("stm-empty", 0xE8A10000, 0, {}, 1),
    ("ldm-one", 0xE8B10004, 0, {}, 1),
    # The branch tables' registers; their should-be bits are SEQUENCES'.
    ("tbb", 0xE8D1F000, 0, {"m": M}, 1),
    ("tbh", 0xE8D1F010, 0, {"m": M}, 1),
    # Registers only.
    ("sdiv", 0xFB92F1F3, 0x0000F000, {"n": N, "d": D, "m": M}, None),
    ("udiv", 0xFBB2F1F3, 0x0000F000, {"n": N, "d": D, "m": M}, None),
    ("sdiv-op2", 0xFB92F1F3, 0x000000F0, {}, None),
    ("mul", 0xFB02F103, 0, {"n": N, "d": D, "m": M}, None),
    ("smull", 0xFB821203, 0, {"n": N, "l": T, "h": D, "m": M}, None),
    ("smlal", 0xFBC21203, 0, {"n": N, "l": T, "h": D, "m": M}, None),
    ("sbfx", 0xF3421107, 0x04000020, {"n": N, "d": D}, None),
    ("ubfx", 0xF3C21107, 0x04000020, {"n": N, "d": D}, None),
    ("bfi", 0xF362110B, 0x04000020, {"n": N, "d": D}, None),
    ("bfc", 0xF36F110B, 0x04000020, {"d": D}, None),
    ("ssat", 0xF3021107, 0x04000020, {"n": N, "d": D}, None),
    ("usat", 0xF3821107, 0x04000020, {"n": N, "d": D}, None),
    ("ssat16", 0xF3220107, 0x04000030, {"n": N, "d": D}, None),
    ("usat16", 0xF3A20107, 0x04000030, {"n": N, "d": D}, None),
    ("ssat16-lsb", 0xF3220107, 0x000070C0, {}, None),
    ("add-reg", 0xEB020103, 0x00008000, {"n": N, "d": D, "m": M}, None),
    ("orr-reg", 0xEA420103, 0x00008000, {"n": N, "d": D, "m": M}, None),
    ("mov-reg", 0xEA4F0103, 0x00008000, {"d": D, "m": M}, None),
    ("pkhbt", 0xEAC20103, 0x00008000, {"n": N, "d": D, "m": M}, None),
    ("pkh-ts", 0xEAC20103, 0x00100010, {}, None),
    ("lsl-reg", 0xFA02F103, 0, {"n": N, "d": D, "m": M}, None),
    ("sxtb", 0xFA4FF183, 0x00000040, {"d": D, "m": M}, None),
    ("uxtah", 0xFA12F183, 0x00000040, {"n": N, "d": D, "m": M}, None),
    ("clz", 0xFAB2F182, 0x000F0000, {"d": D, "n": N}, None),
    ("rev", 0xFA92F182, 0x000F0000, {"d": D, "n": N}, None),
    ("rbit", 0xFA92F1A2, 0x000F0000, {"d": D, "n": N}, None),
    ("qadd", 0xFA82F183, 0, {"n": N, "d": D, "m": M}, None),
    ("sel", 0xFAA2F183, 0, {"n": N, "d": D, "m": M}, None),
    ("uadd8", 0xFA82F143, 0, {"n": N, "d": D, "m": M}, None),
    ("movw", 0xF2401123, 0, {"d": D}, None),
    # The system registers: a read and a write of each kind.
    ("mrs-apsr", 0xF3EF8200, 0x001F3000, {"d": D}, None),
    ("mrs-control", 0xF3EF8214, 0x001F3000, {"d": D}, None),
    ("msr-apsr", 0xF3828800, 0x00103300, {"n": N}, None),
    ("msr-apsr-g", 0xF3828400, 0x00103300, {"n": N}, None),
    ("msr-apsr-0", 0xF3828000, 0, {}, None),
    ("msr-none", 0xF38288AA, 0x00103300, {"n": N}, None),
    # Barriers, and the hints that do nothing (WFE, WFI and SEV do).
    ("dsb", 0xF3BF8F4F, 0x000F2F00, {}, None),
    ("dmb", 0xF3BF8F5F, 0x000F2F00, {}, None),
    ("isb", 0xF3BF8F6F, 0x000F2F00, {}, None),
    ("clrex", 0xF3BF8F2F, 0x000F2F0F, {}, None),
    ("barrier-op", 0xF3BF8F4F, 0x000000F0, {}, None),
    ("nop", 0xF3AF8000, 0x000F2800, {}, None),
    ("hint-6f", 0xF3AF806F, 0x000F2800, {}, None),
    ("hint-op1", 0xF3AF8000, 0x00000700, {}, None),
    # Between the core and the FP unit.
    ("vmov-sr", 0xEE001A90, 0x0000006F, {"t": T}, None),
    ("vmov-rs", 0xEE101A90, 0x0000006F, {"t": T}, None),
    ("vmov-dr", 0xEE001B10, 0x0000000F, {"t": T}, None),
    ("vmov-dr-op", 0xEE001B10, 0x00400060, {}, None),
    ("vmov-rd", 0xEE101B10, 0x0000000F, {"t": T}, None),
    ("vmov-rrd", 0xEC532B11, 0, {"t": T, "u": N}, None),
    ("vmov-drr", 0xEC432B11, 0, {"t": T, "u": N}, None),
    ("vmov-rrss", 0xEC532A11, 0, {"t": T, "u": N}, None),
    ("vmov-rrss-s31", 0xEC532A3F, 0, {}, None),
    ("vmov-rr-op", 0xEC532A11, 0x000000C0, {}, None),
    ("vmrs", 0xEEF11A10, 0x000000EF, {"t": T}, None),
    ("vmsr", 0xEEE11A10, 0x000000EF, {}, None),
    ("vmrs-reg", 0xEEF11A10, 0x000F0000, {}, None),
    ("vmov-imm", 0xEEB00A08, 0x000000A0, {}, None),
    ("vcmp-zero", 0xEEB50A40, 0x0000002F, {}, None),
    # Lists of FP registers: none, an odd number of words, past the end.
    ("vldm-s", 0xEC910A04, 0, {}, 1),
    ("vldm-none", 0xEC910A00, 0, {}, 1),
    ("vldm-d-odd", 0xEC910B05, 0, {}, 1),
    ("vldm-d-one", 0xEC910B01, 0, {}, 1),
    ("vldm-past-s", 0xECD1EA08, 0, {}, 1),
    ("vldm-past-d", 0xEC91EB08, 0, {}, 1),
    ("vldm-d16", 0xECD10B04, 0, {}, 1),
    ("vldmdb-s", 0xED310A04, 0, {}, 1),
    ("vstm-none", 0xEC810A00, 0, {}, 1),
    ("vstm-d-odd", 0xEC810B05, 0, {}, 1),
    ("vstm-past-s", 0xECC1EA08, 0, {}, 1),
    ("vstm-past-d", 0xEC81EB08, 0, {}, 1),
    ("vldr-d", 0xED910B02, 0, {}, 1),
    ("vldr-d16", 0xEDD10B02, 0, {}, 1),
]

# A bitfield is a relation of two immediates: past bit 31, and ending
# before it starts.
for _lsb in (0, 1, 15, 16, 24, 30, 31):
    for _w in (0, 1, 15, 16, 30, 31):
        _imm = ((_lsb >> 2) << 12) | ((_lsb & 3) << 6) | _w
        for _n, _op in (("sbfx", 0xF3420100), ("ubfx", 0xF3C20100),
                        ("bfi", 0xF3620100), ("bfc", 0xF36F0100)):
            FORMS.append(("%s-%d-%d" % (_n, _lsb, _w), _op | _imm, 0, {},
                          None))

# Every value of the barriers' op field; CLREX, DSB, DMB and ISB are four.
for _op in range(16):
    FORMS.append(("barrier-%x" % _op, 0xF3BF8F0F | _op << 4, 0, {}, None))

# FP lists past the last register, by how far. An odd count of words is
# FSTMX and FLDMX, which an M33 runs up to d31 of the sixteen it has.
for _load in (0, 1):
    for _vd, _d, _ns in ((0, 0, (32, 33, 48, 64, 65, 96, 128, 160, 255)),
                         (0, 1, (31, 32, 33, 63, 64, 95, 96)),
                         (14, 0, (4, 5, 36, 37, 68))):
        for _c in _ns:
            FORMS.append(("%s-s%d-%d" % ("vldm" if _load else "vstm",
                                         _vd * 2 + _d, _c),
                          0xEC810A00 | _load << 20 | _d << 22 | _vd << 12 |
                          _c, 0, {}, 1))
    for _vd, _d, _ns in ((0, 0, (16, 17, 24, 32, 33, 48, 64, 127)),
                         (8, 0, (8, 9, 16, 23, 24, 25, 32, 40, 56)),
                         (14, 0, (2, 3, 17, 18, 19, 34)),
                         (0, 1, (1, 15, 16, 17, 32))):
        for _c in _ns:
            FORMS.append(("%s-d%d-%d" % ("vldm" if _load else "vstm",
                                         _d * 16 + _vd, _c),
                          0xEC810B00 | _load << 20 | _d << 22 | _vd << 12 |
                          _c * 2, 0, {}, 1))
            FORMS.append(("%sx-d%d-%d" % ("fldm" if _load else "fstm",
                                          _d * 16 + _vd, _c),
                          0xEC810B01 | _load << 20 | _d << 22 | _vd << 12 |
                          _c * 2, 0, {}, 1))

# No register at all, from one there is not.
for _c in (0, 1, 2):
    for _op in (0xECD10B00, 0xECC10B00, 0xEC910B00, 0xEC810B00, 0xED7C0B00):
        FORMS.append(("vlist-d16-%x-%d" % (_op >> 16 & 0xFF, _c), _op | _c, 0,
                      {}, 1 if _op != 0xED7C0B00 else 12))

# pc for the base, which each encoding either has another meaning for or
# leaves open; and the two ways out in one list.
FORMS += [
    ("ldrex-pc", 0xE85F2F02, 0, {}, None),
    ("strex-pc", 0xE84F2300, 0, {}, None),
    ("ldrexb-pc", 0xE8DF2F4F, 0, {}, None),
    ("lda-pc", 0xE8DF2FAF, 0, {}, None),
    ("stl-pc", 0xE8CF2FAF, 0, {}, None),
    ("tt-pc", 0xE84FF200, 0, {}, None),
    ("ldrd-pc-pre", 0xE9FF2302, 0, {}, None),
    ("ldrd-pc-post", 0xE8FF2302, 0, {}, None),
    ("strd-pc", 0xE9CF2302, 0, {}, None),
    ("str-pc", 0xF84F2004, 0, {}, None),
    ("ldm-pc", 0xE89F000C, 0, {}, None),
    ("stm-pc", 0xE88F000C, 0, {}, None),
    ("vldm-pc", 0xEC9F0A04, 0, {}, None),
    ("vldm-pc-wb", 0xECBF0A04, 0, {}, None),
    ("vstm-pc", 0xEC8F0A04, 0, {}, None),
    ("vstr-pc", 0xED8F0A02, 0, {}, None),
    ("ldm-lr-and-pc", 0xE891C004, 0, {}, 1),
    ("ldm-sp-wb-sp", 0xE8B12004, 0, {}, 1),
    # sp for the base and the data at once.
    ("str-pre-sp-sp", 0xF84DDD04, 0, {}, None),
    ("str-post-sp-sp", 0xF84DDB04, 0, {}, None),
    ("strb-pre-sp-sp", 0xF80DDD04, 0, {}, None),
    ("strd-pre-sp-sp", 0xE96DD204, 0, {}, None),
    ("ldr-pre-sp-sp", 0xF85DDF04, 0, {}, None),
    ("ldr-post-sp-sp", 0xF85DDB04, 0, {}, None),
    ("ldrb-post-sp-sp", 0xF81DDB04, 0, {}, None),
]

# The 16-bit encodings with nothing in them, as a word whose first halfword
# is zero: empty lists, CMP T2 of two low registers and of pc, CPS and the
# rest of 0xB600-0xB8FF. BKPT, HLT, BX and the branches are left out: a
# probe answers the first two and the others go where they go.
HALFWORDS = (
    [(0xB400, None), (0xBC00, None)] +
    [(_b | _n << 8, _n) for _n in range(8) for _b in (0xC000, 0xC800)] +
    [(_h, None) for _h in (0x4500, 0x4501, 0x4508, 0x453F)] +
    [(_h, None) for _h in range(0x4578, 0x4600)
     if _h & 7 == 7 or _h & 0x78 == 0x78] +
    [(_h, None) for _h in range(0xB600, 0xB900)
     if not 0xB660 <= _h < 0xB680 or _h & 7 == 0] +
    [(0xBF00 | _h << 4, None) for _h in range(5, 16)])

# What a sequence shows and one instruction cannot: a store-exclusive that
# succeeds, with its status over the data or the base; and two hints as
# 16-bit words.
SEQUENCES = [
    # What was stored, less the base after it: 0 if the updated one.
    ("str-pre-stored", "nf841+1f04+680a+1a52", 1),
    ("str-post-stored", "nf841+1b04+f851+2c04+1a52", 1),
    ("strd-pre-stored", "ne9e1+1302+680a+1a52", 1),
    ("strd-pre-stored-2", "ne9e1+3102+684a+1a52", 1),
    ("strd-post-stored", "ne8e1+1302+f851+2c08+1a52", 1),
    ("stm-low-stored", "ne8a1+000e+f851+4c0c+1a64", 1),
    ("stm-mid-stored", "ne8a1+000f+f851+4c0c+1a64", 1),
    ("stmdb-low-stored", "ne921+000e+680c+1a64", 1),
    ("stmdb-mid-stored", "ne921+000f+684c+1a64", 1),
    ("stm16-low-stored", "nc10e+f851+4c0c+1a64", 1),
    ("stm16-mid-stored", "nc10f+f851+4c0c+1a64", 1),
    # FSTMX of more doubles than there are: the words for d16 and d31, and
    # the base after an odd count of words, up and down.
    ("fstmx-past", "nec81+8b31+f8d1+2040+f8d1+3044+f8d1+40b8+f8d1+50bc", 1),
    ("fstmx-past-0", "nec81+0b41+f8d1+2080+f8d1+3084+f8d1+40f8+f8d1+50fc", 1),
    ("fstmx-wb", "neca1+0b05+bf00", 1),
    ("fstmdbx-wb", "ned21+0b05+bf00", 1),
    ("fldmx-wb", "necb1+0b05+bf00", 1),
    ("fldmdbx-wb", "ned31+0b05+bf00", 1),
    ("fstmx-past-wb", "neca1+eb07+bf00", 1),
    # BASEPRI, written with each mask, read back and put back to 0.
    ("msr-basepri-0", "nf382+8011+f3ef+8311+2400+f384+8811", 1),
    ("msr-basepri-4", "nf382+8411+f3ef+8311+2400+f384+8811", 1),
    ("msr-basepri-8", "nf382+8811+f3ef+8311+2400+f384+8811", 1),
    ("msr-basepri-c", "nf382+8c11+f3ef+8311+2400+f384+8811", 1),
    ("strex-ok", "ne851+4f00+e841+2300", 1),
    ("strex-ok-d-is-t", "ne851+4f00+e841+2200", 1),
    ("strex-ok-d-is-n", "ne851+4f00+e841+2100", 1),
    ("strexb-ok-d-is-t", "ne8d1+4f4f+e8c1+2f42", 1),
    ("strexh-ok-d-is-n", "ne8d1+4f5f+e8c1+2f51", 1),
    ("stlex-ok-d-is-t", "ne8d1+4fef+e8c1+2fe2", 1),
    ("stlex-ok-d-is-n", "ne8d1+4fef+e8c1+2fe1", 1),
    ("ldaex-strex", "ne8d1+4fef+e841+2300", 1),
    ("ldrex-stlexb", "ne851+4f00+e8c1+2fc3", 1),
    ("ldrexb-strex", "ne8d1+4f4f+e841+2300", 1),
    ("ldrex-clrex-strex", "ne851+4f00+f3bf+8f2f+e841+2300", 1),
    # sp for the base and the data: sp to r2, room, the access, sp to r1,
    # sp back -- and what was stored to r3.
    ("str-pre-sp-sp-kept", "n466a+f84d+dd04+4669+4695+f852+3c04", 4),
    ("str-post-sp-sp-kept", "n466a+b082+f84d+db04+4669+4695+f852+3c08", 4),
    ("ldr-pre-sp-sp-kept", "n466a+b082+9201+f85d+df04+4669+4695", 4),
    ("ldr-post-sp-sp-kept", "n466a+b082+9200+f85d+db04+4669+4695", 4),
]


# What has no answer to keep: a stack pointer from random memory or moved
# for good, which the harness does not come back from (`run.py --resume`
# says at which case the board went quiet), and a pc from random memory or
# a random table entry, which is somewhere else in the board's image than
# in the emulator's. Asked apart from the rest; SEQUENCES has sp's.
STOPS = {0xF851DF04, 0xF851DB04, 0xEA4F0D03, 0xF85DDB04, 0xF85DDF04,
         0xF84DDD04, 0xF84DDB04, 0xF851FF04, 0xF851FB04,
         0xE8D1F000, 0xE8D1F010, 0xE891C004}

# The branch tables' should-be bits, with a table of ones and an index of
# 0: the `movs r4, #17` after it is what a taken branch steps over.
for _name, _tab, _op in (("tbb", "f04f+3301", 0xF002), ("tbh", "f04f+1301",
                                                        0xF012)):
    for _x in [0] + [1 << _b for _b in range(8, 16)] + [0xFF00]:
        SEQUENCES.append(("%s-x%04x" % (_name, _x),
                          "n%s+600b+2200+e8d1+%04x+2411+bf00" %
                          (_tab, _op ^ _x), 1))


def variants(enc, sb, regs, base):
    out = [enc]
    bits = [1 << b for b in range(32) if sb >> b & 1]
    out += [enc ^ b for b in bits]
    if len(bits) > 1:
        out.append(enc ^ sb)

    def put(e, at, r):
        return (e & ~(15 << at)) | (r << at)

    for at in regs.values():
        out += [put(enc, at, 13), put(enc, at, 15)]
    names = sorted(regs)
    for i, a in enumerate(names):
        for b in names[i + 1:]:
            out.append(put(enc, regs[a], enc >> regs[b] & 15))
        if base is not None:
            out.append(put(enc, regs[a], base))
    return out


def main():
    want = set(sys.argv[1:])
    stops = "--stops" in want
    want.discard("--stops")
    seen = set()
    for name, enc, sb, regs, base in FORMS:
        if want and name not in want:
            continue
        for e in variants(enc, sb, regs, base):
            if e not in seen and (e in STOPS) == stops:
                seen.add(e)
                print("%08x%s" % (e, "" if base is None else ":r%d" % base))
    if stops:
        return
    if not want or "halfwords" in want:
        for hw, base in HALFWORDS:
            print("n%04x%s" % (hw, "" if base is None else ":r%d" % base))
    for name, seq, base in SEQUENCES:
        if not want or name in want:
            print("%s:r%d" % (seq, base))


if __name__ == "__main__":
    main()
