/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_fpcir.c - the 68881's side of its dialogues (UM section 7).
 *
 * An instruction is worked out when its last operand arrives; how long the
 * part would have taken is `busy`, and until then the response says so. The
 * order of the answers is the manual's: 8900 while the one before is still
 * at it, then what this one wants, then 0900 once the program is free to go
 * on, and 0802 at the end.
 */
#include "m68k/m68k_fpcir.h"

#include <string.h>

enum { RESPONSE = 0x00, CONTROL = 0x02, SAVE = 0x04, RESTORE = 0x06,
       COMMAND = 0x0A, CONDITION = 0x0E, OPERAND = 0x10, SELECT = 0x14,
       ADDRESS = 0x18 };

/* Response primitives (table 7-7). */
#define NULL_FALSE 0x0800u
#define NULL_IDLE 0x0802u  /* PF: nothing is being executed           */
#define NULL_WORKS 0x0900u /* IA: it is, and wants nothing            */
#define NULL_AGAIN 0x8900u /* CA: it is, and will want something      */
#define PASS_PC 0x4000u
#define TRANSFER_EA 0x9000u /* evaluate <ea> and transfer data        */
#define FROM_ANY 0x0400u    /* from what a program cannot write, too   */
#define TRANSFER_REGS 0x810Cu
#define TRANSFER_DN 0x8C00u
#define TO_PROGRAM 0x2000u
#define TAKE_BEFORE 0x1C00u
#define TAKE_AMID 0x1D00u

typedef enum {
    IDLE,
    COMMANDED, /* and the response not read yet                      */
    OPERANDS,  /* asked for, or offered                              */
    CONVERTS,  /* a store, before it has something to offer          */
    WANTS_DN,  /* the k-factor, or a register list                   */
    LISTED,    /* an FMOVEM whose register select is to be read      */
    CONDITIONED,
    SAVING,
    RESTORING,
    REPORTS, /* an exception, until the program acknowledges it      */
} phase_t;

/* Table 8-2, from register to register; the encodings that are another's
 * have the other's. */
static const uint16_t to_register[0x40] = {
    33, 55, 687, 55, 107, 107, 571, 571, 545, 661, 403, 403, 581, 693, 391, 473,
    497, 567, 567, 567, 525, 581, 581, 581, 35, 607, 35, 35, 625, 391, 45, 31,
    103, 70, 51, 71, 69, 100, 41, 59, 51, 51, 51, 51, 51, 51, 51, 51,
    451, 451, 451, 451, 451, 451, 451, 451, 33, 33, 33, 33, 33, 33, 33, 33,
};
/* And what an operand in each format adds, two more for an operation of two
 * but where it is packed; a store's own time in `out`. */
static const uint16_t from_format[8] = {27, 19, 23, 837, 27, 25, 27, 0};
static const uint16_t out_format[8] = {100, 80, 72, 2002, 100, 86, 100, 2016};

uint32_t m68k_fpu_periods(uint32_t cmd)
{
    const uint32_t fmt = (cmd >> 10) & 7u;
    const uint32_t op = cmd & 0x3Fu;
    const bool of_two = (op >= 0x20u && op < 0x30u) || (op >= 0x38u && op < 0x3Au);

    switch (cmd >> 13) {
    case M68K_FPC_EA:
        if (m68k_fpu_is_constant(cmd)) {
            return 29u;
        }
        return (uint32_t)to_register[op] + from_format[fmt] +
               (of_two && fmt != M68K_FPF_P ? 2u : 0u);
    case M68K_FPC_STORE:
        return out_format[fmt];
    case M68K_FPC_REG:
        return to_register[op];
    default:
        return 0u;
    }
}

void m68k_fpcir_reset(m68k_fpcir_t *c)
{
    const uint8_t model = c->fpu.model;
    const uint32_t commands = c->commands;

    (void)memset(c, 0, sizeof *c);
    c->fpu.model = model;
    c->commands = commands;
    m68k_fpu_reset(&c->fpu);
    c->response = NULL_IDLE;
}

static void go(m68k_fpcir_t *c, phase_t phase, uint32_t response)
{
    c->phase = (uint8_t)phase;
    c->response = (uint16_t)response;
}

static void violated(m68k_fpcir_t *c)
{
    go(c, REPORTS, TAKE_AMID | M68K_VEC_PROTOCOL);
}

static void expect(m68k_fpcir_t *c, uint32_t bytes, bool out)
{
    c->at = 0u;
    c->bytes = (uint8_t)bytes;
    c->out = out;
}

/* Whether an exception could come of it, so that the address is wanted. */
static uint32_t wants_pc(const m68k_fpcir_t *c)
{
    return (c->fpu.fpcr & M68K_FPEXC_ARITHMETIC) != 0u ? PASS_PC : 0u;
}

static uint32_t set_bits(uint32_t v)
{
    uint32_t n = 0u;

    for (; v != 0u; v &= v - 1u) {
        n++;
    }
    return n;
}

/* The primitive for `bytes` of an operand, with the addressing modes that
 * tables 7-5 and 7-7 allow. */
static uint32_t transfer(uint32_t bytes, bool out, bool address_too)
{
    const uint32_t modes = bytes > 4u ? 0x200u : address_too ? 0x300u : 0x100u;

    return TRANSFER_EA | modes | bytes | (out ? TO_PROGRAM : FROM_ANY);
}

static uint32_t format_of(uint32_t cmd)
{
    return (cmd >> 10) & 7u;
}

/* A command whose operands are all in the part. */
static bool wants_nothing(uint32_t cmd)
{
    return (cmd >> 13) == M68K_FPC_REG || m68k_fpu_is_constant(cmd);
}

static bool is_dynamic(uint32_t cmd)
{
    return (cmd & 0x0800u) != 0u;
}

/* FPn for the i-th bit of the list, from the left: FP7 first for a
 * predecrement, FP0 for the others. */
static uint32_t listed(uint32_t cmd, uint32_t i)
{
    return (cmd & 0x1000u) != 0u ? i : 7u - i;
}

static void list_ready(m68k_fpcir_t *c, uint32_t mask)
{
    const bool out = (c->command >> 13) == M68K_FPC_MOVEM_OUT;

    c->mask = (uint8_t)mask;
    expect(c, 12u * set_bits(c->mask), out);
    if (out) {
        uint32_t *w = c->w;

        for (uint32_t i = 0u; i < 8u; i++) {
            if ((c->mask & (0x80u >> i)) != 0u) {
                m68k_fpu_get_reg(&c->fpu, listed(c->command, i), w);
                w += 3;
            }
        }
    }
    go(c, LISTED, TRANSFER_REGS | (out ? TO_PROGRAM : 0u));
}

static void convert(m68k_fpcir_t *c, uint32_t k, uint64_t now)
{
    const uint32_t bytes = m68k_fpu_bytes[format_of(c->command)];
    uint32_t op[3] = {0u, 0u, 0u};

    c->vector = (uint8_t)m68k_fpu_store(&c->fpu, c->command, k, op);
    /* A byte or a word is at the top of the operand register. */
    c->w[0] = bytes < 4u ? op[0] << (32u - 8u * bytes) : op[0];
    c->w[1] = op[1];
    c->w[2] = op[2];
    expect(c, bytes, true);
    c->busy = now + m68k_fpu_periods(c->command);
}

/* A command, taken up when nothing is being executed any more. */
static void start(m68k_fpcir_t *c, uint32_t cmd)
{
    static const uint32_t none[3] = {0u, 0u, 0u};
    const uint32_t class = cmd >> 13;
    const uint32_t select = (cmd >> 10) & 7u;
    uint32_t vector = 0u;

    c->command = (uint16_t)cmd;
    c->commands++;
    if (class <= M68K_FPC_STORE) {
        vector = m68k_fpu_report(&c->fpu);
    }
    if (vector == 0u && class == M68K_FPC_UNDEFINED) {
        vector = M68K_VEC_FLINE;
    }
    if (vector == 0u && class <= M68K_FPC_EA && !m68k_fpu_is_constant(cmd) &&
        (cmd & 0x40u) != 0u) {
        vector = M68K_VEC_FLINE;
    }
    if (vector != 0u) {
        go(c, REPORTS, TAKE_BEFORE | vector);
        return;
    }
    if (wants_nothing(cmd)) {
        (void)m68k_fpu_operate(&c->fpu, cmd, none);
        expect(c, 0u, false);
        go(c, COMMANDED, NULL_WORKS | wants_pc(c));
        return;
    }
    switch (class) {
    case M68K_FPC_EA:
        expect(c, m68k_fpu_bytes[select], false);
        go(c, COMMANDED, transfer(c->bytes, false, false) | wants_pc(c));
        break;
    case M68K_FPC_STORE:
        if (select == M68K_FPF_PD) {
            expect(c, 4u, false);
            go(c, WANTS_DN, TRANSFER_DN | ((cmd >> 4) & 7u) | wants_pc(c));
        } else {
            go(c, COMMANDED, NULL_AGAIN | wants_pc(c));
        }
        break;
    case M68K_FPC_CR_IN:
    case M68K_FPC_CR_OUT: {
        const uint32_t which = select == 0u ? 1u : select;
        const uint32_t bytes = 4u * set_bits(which);
        const bool out = class == M68K_FPC_CR_OUT;
        uint32_t n = 0u;

        expect(c, bytes, out);
        for (uint32_t bit = 4u; bit != 0u; bit >>= 1) {
            if (out && (which & bit) != 0u) {
                c->w[n++] = m68k_fpu_get_control(&c->fpu, bit);
            }
        }
        go(c, COMMANDED, transfer(bytes, out, which == 1u));
        break;
    }
    default:
        if (is_dynamic(cmd)) {
            expect(c, 4u, false);
            go(c, WANTS_DN, TRANSFER_DN | ((cmd >> 4) & 7u));
        } else {
            list_ready(c, cmd & 0xFFu);
        }
        break;
    }
}

/* The last byte of an operand has gone. */
static void operand_done(m68k_fpcir_t *c, uint64_t now)
{
    const uint32_t cmd = c->command;
    const uint32_t class = cmd >> 13;
    const phase_t was = (phase_t)c->phase;

    go(c, IDLE, NULL_IDLE);
    if (was == RESTORING) {
        m68k_fpu_restore(&c->fpu, c->w);
        return;
    }
    if (was == SAVING) {
        return;
    }
    if (was == WANTS_DN) {
        if (class == M68K_FPC_STORE) {
            convert(c, c->w[0], now);
            go(c, CONVERTS, NULL_AGAIN);
        } else {
            list_ready(c, c->w[0] & 0xFFu);
        }
        return;
    }
    switch (class) {
    case M68K_FPC_EA: {
        const uint32_t bytes = m68k_fpu_bytes[format_of(cmd)];

        if (bytes < 4u) {
            c->w[0] >>= 32u - 8u * bytes;
        }
        (void)m68k_fpu_operate(&c->fpu, cmd, c->w);
        c->busy = now + m68k_fpu_periods(cmd);
        break;
    }
    case M68K_FPC_STORE:
        if (c->vector != 0u) {
            go(c, REPORTS, TAKE_AMID | c->vector);
        }
        break;
    case M68K_FPC_CR_IN: {
        const uint32_t select = (cmd >> 10) & 7u;
        const uint32_t *w = c->w;

        for (uint32_t bit = 4u; bit != 0u; bit >>= 1) {
            if (((select == 0u ? 1u : select) & bit) != 0u) {
                m68k_fpu_set_control(&c->fpu, bit, *w++);
            }
        }
        break;
    }
    case M68K_FPC_MOVEM_IN: {
        const uint32_t *w = c->w;

        for (uint32_t i = 0u; i < 8u; i++) {
            if ((c->mask & (0x80u >> i)) != 0u) {
                m68k_fpu_set_reg(&c->fpu, listed(cmd, i), w);
                w += 3;
            }
        }
        break;
    }
    default:
        break;
    }
}

static uint32_t read_response(m68k_fpcir_t *c, uint64_t now)
{
    const uint32_t r = c->response;
    const uint32_t class = c->command >> 13;

    if (c->phase == REPORTS) {
        return r; /* until the control register is written */
    }
    if (now < c->busy) {
        if (c->phase == IDLE) {
            return NULL_WORKS;
        }
        return NULL_AGAIN;
    }
    switch (c->phase) {
    case COMMANDED:
        /* What it says once it has said this. */
        if (wants_nothing(c->command)) {
            go(c, IDLE, NULL_IDLE);
            c->busy = now + m68k_fpu_periods(c->command);
        } else if (class == M68K_FPC_STORE) {
            convert(c, 0u, now);
            go(c, CONVERTS, NULL_AGAIN);
        } else {
            go(c, OPERANDS, NULL_AGAIN);
        }
        return r;
    case CONVERTS:
        go(c, OPERANDS, NULL_AGAIN);
        return transfer(c->bytes, true, false);
    case WANTS_DN:
    case LISTED:
        c->response = NULL_AGAIN;
        if (c->phase == LISTED && c->bytes == 0u) {
            go(c, IDLE, NULL_IDLE); /* a list of none */
        }
        return r;
    case CONDITIONED:
        go(c, IDLE, NULL_IDLE);
        return r;
    default:
        return r;
    }
}

/* `size` bytes of the operand, wherever in the register the program put
 * them: the part counts, and a bus of 16 bits brings a long word in two. */
static uint32_t operand(m68k_fpcir_t *c, uint32_t size, uint32_t val, bool out,
                        uint64_t now)
{
    uint32_t r = 0u;

    if (c->out != out || c->at >= c->bytes ||
        (c->phase != OPERANDS && c->phase != WANTS_DN && c->phase != LISTED &&
         c->phase != SAVING && c->phase != RESTORING)) {
        violated(c);
        return ~0u;
    }
    for (uint32_t i = 0u; i < size; i++) {
        const uint32_t from = 8u * (size - 1u - i);
        const uint32_t to = 24u - 8u * (c->at & 3u);
        uint32_t *w = &c->w[c->at / 4u];

        if (c->at >= c->bytes) {
            r |= 0xFFu << from; /* wider than what was left */
            continue;
        }
        if (out) {
            r |= ((*w >> to) & 0xFFu) << from;
        } else {
            *w = (*w & ~(0xFFu << to)) | (((val >> from) & 0xFFu) << to);
        }
        c->at++;
    }
    if (c->at >= c->bytes) {
        operand_done(c, now);
    }
    return r;
}

static uint32_t read_save(m68k_fpcir_t *c, uint64_t now)
{
    uint32_t frame[M68K_FPU_FRAME_WORDS];
    uint32_t words;

    if (c->phase == SAVING || c->phase == RESTORING) {
        return 0x0200u; /* invalid */
    }
    if (now < c->busy) {
        return 0x0100u; /* not ready, come again */
    }
    words = m68k_fpu_save(&c->fpu, frame);
    /* From the last long word to the first: the program stores them down
     * towards the format word. */
    for (uint32_t i = 1u; i < words; i++) {
        c->w[i - 1u] = frame[words - i];
    }
    expect(c, 4u * (words - 1u), true);
    go(c, words > 1u ? SAVING : IDLE, NULL_IDLE);
    return frame[0] >> 16;
}

static void write_restore(m68k_fpcir_t *c, uint32_t format)
{
    const int32_t words = m68k_fpu_frame_words(&c->fpu, format << 16);

    c->busy = 0u;
    c->restore = (uint16_t)(words < 0 ? 0x0200u : format);
    go(c, IDLE, NULL_IDLE);
    if (words < 0) {
        return;
    }
    if (words == 0) {
        m68k_fpu_reset(&c->fpu);
        return;
    }
    c->w[0] = format << 16;
    expect(c, 4u * (uint32_t)words + 4u, false);
    c->at = 4u;
    go(c, RESTORING, NULL_IDLE);
}

uint32_t m68k_fpcir_read(m68k_fpcir_t *c, uint32_t offset, uint32_t size,
                         uint64_t now)
{
    uint32_t v;

    if ((offset & ~3u) == OPERAND) {
        return operand(c, size, 0u, true, now);
    }
    if (size == 4u) {
        v = m68k_fpcir_read(c, offset, 2u, now) << 16;
        return v | m68k_fpcir_read(c, offset + 2u, 2u, now);
    }
    switch (offset & ~1u) {
    case RESPONSE:
        v = read_response(c, now);
        break;
    case SAVE:
        v = read_save(c, now);
        break;
    case RESTORE:
        v = c->restore;
        break;
    case SELECT:
        v = 0u;
        if (c->phase == LISTED) {
            v = (uint32_t)c->mask << 8;
        } else {
            violated(c);
        }
        break;
    default:
        v = 0xFFFFu; /* written only, or nothing */
        break;
    }
    return size == 1u ? (v >> ((offset & 1u) != 0u ? 0u : 8u)) & 0xFFu : v;
}

static void write_condition(m68k_fpcir_t *c, uint32_t predicate)
{
    uint32_t vector = m68k_fpu_report(&c->fpu);
    bool yes = false;

    if (vector != 0u) {
        go(c, REPORTS, TAKE_BEFORE | vector);
        return;
    }
    vector = m68k_fpu_condition(&c->fpu, predicate & 0x3Fu, &yes);
    if (vector != 0u) {
        go(c, REPORTS, TAKE_BEFORE | PASS_PC | vector);
        return;
    }
    go(c, CONDITIONED, NULL_FALSE | (yes ? 1u : 0u));
}

void m68k_fpcir_write(m68k_fpcir_t *c, uint32_t offset, uint32_t size,
                      uint32_t val, uint64_t now)
{
    if ((offset & ~3u) == OPERAND) {
        (void)operand(c, size, val, false, now);
        return;
    }
    if ((offset & ~3u) == ADDRESS) {
        /* A bus of 16 bits brings the halves one after the other. */
        const uint32_t at = 32u - 8u * ((offset & 3u) + size);
        const uint32_t mask = size == 4u ? ~0u : ((1u << (8u * size)) - 1u) << at;

        m68k_fpu_set_control(&c->fpu, 1u,
                             (c->fpu.fpiar & ~mask) | ((val << at) & mask));
        return;
    }
    if (size == 4u) {
        m68k_fpcir_write(c, offset, 2u, val >> 16, now);
        m68k_fpcir_write(c, offset + 2u, 2u, val & 0xFFFFu, now);
        return;
    }
    if (size == 1u) {
        val *= 0x0101u; /* on both halves of the bus */
    }
    switch (offset & ~1u) {
    case CONTROL:
        /* The 68881 takes any value for an abort, which acknowledges an
         * exception as well. */
        c->busy = 0u;
        if (c->fpu.model == M68K_FPU_68881) {
            c->fpu.pending = false;
        }
        go(c, IDLE, NULL_IDLE);
        break;
    case RESTORE:
        write_restore(c, val);
        break;
    case COMMAND:
    case CONDITION:
        if (c->phase != IDLE) {
            violated(c);
        } else if ((offset & ~1u) == COMMAND) {
            start(c, val);
        } else {
            write_condition(c, val);
        }
        break;
    default:
        break; /* the operation word and the operand address: ignored */
    }
}
