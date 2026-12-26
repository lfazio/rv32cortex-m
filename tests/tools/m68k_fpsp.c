/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_fpsp.c - a 68040 with Motorola's floating-point package in it, one
 * command word a line.
 *
 *     m68k-fpsp FPSP.BIN < cases
 *
 * The lines are m68k-fpu's, in and out, and so tests/m68k-check/fpu.py has
 * the answers: with the package a program finds in a 68040 what it found in
 * a 68881. Here the command is an instruction, of a user's program and of a
 * supervisor's by turns, with its operand wherever it can be; an FNOP after
 * it brings out what it left waiting, and TRAP #0 ends it. What the package
 * does in between is its own affair, but for the integer registers and the
 * stack, which must be as they were: a line that starts `!` says which was
 * not. The exceptional operand is printed as zeros, and the vector is that
 * of the user's handler the package went to.
 *
 * tests/m68k-check/fpsp_build.py makes the image, and fpsp_shell.S is what
 * is round the package in it.
 */
#include "emu/emu_bus.h"
#include "m68k/m68k_cpu.h"

#include <stdio.h>
#include <string.h>

#define SIZE 0x80000u
#define SEEN 0x400u /* fpsp_shell.S's, behind the vectors */
#define SUPER_STACK 0x40000u
#define USER_STACK 0x50000u
#define PROGRAM 0x60000u
#define OPERAND 0x70000u
#define DONE 255u

static uint8_t g_mem[SIZE];
static uint8_t g_image[0x20000];
static size_t g_image_len;
static emu_bus_t g_bus;
static m68k_cpu_t g_cpu;

static uint32_t get(uint32_t at, uint32_t size)
{
    uint32_t v = 0u;

    for (uint32_t i = 0u; i < size; i++) {
        v = (v << 8) | g_mem[at + i];
    }
    return v;
}

static void put(uint32_t at, uint32_t size, uint32_t v)
{
    for (uint32_t i = 0u; i < size; i++) {
        g_mem[at + i] = (uint8_t)(v >> (8u * (size - 1u - i)));
    }
}

/* Where an operand is: what the instruction's last six bits say, the words
 * behind it, and what A0 is before and after. */
typedef enum { AT_AN, AT_POST, AT_PRE, AT_DISP, AT_ABS, AT_IMM, AT_DN, PLACES } place_t;

typedef struct {
    uint32_t ea, before, after;
    place_t place;
} where_t;

static where_t somewhere(uint32_t turn, uint32_t bytes, bool store)
{
    where_t w = {.before = OPERAND, .after = OPERAND, .place = (place_t)(turn % PLACES)};

    if ((w.place == AT_IMM && store) || (w.place == AT_DN && bytes > 4u)) {
        w.place = AT_AN;
    }
    switch (w.place) {
    case AT_AN:
        w.ea = 0x10u;
        break;
    case AT_POST:
        w.ea = 0x18u;
        w.after = OPERAND + bytes;
        break;
    case AT_PRE:
        w.ea = 0x20u;
        w.before = OPERAND + bytes;
        break;
    case AT_DISP:
        w.ea = 0x28u;
        w.before = w.after = OPERAND - 0x1234u;
        break;
    case AT_ABS:
        w.ea = 0x39u;
        break;
    case AT_IMM:
        w.ea = 0x3Cu;
        break;
    default:
        w.ea = 0u; /* D0 */
        break;
    }
    return w;
}

int main(int argc, char **argv)
{
    m68k_cpu_t *const c = &g_cpu;
    m68k_fpu_t *const f = &c->ext.fpu;
    char line[256];
    uint32_t turn = 0u;
    FILE *in;

    if (argc != 2 || (in = fopen(argv[1], "rb")) == NULL) {
        fputs("usage: m68k-fpsp FPSP.BIN < cases\n", stderr);
        return 2;
    }
    g_image_len = fread(g_image, 1u, sizeof(g_image), in);
    (void)fclose(in);
    if (g_image_len < SEEN || g_image_len == sizeof(g_image)) {
        fputs("m68k-fpsp: that is not the image\n", stderr);
        return 2;
    }
    emu_bus_init(&g_bus);
    emu_bus_set_big_endian(&g_bus, true);
    if (!emu_bus_add_ram(&g_bus, "ram", 0u, g_mem, SIZE)) {
        return 2;
    }
    m68k_cpu_init(c, &g_bus);
    m68020_set_model(c, M68K_MODEL_68040, M68K_FPU_68040);
    memcpy(g_mem, g_image, g_image_len);

    while (fgets(line, sizeof line, stdin) != NULL) {
        unsigned w[10] = {0u};
        uint32_t reg[3];
        uint32_t want[16];
        uint32_t at = PROGRAM;
        uint32_t cmd;
        uint32_t class;
        uint32_t bytes;
        uint32_t seen;
        uint32_t ran = 0u;
        where_t o = {0};
        bool super;
        const char *wrong = NULL;
        const int n = sscanf(line, "%x %x %x %x %x %x %x %x %x %x", &w[0], &w[1], &w[2],
                             &w[3], &w[4], &w[5], &w[6], &w[7], &w[8], &w[9]);

        if (n < 9) {
            puts("? short");
            continue;
        }
        cmd = w[0];
        class = cmd >> 13;
        bytes = m68k_fpu_bytes[(cmd >> 10) & 7u];
        turn++;
        super = (turn / PLACES) % 2u != 0u;

        m68k_cpu_reset(c, PROGRAM);
        m68k_set_sr(c, M68K_SR_S);
        m68k_set_usp(c, USER_STACK);
        m68020_set_isp(c, SUPER_STACK);
        m68k_set_sr(c, super ? M68K_SR_S : 0u);
        for (uint32_t i = 0u; i < 15u; i++) {
            c->r[i] = 0x01010101u * (0x40u + i);
        }
        put(SEEN, 4u, 0u);
        memset(&g_mem[OPERAND - 16u], 0xA5, 48u);

        if ((class == M68K_FPC_EA && !m68k_fpu_is_constant(cmd)) || class == M68K_FPC_STORE) {
            o = somewhere(turn, bytes, class == M68K_FPC_STORE);
            if (o.ea != 0u) {
                c->r[M68K_A0] = o.before;
            }
        }
        if (class == M68K_FPC_STORE && ((cmd >> 10) & 7u) == M68K_FPF_PD) {
            c->r[(cmd >> 4) & 7u] = w[9];
        }
        put(at, 2u, 0xF200u | o.ea);
        put(at + 2u, 2u, cmd);
        at += 4u;
        if (o.place == AT_DISP && o.ea != 0u) {
            put(at, 2u, 0x1234u);
            at += 2u;
        } else if (o.place == AT_ABS && o.ea != 0u) {
            put(at, 4u, OPERAND);
            at += 4u;
        }
        if (class == M68K_FPC_EA && !m68k_fpu_is_constant(cmd)) {
            uint32_t to = OPERAND;

            if (o.ea == 0u) {
                c->r[0] = (bytes == 4u) ? w[6]
                                        : (c->r[0] << (8u * bytes)) |
                                              (w[6] & (0xFFFFFFFFu >> (32u - 8u * bytes)));
            } else if (o.place == AT_IMM) {
                to = at;
                at += (bytes == 1u) ? 2u : bytes;
                put(to, 2u, 0u);
                to += (bytes == 1u) ? 1u : 0u;
            }
            if (o.ea != 0u) {
                for (uint32_t i = 0u; i < bytes; i += 4u) {
                    put(to + i, (bytes < 4u) ? bytes : 4u, w[6u + i / 4u]);
                }
            }
        }
        put(at, 4u, 0xF2800000u);
        put(at + 4u, 2u, 0x4E40u);

        m68k_fpu_reset(f);
        m68k_fpu_set_control(f, 4u, w[1]);
        m68k_fpu_set_control(f, 2u, w[2]);
        for (uint32_t i = 0u; i < 3u; i++) {
            reg[i] = w[3u + i];
        }
        m68k_fpu_set_reg(f, (cmd >> 7) & 7u, reg);
        if (class == M68K_FPC_REG) {
            for (uint32_t i = 0u; i < 3u; i++) {
                reg[i] = w[6u + i];
            }
            m68k_fpu_set_reg(f, (cmd >> 10) & 7u, reg);
        }
        memcpy(want, c->r, sizeof(want));
        if (o.ea != 0u) {
            want[M68K_A0] = o.after;
        }

        while (c->state == EMU_STATE_RUNNING && ran < 4000000u) {
            uint32_t k = 0u;

            (void)m68020_run(c, 1000u, &k);
            ran += (k == 0u) ? 1000u : k;
        }
        seen = get(SEEN, 4u);

        if (class == M68K_FPC_STORE) {
            const uint32_t mask = 0xFFFFFFFFu >> ((bytes < 4u) ? 32u - 8u * bytes : 0u);

            memset(reg, 0, sizeof(reg));
            for (uint32_t i = 0u; i < bytes; i += 4u) {
                reg[i / 4u] = get(OPERAND + i, (bytes < 4u) ? bytes : 4u);
            }
            if (o.ea == 0u) {
                reg[0] = c->r[0] & mask;
                want[0] = (want[0] & ~mask) | reg[0];
            }
        } else {
            m68k_fpu_get_reg(f, (cmd >> 7) & 7u, reg);
        }
        if (c->state != EMU_STATE_WFI || seen == 0u || seen == 254u) {
            wrong = "it did not end";
        } else if (memcmp(want, c->r, 15u * sizeof(want[0])) != 0) {
            wrong = "an integer register";
        } else if (seen == DONE && c->r[M68K_SP] != SUPER_STACK - 8u) {
            wrong = "the stack";
        } else if (seen == DONE && f->null) {
            wrong = "a state that is still null";
        }
        if (wrong != NULL) {
            printf("! %s: pc %x, seen %u, sp %x, %s\n", wrong, (unsigned)c->pc, (unsigned)seen,
                   (unsigned)c->r[M68K_SP], super ? "supervisor" : "user");
            continue;
        }
        printf("%08x %08x %08x %08x 00000000 00000000 00000000 0 %u", (unsigned)reg[0],
               (unsigned)reg[1], (unsigned)reg[2], (unsigned)m68k_fpu_get_control(f, 2u),
               (unsigned)((seen == DONE) ? 0u : seen));
        if (class != M68K_FPC_STORE && (cmd & 0x78u) == 0x30u) {
            m68k_fpu_get_reg(f, cmd & 7u, reg);
            printf(" %08x %08x %08x", (unsigned)reg[0], (unsigned)reg[1], (unsigned)reg[2]);
        }
        putchar('\n');
    }
    return 0;
}
