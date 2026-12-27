/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_fpu.h - the MC68881 and MC68882 floating-point coprocessors, and the
 * registers of the unit a 68040 has instead (m68040_fpu.h).
 *
 * The part from its command word inwards: what it computes, its three
 * control registers, what it refuses and the frames it saves. How the word
 * and the operands come to it is somebody else's -- a 68020 that has an
 * F-line instruction, or a program on a 68000 that writes the coprocessor
 * interface registers itself, as an Atari Mega ST's does.
 *
 * Everything is in integers, so a host with no floating point, or another
 * one, gives the same bits. Where the two manuals and the arithmetic do not
 * settle something it is said at the place, and in docs/frontend/m68k.md.
 */
#ifndef M68K_FPU_H
#define M68K_FPU_H

#include "m68k/m68k_types.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    M68K_FPU_NONE,
    M68K_FPU_68881,
    M68K_FPU_68882,
    M68K_FPU_68040,
} m68k_fpu_model_t;

/* FPSR: the condition codes, and the exceptions of the last instruction,
 * whose places are FPCR's enables too. */
#define M68K_FPSR_N 0x08000000u
#define M68K_FPSR_Z 0x04000000u
#define M68K_FPSR_I 0x02000000u
#define M68K_FPSR_NAN 0x01000000u
#define M68K_FPEXC_BSUN 0x8000u
#define M68K_FPEXC_SNAN 0x4000u
#define M68K_FPEXC_OPERR 0x2000u
#define M68K_FPEXC_OVFL 0x1000u
#define M68K_FPEXC_UNFL 0x0800u
#define M68K_FPEXC_DZ 0x0400u
#define M68K_FPEXC_INEX2 0x0200u
#define M68K_FPEXC_INEX1 0x0100u
/* Enabled, one of these makes a 68881 keep an instruction's address: all but
 * BSUN, which is a condition's. */
#define M68K_FPEXC_ARITHMETIC 0x7F00u

/* Vectors, of the exceptions a coprocessor reports. */
#define M68K_VEC_FLINE 11u
#define M68K_VEC_PROTOCOL 13u
#define M68K_VEC_FORMAT 14u
#define M68K_VEC_FP_BSUN 48u
#define M68K_VEC_FP_INEX 49u
#define M68K_VEC_FP_DZ 50u
#define M68K_VEC_FP_UNFL 51u
#define M68K_VEC_FP_OPERR 52u
#define M68K_VEC_FP_OVFL 53u
#define M68K_VEC_FP_SNAN 54u
#define M68K_VEC_FP_UNSUPP 55u /* a data type, and a 68040's alone */

/* A data register as FMOVEM has it: 80 bits, with the explicit one. */
typedef struct {
    uint64_t man;
    uint16_t se;
} m68k_fpreg_t;

typedef struct {
    m68k_fpreg_t fp[8];
    uint32_t fpcr, fpsr, fpiar;
    uint8_t model;    /* m68k_fpu_model_t                        */
    union {
        struct {
            bool null;          /* nothing has happened since a reset      */
            bool pending;       /* an exception waits for the next one     */
            uint8_t frame_kind; /* of a 68040: what FSAVE has to say       */
        };
        uint32_t busy; /* 0: none of them, and an instruction just runs    */
    };
    uint16_t command; /* the last command word, for FSAVE        */
    m68k_fpreg_t exceptional;
#if M68K_020
    uint32_t frame[24]; /* of a 68040: what FSAVE says it with, but for the
                         * header */
#endif
} m68k_fpu_t;

void m68k_fpu_reset(m68k_fpu_t *f);

/* What a command word asks for. */
typedef enum {
    M68K_FPC_REG = 0,      /* FPm to FPn                             */
    M68K_FPC_UNDEFINED = 1,
    M68K_FPC_EA = 2,       /* <ea> to FPn, or a constant             */
    M68K_FPC_STORE = 3,    /* FPm to <ea>                            */
    M68K_FPC_CR_IN = 4,    /* <ea> to control registers              */
    M68K_FPC_CR_OUT = 5,   /* and from them                          */
    M68K_FPC_MOVEM_IN = 6, /* <ea> to data registers                 */
    M68K_FPC_MOVEM_OUT = 7,
} m68k_fpc_t;

/* The data formats, as the command word has them. */
typedef enum {
    M68K_FPF_L, M68K_FPF_S, M68K_FPF_X, M68K_FPF_P,
    M68K_FPF_W, M68K_FPF_D, M68K_FPF_B, M68K_FPF_PD,
} m68k_fpf_t;
extern const uint8_t m68k_fpu_bytes[8]; /* of each */

static inline bool m68k_fpu_is_constant(uint32_t cmd)
{
    return (cmd >> 10) == 0x17u;
}

/*
 * The vector of an exception an earlier instruction left, or zero: every
 * instruction but FMOVEM, those of the control registers, FSAVE and
 * FRESTORE asks first, and is not started if there is one. Taking it ends
 * it on a 68881. A 68882 goes on reporting it until its handler has
 * restored a frame that says it is done.
 */
uint32_t m68k_fpu_report(m68k_fpu_t *f);

/* A command of the classes REG and EA, `op` its operand as it is in memory
 * -- a byte or a word in the low end of op[0]. The vector to take in its
 * place, or zero. */
uint32_t m68k_fpu_operate(m68k_fpu_t *f, uint32_t cmd, const uint32_t op[3]);

/* STORE, `k` the register that has the k-factor where one does. The vector
 * to take once `op` is stored, or zero. */
uint32_t m68k_fpu_store(m68k_fpu_t *f, uint32_t cmd, uint32_t k, uint32_t op[3]);

/* A conditional predicate; the vector if it is BSUN's, or zero. */
uint32_t m68k_fpu_condition(m68k_fpu_t *f, uint32_t predicate, bool *yes);

/* The control registers, by their bit of the command word's select field:
 * 4 FPCR, 2 FPSR, 1 FPIAR. */
uint32_t m68k_fpu_get_control(const m68k_fpu_t *f, uint32_t which);
void m68k_fpu_set_control(m68k_fpu_t *f, uint32_t which, uint32_t v);

void m68k_fpu_get_reg(const m68k_fpu_t *f, uint32_t n, uint32_t op[3]);
void m68k_fpu_set_reg(m68k_fpu_t *f, uint32_t n, const uint32_t op[3]);

/*
 * The state frame's long words, the format word at the top of w[0]; their
 * number. FSAVE leaves the part idle, a pending exception being in the
 * frame.
 */
#define M68K_FPU_FRAME_WORDS 25u
uint32_t m68k_fpu_save(m68k_fpu_t *f, uint32_t w[M68K_FPU_FRAME_WORDS]);
/* The long words that follow a format word, or -1 for one that this part
 * never wrote. */
int32_t m68k_fpu_frame_words(const m68k_fpu_t *f, uint32_t first);
void m68k_fpu_restore(m68k_fpu_t *f, const uint32_t *w);

#endif /* M68K_FPU_H */
