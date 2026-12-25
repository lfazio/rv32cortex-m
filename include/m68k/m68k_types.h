/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_types.h - the MC68000's status register, vectors and bus, as the
 * M68000 User's Manual (UM) and the Programmer's Reference Manual (PRM)
 * number them; both are in docs/motorola.
 */
#ifndef M68K_TYPES_H
#define M68K_TYPES_H

#include "emu/emu_types.h"

/* The parts after the 68000 too (m68020.h). */
#ifndef M68K_020
#define M68K_020 0
#endif

/* ELF e_machine: EM_68K. */
#define M68K_EM_68K 4u

/* The status register's system byte. */
#define M68K_SR_T 0x8000u /* trace                      */
#define M68K_SR_S 0x2000u /* supervisor                 */
#define M68K_SR_I 0x0700u /* interrupt priority mask    */
#define M68K_SR_I_SHIFT 8u

/* The condition codes, the low byte. */
#define M68K_CCR_C 0x01u
#define M68K_CCR_V 0x02u
#define M68K_CCR_Z 0x04u
#define M68K_CCR_N 0x08u
#define M68K_CCR_X 0x10u
#define M68K_CCR_NZVC 0x0Fu

/*
 * N, Z, V and C as the core keeps them (m68k_cpu_t::ccr): where an ARM
 * host's flags are, so that translated code there stores its own.
 */
#define M68K_F_N (1u << 31)
#define M68K_F_Z (1u << 30)
#define M68K_F_C (1u << 29)
#define M68K_F_V (1u << 28)

/* The bits a 68000 has; the others read zero. */
#define M68K_SR_SYS (M68K_SR_T | M68K_SR_S | M68K_SR_I)
#define M68K_SR_IMPL (M68K_SR_SYS | M68K_CCR_X | M68K_CCR_NZVC)

/*
 * The address bus is 24 bits (UM 6.2.1): an address register holds 32
 * and the pins carry the low 24, so $FF001234 is $001234. Applied at each
 * access and nowhere else -- a program that keeps a tag in the top byte
 * must find it there again.
 */
#define M68K_ADDR_MASK 0x00FFFFFFu

/* Exception vectors (UM table 6-2). */
typedef enum {
    M68K_VEC_RESET_SSP = 0,
    M68K_VEC_RESET_PC = 1,
    M68K_VEC_BUS_ERROR = 2,
    M68K_VEC_ADDRESS_ERROR = 3,
    M68K_VEC_ILLEGAL = 4,
    M68K_VEC_ZERO_DIVIDE = 5,
    M68K_VEC_CHK = 6,
    M68K_VEC_TRAPV = 7,
    M68K_VEC_PRIVILEGE = 8,
    M68K_VEC_TRACE = 9,
    M68K_VEC_LINE_A = 10,
    M68K_VEC_LINE_F = 11,
    M68K_VEC_UNINITIALISED = 15,
    M68K_VEC_SPURIOUS = 24,
    M68K_VEC_AUTO = 24, /* plus the level, 1 to 7 */
    M68K_VEC_TRAP = 32, /* plus TRAP #n's n       */
    M68K_VEC_USER = 64,
} m68k_vector_t;

/* Function codes (UM table 6-1), as a group 0 frame stacks them. */
#define M68K_FC_DATA 1u
#define M68K_FC_PROGRAM 2u
#define M68K_FC_SUPER 4u

/*
 * The first word of a bus or address error's frame (UM figure 6-7), its
 * low five bits. The manual gives the rest no meaning.
 */
#define M68K_G0_READ 0x10u    /* R/W: read is 1                       */
#define M68K_G0_NOT_INSN 0x08u /* I/N: 1 in a group 0 or 1 exception   */

/* The registers, as an extension word and MOVEM number them. */
#define M68K_NREGS 16u
#define M68K_A0 8u
#define M68K_SP 15u

#endif /* M68K_TYPES_H */
