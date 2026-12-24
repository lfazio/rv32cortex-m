/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv81m_fp.h - floating point in three widths, as ARMv8.1-M has it.
 *
 * The scalar unit of a Cortex-M55 computes in half, single and double
 * precision, and its vector unit in the first two. Every function here
 * takes the format as FPv5's `size` field spells it, the operands in a
 * uint64_t's low bits, and FPSCR -- or, for a vector operation, the
 * StandardFPSCRValue made from it -- by address: the modes are read from
 * it and the cumulative flags are set in it.
 *
 * armv7m_fpu.c stays the ARMv7-M and ARMv8-M cores', in 32 bits: those
 * have single precision alone, and it is on their fast path.
 */
#ifndef ARMV81M_FP_H
#define ARMV81M_FP_H

#include <stdbool.h>
#include <stdint.h>

enum { FMT_H = 1, FMT_S = 2, FMT_D = 3 };

#define FPS_IOC 0x01u
#define FPS_DZC 0x02u
#define FPS_OFC 0x04u
#define FPS_UFC 0x08u
#define FPS_IXC 0x10u
#define FPS_IDC 0x80u
#define FPS_FLAGS 0x9Fu
#define FPS_LTPSIZE_SHIFT 16
#define FPS_LTPSIZE_MASK (7u << 16)
#define FPS_FZ16 (1u << 19)
#define FPS_FZ (1u << 24)
#define FPS_DN (1u << 25)
#define FPS_AHP (1u << 26)
#define FPS_QC (1u << 27)
#define FPS_C (1u << 29)
#define FPS_NZCV 0xF0000000u

/* FPSCR.RMode's four, and the directed instructions' fifth. */
enum { FPR_RN, FPR_RP, FPR_RM, FPR_RZ, FPR_RA };

static inline uint32_t fpx_rmode(uint32_t fpscr)
{
    return (fpscr >> 22) & 3u;
}

/* StandardFPSCRValue: what vector arithmetic uses in FPSCR's place. */
static inline uint32_t fpx_standard(uint32_t fpscr)
{
    return (fpscr & (FPS_AHP | FPS_FZ16)) | FPS_DN | FPS_FZ;
}

enum { FPX_ADD, FPX_SUB, FPX_MUL, FPX_DIV };

uint64_t fpx_sign(uint32_t fmt);
uint64_t fpx_binop(uint32_t *fs, uint32_t fmt, uint32_t op, uint64_t a,
                   uint64_t b);
/* addend + x * y, rounded once. */
uint64_t fpx_muladd(uint32_t *fs, uint32_t fmt, uint64_t addend, uint64_t x,
                    uint64_t y);
uint64_t fpx_sqrt(uint32_t *fs, uint32_t fmt, uint64_t a);
/* NZCV as the four low bits; `e` for a quiet NaN's Invalid Operation. */
uint32_t fpx_compare(uint32_t *fs, uint32_t fmt, uint64_t a, uint64_t b,
                     bool e);
uint64_t fpx_maxmin(uint32_t *fs, uint32_t fmt, uint64_t a, uint64_t b,
                    bool max);
uint64_t fpx_round_int(uint32_t *fs, uint32_t fmt, uint64_t a, uint32_t rm,
                       bool exact);
/* To a fixed-point number of `size` bits, 16 or 32, `fbits` of fraction
 * (less than none: so many zeroes), its bits above `size` clear. */
uint32_t fpx_to_fixed(uint32_t *fs, uint32_t fmt, uint64_t a, uint32_t size,
                      int32_t fbits, bool is_unsigned, uint32_t rm);
uint64_t fpx_from_fixed(uint32_t *fs, uint32_t fmt, uint32_t v, uint32_t size,
                        int32_t fbits, bool is_unsigned, uint32_t rm);
/* Between two of the formats. */
uint64_t fpx_convert(uint32_t *fs, uint32_t to, uint32_t from, uint64_t a);
/* FPConvertNaN: a signalling NaN quietened, whatever DN says. */
uint64_t fpx_convert_nan(uint32_t *fs, uint32_t fmt, uint64_t a);
/* VFPExpandImm. */
uint64_t fpx_expand_imm(uint32_t fmt, uint32_t imm8);

#endif /* ARMV81M_FP_H */
