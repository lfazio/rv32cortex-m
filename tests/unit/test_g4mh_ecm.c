/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_g4mh_ecm.c - the Error Control Module, RH850/U2B section 56, by its
 * registers, with the interrupt controllers of three cores behind it.
 *
 * What a guest sees of it -- FEINT taken, a reset, on both backends -- is in
 * test_g4mh.c, with the watchdogs.
 */

#include "tests.h"

#include <string.h>

#include "g4mh/g4mh_cpu.h"
#include "g4mh/g4mh_ecm.h"
#include "g4mh/g4mh_intc.h"
#include "g4mh/g4mh_ostm.h"

/*
 * Table 56.11, the U2B6's column of it: what each error can do, a bit a
 * column in the manual's order. Taken from the manual's text by a script
 * and not from g4mh_ecm.c, whose masks are a rule and exceptions to it.
 * The trigger's column is the ports': the errors of its note 1 (2, 11, 33
 * and 34) have the PIC's Hi-Z control alone, and that goes with the output.
 */
#define T_FLAG 0x01u
#define T_EI 0x02u
#define T_FE 0x04u
#define T_RESET 0x08u
#define T_OUT 0x10u
#define T_TRIG 0x20u
#define T_DELAY 0x40u
#define T_PSEUDO 0x80u

/* clang-format off */
static const uint8_t k_table[320] = {
    0x01, 0x00, 0x11, 0x21, 0x21, 0x21, 0x00, 0x00, 0x00, 0x00, 0x00, 0x99, 0x00, 0x00, 0x00, 0x00, /* 0 */
    0x00, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, /* 16 */
    0xFF, 0x91, 0x91, 0x00, 0xFF, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, /* 32 */
    0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x00, 0xFF, 0xFF, 0xFF, 0x00, /* 48 */
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xBF, 0xBF, 0xBF, 0xBF, 0xBF, 0xBF, 0xBF, 0xBF, 0xBF, /* 64 */
    0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 80 */
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, /* 96 */
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 112 */
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, /* 128 */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, /* 144 */
    0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, /* 160 */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, /* 176 */
    0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, /* 192 */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 208 */
    0xFF, 0xFF, 0x00, 0xFF, 0xFF, 0xBF, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0x00, 0xFF, 0x00, 0x00, 0x00, /* 224 */
    0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xCF, /* 240 */
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xBF, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0x00, 0xFF, 0x00, 0x00, 0x00, /* 256 */
    0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xCF, /* 272 */
    0x00, 0x00, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0x00, 0xFF, 0x00, 0x00, 0x00, /* 288 */
    0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xCF, /* 304 */
};
/* clang-format on */

static g4mh_ecm_t g_e;
static g4mh_cpu_t g_cpu[3];
static g4mh_intc_t g_ic[3];
static g4mh_intc2_t g_ic2;
static g4mh_ostm_t g_os;
static int g_reset; /* the last error that asked for one, or -1 */
static unsigned g_resets;

static void on_reset(void *ctx, unsigned error)
{
    (void)ctx;
    g_reset = (int)error;
    g_resets++;
}

static uint32_t rd(uint32_t off)
{
    uint32_t v = 0xDEADBEEFu;

    CHECK_EQ(g4mh_ecm_ops.read(&g_e, off, 4u, &v), EMU_FAULT_NONE);
    return v;
}

static void wr(uint32_t off, uint32_t v)
{
    CHECK_EQ(g4mh_ecm_ops.write(&g_e, off, 4u, v), EMU_FAULT_NONE);
}

static uint32_t flags(unsigned j) /* the two halves must agree */
{
    const uint32_t m = rd(G4MH_ECMM + G4MH_ECM_ESSTR(j));

    CHECK_EQ(rd(G4MH_ECMC + G4MH_ECM_ESSTR(j)), m);
    return m;
}

/* ERROROUT_M: true is high, no error. */
static bool pin(void)
{
    return (rd(G4MH_ECMM + G4MH_ECM_ESSTR(0u)) & 1u) != 0u;
}

/* Is channel `ch` of core `pe` requested? And take it back. */
static bool took(unsigned pe, uint32_t ch)
{
    const bool r = (g_ic[pe].chan[ch] & G4MH_EEIC_EIRF) != 0u;

    g_ic[pe].chan[ch] &= ~(G4MH_EEIC_EIRF | G4MH_EEIC_EIOV);
    return r;
}

static bool took_fe(unsigned pe)
{
    const uint32_t f = g_ic[pe].feintf;

    CHECK((f & ~G4MH_FEINT_ECM) == 0u);
    g_ic[pe].feintf = 0u;
    return f != 0u;
}

static void out_of_reset(void)
{
    memset(g_cpu, 0, sizeof(g_cpu));
    for (unsigned pe = 0u; pe < 3u; pe++) {
        g_cpu[pe].coreid = (uint8_t)pe;
        g4mh_intc_init(&g_ic[pe], &g_cpu[pe], pe == 0u ? NULL : &g_ic[0],
                       pe == 0u ? &g_ic2 : NULL);
    }
    g4mh_ostm_init(&g_os, NULL, 0u);
    memset(&g_e, 0xA5, sizeof(g_e));
    g4mh_ecm_init(&g_e, &g_os, on_reset, NULL);
    for (unsigned pe = 0u; pe < 3u; pe++) {
        g4mh_ecm_attach(&g_e, pe, &g_ic[pe]);
    }
    g_reset = -1;
    g_resets = 0u;
}

static void unlock(void)
{
    wr(G4MH_ECM_KCPROT, 0xA5A5A501u);
}

/* The error output and the triggers put to their normal level, both. */
static void clear_outputs(void)
{
    wr(G4MH_ECM_PEM, 3u);
    for (uint32_t half = G4MH_ECMM; half <= G4MH_ECMC; half += 0x1000u) {
        wr(half + G4MH_ECM_ECLR, 1u);
        for (unsigned n = 0u; n < 3u; n++) {
            wr(half + G4MH_ECM_ECLRN(n), 1u);
        }
    }
    wr(G4MH_ECM_PEM, 0u);
}

static void all_words(uint32_t (*reg)(unsigned), uint32_t v)
{
    for (unsigned j = 0u; j < 10u; j++) {
        wr(reg(j), v);
    }
}

static uint32_t iscfg(unsigned j) { return G4MH_ECM_ISCFG(j); }
static uint32_t incfg0(unsigned j) { return G4MH_ECM_INCFG(0u, j); }
static uint32_t incfg1(unsigned j) { return G4MH_ECM_INCFG(1u, j); }
static uint32_t incfg2(unsigned j) { return G4MH_ECM_INCFG(2u, j); }
static uint32_t ircfg(unsigned j) { return G4MH_ECM_IRCFG(j); }
static uint32_t emk(unsigned j) { return G4MH_ECM_EMK(j); }
static uint32_t etmk0(unsigned j) { return G4MH_ECM_ETMK(0u, j); }
static uint32_t etmk1(unsigned j) { return G4MH_ECM_ETMK(1u, j); }
static uint32_t etmk2(unsigned j) { return G4MH_ECM_ETMK(2u, j); }
static uint32_t dtmcfg(unsigned j) { return G4MH_ECM_DTMCFG(j); }
static uint32_t esstc(unsigned j) { return G4MH_ECM_ESSTC(j); }

/* ------------------------------------------------------------------ */

static void test_reset_values(void)
{
    out_of_reset();
    CHECK_EQ(rd(G4MH_ECM_EPCFG), 0u);
    CHECK_EQ(rd(G4MH_ECM_KCPROT), 0u);
    CHECK_EQ(rd(G4MH_ECM_DTMCTL), 0u);
    CHECK_EQ(rd(G4MH_ECM_DTMR), 0u);
    CHECK_EQ(rd(G4MH_ECM_DTMCMP), 0u);
    CHECK_EQ(rd(G4MH_ECM_EOCCFG), 0u);
    CHECK_EQ(rd(G4MH_ECM_PEM), 0u);
    for (unsigned j = 0u; j < 10u; j++) {
        CHECK_EQ(rd(iscfg(j)), 0u);
        CHECK_EQ(rd(incfg0(j)) | rd(incfg1(j)) | rd(incfg2(j)), 0u);
        CHECK_EQ(rd(ircfg(j)), j == 7u ? 0x10u : 0u); /* WDTB0's */
        CHECK_EQ(rd(emk(j)), 0u);
        CHECK_EQ(rd(etmk0(j)) & rd(etmk1(j)) & rd(etmk2(j)), 0xFFFFFFFFu);
        CHECK_EQ(rd(dtmcfg(j)), 0u);
        CHECK_EQ(rd(esstc(j)) | rd(G4MH_ECM_PE(j)), 0u); /* write only */
        CHECK_EQ(flags(j), 0u); /* and the output pin low */
    }
    for (unsigned n = 0u; n < 3u; n++) {
        CHECK_EQ(rd(G4MH_ECM_ETCCFG(n)), 0u);
        CHECK(!g_e.half[0].trig[n] && !g_e.half[1].trig[n]);
    }
    /* All that is not a flag of a half's reads as nought, set or not. */
    for (unsigned pass = 0u; pass < 2u; pass++) {
        for (uint32_t off = 0u; off < 0x1000u; off += 4u) {
            if (off < 0x48u || off >= 0x70u) {
                CHECK_EQ(rd(G4MH_ECMM + off) | rd(G4MH_ECMC + off), 0u);
            }
        }
        unlock();
        clear_outputs();
        wr(G4MH_ECMC + G4MH_ECM_ESET, 1u);
    }
    wr(G4MH_ECM_KCPROT, 0xA5A5A500u);
    uint32_t v;
    CHECK(g4mh_ecm_ops.read(&g_e, G4MH_ECM_EMK(1u), 2u, &v) != EMU_FAULT_NONE);
    CHECK(g4mh_ecm_ops.write(&g_e, G4MH_ECM_PEM, 1u, 3u) != EMU_FAULT_NONE);
    CHECK_EQ(rd(G4MH_ECM_PEM), 0u);
}

/*
 * Every register that is kept as written: where it is, and which of its bits
 * can be. All of them written with a value of their own first, so that two
 * at one place, or one at another's, reads another's value.
 */
static void test_registers(void)
{
    struct {
        uint32_t off, mask;
    } reg[128];
    unsigned n = 0u;

    out_of_reset();
    for (unsigned j = 0u; j < 10u; j++) {
        const uint32_t first = j == 0u ? 0xFFF00000u : 0xFFFFFFFFu;

        reg[n].off = 0x004u + 4u * j, reg[n++].mask = ~0u;
        for (unsigned i = 0u; i < 3u; i++) {
            reg[n].off = 0x040u + 0x3Cu * i + 4u * j, reg[n++].mask = ~0u;
        }
        reg[n].off = 0x220u + 4u * j, reg[n++].mask = ~0u;
        reg[n].off = 0x25Cu + 4u * j;
        reg[n++].mask = j == 0u ? 0xFFF00800u : ~0u;
        for (unsigned k = 0u; k < 3u; k++) {
            reg[n].off = 0x298u + 0x3Cu * k + 4u * j, reg[n++].mask = first;
        }
        reg[n].off = 0x500u + 4u * j, reg[n++].mask = ~0u;
    }
    reg[n].off = 0x4FCu, reg[n++].mask = 0x00FFFFFFu;
    reg[n].off = 0x71Cu, reg[n++].mask = 0x80FFFFFFu;
    for (unsigned k = 0u; k < 3u; k++) {
        reg[n].off = 0x720u + 4u * k, reg[n++].mask = 0x80FFFFFFu;
    }
    CHECK_EQ(n, 105u);

    /* Locked, by reset or by a key that is not the key, nothing moves. */
    for (unsigned pass = 0u; pass < 3u; pass++) {
        if (pass == 1u) {
            unlock();
            CHECK_EQ(rd(G4MH_ECM_KCPROT), 1u);
            wr(G4MH_ECM_KCPROT, 0xA5A5A500u);
        } else if (pass == 2u) {
            wr(G4MH_ECM_KCPROT, 0xA5A5A401u);
            wr(G4MH_ECM_KCPROT, 0x00000001u);
            wr(G4MH_ECM_KCPROT, 0xA5A5A503u);
        }
        CHECK_EQ(rd(G4MH_ECM_KCPROT), 0u);
        for (unsigned i = 0u; i < n; i++) {
            const uint32_t was = rd(reg[i].off);

            wr(reg[i].off, ~was);
            CHECK_EQ(rd(reg[i].off), was);
        }
        wr(G4MH_ECM_EPCFG, 1u);
        CHECK_EQ(rd(G4MH_ECM_EPCFG), 0u);
        wr(G4MH_ECM_DTMCTL, 1u);
        CHECK_EQ(rd(G4MH_ECM_DTMCTL), 0u);
        wr(G4MH_ECM_PE(1u), 1u);
        wr(G4MH_ECMM + G4MH_ECM_ESET, 1u);
        wr(G4MH_ECMM + G4MH_ECM_ECLR, 1u);
        CHECK_EQ(flags(0u) | flags(1u), 0u);
        CHECK(!pin());
    }
    /* A key that is not one does not lock it either. */
    unlock();
    wr(G4MH_ECM_KCPROT, 0xA5A5A400u);
    CHECK_EQ(rd(G4MH_ECM_KCPROT), 1u);

    for (unsigned i = 0u; i < n; i++) {
        /* What cannot be written: 0, but in the triggers' masks 1. */
        const bool etmk = reg[i].off >= 0x298u && reg[i].off < 0x34Cu;
        const uint32_t fixed = etmk ? ~reg[i].mask : 0u;

        wr(reg[i].off, 0u);
        CHECK_EQ(rd(reg[i].off), fixed);
        wr(reg[i].off, 0xFFFFFFFFu);
        CHECK_EQ(rd(reg[i].off), reg[i].mask | fixed);
    }
    for (unsigned i = 0u; i < n; i++) {
        wr(reg[i].off, 0x9E3779B1u * (i + 1u));
    }
    for (unsigned i = 0u; i < n; i++) {
        CHECK_EQ((rd(reg[i].off) ^ (0x9E3779B1u * (i + 1u))) & reg[i].mask, 0u);
    }
    wr(G4MH_ECM_EPCFG, 0xFFFFFFFFu);
    CHECK_EQ(rd(G4MH_ECM_EPCFG), 1u);

    /* The mask of the comparison is not protected. */
    out_of_reset();
    wr(G4MH_ECM_PEM, 0xFFFFFFFFu);
    CHECK_EQ(rd(G4MH_ECM_PEM), 3u);
}

/* Table 56.11, each error against each column: enabled, and not. */
static void test_whole_table(void)
{
    unsigned real = 0u;

    for (unsigned number = 0u; number < 352u; number++) {
        const uint32_t t = number < 320u ? k_table[number] : 0u;
        const unsigned j = number / 32u;
        const uint32_t bit = 1u << (number % 32u);
        /* Its number is the ECM's own: nothing outside raises it. */
        const bool own = number == 0u || (number >= 2u && number <= 5u);
        const bool can = t != 0u && !own;

        real += t != 0u;

        /* All it can do, asked for: EI level first. */
        out_of_reset();
        unlock();
        clear_outputs();
        all_words(ircfg, 0u);
        g4mh_ecm_error(&g_e, number);
        if (j < 10u) {
            CHECK_EQ(flags(j) & ~(j == 0u ? 1u : 0u), can ? bit : 0u);
        }
        CHECK_EQ(pin(), !(can && (t & T_OUT) != 0u));
        for (unsigned n = 0u; n < 3u; n++) { /* masked out of reset */
            CHECK(!g_e.half[0].trig[n] && !g_e.half[1].trig[n]);
        }
        for (unsigned pe = 0u; pe < 3u; pe++) {
            CHECK(!took(pe, 8u) && !took(pe, 9u) && !took_fe(pe));
        }
        CHECK_EQ(g_resets, 0u);

        out_of_reset();
        unlock();
        clear_outputs();
        all_words(incfg0, ~0u);
        all_words(incfg1, ~0u);
        all_words(incfg2, ~0u);
        all_words(ircfg, ~0u);
        all_words(etmk0, 0u);
        all_words(etmk1, 0u);
        all_words(etmk2, 0u);
        all_words(dtmcfg, ~0u);
        wr(G4MH_ECM_DTMCMP, 0xFFFFFFu);
        g4mh_ecm_error(&g_e, number);
        for (unsigned pe = 0u; pe < 3u; pe++) {
            const bool ei = can && (t & T_EI) != 0u;
            const bool lock_step = number == 224u + 32u * pe;

            CHECK_EQ(took(pe, 8u), ei && !lock_step);
            CHECK_EQ(took(pe, 9u), ei && lock_step);
            CHECK(!took_fe(pe));
        }
        CHECK_EQ(g_resets, can && (t & T_RESET) != 0u ? 1u : 0u);
        CHECK_EQ(g_reset, can && (t & T_RESET) != 0u ? (int)number : -1);
        CHECK_EQ(pin(), !(can && (t & T_OUT) != 0u));
        for (unsigned n = 0u; n < 3u; n++) {
            CHECK_EQ(g_e.half[0].trig[n], can && (t & T_TRIG) != 0u);
            CHECK_EQ(g_e.half[1].trig[n], can && (t & T_TRIG) != 0u);
        }
        CHECK_EQ(rd(G4MH_ECM_DTMCTL),
                 can && (t & T_DELAY) != 0u ? 0x11u : 0u);

        /* FE level, each output masked, by the pseudo error's register. */
        if (j >= 10u) {
            continue;
        }
        out_of_reset();
        unlock();
        clear_outputs();
        all_words(iscfg, ~0u);
        all_words(incfg0, ~0u);
        all_words(incfg1, 0u);
        all_words(incfg2, ~0u);
        all_words(emk, ~0u);
        wr(G4MH_ECM_PE(j), bit);
        CHECK_EQ(flags(j) & bit & (j == 0u ? ~1u : ~0u),
                 (t & T_PSEUDO) != 0u ? bit : 0u);
        for (unsigned pe = 0u; pe < 3u; pe++) {
            CHECK_EQ(took_fe(pe), pe != 1u && (t & T_FE) != 0u);
            CHECK(!took(pe, 8u) && !took(pe, 9u));
        }
        CHECK(pin()); /* what can be seen at all can be masked */
        CHECK_EQ(rd(G4MH_ECM_DTMCTL), 0u);
    }
    CHECK_EQ(real, 152u);
}

/* An enable is its own error's and its own core's, and so is each mask. */
static void test_one_bit_each(void)
{
    static const unsigned k_num[] = {24u,  32u,  95u + 1u, 143u, 159u,
                                     191u, 192u, 233u,     265u, 297u};

    for (unsigned a = 0u; a < sizeof(k_num) / sizeof(k_num[0]); a++) {
        const unsigned j = k_num[a] / 32u;
        const uint32_t bit = 1u << (k_num[a] % 32u);

        CHECK_EQ(k_table[k_num[a]], 0xFFu);
        out_of_reset();
        unlock();
        clear_outputs();
        /* All but it. */
        all_words(incfg0, ~0u);
        all_words(incfg2, ~0u);
        all_words(ircfg, ~0u);
        all_words(dtmcfg, ~0u);
        wr(incfg0(j), ~bit);
        wr(incfg2(j), ~bit);
        wr(ircfg(j), ~bit);
        wr(emk(j), bit);
        all_words(etmk1, 0u);
        wr(etmk1(j), bit);
        g4mh_ecm_error(&g_e, k_num[a]);
        CHECK(!took(0u, 8u) && !took(1u, 8u) && !took(2u, 8u));
        CHECK_EQ(g_resets, 0u);
        CHECK(pin());
        CHECK(!g_e.half[0].trig[0] && !g_e.half[0].trig[1]);
        CHECK_EQ(rd(G4MH_ECM_DTMCTL), 0u); /* only with an interrupt */

        /* And it alone; a mask taken off lets the flag that is up through. */
        all_words(incfg0, 0u);
        all_words(incfg2, 0u);
        all_words(ircfg, 0u);
        all_words(dtmcfg, 0u);
        wr(emk(j), 0u);
        CHECK(!pin());
        wr(etmk1(j), ~bit);
        CHECK(!g_e.half[0].trig[0] && g_e.half[0].trig[1] &&
              g_e.half[1].trig[1] && !g_e.half[0].trig[2]);
        wr(incfg1(j), bit);
        wr(ircfg(j), bit);
        g4mh_ecm_error(&g_e, k_num[a]); /* again, its flag still up */
        CHECK(!took(0u, 8u) && took(1u, 8u) && !took(2u, 8u));
        CHECK_EQ(g_reset, (int)k_num[a]);
        CHECK_EQ(rd(G4MH_ECM_DTMCTL), 0u);
        wr(iscfg(j), bit);
        g4mh_ecm_error(&g_e, k_num[a]);
        CHECK(took_fe(1u) && !took_fe(0u) && !took(1u, 8u));
        CHECK_EQ(flags(j) & ~(j == 0u ? 1u : 0u), bit);
        wr(esstc(j), ~bit);
        CHECK_EQ(flags(j) & bit, bit);
        wr(esstc(j), bit);
        CHECK_EQ(flags(j), 0u);
    }
}

/*
 * The error output: low until ECLR of both halves, low for as long as a flag
 * is up whatever ECLR does, and low after the flag has gone until ECLR.
 */
static void test_output(void)
{
    out_of_reset();
    unlock();
    CHECK(!pin());
    wr(G4MH_ECMM + G4MH_ECM_ECLR, 0u); /* not a 1 */
    CHECK(!pin());
    CHECK_EQ(flags(0u), 0u);
    clear_outputs();
    CHECK(pin());
    CHECK_EQ(flags(0u), 1u); /* the pin's level alone: 20 was masked */

    g4mh_ecm_error(&g_e, 45u);
    CHECK(!pin());
    clear_outputs();
    CHECK(!pin()); /* its flag is up */
    wr(esstc(1u), 1u << 13);
    CHECK_EQ(flags(1u), 0u);
    CHECK(!pin()); /* and the output waits to be cleared */
    clear_outputs();
    CHECK(pin());

    /* By software: ESET, its flag 2, which only the output has. */
    wr(G4MH_ECM_PEM, 3u);
    all_words(etmk0, 0u);
    wr(G4MH_ECMM + G4MH_ECM_ESET, 1u);
    CHECK(!pin());
    wr(G4MH_ECMC + G4MH_ECM_ESET, 1u);
    CHECK_EQ(flags(0u), 1u << 2);
    CHECK(!g_e.half[0].trig[0]);
    wr(esstc(0u), 1u << 2);
    clear_outputs();
    CHECK(pin());

    /* The three triggers' own, which the output has not. */
    for (unsigned n = 0u; n < 3u; n++) {
        wr(G4MH_ECM_PEM, 3u);
        wr(G4MH_ECMM + G4MH_ECM_ESETN(n), 1u);
        wr(G4MH_ECMC + G4MH_ECM_ESETN(n), 1u);
        CHECK_EQ(flags(0u), 1u | 1u << (3u + n));
        for (unsigned k = 0u; k < 3u; k++) {
            CHECK_EQ(g_e.half[0].trig[k], k == n);
            CHECK_EQ(g_e.half[1].trig[k], k == n);
        }
        wr(esstc(0u), 1u << (3u + n));
        wr(G4MH_ECMM + G4MH_ECM_ECLRN(n), 1u);
        CHECK(!g_e.half[0].trig[n] && g_e.half[1].trig[n]);
        wr(G4MH_ECMC + G4MH_ECM_ECLRN(n), 1u);
        CHECK(!g_e.half[1].trig[n]);
    }
    /* A bit 0 that is not in the pin's flag is not to be cleared. */
    wr(esstc(0u), 1u);
    CHECK_EQ(flags(0u), 1u);
}

/* The two halves compared: error 20 in each, unless ECMPEM says not to. */
static void test_compare(void)
{
    const uint32_t k20 = 1u << 20;

    for (unsigned pem = 0u; pem < 4u; pem++) {
        const uint32_t m = (pem & 2u) != 0u ? 0u : k20;
        const uint32_t c = (pem & 1u) != 0u ? 0u : k20;

        out_of_reset();
        unlock();
        clear_outputs();
        wr(incfg0(0u), k20);
        wr(G4MH_ECM_PEM, pem);
        wr(emk(0u), k20);
        wr(G4MH_ECMM + G4MH_ECM_ESET, 1u);
        CHECK_EQ(rd(G4MH_ECMM + G4MH_ECM_ESSTR(0u)), m | 1u << 2);
        CHECK_EQ(rd(G4MH_ECMC + G4MH_ECM_ESSTR(0u)), c);
        CHECK_EQ(took(0u, 8u), pem != 3u);
        /* Once, for as long as its flags stand; the checker's then. */
        wr(G4MH_ECMC + G4MH_ECM_ESET, 1u);
        CHECK(!took(0u, 8u));
        CHECK_EQ(rd(G4MH_ECMC + G4MH_ECM_ESSTR(0u)), c | 1u << 2);
        /* The same: nothing to say once the flags are taken down... */
        wr(esstc(0u), ~0u);
        CHECK_EQ(flags(0u), 0u);
        CHECK(!took(0u, 8u));
        /* ...and different again with the master's cleared alone. */
        wr(G4MH_ECMM + G4MH_ECM_ECLR, 1u);
        CHECK_EQ(rd(G4MH_ECMM + G4MH_ECM_ESSTR(0u)), m | 1u);
        CHECK_EQ(took(0u, 8u), pem != 3u);
        wr(esstc(0u), k20); /* the difference is still there */
        CHECK_EQ(rd(G4MH_ECMC + G4MH_ECM_ESSTR(0u)), c | 1u);
        CHECK_EQ(took(0u, 8u), pem != 3u);
        wr(G4MH_ECMC + G4MH_ECM_ECLR, 1u);
        wr(esstc(0u), k20);
        CHECK_EQ(flags(0u), 1u);
        CHECK(!took(0u, 8u));
        /* A trigger's difference is one too, each of the three. */
        for (unsigned n = 0u; n < 3u; n++) {
            wr(G4MH_ECMC + G4MH_ECM_ESETN(n), 1u);
            CHECK_EQ(took(0u, 8u), pem != 3u);
            wr(G4MH_ECMM + G4MH_ECM_ESETN(n), 1u);
            wr(esstc(0u), ~0u);
            CHECK_EQ(flags(0u), 1u);
        }
        clear_outputs();
    }
}

/*
 * A clear held off (56.3.25, 56.3.26): ignored until the count since the
 * last error reaches the register's, for the output and for each trigger.
 */
static void test_clear_held_off(void)
{
    for (unsigned n = 0u; n < 4u; n++) { /* the output, then the triggers */
        const uint32_t cfg =
            n == 0u ? G4MH_ECM_EOCCFG : G4MH_ECM_ETCCFG(n - 1u);

        out_of_reset();
        unlock();
        clear_outputs();
        for (unsigned j = 0u; j < 10u; j++) {
            wr(n == 0u ? etmk0(j) : G4MH_ECM_ETMK(n - 1u, j), 0u);
        }
        wr(cfg, 0x80000000u | 100u);
        g4mh_ecm_set_time(&g_e, 10000u);
        g4mh_ecm_error(&g_e, 100u);
        g4mh_ecm_set_time(&g_e, 10050u);
        g4mh_ecm_error(&g_e, 101u); /* 50 counts on: it begins again */
        all_words(esstc, ~0u);
        for (unsigned at = 1006u; at < 1018u; at++) {
            g4mh_ecm_set_time(&g_e, 10u * at);
            clear_outputs();
            if (n == 0u) {
                CHECK_EQ(pin(), at >= 1015u);
            } else {
                CHECK_EQ(g_e.half[0].trig[n - 1u], at < 1015u);
                CHECK_EQ(g_e.half[1].trig[n - 1u], at < 1015u);
            }
        }

        /* An error that is masked does not begin it again... */
        g4mh_ecm_set_time(&g_e, 20000u);
        g4mh_ecm_error(&g_e, 100u);
        wr(n == 0u ? emk(3u) : G4MH_ECM_ETMK(n - 1u, 3u), 1u << 5);
        g4mh_ecm_set_time(&g_e, 20090u);
        g4mh_ecm_error(&g_e, 101u);
        all_words(esstc, ~0u);
        g4mh_ecm_set_time(&g_e, 20100u);
        clear_outputs();
        CHECK(n == 0u ? pin() : !g_e.half[0].trig[n - 1u]);

        /* ...ESET does, and without the enable nothing is held off. */
        for (unsigned on = 0u; on < 2u; on++) {
            wr(cfg, on << 31 | 100u);
            wr(G4MH_ECM_PEM, 3u);
            for (uint32_t h = G4MH_ECMM; h <= G4MH_ECMC; h += 0x1000u) {
                wr(h + (n == 0u ? G4MH_ECM_ESET : G4MH_ECM_ESETN(n - 1u)), 1u);
            }
            all_words(esstc, ~0u);
            clear_outputs();
            CHECK_EQ(n == 0u ? pin() : !g_e.half[0].trig[n - 1u], on == 0u);
        }
    }
}

/* On by `us` microseconds of its 10 MHz clock. */
static void go(uint32_t us)
{
    g4mh_ecm_set_time(&g_e, g_e.now + 10u * us);
}

/* The delay timer (56.2.3.4): started by an error's interrupt or software,
 * stopped by software, and error 11 when it is not. */
static void test_delay_timer(void)
{
    for (unsigned by_error = 0u; by_error < 2u; by_error++) {
        out_of_reset();
        unlock();
        clear_outputs();
        wr(incfg0(2u), 1u << 16);
        wr(dtmcfg(2u), 1u << 16);
        wr(ircfg(0u), 1u << 11);
        wr(G4MH_ECM_DTMCMP, 0x010000C8u); /* bit 24 is a status */
        CHECK_EQ(rd(G4MH_ECM_DTMCMP), 200u);
        go(7u);
        if (by_error != 0u) {
            g4mh_ecm_error(&g_e, 80u);
            CHECK(took(0u, 8u));
        } else {
            wr(G4MH_ECM_DTMCTL, 1u);
        }
        CHECK_EQ(rd(G4MH_ECM_DTMCTL), 0x11u);
        CHECK_EQ(rd(G4MH_ECM_DTMR), 0u);
        go(5u);
        CHECK_EQ(rd(G4MH_ECM_DTMR), 50u);

        /* Another while it runs is no new start; stopped, it is at 0. */
        g4mh_ecm_error(&g_e, 80u);
        CHECK(took(0u, 8u));
        wr(G4MH_ECM_DTMCTL, 1u);
        CHECK_EQ(rd(G4MH_ECM_DTMR), 50u);
        wr(G4MH_ECM_DTMCTL, by_error != 0u ? 2u : 0u);
        CHECK_EQ(rd(G4MH_ECM_DTMCTL), 0u);
        CHECK_EQ(rd(G4MH_ECM_DTMR), 0u);
        go(100u);
        CHECK_EQ(flags(0u) & 1u << 11, 0u);
        CHECK_EQ(g_resets, 0u);

        /* Not stopped: at the count, not before, and once. */
        wr(G4MH_ECM_DTMCTL, 1u);
        go(19u);
        CHECK_EQ(flags(0u) & 1u << 11, 0u);
        CHECK_EQ(rd(G4MH_ECM_DTMR), 190u);
        go(1u);
        CHECK_EQ(flags(0u) & 1u << 11, 1u << 11);
        CHECK_EQ(g_reset, 11);
        CHECK(!took(0u, 8u)); /* which interrupts nobody */
        go(50u);
        CHECK_EQ(g_resets, 1u);

        /* Stopped and started again, it does it again. */
        wr(G4MH_ECM_DTMCTL, 3u); /* the stop is what counts */
        CHECK_EQ(rd(G4MH_ECM_DTMCTL), 0u);
        wr(G4MH_ECM_DTMCTL, 1u);
        go(25u);
        CHECK_EQ(g_resets, 2u);
    }
    /* A compare value of nought: at once, whoever starts it. */
    out_of_reset();
    unlock();
    wr(G4MH_ECM_DTMCTL, 1u);
    CHECK_EQ(flags(0u), 1u << 11);
    out_of_reset();
    unlock();
    wr(incfg0(2u), 1u << 16);
    wr(dtmcfg(2u), 1u << 16);
    g4mh_ecm_error(&g_e, 80u);
    CHECK_EQ(flags(0u), 1u << 11);
}

/* Dynamic mode: the output is OSTM0's wave until there is an error. */
static void test_dynamic(void)
{
    out_of_reset();
    unlock();
    wr(G4MH_ECM_EPCFG, 1u);
    CHECK(!pin());
    clear_outputs();
    CHECK(!pin()); /* OSTM0TO is 0 out of reset */
    g_os.to = 1u;
    CHECK(pin());
    g4mh_ecm_error(&g_e, 24u);
    CHECK(!pin());
    all_words(esstc, ~0u);
    clear_outputs();
    CHECK(pin());
    g_os.to = 0u;
    CHECK(!pin());
    wr(G4MH_ECM_EPCFG, 0u);
    CHECK(pin());
}

/*
 * FEINC (6.3.18 to 6.3.20): each core's flags and mask, at each core's own
 * address and reached from any. The core is told when a flag that is let
 * through goes up, and when one that is up is let through.
 */
static uint32_t fe_rd(unsigned pe, uint32_t r)
{
    uint32_t v = 0xDEADBEEFu;

    CHECK_EQ(g4mh_fenc_ops.read(&g_ic[0], 0x100u * (pe + 1u) + r, 4u, &v),
             EMU_FAULT_NONE);
    return v;
}

static void fe_wr(unsigned pe, uint32_t r, uint32_t v)
{
    CHECK_EQ(g4mh_fenc_ops.write(&g_ic[0], 0x100u * (pe + 1u) + r, 4u, v),
             EMU_FAULT_NONE);
}

static void test_feinc(void)
{
    out_of_reset();
    for (unsigned pe = 0u; pe < 3u; pe++) {
        CHECK_EQ(fe_rd(pe, 0u), 0u);
        CHECK_EQ(fe_rd(pe, 4u), 7u);
        CHECK_EQ(fe_rd(pe, 8u) | fe_rd(pe, 0xCu), 0u);
        CHECK(!g4mh_intc_fe_pending(&g_ic[pe]));
        CHECK(!g4mh_intc_wakeable(&g_ic[pe], pe));
    }
    for (unsigned pe = 3u; pe < 9u; pe++) { /* no such core here */
        fe_wr(pe, 4u, 0u);
        fe_wr(pe, 8u, 7u);
        CHECK_EQ(fe_rd(pe, 0u) | fe_rd(pe, 4u), 0u);
    }
    for (unsigned pe = 0u; pe < 3u; pe++) {
        for (uint32_t s = 1u; s <= 4u; s <<= 1) {
            g_cpu[pe].irq_dirty = false;
            g4mh_intc_raise_fe(&g_ic[pe], s);
            CHECK_EQ(fe_rd(pe, 0u), s);
            CHECK_EQ(fe_rd((pe + 1u) % 3u, 0u), 0u);
            CHECK(!g4mh_intc_fe_pending(&g_ic[pe]) && !g_cpu[pe].irq_dirty);
            fe_wr(pe, 4u, s); /* the other two let through */
            CHECK(!g4mh_intc_fe_pending(&g_ic[pe]) && !g_cpu[pe].irq_dirty);
            CHECK(g4mh_intc_wakeable(&g_ic[pe], pe));
            fe_wr(pe, 4u, 0xFFFFFFFFu & ~s);
            CHECK_EQ(fe_rd(pe, 4u), 7u & ~s);
            CHECK_EQ(fe_rd((pe + 1u) % 3u, 4u), 7u);
            CHECK(g4mh_intc_fe_pending(&g_ic[pe]) && g_cpu[pe].irq_dirty);
            CHECK(!g4mh_intc_fe_pending(&g_ic[(pe + 1u) % 3u]));

            fe_wr(pe, 0u, 0u); /* a status: not to be written */
            fe_wr(pe, 8u, 7u & ~s);
            CHECK_EQ(fe_rd(pe, 0u), s);
            fe_wr(pe, 8u, s);
            CHECK_EQ(fe_rd(pe, 0u), 0u);
            CHECK(!g4mh_intc_fe_pending(&g_ic[pe]));

            g_cpu[pe].irq_dirty = false;
            g4mh_intc_raise_fe(&g_ic[pe], s);
            CHECK(g4mh_intc_fe_pending(&g_ic[pe]) && g_cpu[pe].irq_dirty);
            fe_wr(pe, 8u, 7u);
            fe_wr(pe, 4u, 7u);
        }
        CHECK(!g4mh_intc_wakeable(&g_ic[pe], pe));
    }
    /* FENC's own two are where they were. */
    uint32_t v = 1u;
    g4mh_intc_raise_nmi(&g_ic[0]);
    (void)g4mh_fenc_ops.write(&g_ic[0], 8u, 4u, 0u);
    (void)g4mh_fenc_ops.write(&g_ic[0], 0u, 4u, 1u);
    (void)g4mh_fenc_ops.read(&g_ic[0], 0u, 4u, &v);
    CHECK_EQ(v, 1u);
    (void)g4mh_fenc_ops.read(&g_ic[0], 8u, 4u, &v);
    CHECK_EQ(v, 0u);
    (void)g4mh_fenc_ops.write(&g_ic[0], 8u, 4u, 1u);
    (void)g4mh_fenc_ops.read(&g_ic[0], 0u, 4u, &v);
    CHECK_EQ(v, 0u);
}

/* TPTMSEL (6.3.15): each core's timer to FEINT, or to its EIINT31. */
static void test_tptmsel(void)
{
    for (unsigned sel = 0u; sel < 8u; sel++) {
        uint32_t v = 0u;

        out_of_reset();
        CHECK_EQ(g4mh_intif_ops.write(&g_ic[0], G4MH_INTIF_TPTMSEL, 4u,
                                      0xFFFFFFC0u | sel),
                 EMU_FAULT_NONE);
        (void)g4mh_intif_ops.read(&g_ic[0], G4MH_INTIF_TPTMSEL, 4u, &v);
        CHECK_EQ(v, sel);
        (void)g4mh_intif_ops.read(&g_ic[0], G4MH_INTIF_TPTMSEL + 4u, 4u, &v);
        CHECK_EQ(v, 0u);
        for (unsigned pe = 0u; pe < 3u; pe++) {
            const bool ei = ((sel >> pe) & 1u) != 0u;

            g4mh_intc_tptm(&g_ic[pe], pe, true);
            CHECK_EQ(took(pe, 31u), ei);
            CHECK_EQ(g_ic[pe].feintf, ei ? 0u : G4MH_FEINT_TPTM);
            /* Still high: no edge, and FEINT's flag is not to be cleared. */
            g4mh_intc_tptm(&g_ic[pe], pe, true);
            CHECK(!took(pe, 31u));
            (void)g4mh_fenc_ops.write(&g_ic[0], G4MH_FEINC_PE(pe) + 8u, 4u, 7u);
            CHECK_EQ(g_ic[pe].feintf, ei ? 0u : G4MH_FEINT_TPTM);
            g4mh_intc_tptm(&g_ic[pe], pe, false);
            CHECK(!took(pe, 31u));
            CHECK_EQ(g_ic[pe].feintf, ei ? 0u : G4MH_FEINT_TPTM);
            (void)g4mh_fenc_ops.write(&g_ic[0], G4MH_FEINC_PE(pe) + 8u, 4u, 7u);
            CHECK_EQ(g_ic[pe].feintf, 0u);
            g4mh_intc_tptm(&g_ic[pe], pe, true);
            CHECK_EQ(took(pe, 31u), ei);
        }
    }
    /* What can wake a core of its own channels: the ends of them. */
    for (uint32_t ch = 0u; ch < 32u; ch += 31u) {
        out_of_reset();
        g_ic[1].chan[ch] &= ~G4MH_EEIC_EIMK;
        CHECK(!g4mh_intc_wakeable(&g_ic[0], 0u));
        CHECK(g4mh_intc_wakeable(&g_ic[1], 1u));
    }
}

/* A build with fewer cores than the ECM has rows for. */
static void test_missing_core(void)
{
    out_of_reset();
    unlock();
    g4mh_ecm_init(&g_e, NULL, NULL, NULL);
    g4mh_ecm_attach(&g_e, 1u, &g_ic[1]);
    g4mh_ecm_attach(&g_e, 3u, &g_ic[2]); /* no such row */
    unlock();
    clear_outputs();
    wr(G4MH_ECM_EPCFG, 1u);
    CHECK(pin()); /* no OSTM0: static */
    all_words(incfg0, ~0u);
    all_words(incfg1, ~0u);
    all_words(incfg2, ~0u);
    all_words(ircfg, ~0u);
    g4mh_ecm_error(&g_e, 24u); /* and nobody to reset */
    CHECK(!took(0u, 8u) && took(1u, 8u) && !took(2u, 8u));
}

void test_g4mh_ecm(void)
{
    test_reset_values();
    test_registers();
    test_whole_table();
    test_one_bit_each();
    test_output();
    test_compare();
    test_clear_held_off();
    test_delay_timer();
    test_dynamic();
    test_missing_core();
    test_feinc();
    test_tptmsel();
}
