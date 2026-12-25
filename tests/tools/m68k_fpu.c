/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_fpu.c - the 68881, one command word a line.
 *
 * For tests/m68k-check/fpu.py, which holds the other opinion: it reads
 *
 *     <command> <fpcr> <fpsr> <FPn, 3 words> <operand, 3 words> [<k>]
 *
 * all hex, with FPn where the command has its register -- the operand's
 * too, for one from a register, which wins where they are one -- runs it,
 * and prints FPn or, for a store, the operand; FPSR; the exceptional
 * operand; whether something is pending and the vector that came at once.
 * FSINCOS's cosine is a last three words. Nothing here decides whether an
 * answer is right.
 *
 * Each is done twice: by the calls a 68020 would make, and as a program on
 * a 68000 does it, through the interface registers and on a bus of 16 bits
 * for every other line. A line starting `!` says where the two differ.
 */
#include "m68k/m68k_fpcir.h"

#include <stdio.h>
#include <string.h>

/* What there is to see of an instruction once it is over. */
typedef struct {
    uint32_t out[3], cosine[3], fpsr, exceptional[3], vector, pending;
} seen_t;

static void see_exceptional(const m68k_fpu_t *f, seen_t *s)
{
    s->exceptional[0] = (uint32_t)f->exceptional.se << 16;
    s->exceptional[1] = (uint32_t)(f->exceptional.man >> 32);
    s->exceptional[2] = (uint32_t)f->exceptional.man;
    s->pending = f->pending;
}

/* ------------------------------------------------------------------ */
/* The program on a 68000                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    m68k_fpcir_t c;
    uint64_t now;
    bool halves; /* a bus of 16 bits */
} port_t;

/* A dialogue to its end, `w` the operand either way and `dn` what a data
 * register has: the vector it was told to take, 0, or -1 for an answer that
 * is not one of the manual's. */
static int32_t talk(port_t *p, uint32_t cmd, uint32_t *w, uint32_t dn)
{
    m68k_fpcir_write(&p->c, 0x0Au, 2u, cmd, p->now);
    for (uint32_t turn = 0u; turn < 40u; turn++) {
        const uint32_t r = m68k_fpcir_read(&p->c, 0u, 2u, p->now) & ~0x4000u;
        uint32_t bytes = r & 0xFFu;

        p->now += 150u; /* a decimal takes 2,016 */
        if (r == 0x0802u) {
            return 0;
        }
        if (r == 0x8900u || r == 0x0900u) {
            continue;
        }
        if ((r & 0xBE00u) == 0x1C00u) {
            m68k_fpcir_write(&p->c, 2u, 2u, 0u, p->now);
            return (int32_t)(r & 0xFFu);
        }
        if ((r & 0xFFF8u) == 0x8C00u) {
            m68k_fpcir_write(&p->c, 0x10u, 4u, dn, p->now);
            continue;
        }
        if ((r & 0xDFFFu) == 0x810Cu) {
            const uint32_t list = m68k_fpcir_read(&p->c, 0x14u, 2u, p->now);

            bytes = 12u * (uint32_t)__builtin_popcount(list);
        } else if ((r & 0xD800u) != 0x9000u) {
            return -1;
        }
        for (uint32_t at = 0u; at < bytes;) {
            const uint32_t left = bytes - at;
            const uint32_t size = left < 2u ? 1u : (left < 4u || p->halves) ? 2u : 4u;
            const uint32_t to = 32u - 8u * ((at & 3u) + size);
            const uint32_t mask = 0xFFFFFFFFu >> (32u - 8u * size);

            if ((r & 0x2000u) != 0u) {
                if ((at & 3u) == 0u) {
                    w[at / 4u] = 0u;
                }
                w[at / 4u] |= m68k_fpcir_read(&p->c, 0x10u + (at & 3u), size,
                                              p->now) << to;
            } else {
                m68k_fpcir_write(&p->c, 0x10u + (at & 3u), size,
                                 (w[at / 4u] >> to) & mask, p->now);
            }
            at += size;
        }
    }
    return -1;
}

static bool by_port(port_t *p, uint32_t model, const unsigned w[10], seen_t *s)
{
    const uint32_t cmd = w[0];
    const uint32_t class = cmd >> 13;
    const uint32_t bytes = m68k_fpu_bytes[(cmd >> 10) & 7u];
    const uint32_t shift = bytes < 4u ? 32u - 8u * bytes : 0u;
    uint32_t v[6];
    int32_t vector;

    p->c.fpu.model = (uint8_t)model;
    m68k_fpcir_reset(&p->c);
    v[0] = w[1];
    v[1] = w[2];
    if (talk(p, 0x9800u, v, 0u) != 0) { /* FPCR and FPSR */
        return false;
    }
    /* FPn, and FPm if there is one, which wins where they are one */
    for (uint32_t i = 0u; i < 3u; i++) {
        v[i] = w[3u + i];
    }
    if (talk(p, 0xD000u | (0x80u >> ((cmd >> 7) & 7u)), v, 0u) != 0) {
        return false;
    }
    for (uint32_t i = 0u; i < 3u; i++) {
        v[i] = w[6u + i];
    }
    if (class == M68K_FPC_REG &&
        talk(p, 0xD800u | 3u << 4, v, 0xFFFFFF00u | 0x80u >> ((cmd >> 10) & 7u)) != 0) {
        return false;
    }
    if (class == M68K_FPC_EA) {
        v[0] <<= shift;
    }
    memset(&p->c.fpu.exceptional, 0, sizeof p->c.fpu.exceptional);
    vector = talk(p, cmd, v, w[9]);
    if (vector < 0) {
        return false;
    }
    s->vector = (uint32_t)vector;
    see_exceptional(&p->c.fpu, s);
    if (class == M68K_FPC_STORE) {
        s->out[0] = v[0] >> shift;
        s->out[1] = bytes > 4u ? v[1] : 0u;
        s->out[2] = bytes > 8u ? v[2] : 0u;
    } else if (talk(p, 0xE000u | 1u << ((cmd >> 7) & 7u), s->out, 0u) != 0 ||
               talk(p, 0xF800u, s->cosine, 0x80u >> (cmd & 7u)) != 0) {
        return false;
    }
    return talk(p, 0xA800u, &s->fpsr, 0u) == 0;
}

/* ------------------------------------------------------------------ */
/* The calls                                                           */
/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    static m68k_fpu_t f;
    static port_t port;
    char line[256];

    f.model = argc > 1 && argv[1][0] == '2' ? M68K_FPU_68882 : M68K_FPU_68881;
    while (fgets(line, sizeof line, stdin) != NULL) {
        unsigned w[10] = {0u};
        uint32_t op[3], out[3];
        seen_t s = {0}, t = {0};
        uint32_t cmd;
        const int n = sscanf(line, "%x %x %x %x %x %x %x %x %x %x", &w[0], &w[1],
                             &w[2], &w[3], &w[4], &w[5], &w[6], &w[7], &w[8],
                             &w[9]);

        if (n < 9) {
            puts("? short");
            continue;
        }
        cmd = w[0];
        for (uint32_t i = 0u; i < 3u; i++) {
            op[i] = w[6u + i];
        }
        m68k_fpu_reset(&f);
        m68k_fpu_set_control(&f, 4u, w[1]);
        m68k_fpu_set_control(&f, 2u, w[2]);
        for (uint32_t i = 0u; i < 3u; i++) {
            out[i] = w[3u + i];
        }
        m68k_fpu_set_reg(&f, (cmd >> 7) & 7u, out);
        if ((cmd >> 13) == M68K_FPC_REG) {
            m68k_fpu_set_reg(&f, (cmd >> 10) & 7u, op);
        }
        if ((cmd >> 13) == M68K_FPC_STORE) {
            s.vector = m68k_fpu_store(&f, cmd, w[9], op);
            /* what a byte, a word or a long word does not have */
            for (uint32_t i = 0u; i < 3u; i++) {
                s.out[i] = 4u * i < m68k_fpu_bytes[(cmd >> 10) & 7u] ? op[i] : 0u;
            }
        } else {
            s.vector = m68k_fpu_operate(&f, cmd, op);
            m68k_fpu_get_reg(&f, (cmd >> 7) & 7u, s.out);
            m68k_fpu_get_reg(&f, cmd & 7u, s.cosine);
        }
        s.fpsr = m68k_fpu_get_control(&f, 2u);
        see_exceptional(&f, &s);

        port.halves = !port.halves;
        if (!by_port(&port, f.model, w, &t)) {
            puts("! a dialogue that did not end");
            continue;
        }
        /* An exception acknowledged is not one that waits. */
        if (t.vector != 0u) {
            t.pending = s.pending;
        }
        if (memcmp(&s, &t, sizeof s) != 0) {
            printf("! %08x %08x %08x %08x, %08x %08x %08x, %u %u\n",
                   (unsigned)t.out[0], (unsigned)t.out[1], (unsigned)t.out[2],
                   (unsigned)t.fpsr, (unsigned)t.exceptional[0],
                   (unsigned)t.exceptional[1], (unsigned)t.exceptional[2],
                   (unsigned)t.pending, (unsigned)t.vector);
            continue;
        }
        printf("%08x %08x %08x %08x %08x %08x %08x %u %u", (unsigned)s.out[0],
               (unsigned)s.out[1], (unsigned)s.out[2], (unsigned)s.fpsr,
               (unsigned)s.exceptional[0], (unsigned)s.exceptional[1],
               (unsigned)s.exceptional[2], (unsigned)s.pending,
               (unsigned)s.vector);
        if ((cmd >> 13) != M68K_FPC_STORE && (cmd & 0x78u) == 0x30u) {
            printf(" %08x %08x %08x", (unsigned)s.cosine[0],
                   (unsigned)s.cosine[1], (unsigned)s.cosine[2]);
        }
        putchar('\n');
    }
    return 0;
}
