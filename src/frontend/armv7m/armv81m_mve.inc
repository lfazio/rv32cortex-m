/* SPDX-License-Identifier: Apache-2.0 */
/* Written by scripts/mve-table.py: edit that, not this. */

#ifdef MVE_OP
MVE_OP(VADD)
MVE_OP(VSUB)
MVE_OP(VMUL)
MVE_OP(VQDMULH)
MVE_OP(VQRDMULH)
MVE_OP(VHADD)
MVE_OP(VRHADD)
MVE_OP(VHSUB)
MVE_OP(VQADD)
MVE_OP(VQSUB)
MVE_OP(VMAX)
MVE_OP(VMIN)
MVE_OP(VABD)
MVE_OP(VSHLV)
MVE_OP(VRSHLV)
MVE_OP(VQSHLV)
MVE_OP(VQRSHLV)
MVE_OP(VAND)
MVE_OP(VBIC)
MVE_OP(VORR)
MVE_OP(VORN)
MVE_OP(VEOR)
MVE_OP(VADDF)
MVE_OP(VSUBF)
MVE_OP(VMULF)
MVE_OP(VABDF)
MVE_OP(VFMA)
MVE_OP(VFMS)
MVE_OP(VMAXNM)
MVE_OP(VMINNM)
MVE_OP(VCADDF)
MVE_OP(VCMLA)
MVE_OP(VREV64)
MVE_OP(VREV32)
MVE_OP(VREV16)
MVE_OP(VCLS)
MVE_OP(VCLZ)
MVE_OP(VMVN)
MVE_OP(VQABS)
MVE_OP(VQNEG)
MVE_OP(VABS)
MVE_OP(VNEG)
MVE_OP(VABSF)
MVE_OP(VNEGF)
MVE_OP(VRINT)
MVE_OP(VCVTI)
MVE_OP(VCVTD)
MVE_OP(VORRI)
MVE_OP(VBICI)
MVE_OP(VMOVI)
MVE_OP(VMVNI)
MVE_OP(VSHR)
MVE_OP(VRSHR)
MVE_OP(VSRI)
MVE_OP(VSHLI)
MVE_OP(VSLI)
MVE_OP(VQSHLU)
MVE_OP(VQSHLI)
MVE_OP(VCVTFX)
MVE_OP(VSHRN)
MVE_OP(VRSHRN)
MVE_OP(VQSHRN)
MVE_OP(VQRSHRN)
MVE_OP(VQSHRUN)
MVE_OP(VQRSHRUN)
MVE_OP(VSHLLI)
MVE_OP(VSHLC)
MVE_OP(VDUP)
MVE_OP(VADC)
MVE_OP(VSBC)
MVE_OP(VQDMULL)
MVE_OP(VCMUL)
MVE_OP(VMULLP)
MVE_OP(VFMAR)
MVE_OP(VFMASR)
MVE_OP(VCVTSH)
MVE_OP(VCVTHS)
MVE_OP(VSHLLT)
MVE_OP(VMOVN)
MVE_OP(VQMOVUN)
MVE_OP(VQMOVN)
MVE_OP(VMAXNMA)
MVE_OP(VMINNMA)
MVE_OP(VMAXA)
MVE_OP(VMINA)
MVE_OP(VSHLR)
MVE_OP(VRSHLR)
MVE_OP(VQSHLR)
MVE_OP(VQRSHLR)
MVE_OP(VCADD)
MVE_OP(VHCADD)
MVE_OP(VQDMLADH)
MVE_OP(VQRDMLADH)
MVE_OP(VQDMLSDH)
MVE_OP(VQRDMLSDH)
MVE_OP(VMULL)
MVE_OP(VMULH)
MVE_OP(VRMULH)
MVE_OP(VBRSR)
MVE_OP(VMLA)
MVE_OP(VMLAS)
MVE_OP(VQDMLAH)
MVE_OP(VQRDMLAH)
MVE_OP(VQDMLASH)
MVE_OP(VQRDMLASH)
MVE_OP(VPNOT)
MVE_OP(VPST)
MVE_OP(VPSEL)
MVE_OP(VCMP)
MVE_OP(VCMPF)
MVE_OP(VCTP)
MVE_OP(VADDV)
MVE_OP(VADDLV)
MVE_OP(VABAV)
MVE_OP(VMAXNMV)
MVE_OP(VMAXNMAV)
MVE_OP(VMINNMV)
MVE_OP(VMINNMAV)
MVE_OP(VMAXV)
MVE_OP(VMAXAV)
MVE_OP(VMINV)
MVE_OP(VMINAV)
MVE_OP(VMLADAV)
MVE_OP(VMLALDAV)
MVE_OP(VRMLALDAVH)
MVE_OP(VMOVGQ)
MVE_OP(VMOVQG)
MVE_OP(VMOVRR)
MVE_OP(VMOVQQ)
MVE_OP(VIDUP)
MVE_OP(VDDUP)
MVE_OP(VLD2)
MVE_OP(VLD4)
MVE_OP(VST2)
MVE_OP(VST4)
MVE_OP(VLDRX)
MVE_OP(VLDRC)
MVE_OP(VLDRG)
MVE_OP(VLDRD)
MVE_OP(VLDRVW)
MVE_OP(VLDRVD)
MVE_OP(VSTRX)
MVE_OP(VSTRC)
MVE_OP(VSTRG)
MVE_OP(VSTRD)
MVE_OP(VSTRVW)
MVE_OP(VSTRVD)
#endif

#ifdef MVE_ROW
MVE_ROW(0xFFC11FF1u, 0xEF000840u, VADD, SZ_Z20, CORE_0, F_N3,
        "vadd.i%z %d, %n, %m")
MVE_ROW(0xFFC11FF1u, 0xFF000840u, VSUB, SZ_Z20, CORE_0, F_N3,
        "vsub.i%z %d, %n, %m")
MVE_ROW(0xFFC11FF1u, 0xEF000950u, VMUL, SZ_Z20, CORE_0, F_N3,
        "vmul.i%z %d, %n, %m")
MVE_ROW(0xFFC11FF1u, 0xEF000B40u, VQDMULH, SZ_Z20, CORE_0, F_N3,
        "vqdmulh.s%z %d, %n, %m")
MVE_ROW(0xFFC11FF1u, 0xFF000B40u, VQRDMULH, SZ_Z20, CORE_0, F_N3,
        "vqrdmulh.s%z %d, %n, %m")
MVE_ROW(0xEFC11FF1u, 0xEF000040u, VHADD, SZ_Z20, CORE_0, F_N3,
        "vhadd.%u%z %d, %n, %m")
MVE_ROW(0xEFC11FF1u, 0xEF000140u, VRHADD, SZ_Z20, CORE_0, F_N3,
        "vrhadd.%u%z %d, %n, %m")
MVE_ROW(0xEFC11FF1u, 0xEF000240u, VHSUB, SZ_Z20, CORE_0, F_N3,
        "vhsub.%u%z %d, %n, %m")
MVE_ROW(0xEFC11FF1u, 0xEF000050u, VQADD, SZ_Z20, CORE_0, F_N3,
        "vqadd.%u%z %d, %n, %m")
MVE_ROW(0xEFC11FF1u, 0xEF000250u, VQSUB, SZ_Z20, CORE_0, F_N3,
        "vqsub.%u%z %d, %n, %m")
MVE_ROW(0xEFC11FF1u, 0xEF000640u, VMAX, SZ_Z20, CORE_0, F_N3,
        "vmax.%u%z %d, %n, %m")
MVE_ROW(0xEFC11FF1u, 0xEF000650u, VMIN, SZ_Z20, CORE_0, F_N3,
        "vmin.%u%z %d, %n, %m")
MVE_ROW(0xEFC11FF1u, 0xEF000740u, VABD, SZ_Z20, CORE_0, F_N3,
        "vabd.%u%z %d, %n, %m")
MVE_ROW(0xEFC11FF1u, 0xEF000440u, VSHLV, SZ_Z20, CORE_0, F_N3,
        "vshl.%u%z %d, %m, %n")
MVE_ROW(0xEFC11FF1u, 0xEF000540u, VRSHLV, SZ_Z20, CORE_0, F_N3,
        "vrshl.%u%z %d, %m, %n")
MVE_ROW(0xEFC11FF1u, 0xEF000450u, VQSHLV, SZ_Z20, CORE_0, F_N3,
        "vqshl.%u%z %d, %m, %n")
MVE_ROW(0xEFC11FF1u, 0xEF000550u, VQRSHLV, SZ_Z20, CORE_0, F_N3,
        "vqrshl.%u%z %d, %m, %n")
MVE_ROW(0xFFF11FF1u, 0xEF000150u, VAND, SZ_B, CORE_0, 0,
        "vand %d, %n, %m")
MVE_ROW(0xFFF11FF1u, 0xEF100150u, VBIC, SZ_B, CORE_0, 0,
        "vbic %d, %n, %m")
MVE_ROW(0xFFF11FF1u, 0xEF200150u, VORR, SZ_B, CORE_0, 0,
        "vorr %d, %n, %m")
MVE_ROW(0xFFF11FF1u, 0xEF300150u, VORN, SZ_B, CORE_0, 0,
        "vorn %d, %n, %m")
MVE_ROW(0xFFF11FF1u, 0xFF000150u, VEOR, SZ_B, CORE_0, 0,
        "veor %d, %n, %m")
MVE_ROW(0xFFE11FF1u, 0xEF000D40u, VADDF, SZ_F20, CORE_0, 0,
        "vadd.f%z %d, %n, %m")
MVE_ROW(0xFFE11FF1u, 0xEF200D40u, VSUBF, SZ_F20, CORE_0, 0,
        "vsub.f%z %d, %n, %m")
MVE_ROW(0xFFE11FF1u, 0xFF000D50u, VMULF, SZ_F20, CORE_0, 0,
        "vmul.f%z %d, %n, %m")
MVE_ROW(0xFFE11FF1u, 0xFF200D40u, VABDF, SZ_F20, CORE_0, 0,
        "vabd.f%z %d, %n, %m")
MVE_ROW(0xFFE11FF1u, 0xEF000C50u, VFMA, SZ_F20, CORE_0, 0,
        "vfma.f%z %d, %n, %m")
MVE_ROW(0xFFE11FF1u, 0xEF200C50u, VFMS, SZ_F20, CORE_0, 0,
        "vfms.f%z %d, %n, %m")
MVE_ROW(0xFFE11FF1u, 0xFF000F50u, VMAXNM, SZ_F20, CORE_0, 0,
        "vmaxnm.f%z %d, %n, %m")
MVE_ROW(0xFFE11FF1u, 0xFF200F50u, VMINNM, SZ_F20, CORE_0, 0,
        "vminnm.f%z %d, %n, %m")
MVE_ROW(0xFEE11FF1u, 0xFC800840u, VCADDF, SZ_S20, CORE_0, 0,
        "vcadd.f%z %d, %n, %m, #%a")
MVE_ROW(0xFE611FF1u, 0xFC200840u, VCMLA, SZ_S20, CORE_0, 0,
        "vcmla.f%z %d, %n, %m, #%A")
MVE_ROW(0xFFF31FF1u, 0xFFB00040u, VREV64, SZ_Z18, CORE_0, F_N3,
        "vrev64.%z %d, %m")
MVE_ROW(0xFFF31FF1u, 0xFFB000C0u, VREV32, SZ_Z18, CORE_0, F_N2 | F_N3,
        "vrev32.%z %d, %m")
MVE_ROW(0xFFF31FF1u, 0xFFB00140u, VREV16, SZ_Z18, CORE_0, F_N1 | F_N2 | F_N3,
        "vrev16.%z %d, %m")
MVE_ROW(0xFFF31FF1u, 0xFFB00440u, VCLS, SZ_Z18, CORE_0, F_N3,
        "vcls.s%z %d, %m")
MVE_ROW(0xFFF31FF1u, 0xFFB004C0u, VCLZ, SZ_Z18, CORE_0, F_N3,
        "vclz.i%z %d, %m")
MVE_ROW(0xFFFF1FF1u, 0xFFB005C0u, VMVN, SZ_B, CORE_0, 0,
        "vmvn %d, %m")
MVE_ROW(0xFFF31FF1u, 0xFFB00740u, VQABS, SZ_Z18, CORE_0, F_N3,
        "vqabs.s%z %d, %m")
MVE_ROW(0xFFF31FF1u, 0xFFB007C0u, VQNEG, SZ_Z18, CORE_0, F_N3,
        "vqneg.s%z %d, %m")
MVE_ROW(0xFFF31FF1u, 0xFFB10340u, VABS, SZ_Z18, CORE_0, F_N3,
        "vabs.s%z %d, %m")
MVE_ROW(0xFFF31FF1u, 0xFFB103C0u, VNEG, SZ_Z18, CORE_0, F_N3,
        "vneg.s%z %d, %m")
MVE_ROW(0xFFF31FF1u, 0xFFB10740u, VABSF, SZ_Z18, CORE_0, F_N3 | F_N0,
        "vabs.f%z %d, %m")
MVE_ROW(0xFFF31FF1u, 0xFFB107C0u, VNEGF, SZ_Z18, CORE_0, F_N3 | F_N0,
        "vneg.f%z %d, %m")
MVE_ROW(0xFFF31FF1u, 0xFFB20440u, VRINT, SZ_Z18, CORE_0, F_N3 | F_N0,
        "vrintn.f%z %d, %m")
MVE_ROW(0xFFF31FF1u, 0xFFB204C0u, VRINT, SZ_Z18, CORE_0, F_N3 | F_N0,
        "vrintx.f%z %d, %m")
MVE_ROW(0xFFF31FF1u, 0xFFB20540u, VRINT, SZ_Z18, CORE_0, F_N3 | F_N0,
        "vrinta.f%z %d, %m")
MVE_ROW(0xFFF31FF1u, 0xFFB205C0u, VRINT, SZ_Z18, CORE_0, F_N3 | F_N0,
        "vrintz.f%z %d, %m")
MVE_ROW(0xFFF31FF1u, 0xFFB206C0u, VRINT, SZ_Z18, CORE_0, F_N3 | F_N0,
        "vrintm.f%z %d, %m")
MVE_ROW(0xFFF31FF1u, 0xFFB207C0u, VRINT, SZ_Z18, CORE_0, F_N3 | F_N0,
        "vrintp.f%z %d, %m")
MVE_ROW(0xFFF31E71u, 0xFFB30640u, VCVTI, SZ_Z18, CORE_0, F_N3 | F_N0,
        "vcvt.%q %d, %m")
MVE_ROW(0xFFF31C71u, 0xFFB30040u, VCVTD, SZ_Z18, CORE_0, F_N3 | F_N0,
        "vcvt%Q.f%z %d, %m")
MVE_ROW(0xEFF819F0u, 0xEF800150u, VORRI, SZ_W, CORE_0, 0,
        "vorr.i32 %d, #%I")
MVE_ROW(0xEFF81DF0u, 0xEF800950u, VORRI, SZ_H, CORE_0, 0,
        "vorr.i16 %d, #%I")
MVE_ROW(0xEFF819F0u, 0xEF800170u, VBICI, SZ_W, CORE_0, 0,
        "vbic.i32 %d, #%I")
MVE_ROW(0xEFF81DF0u, 0xEF800970u, VBICI, SZ_H, CORE_0, 0,
        "vbic.i16 %d, #%I")
MVE_ROW(0xEFF819F0u, 0xEF800050u, VMOVI, SZ_W, CORE_0, 0,
        "vmov.i32 %d, #%I")
MVE_ROW(0xEFF81DF0u, 0xEF800850u, VMOVI, SZ_H, CORE_0, 0,
        "vmov.i16 %d, #%I")
MVE_ROW(0xEFF81EF0u, 0xEF800C50u, VMOVI, SZ_W, CORE_0, 0,
        "vmov.i32 %d, #%I")
MVE_ROW(0xEFF81FF0u, 0xEF800E50u, VMOVI, SZ_B, CORE_0, 0,
        "vmov.i8 %d, #%I")
MVE_ROW(0xEFF81FF0u, 0xEF800F50u, VMOVI, SZ_W, CORE_0, 0,
        "vmov.f32 %d, #%I")
MVE_ROW(0xEFF81FF0u, 0xEF800E70u, VMOVI, SZ_W, CORE_0, 0,
        "vmov.i64 %d, #%I")
MVE_ROW(0xEFF819F0u, 0xEF800070u, VMVNI, SZ_W, CORE_0, 0,
        "vmvn.i32 %d, #%I")
MVE_ROW(0xEFF81DF0u, 0xEF800870u, VMVNI, SZ_H, CORE_0, 0,
        "vmvn.i16 %d, #%I")
MVE_ROW(0xEFF81EF0u, 0xEF800C70u, VMVNI, SZ_W, CORE_0, 0,
        "vmvn.i32 %d, #%I")
MVE_ROW(0xEFC01FF1u, 0xEF800050u, VSHR, SZ_SH, CORE_0, 0,
        "vshr.%u%z %d, %m, #%x")
MVE_ROW(0xEFC01FF1u, 0xEF800250u, VRSHR, SZ_SH, CORE_0, 0,
        "vrshr.%u%z %d, %m, #%x")
MVE_ROW(0xFFC01FF1u, 0xFF800450u, VSRI, SZ_SH, CORE_0, 0,
        "vsri.%z %d, %m, #%x")
MVE_ROW(0xFFC01FF1u, 0xEF800550u, VSHLI, SZ_SH, CORE_0, 0,
        "vshl.i%z %d, %m, #%X")
MVE_ROW(0xFFC01FF1u, 0xFF800550u, VSLI, SZ_SH, CORE_0, 0,
        "vsli.%z %d, %m, #%X")
MVE_ROW(0xFFC01FF1u, 0xFF800650u, VQSHLU, SZ_SH, CORE_0, 0,
        "vqshlu.s%z %d, %m, #%X")
MVE_ROW(0xEFC01FF1u, 0xEF800750u, VQSHLI, SZ_SH, CORE_0, 0,
        "vqshl.%u%z %d, %m, #%X")
MVE_ROW(0xEFE01CF1u, 0xEFA00C50u, VCVTFX, SZ_S9, CORE_0, 0,
        "vcvt.%V %d, %m, #%c")
MVE_ROW(0xFFE00FF1u, 0xEE800FC1u, VSHRN, SZ_SN, CORE_0, 0,
        "vshrn%T.i%y %d, %m, #%x")
MVE_ROW(0xFFE00FF1u, 0xFE800FC1u, VRSHRN, SZ_SN, CORE_0, 0,
        "vrshrn%T.i%y %d, %m, #%x")
MVE_ROW(0xEFE00FF1u, 0xEE800F40u, VQSHRN, SZ_SN, CORE_0, 0,
        "vqshrn%T.%u%y %d, %m, #%x")
MVE_ROW(0xEFE00FF1u, 0xEE800F41u, VQRSHRN, SZ_SN, CORE_0, 0,
        "vqrshrn%T.%u%y %d, %m, #%x")
MVE_ROW(0xFFE00FF1u, 0xEE800FC0u, VQSHRUN, SZ_SN, CORE_0, 0,
        "vqshrun%T.s%y %d, %m, #%x")
MVE_ROW(0xFFE00FF1u, 0xFE800FC0u, VQRSHRUN, SZ_SN, CORE_0, 0,
        "vqrshrun%T.s%y %d, %m, #%x")
MVE_ROW(0xEFE00FF1u, 0xEEA00F40u, VSHLLI, SZ_SL, CORE_0, 0,
        "%h")
MVE_ROW(0xFFE01FF0u, 0xEEA00FC0u, VSHLC, SZ_W, CORE_M, 0,
        "vshlc %d, %r, #%S")
MVE_ROW(0xFFB10FD0u, 0xEEA00B10u, VDUP, SZ_B, CORE_D, 0,
        "vdup.%B %n, %t")
MVE_ROW(0xFFF10FF1u, 0xEE300F00u, VADC, SZ_W, CORE_0, 0,
        "vadc%i.i32 %d, %n, %m")
MVE_ROW(0xFFF10FF1u, 0xFE300F00u, VSBC, SZ_W, CORE_0, 0,
        "vsbc%i.i32 %d, %n, %m")
MVE_ROW(0xEFF10FF1u, 0xEE300F01u, VQDMULL, SZ_S28, CORE_0, 0,
        "vqdmull%T.s%z %d, %n, %m")
MVE_ROW(0xEFF10FF0u, 0xEE300F60u, VQDMULL, SZ_S28, CORE_M, F_SC,
        "vqdmull%T.s%z %d, %n, %r")
MVE_ROW(0xEFF10FF0u, 0xEE300E00u, VCMUL, SZ_S28, CORE_0, 0,
        "vcmul.f%z %d, %n, %m, #%E")
MVE_ROW(0xEFF11FF0u, 0xEE300F40u, VADDF, SZ_F28, CORE_M, F_SC,
        "vadd.f%z %d, %n, %r")
MVE_ROW(0xEFF11FF0u, 0xEE301F40u, VSUBF, SZ_F28, CORE_M, F_SC,
        "vsub.f%z %d, %n, %r")
MVE_ROW(0xEFF10FF1u, 0xEE310E00u, VMULLP, SZ_P, CORE_0, 0,
        "vmull%T.p%z %d, %n, %m")
MVE_ROW(0xEFF11FF0u, 0xEE310E40u, VFMAR, SZ_F28, CORE_M, F_SC,
        "vfma.f%z %d, %n, %r")
MVE_ROW(0xEFF11FF0u, 0xEE311E40u, VFMASR, SZ_F28, CORE_M, F_SC,
        "vfmas.f%z %d, %n, %r")
MVE_ROW(0xEFF11FF0u, 0xEE310E60u, VMULF, SZ_F28, CORE_M, F_SC,
        "vmul.f%z %d, %n, %r")
MVE_ROW(0xFFFF0FF1u, 0xEE3F0E01u, VCVTSH, SZ_H, CORE_0, 0,
        "vcvt%T.f16.f32 %d, %m")
MVE_ROW(0xFFFF0FF1u, 0xFE3F0E01u, VCVTHS, SZ_H, CORE_0, 0,
        "vcvt%T.f32.f16 %d, %m")
MVE_ROW(0xEFF30FF1u, 0xEE310E01u, VSHLLT, SZ_Z18, CORE_0, F_N3 | F_N2,
        "vshll%T.%w%z %d, %m, #%z")
MVE_ROW(0xFFF30FF1u, 0xFE310E81u, VMOVN, SZ_Z18, CORE_0, F_N3 | F_N2,
        "vmovn%T.i%y %d, %m")
MVE_ROW(0xFFF30FF1u, 0xEE310E81u, VQMOVUN, SZ_Z18, CORE_0, F_N3 | F_N2,
        "vqmovun%T.s%y %d, %m")
MVE_ROW(0xEFF30FF1u, 0xEE330E01u, VQMOVN, SZ_Z18, CORE_0, F_N3 | F_N2,
        "vqmovn%T.%u%y %d, %m")
MVE_ROW(0xEFFF1FF1u, 0xEE3F0E81u, VMAXNMA, SZ_F28, CORE_0, 0,
        "vmaxnma.f%z %d, %m")
MVE_ROW(0xEFFF1FF1u, 0xEE3F1E81u, VMINNMA, SZ_F28, CORE_0, 0,
        "vminnma.f%z %d, %m")
MVE_ROW(0xEFF31FF1u, 0xEE330E81u, VMAXA, SZ_Z18, CORE_0, F_N3,
        "vmaxa.s%z %d, %m")
MVE_ROW(0xEFF31FF1u, 0xEE331E81u, VMINA, SZ_Z18, CORE_0, F_N3,
        "vmina.s%z %d, %m")
MVE_ROW(0xEFF31FF0u, 0xEE311E60u, VSHLR, SZ_Z18, CORE_M, F_N3 | F_SC,
        "vshl.%u%z %d, %r")
MVE_ROW(0xEFF31FF0u, 0xEE331E60u, VRSHLR, SZ_Z18, CORE_M, F_N3 | F_SC,
        "vrshl.%u%z %d, %r")
MVE_ROW(0xEFF31FF0u, 0xEE311EE0u, VQSHLR, SZ_Z18, CORE_M, F_N3 | F_SC,
        "vqshl.%u%z %d, %r")
MVE_ROW(0xEFF31FF0u, 0xEE331EE0u, VQRSHLR, SZ_Z18, CORE_M, F_N3 | F_SC,
        "vqrshl.%u%z %d, %r")
MVE_ROW(0xFFC10FF1u, 0xFE000F00u, VCADD, SZ_Z20, CORE_0, F_N3,
        "vcadd.i%z %d, %n, %m, #%b")
MVE_ROW(0xFFC10FF1u, 0xEE000F00u, VHCADD, SZ_Z20, CORE_0, F_N3,
        "vhcadd.s%z %d, %n, %m, #%b")
MVE_ROW(0xFFC10FF1u, 0xEE000E00u, VQDMLADH, SZ_Z20, CORE_0, F_N3,
        "vqdmladh%Y.s%z %d, %n, %m")
MVE_ROW(0xFFC10FF1u, 0xEE000E01u, VQRDMLADH, SZ_Z20, CORE_0, F_N3,
        "vqrdmladh%Y.s%z %d, %n, %m")
MVE_ROW(0xFFC10FF1u, 0xFE000E00u, VQDMLSDH, SZ_Z20, CORE_0, F_N3,
        "vqdmlsdh%Y.s%z %d, %n, %m")
MVE_ROW(0xFFC10FF1u, 0xFE000E01u, VQRDMLSDH, SZ_Z20, CORE_0, F_N3,
        "vqrdmlsdh%Y.s%z %d, %n, %m")
MVE_ROW(0xEFC10FF1u, 0xEE010E00u, VMULL, SZ_Z20, CORE_0, F_N3,
        "vmull%T.%u%z %d, %n, %m")
MVE_ROW(0xEFC11FF1u, 0xEE010E01u, VMULH, SZ_Z20, CORE_0, F_N3,
        "vmulh.%u%z %d, %n, %m")
MVE_ROW(0xEFC11FF1u, 0xEE011E01u, VRMULH, SZ_Z20, CORE_0, F_N3,
        "vrmulh.%u%z %d, %n, %m")
MVE_ROW(0xFFC11FF0u, 0xEE010F40u, VADD, SZ_Z20, CORE_M, F_N3 | F_SC,
        "vadd.i%z %d, %n, %r")
MVE_ROW(0xFFC11FF0u, 0xEE011F40u, VSUB, SZ_Z20, CORE_M, F_N3 | F_SC,
        "vsub.i%z %d, %n, %r")
MVE_ROW(0xEFC11FF0u, 0xEE000F40u, VHADD, SZ_Z20, CORE_M, F_N3 | F_SC,
        "vhadd.%u%z %d, %n, %r")
MVE_ROW(0xEFC11FF0u, 0xEE001F40u, VHSUB, SZ_Z20, CORE_M, F_N3 | F_SC,
        "vhsub.%u%z %d, %n, %r")
MVE_ROW(0xEFC11FF0u, 0xEE000F60u, VQADD, SZ_Z20, CORE_M, F_N3 | F_SC,
        "vqadd.%u%z %d, %n, %r")
MVE_ROW(0xEFC11FF0u, 0xEE001F60u, VQSUB, SZ_Z20, CORE_M, F_N3 | F_SC,
        "vqsub.%u%z %d, %n, %r")
MVE_ROW(0xFFC11FF0u, 0xFE011E60u, VBRSR, SZ_Z20, CORE_M, F_N3 | F_SC,
        "vbrsr.%z %d, %n, %r")
MVE_ROW(0xFFC11FF0u, 0xEE011E60u, VMUL, SZ_Z20, CORE_M, F_N3 | F_SC,
        "vmul.i%z %d, %n, %r")
MVE_ROW(0xFFC11FF0u, 0xEE010E60u, VQDMULH, SZ_Z20, CORE_M, F_N3 | F_SC,
        "vqdmulh.s%z %d, %n, %r")
MVE_ROW(0xFFC11FF0u, 0xFE010E60u, VQRDMULH, SZ_Z20, CORE_M, F_N3 | F_SC,
        "vqrdmulh.s%z %d, %n, %r")
MVE_ROW(0xEFC11FF0u, 0xEE010E40u, VMLA, SZ_Z20, CORE_M, F_N3 | F_SC,
        "vmla.%u%z %d, %n, %r")
MVE_ROW(0xEFC11FF0u, 0xEE011E40u, VMLAS, SZ_Z20, CORE_M, F_N3 | F_SC,
        "vmlas.%u%z %d, %n, %r")
MVE_ROW(0xEFC11FF0u, 0xEE000E60u, VQDMLAH, SZ_Z20, CORE_M, F_N3 | F_SC,
        "vqdmlah.s%z %d, %n, %r")
MVE_ROW(0xEFC11FF0u, 0xEE000E40u, VQRDMLAH, SZ_Z20, CORE_M, F_N3 | F_SC,
        "vqrdmlah.s%z %d, %n, %r")
MVE_ROW(0xEFC11FF0u, 0xEE001E60u, VQDMLASH, SZ_Z20, CORE_M, F_N3 | F_SC,
        "vqdmlash.s%z %d, %n, %r")
MVE_ROW(0xEFC11FF0u, 0xEE001E40u, VQRDMLASH, SZ_Z20, CORE_M, F_N3 | F_SC,
        "vqrdmlash.s%z %d, %n, %r")
MVE_ROW(0xFFF1EF5Fu, 0xFE310F4Du, VPNOT, SZ_B, CORE_0, 0,
        "vpnot")
MVE_ROW(0xFFB10F5Fu, 0xFE310F4Du, VPST, SZ_B, CORE_0, 0,
        "vpst%M")
MVE_ROW(0xFFF11FF1u, 0xFE310F01u, VPSEL, SZ_B, CORE_0, 0,
        "vpsel %d, %n, %m")
MVE_ROW(0xFF811F71u, 0xFE010F00u, VCMP, SZ_Z20, CORE_0, F_N3,
        "%W.i%z %K, %n, %m")
MVE_ROW(0xFF811F71u, 0xFE010F01u, VCMP, SZ_Z20, CORE_0, F_N3,
        "%W.u%z %K, %n, %m")
MVE_ROW(0xFF811F70u, 0xFE011F00u, VCMP, SZ_Z20, CORE_0, F_N3,
        "%W.s%z %K, %n, %m")
MVE_ROW(0xFF811F70u, 0xFE010F40u, VCMP, SZ_Z20, CORE_0, F_N3 | F_SC,
        "%W.i%z %K, %n, %r")
MVE_ROW(0xFF811F70u, 0xFE010F60u, VCMP, SZ_Z20, CORE_0, F_N3 | F_SC,
        "%W.u%z %K, %n, %r")
MVE_ROW(0xFF811F50u, 0xFE011F40u, VCMP, SZ_Z20, CORE_0, F_N3 | F_SC,
        "%W.s%z %K, %n, %r")
MVE_ROW(0xEFB11F70u, 0xEE311F00u, VCMPF, SZ_F28, CORE_0, 0,
        "%W.f%z %K, %n, %m")
MVE_ROW(0xEFB11F71u, 0xEE310F00u, VCMPF, SZ_F28, CORE_0, 0,
        "%W.f%z %K, %n, %m")
MVE_ROW(0xEFB10F50u, 0xEE310F40u, VCMPF, SZ_F28, CORE_0, F_SC | F_RD,
        "%W.f%z %K, %n, %r")
MVE_ROW(0xFFC0F801u, 0xF000E801u, VCTP, SZ_Z20, CORE_N, F_RN,
        "vctp.%z %N")
MVE_ROW(0xEFF30FD1u, 0xEEF10F00u, VADDV, SZ_Z18, CORE_0, F_N3 | F_RA,
        "vaddv%Z.%u%z %D, %m")
MVE_ROW(0xEF830FD1u, 0xEE810F00u, VADDLV, SZ_W, CORE_G, 0,
        "vaddlv%Z.%u32 %D, %g, %m")
MVE_ROW(0xEFC10FF1u, 0xEE800F01u, VABAV, SZ_Z20, CORE_D, F_N3 | F_RA,
        "vabav.%u%z %t, %n, %m")
MVE_ROW(0xEFFF0FF1u, 0xEEEE0F00u, VMAXNMV, SZ_F28, CORE_D, F_RA,
        "vmaxnmv.f%z %t, %m")
MVE_ROW(0xEFFF0FF1u, 0xEEEC0F00u, VMAXNMAV, SZ_F28, CORE_D, F_RA,
        "vmaxnmav.f%z %t, %m")
MVE_ROW(0xEFFF0FF1u, 0xEEEE0F80u, VMINNMV, SZ_F28, CORE_D, F_RA,
        "vminnmv.f%z %t, %m")
MVE_ROW(0xEFFF0FF1u, 0xEEEC0F80u, VMINNMAV, SZ_F28, CORE_D, F_RA,
        "vminnmav.f%z %t, %m")
MVE_ROW(0xEFF30FF1u, 0xEEE20F00u, VMAXV, SZ_Z18, CORE_D, F_N3 | F_RA,
        "vmaxv.%u%z %t, %m")
MVE_ROW(0xEFF30FF1u, 0xEEE00F00u, VMAXAV, SZ_Z18, CORE_D, F_N3 | F_RA,
        "vmaxav.s%z %t, %m")
MVE_ROW(0xEFF30FF1u, 0xEEE20F80u, VMINV, SZ_Z18, CORE_D, F_N3 | F_RA,
        "vminv.%u%z %t, %m")
MVE_ROW(0xEFF30FF1u, 0xEEE00F80u, VMINAV, SZ_Z18, CORE_D, F_N3 | F_RA,
        "vminav.s%z %t, %m")
MVE_ROW(0xEFF00FD1u, 0xEEF00E00u, VMLADAV, SZ_S16, CORE_0, F_UX | F_RA,
        "vmladav%Z%Y.%u%z %D, %n, %m")
MVE_ROW(0xEFF10FD1u, 0xEEF00F00u, VMLADAV, SZ_B, CORE_0, F_UX | F_RA,
        "vmladav%Z%Y.%u%z %D, %n, %m")
MVE_ROW(0xFFF00FD1u, 0xEEF00E01u, VMLADAV, SZ_S16, CORE_0, F_RA,
        "vmlsdav%Z%Y.s%z %D, %n, %m")
MVE_ROW(0xFFF10FD1u, 0xFEF00E01u, VMLADAV, SZ_B, CORE_0, F_RA,
        "vmlsdav%Z%Y.s%z %D, %n, %m")
MVE_ROW(0xEF800FD1u, 0xEE800E00u, VMLALDAV, SZ_S16, CORE_G, F_UX,
        "vmlaldav%Z%Y.%u%z %D, %g, %n, %m")
MVE_ROW(0xEF810FD1u, 0xEE800F00u, VRMLALDAVH, SZ_W, CORE_G, F_UX,
        "vrmlaldavh%Z%Y.%u%z %D, %g, %n, %m")
MVE_ROW(0xFF800FD1u, 0xEE800E01u, VMLALDAV, SZ_S16, CORE_G, 0,
        "vmlsldav%Z%Y.s%z %D, %g, %n, %m")
MVE_ROW(0xFF810FD1u, 0xFE800E01u, VRMLALDAVH, SZ_W, CORE_G, 0,
        "vrmlsldavh%Z%Y.s%z %D, %g, %n, %m")
MVE_ROW(0xFF900F90u, 0xEE000B10u, VMOVGQ, SZ_W, CORE_D, F_LN,
        "vmov.%e %L, %t")
MVE_ROW(0xFF100F90u, 0xEE100B10u, VMOVQG, SZ_W, CORE_D, F_LN,
        "vmov.%e %t, %L")
MVE_ROW(0xFFF01F00u, 0xEC000F00u, VMOVRR, SZ_W, CORE_MN, 0,
        "vmov %r, %N, %P")
MVE_ROW(0xFFF01F00u, 0xEC100F00u, VMOVQQ, SZ_W, CORE_MN, 0,
        "vmov %P, %r, %N")
MVE_ROW(0xFFC11F7Eu, 0xEE010F6Eu, VIDUP, SZ_Z20, CORE_0, F_N3,
        "vidup.u%z %d, %f, #%j")
MVE_ROW(0xFFC11F70u, 0xEE010F60u, VIDUP, SZ_Z20, CORE_K, F_N3,
        "viwdup.u%z %d, %f, %k, #%j")
MVE_ROW(0xFFC11F7Eu, 0xEE011F6Eu, VDDUP, SZ_Z20, CORE_0, F_N3,
        "vddup.u%z %d, %f, #%j")
MVE_ROW(0xFFC11F70u, 0xEE011F60u, VDDUP, SZ_Z20, CORE_K, F_N3,
        "vdwdup.u%z %d, %f, %k, #%j")
MVE_ROW(0xFFD01E01u, 0xFC901E00u, VLD2, SZ_Z7, CORE_B, F_N3,
        "vld2%p.%z %l")
MVE_ROW(0xFFD01E01u, 0xFC901E01u, VLD4, SZ_Z7, CORE_B, F_N3,
        "vld4%p.%z %l")
MVE_ROW(0xFFD01E01u, 0xFC801E00u, VST2, SZ_Z7, CORE_B, F_N3,
        "vst2%p.%z %l")
MVE_ROW(0xFFD01E01u, 0xFC801E01u, VST4, SZ_Z7, CORE_B, F_N3,
        "vst4%p.%z %l")
MVE_ROW(0xEE581E00u, 0xEC100E00u, VLDRX, SZ_Z7, CORE_0, F_WB | F_N0 | F_N3 | F_PW,
        "vldrb.%v%z %d, %o")
MVE_ROW(0xEE581E00u, 0xEC180E00u, VLDRX, SZ_Z7, CORE_0, F_WH | F_N0 | F_N1 | F_N3 | F_PW,
        "vldrh.%v%z %d, %o")
MVE_ROW(0xFE501F80u, 0xEC101E00u, VLDRC, SZ_B, CORE_B, F_PW,
        "vldrb.u%z %d, %O")
MVE_ROW(0xFE501F80u, 0xEC101E80u, VLDRC, SZ_H, CORE_B, F_PW,
        "vldrh.u%z %d, %O")
MVE_ROW(0xFE501F80u, 0xEC101F00u, VLDRC, SZ_W, CORE_B, F_PW,
        "vldrw.u%z %d, %O")
MVE_ROW(0xEFF01E70u, 0xEC900E00u, VLDRG, SZ_Z7, CORE_0, F_WB | F_N3 | F_SG,
        "vldrb.%v%z %d, %G")
MVE_ROW(0xEFF01E70u, 0xEC900E10u, VLDRG, SZ_Z7, CORE_0, F_WH | F_N0 | F_N3 | F_SG,
        "vldrh.%v%z %d, %G")
MVE_ROW(0xEFF01E70u, 0xEC900E40u, VLDRG, SZ_Z7, CORE_0, F_WW | F_N0 | F_N1 | F_N3 | F_SG,
        "vldrw.%v%z %d, %G")
MVE_ROW(0xEFF01FF0u, 0xEC900FD0u, VLDRD, SZ_W, CORE_0, F_SG,
        "vldrd.%v64 %d, %G")
MVE_ROW(0xFF501F80u, 0xFD101E00u, VLDRVW, SZ_W, CORE_0, 0,
        "vldrw.u32 %d, %H")
MVE_ROW(0xFF501F80u, 0xFD101F00u, VLDRVD, SZ_W, CORE_0, 0,
        "vldrd.u64 %d, %H")
MVE_ROW(0xEE581E00u, 0xEC000E00u, VSTRX, SZ_Z7, CORE_0, F_WB | F_N0 | F_N3 | F_PW,
        "vstrb.%z %d, %o")
MVE_ROW(0xEE581E00u, 0xEC080E00u, VSTRX, SZ_Z7, CORE_0, F_WH | F_N0 | F_N1 | F_N3 | F_PW,
        "vstrh.%z %d, %o")
MVE_ROW(0xFE501F80u, 0xEC001E00u, VSTRC, SZ_B, CORE_B, F_PW,
        "vstrb.%z %d, %O")
MVE_ROW(0xFE501F80u, 0xEC001E80u, VSTRC, SZ_H, CORE_B, F_PW,
        "vstrh.%z %d, %O")
MVE_ROW(0xFE501F80u, 0xEC001F00u, VSTRC, SZ_W, CORE_B, F_PW,
        "vstrw.%z %d, %O")
MVE_ROW(0xEFF01E70u, 0xEC800E00u, VSTRG, SZ_Z7, CORE_0, F_WB | F_N3,
        "vstrb.%z %d, %G")
MVE_ROW(0xEFF01E70u, 0xEC800E10u, VSTRG, SZ_Z7, CORE_0, F_WH | F_N0 | F_N3,
        "vstrh.%z %d, %G")
MVE_ROW(0xEFF01E70u, 0xEC800E40u, VSTRG, SZ_Z7, CORE_0, F_WW | F_N0 | F_N1 | F_N3,
        "vstrw.%z %d, %G")
MVE_ROW(0xEFF01FF0u, 0xEC800FD0u, VSTRD, SZ_W, CORE_0, 0,
        "vstrd.64 %d, %G")
MVE_ROW(0xFF501F80u, 0xFD001E00u, VSTRVW, SZ_W, CORE_0, 0,
        "vstrw.32 %d, %H")
MVE_ROW(0xFF501F80u, 0xFD001F00u, VSTRVD, SZ_W, CORE_0, 0,
        "vstrd.64 %d, %H")
#endif

#ifdef MVE_KEYS
/* The rows a word may be are k_rows[k_order[i]] for i from
 * k_first[MVE_KEY(w)] up to the next one's. */
#define MVE_KEY(w) \
    (((w) >> 4 & 1u) | \
     ((w) >> 5 & 2u) | \
     ((w) >> 6 & 4u) | \
     ((w) >> 7 & 8u) | \
     ((w) >> 19 & 16u))
static const uint16_t k_first[33] = {
    0, 1, 2, 8, 11, 12, 15, 19, 28, 58, 69, 99, 114, 136, 147, 182, 197, 197,
    197, 202, 208, 208, 210, 214, 219, 241, 257, 279, 302, 329, 343, 374, 397,
};
static const uint8_t k_order[397] = {
    144, 144, 0, 1, 5, 7, 31, 144, 8, 9, 144, 144, 144, 164, 165, 3, 4, 6, 144,
    2, 17, 18, 19, 20, 21, 144, 164, 165, 86, 89, 93, 94, 95, 96, 97, 98, 99,
    100, 101, 102, 109, 110, 111, 112, 113, 114, 115, 144, 176, 177, 178, 179,
    185, 187, 188, 189, 190, 196, 144, 176, 177, 178, 179, 185, 187, 188, 189,
    190, 196, 10, 13, 90, 91, 92, 103, 104, 105, 106, 122, 123, 124, 125, 126,
    127, 128, 129, 130, 131, 144, 176, 177, 178, 179, 185, 187, 188, 189, 190,
    196, 11, 15, 26, 27, 144, 176, 177, 178, 179, 185, 187, 188, 189, 190, 196,
    82, 83, 84, 107, 108, 134, 135, 136, 137, 141, 142, 144, 166, 167, 176,
    177, 180, 186, 187, 188, 191, 197, 144, 166, 167, 176, 177, 180, 186, 187,
    188, 191, 197, 12, 14, 22, 23, 25, 85, 87, 88, 116, 117, 118, 119, 120,
    121, 132, 133, 138, 139, 140, 143, 144, 166, 167, 168, 169, 170, 171, 176,
    177, 180, 186, 187, 188, 191, 197, 16, 24, 28, 29, 144, 166, 167, 176, 177,
    180, 186, 187, 188, 191, 197, 30, 31, 32, 33, 51, 56, 57, 62, 63, 65, 66,
    81, 165, 34, 40, 41, 51, 52, 53, 54, 55, 165, 156, 158, 159, 160, 162, 163,
    172, 173, 174, 175, 176, 177, 178, 179, 181, 185, 187, 188, 189, 190, 192,
    196, 172, 173, 174, 175, 176, 177, 178, 179, 182, 185, 187, 188, 189, 190,
    193, 196, 35, 36, 44, 45, 48, 50, 172, 173, 174, 175, 176, 177, 178, 179,
    183, 185, 187, 188, 189, 190, 194, 196, 56, 58, 59, 61, 62, 64, 67, 70, 72,
    172, 173, 174, 175, 176, 177, 178, 179, 185, 187, 188, 189, 190, 196, 145,
    146, 147, 148, 149, 150, 151, 152, 153, 154, 155, 157, 161, 172, 173, 174,
    175, 176, 177, 180, 181, 186, 187, 188, 191, 192, 197, 172, 173, 174, 175,
    176, 177, 180, 182, 186, 187, 188, 191, 193, 197, 37, 38, 39, 42, 43, 46,
    47, 49, 50, 73, 74, 75, 76, 77, 78, 79, 80, 172, 173, 174, 175, 176, 177,
    180, 183, 186, 187, 188, 191, 194, 197, 52, 54, 58, 60, 64, 68, 69, 71, 72,
    172, 173, 174, 175, 176, 177, 180, 184, 186, 187, 188, 191, 195, 197,
};
#endif

#ifdef MVE_NATIVE
/* EMU_IR_NATIVE_V's aux of an operation, and 2 where there is one. */
static const uint8_t k_native[MVE_NOPS] = {
    14, 14, 14, 78, 78, 14, 14, 14, 78, 78, 14, 14, 14, 14, 14, 78, 78, 14, 14,
    14, 14, 14, 78, 78, 78, 78, 94, 94, 78, 78, 78, 94, 10, 10, 10, 10, 10, 10,
    74, 74, 10, 10, 10, 10, 74, 74, 74, 18, 18, 2, 2, 10, 10, 26, 10, 26, 74,
    74, 74, 26, 26, 90, 90, 90, 90, 10, 0, 178, 78, 78, 78, 78, 14, 94, 94, 90,
    74, 10, 26, 90, 90, 90, 90, 26, 26, 26, 26, 90, 90, 14, 14, 94, 94, 94, 94,
    14, 14, 14, 14, 30, 30, 94, 94, 94, 94, 0, 0, 15, 142, 206, 0, 154, 0, 158,
    218, 218, 218, 218, 154, 154, 154, 154, 158, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};
#endif
