/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_alu.h - the arithmetic of the 68000 family, for the interpreters of
 * its parts: sizes, condition codes, decimal, shifts. Of m68k_cpu_t it
 * touches the condition codes alone.
 */
#ifndef M68K_ALU_H
#define M68K_ALU_H

#include "m68k/m68k_cpu.h"
#include "m68k/m68k_decode.h"

static EMU_ALWAYS_INLINE uint32_t mask_of(uint32_t size)
{
    return 0xFFFFFFFFu >> (32u - 8u * size);
}

static EMU_ALWAYS_INLINE uint32_t msb_of(uint32_t size)
{
    return 1u << (8u * size - 1u);
}

static EMU_ALWAYS_INLINE uint32_t sext_of(uint32_t v, uint32_t size)
{
    return (uint32_t)emu_sext(v, 8u * size);
}

/* The step of (An)+ and -(An): a byte through the stack pointer moves it
 * by two, so that it stays even (PRM 2.2.4). */
static EMU_ALWAYS_INLINE uint32_t step_of(uint32_t reg, uint32_t size)
{
    return (size == 1u && reg == 7u) ? 2u : size;
}

/* The two halves of the condition codes (m68k_cpu_t). */
typedef struct {
    uint32_t ccr;
    uint32_t x;
} flags_t;

/* The top bit of a value of `size`, at the top of the word. */
static EMU_ALWAYS_INLINE uint32_t to_top(uint32_t v, uint32_t size)
{
    return v << (32u - 8u * size);
}

static EMU_ALWAYS_INLINE uint32_t flags_nz(uint32_t v, uint32_t size)
{
    const uint32_t top = to_top(v, size);

    return (top & M68K_F_N) | ((top == 0u) ? M68K_F_Z : 0u);
}

/* d + s (+ carry in) = r: the carry and the overflow out of the top bit. */
static EMU_ALWAYS_INLINE uint32_t flags_add(uint32_t s, uint32_t d, uint32_t r,
                                            uint32_t size)
{
    const uint32_t c = to_top((s & d) | (~r & (s | d)), size);
    const uint32_t v = to_top((s ^ r) & (d ^ r), size);

    return flags_nz(r, size) | ((c >> 2) & M68K_F_C) | ((v >> 3) & M68K_F_V);
}

/* d - s (- borrow in) = r. */
static EMU_ALWAYS_INLINE uint32_t flags_sub(uint32_t s, uint32_t d, uint32_t r,
                                            uint32_t size)
{
    const uint32_t c = to_top((s & ~d) | (r & (s | ~d)), size);
    const uint32_t v = to_top((s ^ d) & (d ^ r), size);

    return flags_nz(r, size) | ((c >> 2) & M68K_F_C) | ((v >> 3) & M68K_F_V);
}

static EMU_ALWAYS_INLINE void set_with_x(m68k_cpu_t *c, uint32_t f)
{
    c->ccr = f;
    c->x = (f >> 29) & 1u;
}

/* The extended forms clear Z for a result that is not zero and otherwise
 * leave it, so that a chain of them says whether the whole is zero. */
static EMU_ALWAYS_INLINE void set_extended(m68k_cpu_t *c, uint32_t f)
{
    set_with_x(c, (f & ~M68K_F_Z) | (f & c->ccr & M68K_F_Z));
}

/*
 * Two digits a byte. The PRM defines X, C and Z, for digits that are
 * digits; N, V and what a nibble past 9 gives are "undefined". What is
 * computed is the chip's adder as it has been worked out from the outside:
 * a binary sum, then 6 added to each digit that carried or passed 9, with
 * N and V those of the correction. For valid digits it is the decimal
 * result by any reading.
 */
static uint32_t bcd_add(m68k_cpu_t *c, uint32_t s, uint32_t d)
{
    const uint32_t ss = s + d + c->x;
    const uint32_t bc = ((s & d) | (~ss & (s | d))) & 0x88u;
    const uint32_t dc = (((ss + 0x66u) ^ ss) & 0x110u) >> 1;
    const uint32_t fix = (bc | dc) - ((bc | dc) >> 2);
    const uint32_t r = ss + fix;

    set_extended(c, flags_nz(r, 1u) | (((bc | (ss & ~r)) << 22) & M68K_F_C) |
                        (((~ss & r) << 21) & M68K_F_V));
    return r & 0xFFu;
}

static uint32_t bcd_sub(m68k_cpu_t *c, uint32_t s, uint32_t d)
{
    const uint32_t dd = d - s - c->x;
    const uint32_t bc = ((~d & s) | (dd & (~d | s))) & 0x88u;
    const uint32_t r = dd - (bc - (bc >> 2));

    set_extended(c, flags_nz(r, 1u) | (((bc | (~dd & r)) << 22) & M68K_F_C) |
                        (((dd & ~r) << 21) & M68K_F_V));
    return r & 0xFFu;
}

/*
 * `n` is 0 to 63, a count register's low six bits. By zero, C is cleared
 * -- except by ROXd, which gives it X -- and X is left alone; a rotate
 * without X never touches X.
 */
static uint32_t shift(m68k_cpu_t *c, uint32_t op, uint32_t v, uint32_t n, uint32_t size)
{
    const uint32_t bits = 8u * size;
    const uint32_t m = mask_of(size);
    const uint32_t top = msb_of(size);
    uint32_t r = v;
    uint32_t carry = 0u;
    uint32_t over = 0u;
    bool x_too = n != 0u;

    switch ((m68k_op_t)op) {
    case M68K_OP_LSL:
    case M68K_OP_ASL:
        if (n != 0u) {
            r = (n < bits) ? (v << n) & m : 0u;
            carry = (n <= bits) ? (v >> (bits - n)) & 1u : 0u;
        }
        if (op == (uint32_t)M68K_OP_ASL && n != 0u) {
            /* V: the sign was not the same all the way. The bits that pass
             * through it are the top n + 1, and once the zeros shifted in
             * are among them every bit counts and a zero with it. */
            if (n < bits) {
                /* in two steps: n + 1 is 32 for a long by 31 */
                const uint32_t seen = m & ~((m >> n) >> 1);

                over = (v & seen) != 0u && (v & seen) != seen;
            } else {
                over = v != 0u;
            }
        }
        break;
    case M68K_OP_LSR:
        if (n != 0u) {
            r = (n < bits) ? v >> n : 0u;
            carry = (n <= bits) ? (v >> (n - 1u)) & 1u : 0u;
        }
        break;
    case M68K_OP_ASR:
        if (n != 0u) {
            const int32_t sv = (int32_t)sext_of(v, size);
            const uint32_t k = (n < 32u) ? n : 31u;

            r = (uint32_t)(sv >> k) & m;
            carry = ((uint32_t)(sv >> ((n <= 32u) ? n - 1u : 31u))) & 1u;
        }
        break;
    case M68K_OP_ROL:
        x_too = false;
        if (n != 0u) {
            const uint32_t k = n & (bits - 1u);

            r = (k != 0u) ? ((v << k) | (v >> (bits - k))) & m : v;
            carry = r & 1u;
        }
        break;
    case M68K_OP_ROR:
        x_too = false;
        if (n != 0u) {
            const uint32_t k = n & (bits - 1u);

            r = (k != 0u) ? ((v >> k) | (v << (bits - k))) & m : v;
            carry = (r & top) != 0u;
        }
        break;
    default: { /* ROXL, ROXR: X is one more bit of the ring */
        const uint32_t k = n % (bits + 1u);
        uint64_t ring = ((uint64_t)c->x << bits) | v;

        if (k != 0u) {
            const uint32_t left = (op == (uint32_t)M68K_OP_ROXL) ? k : bits + 1u - k;
            const uint64_t all = ((uint64_t)1u << (bits + 1u)) - 1u;

            ring = ((ring << left) | (ring >> (bits + 1u - left))) & all;
        }
        r = (uint32_t)ring & m;
        carry = (uint32_t)(ring >> bits) & 1u;
        c->x = carry;
        x_too = false;
        break;
    }
    }
    c->ccr = flags_nz(r, size) | (carry << 29) | (over << 28);
    if (x_too) {
        c->x = carry;
    }
    return r;
}

#endif /* M68K_ALU_H */
