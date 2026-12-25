/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_fpcir.h - a 68881 as a peripheral: its coprocessor interface
 * registers, in 32 bytes of somebody's address space.
 *
 * A 68020 talks to them by itself. A 68000 has no F-line instruction to do
 * it with, and a program does: it writes the command word, reads what the
 * coprocessor wants next, and gives it (UM section 7). The Atari Mega ST's
 * and the Mega STE's sockets are this, at FFFA40.
 *
 *     00  response       r      0A  command          w
 *     02  control        w      0E  condition        w
 *     04  save           r      10  operand          rw, 32 bits
 *     06  restore        rw     14  register select  r
 *     08  operation word w      18  instruction address  rw, 32 bits
 *                               1C  operand address      rw, 32 bits
 */
#ifndef M68K_FPCIR_H
#define M68K_FPCIR_H

#include "m68k/m68k_fpu.h"

typedef struct {
    m68k_fpu_t fpu;
    /* When the operation in progress ends, in the periods of `now`. */
    uint64_t busy;
    uint32_t w[24]; /* the operand on its way, eight registers at most */
    uint16_t command;
    uint16_t response; /* the primitive to be read next                */
    uint16_t restore;  /* what reading the restore register gives      */
    uint8_t mask;      /* of an FMOVEM, bit 7 first                    */
    uint8_t phase;
    uint8_t at, bytes; /* of the operand: gone, and all of it          */
    bool out;          /* to the program                               */
    uint8_t vector;    /* of an exception once the operand is gone     */
    uint32_t commands; /* taken since the power came on, for a report  */
} m68k_fpcir_t;

/* The part's reset pin; `fpu.model` is the caller's to set, before. */
void m68k_fpcir_reset(m68k_fpcir_t *c);

/* An access of 1, 2 or 4 bytes at `offset`, 0 to 31. `now` is the time in
 * the coprocessor's clock periods: an operation takes the time the manual's
 * table 8-2 gives it, and the program sees it in the response register. */
uint32_t m68k_fpcir_read(m68k_fpcir_t *c, uint32_t offset, uint32_t size,
                         uint64_t now);
void m68k_fpcir_write(m68k_fpcir_t *c, uint32_t offset, uint32_t size,
                      uint32_t val, uint64_t now);

/* What an operation takes, in periods, its operand's conversion included. */
uint32_t m68k_fpu_periods(uint32_t cmd);

#endif /* M68K_FPCIR_H */
