/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_g4mh_tptm.c - the time-protection timers, RH850/U2B section 3.7: the
 * device told the time in strides against a model that is clocked, one
 * period of cpu_clk after another, and what the manual says with numbers.
 *
 * What a guest sees of it -- EIINT31 and FEINT taken -- is in test_g4mh.c.
 */

#include "tests.h"

#include <string.h>

#include "g4mh/g4mh_cpu.h"
#include "g4mh/g4mh_intc.h"
#include "g4mh/g4mh_intercpu.h"

#define PES G4MH_PE_COUNT

static g4mh_tptm_t g_t;
static g4mh_intercpu_port_t g_port[PES];
static g4mh_cpu_t g_cpu[PES];
static g4mh_intc_t g_ic[PES];
static g4mh_intc2_t g_ic2;

/* By PE `by`, at an offset from <TPTM_base>. */
static uint32_t rd(unsigned by, uint32_t off, uint32_t size)
{
    uint32_t v = 0xDEADBEEFu;

    CHECK_EQ(g4mh_tptm_ops.read(&g_port[by], off, size, &v), EMU_FAULT_NONE);
    return v;
}

static void wr(unsigned by, uint32_t off, uint32_t size, uint32_t v)
{
    CHECK_EQ(g4mh_tptm_ops.write(&g_port[by], off, size, v), EMU_FAULT_NONE);
}

/* An EI channel's request, and take it back. */
static bool took(unsigned pe, uint32_t ch)
{
    uint32_t v = 0u;

    if (ch < G4MH_INTC1_CHANNELS) {
        v = g_ic[pe].chan[ch];
        g_ic[pe].chan[ch] = v & ~(G4MH_EEIC_EIRF | G4MH_EEIC_EIOV);
    } else {
        const uint32_t at = G4MH_INTC2_EEIC + 4u * ch;

        CHECK_EQ(g4mh_intc2_ops.read(&g_ic[0], at, 4u, &v), EMU_FAULT_NONE);
        CHECK_EQ(g4mh_intc2_ops.write(&g_ic[0], at, 4u,
                                      v & ~(G4MH_EEIC_EIRF | G4MH_EEIC_EIOV)),
                 EMU_FAULT_NONE);
    }
    return (v & G4MH_EEIC_EIRF) != 0u;
}

static uint32_t feintf(unsigned pe)
{
    uint32_t v = 0u;

    CHECK_EQ(g4mh_fenc_ops.read(&g_ic[0], G4MH_FEINC_PE(pe), 4u, &v),
             EMU_FAULT_NONE);
    return v;
}

static void feintc(unsigned pe, uint32_t v)
{
    CHECK_EQ(g4mh_fenc_ops.write(&g_ic[0], G4MH_FEINC_PE(pe) + 8u, 4u, v),
             EMU_FAULT_NONE);
}

static void out_of_reset(uint32_t tptmsel)
{
    memset(g_cpu, 0, sizeof(g_cpu));
    memset(&g_t, 0xA5, sizeof(g_t));
    g4mh_tptm_init(&g_t);
    for (unsigned pe = 0u; pe < PES; pe++) {
        g_cpu[pe].coreid = (uint8_t)pe;
        g4mh_intc_init(&g_ic[pe], &g_cpu[pe], pe == 0u ? NULL : &g_ic[0],
                       pe == 0u ? &g_ic2 : NULL);
        g4mh_tptm_bind(&g_t, pe, &g_ic[pe]);
        g_port[pe].state = &g_t;
        g_port[pe].pe = pe;
    }
    CHECK_EQ(g4mh_intif_ops.write(&g_ic[0], G4MH_INTIF_TPTMSEL, 4u, tptmsel),
             EMU_FAULT_NONE);
}

/* ------------------------------------------------------------------ */
/* What the manual says with numbers                                   */
/* ------------------------------------------------------------------ */

/* Table 3.169's offsets in a block, what is kept there and what is read
 * back out of reset, which is nought for all of them. */
static const struct {
    uint8_t off;
    uint32_t kept;
} k_regs[] = {
    {0x00u, 0u},      {0x04u, 0u},      {0x08u, 0u},      {0x0Cu, 0u},
    {0x10u, 3u},      {0x14u, 0u},      {0x18u, 0xFFu},   {0x1Cu, 0u},
    {0x20u, 0u},      {0x24u, 0u},      {0x28u, 0u},      {0x2Cu, 0u},
    {0x30u, 0xFFu},   {0x34u, 0u},      {0x38u, 0u},      {0x3Cu, 0u},
    {0x40u, 0u},      {0x44u, 0u},      {0x48u, 0u},      {0x4Cu, 0u},
    {0x50u, 0x0F0Fu}, {0x54u, 0u},      {0x58u, 0xFFu},   {0x5Cu, 0x8181u},
    {0x60u, 1u},      {0x64u, 0u},      {0x70u, 0u},      {0x7Cu, 0u},
};
static const uint8_t k_words[] = {
    0x80u, 0x84u, 0x88u, 0x8Cu, 0xA0u, 0xC0u, 0xC4u, 0xC8u,
    0xCCu, 0xD0u, 0xE0u, 0xE4u, 0xE8u, 0xECu, 0xF0u,
};
#define REGS (sizeof(k_regs) / sizeof(k_regs[0]))
#define WORDS (sizeof(k_words) / sizeof(k_words[0]))

static void test_registers(void)
{
    uint32_t v = 0u;

    for (unsigned pe = 0u; pe < PES; pe++) {
        const uint32_t block = 0x100u + 0x100u * pe;

        out_of_reset(0u);
        for (unsigned i = 0u; i < REGS; i++) {
            const uint32_t own = k_regs[i].off;

            CHECK_EQ(rd(pe, own, 4u), 0u);
            if (own == 0x0u || own == 0x4u || own == 0x20u || own == 0x24u ||
                own == 0x40u || own == 0x44u) {
                continue; /* they start something */
            }
            wr(pe, own, 4u, 0xFFFFFFFFu);
            CHECK_EQ(rd(pe, own, 4u), k_regs[i].kept);
            CHECK_EQ(rd(PES - 1u, block + own, 4u), k_regs[i].kept);
            /* By the byte and the half, each alone. */
            for (uint32_t size = 1u; size <= 2u; size++) {
                for (uint32_t at = 0u; at < 4u; at += size) {
                    const uint32_t m = (size == 1u ? 0xFFu : 0xFFFFu) << (8u * at);

                    wr(0u, block + own, 4u, 0u);
                    CHECK_EQ(rd(pe, own, 4u), 0u);
                    wr(0u, block + own + at, size, 0xFFFFFFFFu);
                    CHECK_EQ(rd(pe, own, 4u), k_regs[i].kept & m);
                    CHECK_EQ(rd(pe, own + at, size), (k_regs[i].kept & m) >> (8u * at));
                    wr(pe, own, 4u, 0xFFFFFFFFu);
                    CHECK_EQ(rd(pe, own + at, size), (k_regs[i].kept & m) >> (8u * at));
                    wr(pe, own + at, size, 0u);
                    CHECK_EQ(rd(0u, block + own, 4u), k_regs[i].kept & ~m);
                }
            }
            wr(pe, own, 4u, 0u);
        }
        for (unsigned i = 0u; i < WORDS; i++) {
            CHECK_EQ(rd(pe, k_words[i], 4u), 0u);
            wr(pe, k_words[i], 4u, 0x81234567u + i);
        }
        for (unsigned i = 0u; i < WORDS; i++) {
            CHECK_EQ(rd(pe, k_words[i], 4u), 0x81234567u + i);
            CHECK_EQ(rd(0u, block + k_words[i], 4u), 0x81234567u + i);
            for (uint32_t size = 1u; size <= 2u; size++) {
                CHECK(g4mh_tptm_ops.read(&g_port[pe], k_words[i], size, &v) ==
                      EMU_FAULT_LOAD);
                CHECK(g4mh_tptm_ops.write(&g_port[pe], k_words[i], size, 0u) ==
                      EMU_FAULT_STORE);
            }
            CHECK_EQ(rd(pe, k_words[i], 4u), 0x81234567u + i);
        }
        CHECK_EQ(rd(pe, 0x90u, 4u), 0u);
        CHECK_EQ(rd(pe, 0xFCu, 4u), 0u);
        for (unsigned other = 0u; other < PES; other++) {
            if (other != pe) {
                CHECK_EQ(rd(other, 0x84u, 4u), 0u);
            }
        }
    }
    /* A PE that is not there. */
    {
        static g4mh_tptm_t was;

        memcpy(&was, &g_t, sizeof(was));
        for (uint32_t r = 0u; r < 0x100u; r += 4u) {
            wr(0u, 0x100u + 0x100u * PES + r, 4u, 5u);
            CHECK_EQ(rd(0u, 0x100u + 0x100u * PES + r, 4u), 0u);
        }
        CHECK(memcmp(&was, &g_t, sizeof(was)) == 0);
    }
    /* INTTPTMU00 to INTTPTMU53, from the table of section 3.3.1.4. */
    for (unsigned n = 0u; n < 24u; n++) {
        static const uint16_t k_ch[24] = {413u, 414u, 415u, 416u, 417u, 418u,
                                          419u, 420u, 843u, 844u, 845u, 846u,
                                          847u, 848u, 849u, 850u, 973u, 974u,
                                          975u, 976u, 977u, 978u, 979u, 980u};

        CHECK_EQ(g4mh_tptm_channel(n / 4u, n % 4u), k_ch[n]);
    }
}

/*
 * Figures 3.56, 3.58 and 3.59: IDIV = 1, ILD = 4, a period of the clock at
 * a time. The counter's values as they are drawn.
 */
static void test_figures(void)
{
    static const uint8_t k_run[] = {4u, 4u, 3u, 3u, 2u, 2u, 1u, 1u, 0u, 0u, 4u, 4u, 3u};
    uint64_t now = 1000u;

    out_of_reset(1u);
    g4mh_tptm_set_time(&g_t, now);
    wr(0u, 0x84u, 4u, 4u);
    wr(0u, 0x18u, 1u, 1u);
    wr(0u, 0x10u, 1u, 1u);
    wr(0u, 0x00u, 1u, 1u);
    for (unsigned i = 0u; i < sizeof(k_run); i++) {
        CHECK_EQ(rd(0u, 0x80u, 4u), k_run[i]);
        CHECK_EQ(rd(0u, 0x14u, 4u), i >= 10u);
        CHECK_EQ(took(0u, 31u), i == 10u);
        g4mh_tptm_set_time(&g_t, ++now);
    }
    /* At 3, half way through it: stopped, it stays there... */
    CHECK_EQ(rd(0u, 0x80u, 4u), 3u);
    wr(0u, 0x08u, 1u, 1u);
    CHECK_EQ(rd(0u, 0x0Cu, 1u), 0u);
    now += 77u;
    g4mh_tptm_set_time(&g_t, now);
    CHECK_EQ(rd(0u, 0x80u, 4u), 3u);
    /* ...and goes on from it, for the half that was left. */
    wr(0u, 0x04u, 1u, 1u);
    CHECK_EQ(rd(0u, 0x0Cu, 1u), 1u);
    CHECK_EQ(rd(0u, 0x80u, 4u), 3u);
    g4mh_tptm_set_time(&g_t, ++now);
    CHECK_EQ(rd(0u, 0x80u, 4u), 2u);
    /* A restart while it runs is nothing, a start is from ILD again. */
    wr(0u, 0x04u, 1u, 1u);
    CHECK_EQ(rd(0u, 0x80u, 4u), 2u);
    wr(0u, 0x00u, 1u, 1u);
    CHECK_EQ(rd(0u, 0x80u, 4u), 4u);

    /* Table 3.203: INTTPTMU02 "asserted either when UCNT0 = UCMP02 or when
     * UCNT1 = UCMP12", by a program that starts one after the other. */
    out_of_reset(1u);
    wr(0u, 0x50u, 4u, 0x0605u);
    for (unsigned i = 0u; i < 4u; i++) {
        wr(0u, 0xC4u + 4u * i, 4u, 10u + 10u * i); /* 10, 20, 30, 40 */
        wr(0u, 0xE4u + 4u * i, 4u, 15u + 10u * i); /* 15, 25, 35, 45 */
    }
    wr(0u, 0x40u, 4u, 3u);
    for (now = 1u; now <= 50u; now++) {
        g4mh_tptm_set_time(&g_t, now);
        CHECK_EQ(took(0u, 413u), now == 10u);
        CHECK_EQ(took(0u, 414u), now == 25u);
        CHECK_EQ(took(0u, 415u), now == 30u || now == 35u);
        CHECK(!took(0u, 416u));
    }
    CHECK_EQ(rd(0u, 0x54u, 4u), 0x0F0Fu);
    /* "It is recommended to use CLR1": the byte of up timer 1's flags. */
    wr(0u, 0x55u, 1u, 0x0Bu);
    CHECK_EQ(rd(0u, 0x54u, 4u), 0x0B0Fu);
}

/* ------------------------------------------------------------------ */
/* The model                                                           */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t cnt[5]; /* ICNT0, ICNT1, FCNT, UCNT0, UCNT1 */
    bool run[5];
    uint32_t ild[2];
    uint32_t cmp[2][4];
    uint32_t div[3], phase[3]; /* counts down, as in figure 3.58 */
    uint32_t ien, iflag, uen, uflag, trg, cfg;
    bool irq;    /* TPTM_IRQ[n] */
    bool up[4];  /* INTTPTMUn[i], under UICFG */
    bool ei31, fe, ei[4]; /* what the controller should hold */
} model_t;

static model_t g_m[PES];
static uint32_t g_sel; /* TPTMSEL */
static unsigned g_seen[8];

static bool group_runs(const model_t *m, unsigned g)
{
    return g == 0u ? m->run[0] || m->run[1]
                   : g == 1u ? m->run[2] : m->run[3] || m->run[4];
}

/* The lines, from what is up now; edges as they are seen. */
static void model_lines(model_t *m, unsigned pe)
{
    const bool irq = (m->iflag & m->ien) != 0u;

    if ((g_sel >> pe & 1u) != 0u) {
        m->ei31 = m->ei31 || (irq && !m->irq);
    } else {
        m->fe = m->fe || irq;
    }
    g_seen[0] += irq && !m->irq;
    m->irq = irq;
    for (unsigned i = 0u; i < 4u; i++) {
        const bool high = m->cfg != 0u && (((m->uflag & m->uen) >> i) & 0x101u) != 0u;

        m->ei[i] = m->ei[i] || (high && !m->up[i]);
        g_seen[1] += high && !m->up[i];
        m->up[i] = high;
    }
}

static void model_match(model_t *m, unsigned u)
{
    for (unsigned i = 0u; i < 4u; i++) {
        const uint32_t bit = 1u << (8u * u + i);

        if (m->cnt[3u + u] == m->cmp[u][i]) {
            m->uflag |= bit;
            if (m->cfg == 0u && (m->uen & bit) != 0u) {
                m->ei[i] = true;
                g_seen[2]++;
            }
        }
    }
}

static void model_clock(model_t *m, unsigned pe)
{
    bool count[3];

    for (unsigned g = 0u; g < 3u; g++) {
        count[g] = group_runs(m, g) && m->phase[g] == 0u;
        if (group_runs(m, g)) {
            m->phase[g] = count[g] ? m->div[g] : m->phase[g] - 1u;
        }
    }
    for (unsigned k = 0u; k < 5u; k++) {
        if (!m->run[k] || !count[k < 2u ? 0u : k == 2u ? 1u : 2u]) {
            continue;
        }
        if (k >= 2u) {
            m->cnt[k]++;
        } else if (m->cnt[k] == 0u) {
            m->iflag |= 1u << k;
            m->cnt[k] = m->ild[k];
        } else {
            m->cnt[k]--;
        }
        if (k >= 3u) {
            model_match(m, k - 3u);
        }
    }
    model_lines(m, pe);
}

/* 0 starts, 4 restarts and 8 stops what `which` says of the timers. */
static void model_command(model_t *m, unsigned pe, unsigned what, unsigned k)
{
    const unsigned g = k < 2u ? 0u : k == 2u ? 1u : 2u;

    if (what == 0u) {
        if (!group_runs(m, g)) {
            m->phase[g] = m->div[g];
        }
        m->cnt[k] = k < 2u ? m->ild[k] : 0u;
        m->run[k] = true;
        if (k >= 3u) {
            model_match(m, k - 3u); /* 0 is a value like another */
        }
    } else {
        m->run[k] = what == 4u;
    }
    model_lines(m, pe);
}

static uint32_t g_seed;

static uint32_t draw(uint32_t n)
{
    g_seed = g_seed * 1664525u + 1013904223u;
    return (g_seed >> 12) % n;
}

/* Close to the counters, to nought and to where they wrap. */
static uint32_t draw_value(const model_t *m)
{
    const uint32_t near = draw(6u) == 0u ? 0u : m->cnt[draw(5u)];

    return near + draw(40u) - 4u;
}

/* A write of `size` bytes at `off` of what the model says will be there. */
static void model_write(unsigned pe, uint32_t off, uint32_t size, uint32_t val)
{
    model_t *const m = &g_m[pe];
    const uint32_t r = off & ~3u, lane = 8u * (off & 3u);
    const uint32_t mask = (size == 4u ? 0xFFFFFFFFu : (1u << (8u * size)) - 1u) << lane;
    const uint32_t v = val << lane & mask;

    switch (r) {
    case 0x00u:
    case 0x04u:
    case 0x08u:
        for (unsigned k = 0u; k < 2u; k++) {
            if ((v >> k & 1u) != 0u) {
                model_command(m, pe, r, k);
            }
        }
        break;
    case 0x20u:
    case 0x24u:
    case 0x28u:
        if ((v & 1u) != 0u) {
            model_command(m, pe, r - 0x20u, 2u);
        }
        break;
    case 0x40u:
    case 0x44u:
    case 0x48u:
        for (unsigned k = 0u; k < 2u; k++) {
            if ((v >> k & 1u) != 0u && (m->trg >> (8u * k) & 0x80u) == 0u) {
                model_command(m, pe, r - 0x40u, 3u + k);
            }
        }
        break;
    case 0x10u:
        m->ien = ((m->ien & ~mask) | v) & 3u;
        break;
    case 0x14u:
        m->iflag &= v | ~mask;
        break;
    case 0x18u:
    case 0x30u:
    case 0x58u: {
        const unsigned g = r == 0x18u ? 0u : r == 0x30u ? 1u : 2u;

        m->div[g] = ((m->div[g] & ~mask) | v) & 0xFFu;
        m->phase[g] = m->div[g];
        break;
    }
    case 0x50u:
        m->uen = ((m->uen & ~mask) | v) & 0x0F0Fu;
        break;
    case 0x54u:
        m->uflag &= v | ~mask;
        break;
    case 0x5Cu:
        m->trg = ((m->trg & ~mask) | v) & 0x8181u;
        break;
    case 0x60u:
        m->cfg = ((m->cfg & ~mask) | v) & 1u;
        break;
    case 0x80u:
    case 0x88u:
        m->cnt[(r - 0x80u) / 8u] = v;
        break;
    case 0x84u:
    case 0x8Cu:
        m->ild[(r - 0x84u) / 8u] = v;
        break;
    case 0xA0u:
        m->cnt[2] = v;
        break;
    case 0xC0u:
    case 0xE0u:
        m->cnt[r == 0xC0u ? 3u : 4u] = v;
        break;
    default:
        m->cmp[r >= 0xE4u ? 1u : 0u][(r & 0x1Fu) / 4u - 1u] = v;
        break;
    }
    model_lines(m, pe);
}

static void compare(void)
{
    for (unsigned pe = 0u; pe < PES; pe++) {
        static const uint8_t k_cnt[5] = {0x80u, 0x88u, 0xA0u, 0xC0u, 0xE0u};
        model_t *const m = &g_m[pe];
        const uint32_t block = 0x100u + 0x100u * pe;

        for (unsigned k = 0u; k < 5u; k++) {
            CHECK_EQ(rd(0u, block + k_cnt[k], 4u), m->cnt[k]);
        }
        CHECK_EQ(rd(pe, 0x0Cu, 4u), (m->run[0] ? 1u : 0u) | (m->run[1] ? 2u : 0u));
        CHECK_EQ(rd(pe, 0x2Cu, 4u), m->run[2]);
        CHECK_EQ(rd(pe, 0x4Cu, 4u), (m->run[3] ? 1u : 0u) | (m->run[4] ? 2u : 0u));
        CHECK_EQ(rd(pe, 0x14u, 4u), m->iflag);
        CHECK_EQ(rd(pe, 0x54u, 4u), m->uflag);
        CHECK_EQ(rd(pe, 0x10u, 4u), m->ien);
        CHECK_EQ(rd(pe, 0x50u, 4u), m->uen);
        CHECK_EQ(rd(pe, 0x18u, 4u), m->div[0]);
        CHECK_EQ(rd(pe, 0x30u, 4u), m->div[1]);
        CHECK_EQ(rd(pe, 0x58u, 4u), m->div[2]);
        CHECK_EQ(rd(pe, 0x5Cu, 4u), m->trg);
        CHECK_EQ(rd(pe, 0x60u, 4u), m->cfg);
        CHECK_EQ(took(pe, 31u), m->ei31);
        CHECK_EQ(feintf(pe), m->fe ? G4MH_FEINT_TPTM : 0u);
        m->ei31 = false;
        for (unsigned i = 0u; i < 4u; i++) {
            CHECK_EQ(took(pe, g4mh_tptm_channel(pe, i)), m->ei[i]);
            m->ei[i] = false;
        }
        if (draw(4u) == 0u) { /* clearing FEINT, before the timer's or after */
            feintc(pe, G4MH_FEINT_TPTM);
            m->fe = m->irq && (g_sel >> pe & 1u) == 0u;
            g_seen[3] += m->fe;
        }
    }
}

static void test_against_model(void)
{
    static const uint8_t k_control[] = {
        0x00u, 0x00u, 0x04u, 0x08u, 0x10u, 0x14u, 0x14u, 0x20u, 0x24u, 0x28u,
        0x40u, 0x40u, 0x44u, 0x48u, 0x50u, 0x54u, 0x54u, 0x5Cu, 0x60u};
    static const uint8_t k_div[3] = {0x18u, 0x30u, 0x58u};

    memset(g_seen, 0, sizeof(g_seen));
    for (unsigned run = 0u; run < 300u; run++) {
        uint64_t now = 0u;

        g_seed = run * 6151u + 7u;
        g_sel = draw(8u);
        out_of_reset(g_sel);
        memset(g_m, 0, sizeof(g_m));
        for (unsigned op = 0u; op < 120u; op++) {
            const unsigned pe = draw(PES), by = draw(PES), kind = draw(16u);
            const bool self = by == pe && draw(2u) == 0u;
            const uint32_t block = self ? 0u : 0x100u + 0x100u * pe;
            uint32_t ticks = draw(60u);

            if (kind < 9u) {
                const uint32_t size = 1u << draw(3u);
                const uint32_t off = k_control[draw(sizeof(k_control))] +
                                     (draw(4u) == 0u ? draw(4u) & ~(size - 1u) : 0u);
                const uint32_t v = draw(0x100000u) << 12 ^ draw(0x100000u);

                wr(by, block + off, size, v);
                model_write(pe, off, size, v);
            } else if (kind == 9u) {
                const uint32_t off = k_div[draw(3u)];
                const uint32_t v = draw(8u) == 0u ? draw(256u) : draw(5u);

                wr(by, block + off, 1u, v);
                model_write(pe, off, 1u, v);
            } else if (kind < 14u) {
                const uint32_t off = k_words[draw(WORDS)];
                const uint32_t v = draw_value(&g_m[pe]);

                wr(by, block + off, 4u, v);
                model_write(pe, off, 4u, v);
            } else if (kind == 14u) {
                const uint32_t g = draw(2u), what = 4u * draw(3u);
                const uint32_t v = draw(4u);

                wr(by, 0x940u + 0x100u * g + what, 1u << draw(3u), v);
                for (unsigned p = 0u; p < PES && (v & 1u) != 0u; p++) {
                    for (unsigned k = 0u; k < 2u; k++) {
                        if ((g_m[p].trg >> (8u * k) & 0x81u) == (0x80u | g)) {
                            model_command(&g_m[p], p, what, 3u + k);
                            g_seen[4]++;
                        }
                    }
                }
            } else {
                ticks = draw(3000u);
            }
            compare();
            for (uint32_t i = 0u; i < ticks; i++) {
                for (unsigned p = 0u; p < PES; p++) {
                    model_clock(&g_m[p], p);
                }
            }
            now += ticks;
            g4mh_tptm_set_time(&g_t, now);
            compare();
        }
    }
    for (unsigned i = 0u; i < 5u; i++) {
        CHECK(g_seen[i] > 300u); /* or it has not asked */
    }
}

/* Counts that need all 32 bits, and a stride that needs more. */
static void test_long(void)
{
    out_of_reset(1u);
    wr(0u, 0x84u, 4u, 0xFFFFFFFFu);
    wr(0u, 0x00u, 4u, 1u);
    wr(0u, 0xC4u, 4u, 0xFFFFFFFFu);
    wr(0u, 0xC8u, 4u, 0x80000000u);
    wr(0u, 0xCCu, 4u, 1u);
    wr(0u, 0xD0u, 4u, 5u);
    wr(0u, 0x40u, 4u, 1u);
    wr(0u, 0x20u, 4u, 1u);
    wr(0u, 0x54u, 4u, 0u);
    g4mh_tptm_set_time(&g_t, 0xFFFFFFFFu);
    CHECK_EQ(rd(0u, 0x80u, 4u), 0u);
    CHECK_EQ(rd(0u, 0x14u, 4u), 0u);
    CHECK_EQ(rd(0u, 0x54u, 4u), 0x000Fu);
    wr(0u, 0x54u, 4u, 0u);
    /* One past the last. */
    g4mh_tptm_set_time(&g_t, 0x100000000ull);
    CHECK_EQ(rd(0u, 0x14u, 4u), 1u);
    CHECK_EQ(rd(0u, 0x80u, 4u), 0xFFFFFFFFu);
    CHECK_EQ(rd(0u, 0xC0u, 4u), 0u);
    CHECK_EQ(rd(0u, 0x54u, 4u), 0u);
    wr(0u, 0x14u, 4u, 0u);
    /* The whole period and seven more. */
    g4mh_tptm_set_time(&g_t, 0x200000007ull);
    CHECK_EQ(rd(0u, 0x14u, 4u), 1u);
    CHECK_EQ(rd(0u, 0x80u, 4u), 0xFFFFFFF8u);
    CHECK_EQ(rd(0u, 0xA0u, 4u), 7u);
    CHECK_EQ(rd(0u, 0xC0u, 4u), 7u);
    CHECK_EQ(rd(0u, 0x54u, 4u), 0x000Fu);
    /* Ten of them at a stride, and time does not go back. */
    g4mh_tptm_set_time(&g_t, 0xA00000009ull);
    CHECK_EQ(rd(0u, 0xA0u, 4u), 9u);
    CHECK_EQ(rd(0u, 0x80u, 4u), 0xFFFFFFF6u);
    g4mh_tptm_set_time(&g_t, 5u);
    CHECK_EQ(rd(0u, 0xA0u, 4u), 9u);
}

void test_g4mh_tptm(void)
{
    test_registers();
    test_figures();
    test_against_model();
    test_long();
}
