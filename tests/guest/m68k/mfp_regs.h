/* SPDX-License-Identifier: Apache-2.0 */
/*
 * mfp_regs.h - the bare board's MC68901, as a 68000 guest addresses it:
 * the registers in the data sheet's order, each the odd byte of a word.
 */
#ifndef M68K_MFP_REGS_H
#define M68K_MFP_REGS_H

#define MFP(r) (*(volatile unsigned char *)(0xFFFFFA01u + 2u * (r)))
#define MFP_IERA 3u
#define MFP_IERB 4u
#define MFP_ISRA 7u
#define MFP_ISRB 8u
#define MFP_IMRA 9u
#define MFP_IMRB 10u
#define MFP_VR 11u
#define MFP_TACR 12u
#define MFP_TCDCR 14u
#define MFP_TADR 15u
#define MFP_TCDR 17u

/* interrupt channels: the vector's low four bits */
#define MFP_TIMER_C 5u
#define MFP_TIMER_A 13u

#endif /* M68K_MFP_REGS_H */
