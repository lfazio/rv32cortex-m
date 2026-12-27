/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_g4mh_timers.c - the RH850/U2B's OS timers, window watchdogs and long
 * term counter (sections 34, 33 and 44), each told the time in strides
 * against a model that is clocked, and the periods the figures give.
 *
 * What a guest sees of them is in test_g4mh.c.
 */

#include "tests.h"

#include <string.h>

#include "g4mh/g4mh_cpu.h"
#include "g4mh/g4mh_intc.h"
#include "g4mh/g4mh_ltsc.h"
#include "g4mh/g4mh_ostm.h"
#include "g4mh/g4mh_wdtb.h"

static g4mh_cpu_t g_cpu;
static g4mh_intc_t g_ic;
static g4mh_intc2_t g_ic2;

static uint32_t g_seed;

static uint32_t draw(uint32_t n)
{
    g_seed = g_seed * 1664525u + 1013904223u;
    return (g_seed >> 12) % n;
}

static void controller(void)
{
    memset(&g_cpu, 0, sizeof(g_cpu));
    g4mh_intc_init(&g_ic, &g_cpu, NULL, &g_ic2);
}

/* An EI channel's request, and take it back. */
static bool took(uint32_t ch)
{
    uint32_t v = 0u;

    if (ch < G4MH_INTC1_CHANNELS) {
        v = g_ic.chan[ch];
        g_ic.chan[ch] = v & ~(G4MH_EEIC_EIRF | G4MH_EEIC_EIOV);
    } else {
        const uint32_t at = G4MH_INTC2_EEIC + 4u * ch;

        CHECK_EQ(g4mh_intc2_ops.read(&g_ic, at, 4u, &v), EMU_FAULT_NONE);
        CHECK_EQ(g4mh_intc2_ops.write(&g_ic, at, 4u,
                                      v & ~(G4MH_EEIC_EIRF | G4MH_EEIC_EIOV)),
                 EMU_FAULT_NONE);
    }
    return (v & G4MH_EEIC_EIRF) != 0u;
}

static uint32_t reg(const emu_dev_ops_t *ops, void *dev, uint32_t off,
                    uint32_t size)
{
    uint32_t v = 0xDEADBEEFu;

    CHECK_EQ(ops->read(dev, off, size, &v), EMU_FAULT_NONE);
    return v;
}

static void put(const emu_dev_ops_t *ops, void *dev, uint32_t off,
                uint32_t size, uint32_t v)
{
    CHECK_EQ(ops->write(dev, off, size, v), EMU_FAULT_NONE);
}

/* ------------------------------------------------------------------ */
/* OSTM                                                                */
/* ------------------------------------------------------------------ */

#define OS_CH G4MH_OSTM_CHANNEL(0u)

static g4mh_ostm_t g_os;

static uint32_t os_rd(uint32_t off)
{
    const bool word = off == G4MH_OSTM_CMP || off == G4MH_OSTM_CNT;

    return reg(&g4mh_ostm_ops, &g_os, off, word ? 4u : 1u);
}

static void os_wr(uint32_t off, uint32_t v)
{
    const bool word = off == G4MH_OSTM_CMP || off == G4MH_OSTM_CNT;

    put(&g4mh_ostm_ops, &g_os, off, word ? 4u : 1u, v);
}

static void os_reset(void)
{
    controller();
    memset(&g_os, 0xA5, sizeof(g_os));
    g4mh_ostm_init(&g_os, &g_ic, OS_CH);
}

/*
 * The figures' requests, one clock at a time: `ctl` with IE and TOE set, CMP
 * given, started at 0. `at` is the clocks a request is seen after.
 */
static void figure(uint32_t ctl, uint32_t cmp, const uint8_t *at, unsigned n)
{
    unsigned k = 0u;
    uint32_t level = 0u;

    os_reset();
    os_wr(G4MH_OSTM_CMP, cmp);
    os_wr(G4MH_OSTM_CTL, ctl | G4MH_OSTM_CTL_IE);
    os_wr(G4MH_OSTM_TOE, 1u);
    os_wr(G4MH_OSTM_TS, 1u);
    for (uint32_t t = 0u; t < 20u; t++) {
        const bool due = k < n && at[k] == t;

        g4mh_ostm_set_time(&g_os, t);
        k += due;
        level ^= due;
        CHECK_EQ(took(OS_CH), due);
        CHECK_EQ(os_rd(G4MH_OSTM_TO), level);
    }
    CHECK_EQ(k, n);
}

static void test_ostm_figures(void)
{
    /* 34.6: A + 1 after the start and from then on. */
    static const uint8_t k_346[] = {0u, 6u, 12u, 18u};
    /* 34.8: continuous; "when an interrupt is prohibited when the counter
     * starts, 1 clock cycle is not generated at the start timing". */
    static const uint8_t k_348[] = {0u,  1u,  2u,  3u,  4u,  5u,  6u,
                                    7u,  8u,  9u,  10u, 11u, 12u, 13u,
                                    14u, 15u, 16u, 17u, 18u, 19u};
    /* 34.12: "generated over two clock cycles". */
    static const uint8_t k_3412[] = {0u, 1u};
    static const uint8_t k_t3419[] = {0u, 8u}; /* table 34.19's [1] */

    figure(G4MH_OSTM_CTL_MD0, 5u, k_346, 4u);
    figure(0u, 5u, k_346 + 1, 3u);
    figure(G4MH_OSTM_CTL_MD0, 0u, k_348, 20u);
    figure(0u, 0u, k_348 + 1, 19u);
    figure(G4MH_OSTM_CTL_MD0 | G4MH_OSTM_CTL_MD1, 0u, k_3412, 2u);
    figure(G4MH_OSTM_CTL_MD1, 0u, k_3412 + 1, 1u);
    figure(G4MH_OSTM_CTL_MD0 | G4MH_OSTM_CTL_MD1, 7u, k_t3419, 2u);

    /* Table 34.19's [2] and [3] and [4], from the match of A at A + 1. */
    os_reset();
    os_wr(G4MH_OSTM_CMP, 100u);
    os_wr(G4MH_OSTM_CTL, G4MH_OSTM_CTL_MD1 | G4MH_OSTM_CTL_IE);
    os_wr(G4MH_OSTM_TS, 1u);
    g4mh_ostm_set_time(&g_os, 100u);
    CHECK(!took(OS_CH));
    g4mh_ostm_set_time(&g_os, 101u);
    CHECK(took(OS_CH));
    g4mh_ostm_set_time(&g_os, 0x100000064ull);
    CHECK(!took(OS_CH));
    g4mh_ostm_set_time(&g_os, 0x100000065ull); /* [2] FFFFFFFFH + 1 */
    CHECK(took(OS_CH));
    os_wr(G4MH_OSTM_CMP, 150u);
    g4mh_ostm_set_time(&g_os, 0x100000065ull + 49u);
    CHECK(!took(OS_CH));
    g4mh_ostm_set_time(&g_os, 0x100000065ull + 50u); /* [3] C - B */
    CHECK(took(OS_CH));
    os_wr(G4MH_OSTM_CMP, 20u);
    g4mh_ostm_set_time(&g_os, 0x200000014ull);
    CHECK(!took(OS_CH));
    g4mh_ostm_set_time(&g_os, 0x200000015ull); /* [4] FFFFFFFFH - C + D + 1 */
    CHECK(took(OS_CH));
}

typedef struct {
    uint32_t cmp, cnt, ctl, to, toe;
    bool te, moved, irq;
} os_t;

static void os_int(os_t *m)
{
    if ((m->ctl & 0x80u) != 0u) {
        m->irq = true;
        m->to ^= m->toe;
    }
}

static void os_clock(os_t *m)
{
    if (!m->te) {
        return;
    }
    if ((m->ctl & 2u) != 0u) {
        if (m->cnt == m->cmp) {
            os_int(m);
        }
        m->cnt++;
    } else if (m->cnt == 0u) {
        os_int(m);
        m->cnt = m->cmp;
    } else {
        m->cnt--;
    }
}

static void os_write(os_t *m, uint32_t off, uint32_t v)
{
    switch (off) {
    case G4MH_OSTM_CMP:
        m->cmp = v;
        break;
    case G4MH_OSTM_CNT:
        if (!m->te) {
            m->cnt = v;
            m->moved = true;
        }
        break;
    case G4MH_OSTM_TO:
        if (m->toe == 0u) {
            m->to = v & 1u;
        }
        break;
    case G4MH_OSTM_TOE:
        m->toe = v & 1u;
        break;
    case G4MH_OSTM_TS:
        if ((v & 1u) == 0u || (m->te && (m->ctl & 2u) != 0u)) {
            break;
        }
        if (m->te || (m->ctl & 4u) == 0u) {
            m->cnt = (m->ctl & 2u) != 0u ? 0u : m->cmp;
        }
        m->te = true;
        m->moved = true;
        if ((m->ctl & 1u) != 0u) {
            os_int(m);
        }
        break;
    case G4MH_OSTM_TT:
        if ((v & 1u) != 0u) {
            m->te = false;
        }
        break;
    case G4MH_OSTM_CTL:
        if (!m->te) {
            /* Table 34.12, for as long as it has not been given another. */
            if (!m->moved && ((v ^ m->ctl) & 2u) != 0u) {
                m->cnt = (v & 2u) != 0u ? 0u : 0xFFFFFFFFu;
            }
            m->ctl = v & 0x87u;
        }
        break;
    default:
        break;
    }
}

static void test_ostm_model(void)
{
    static const uint8_t k_off[] = {
        0x00u, 0x00u, 0x04u, 0x08u, 0x0Cu, 0x10u, 0x14u,
        0x14u, 0x14u, 0x18u, 0x20u, 0x20u, 0x24u, 0x1Cu};
    unsigned irqs = 0u;
    uint32_t v = 0u;

    for (unsigned run = 0u; run < 1500u; run++) {
        os_t m = {.cnt = 0xFFFFFFFFu};
        uint64_t now = 0u;

        g_seed = run * 7919u + 3u;
        os_reset();
        for (unsigned op = 0u; op < 60u; op++) {
            const uint32_t off = k_off[draw(sizeof(k_off))];
            const uint32_t ticks = draw(4u) == 0u ? draw(600u) : draw(30u);

            if (off == G4MH_OSTM_CMP || off == G4MH_OSTM_CNT) {
                static const uint8_t k_wide[4] = {1u, 5u, 40u, 200u};

                v = draw(k_wide[draw(4u)]) + (draw(2u) != 0u ? m.cnt : 0u) -
                    draw(3u);
            } else {
                v = draw(256u) | (draw(2u) == 0u ? 0x81u : 0u);
            }
            if (draw(8u) == 0u) { /* the two that are 32 bits alone */
                CHECK_EQ(g4mh_ostm_ops.write(&g_os, 4u * draw(2u), 1u, v),
                         EMU_FAULT_STORE);
            }
            os_wr(off, v);
            os_write(&m, off, v);
            for (unsigned pass = 0u; pass < 2u; pass++) {
                CHECK_EQ(os_rd(G4MH_OSTM_CMP), m.cmp);
                CHECK_EQ(os_rd(G4MH_OSTM_CNT), m.cnt);
                CHECK_EQ(os_rd(G4MH_OSTM_TO), m.to);
                CHECK_EQ(os_rd(G4MH_OSTM_TOE), m.toe);
                CHECK_EQ(os_rd(G4MH_OSTM_TE), m.te);
                CHECK_EQ(os_rd(G4MH_OSTM_CTL), m.ctl);
                CHECK_EQ(os_rd(G4MH_OSTM_TS), 0u);
                CHECK_EQ(os_rd(G4MH_OSTM_TT), 0u);
                CHECK_EQ(took(OS_CH), m.irq);
                irqs += m.irq;
                m.irq = false;
                for (uint32_t i = 0u; i < ticks && pass == 0u; i++) {
                    os_clock(&m);
                }
                now += pass == 0u ? ticks : 0u;
                g4mh_ostm_set_time(&g_os, now);
            }
        }
    }
    CHECK(irqs > 10000u);
}

/* ------------------------------------------------------------------ */
/* WDTB                                                                */
/* ------------------------------------------------------------------ */

static g4mh_wdtb_t g_wd;
static unsigned g_errors, g_unit;

static void on_error(void *ctx, unsigned unit)
{
    CHECK(ctx == &g_errors);
    g_errors++;
    g_unit = unit;
}

typedef struct {
    bool vac, run, first, dead, irq; /* first: until the first trigger */
    uint32_t cnt, md, wost, wis, evac, ref;
    bool evac_written, set[3];
    unsigned errors;
} wd_t;

static uint32_t wd_interval(const wd_t *m)
{
    return 512u << (m->md >> 4 & 7u);
}

static void wd_error(wd_t *m)
{
    m->errors++;
    m->dead = true; /* "it stops until ... reset is released" */
}

static void wd_clock(wd_t *m)
{
    if (!m->run || m->dead) {
        return;
    }
    if (++m->cnt == wd_interval(m)) {
        wd_error(m);
        return;
    }
    if (m->cnt == ((m->md & 0x80u) != 0u ? m->wis : wd_interval(m) / 4u * 3u) &&
        (m->md & 8u) != 0u) {
        m->irq = true;
    }
}

static void wd_trigger(wd_t *m, uint32_t code)
{
    uint32_t want = 0xACu;

    if (m->dead) {
        return;
    }
    if (m->vac) {
        want = (0xACu - m->ref) & 0xFFu;
        m->ref = (want << 1 & 0xFFu) | want >> 7;
        m->evac = code;
        m->evac_written = true;
    }
    /* "Only allowed when the counter value is equal or larger". */
    if (code != want ||
        (!m->first &&
         m->cnt < ((m->md & 0x80u) != 0u
                       ? m->wost
                       : wd_interval(m) / 4u * (3u - (m->md & 3u))))) {
        wd_error(m);
        return;
    }
    m->run = true;
    m->first = false;
    m->cnt = 0u;
}

static void wd_setting(wd_t *m, unsigned k, uint32_t *r, uint32_t v)
{
    if (m->dead) {
        return;
    }
    if (!m->run && !m->set[k]) {
        m->set[k] = true;
        *r = v;
    } else if (v != *r) {
        wd_error(m);
    }
}

static void wd_compare(wd_t *m)
{
    const uint32_t run = m->run ? 0x80u : 0u;
    void *const w = &g_wd;

    CHECK_EQ(reg(&g4mh_wdtb_ops, w, 0x00u, 1u), 0x2Cu | (m->vac ? 0u : run));
    CHECK_EQ(reg(&g4mh_wdtb_ops, w, 0x04u, 1u),
             !m->vac ? 0x2Cu : m->evac_written ? m->evac : 0x2Cu | run);
    CHECK_EQ(reg(&g4mh_wdtb_ops, w, 0x08u, 1u), m->ref);
    CHECK_EQ(reg(&g4mh_wdtb_ops, w, 0x0Cu, 1u), m->md);
    CHECK_EQ(reg(&g4mh_wdtb_ops, w, 0x10u, 2u), m->wost);
    CHECK_EQ(reg(&g4mh_wdtb_ops, w, 0x14u, 2u), m->wis);
    CHECK_EQ(reg(&g4mh_wdtb_ops, w, 0x18u, 1u), 0u);
    CHECK_EQ(g_errors, m->errors);
    CHECK_EQ(took(G4MH_WDTB_CHANNEL), m->irq);
    m->irq = false;
}

static void test_wdtb_model(void)
{
    unsigned irqs = 0u, errors = 0u, kept = 0u;

    for (unsigned run = 0u; run < 6000u; run++) {
        g4mh_wdtb_options_t opts;
        uint64_t now = 0u;
        wd_t m;

        g_seed = run * 104729u + 11u;
        opts.default_start = draw(2u) != 0u;
        opts.vac = draw(2u) != 0u;
        opts.md = (uint8_t)(draw(256u) & (draw(4u) != 0u ? 0x9Fu : 0xFFu));
        opts.wost = (uint16_t)(draw(4u) == 0u ? draw(65536u) : draw(700u));
        opts.wis = (uint16_t)(1u + (draw(4u) == 0u ? draw(65535u) : draw(700u)));
        controller();
        memset(&g_wd, 0xA5, sizeof(g_wd));
        g4mh_wdtb_init(&g_wd, run % 3u, &g_ic, &opts, on_error, &g_errors);
        g_errors = 0u;
        memset(&m, 0, sizeof(m));
        m.vac = opts.vac;
        m.run = opts.default_start;
        m.first = true;
        m.md = opts.md;
        m.wost = opts.wost;
        m.wis = opts.wis;
        for (unsigned op = 0u; op < 12u; op++) {
            const uint32_t want = m.vac ? (0xACu - m.ref) & 0xFFu : 0xACu;
            const uint32_t open = (m.md & 0x80u) != 0u
                                      ? m.wost
                                      : wd_interval(&m) / 4u * (3u - (m.md & 3u));
            uint32_t ticks = draw(400u), v, kind = draw(16u);

            if (kind < 8u) { /* a trigger, nearly always the right one */
                v = draw(16u) == 0u ? draw(256u) : want;
                put(&g4mh_wdtb_ops, &g_wd, m.vac ? 0x04u : 0x00u, 1u, v);
                wd_trigger(&m, v);
                kept += !m.dead;
            } else if (kind < 11u) {
                const uint32_t off = 0x0Cu + 4u * (kind - 8u);
                uint32_t *const r = kind == 8u ? &m.md
                                    : kind == 9u ? &m.wost : &m.wis;

                v = *r;
                if (!m.run || draw(8u) == 0u) {
                    v = kind == 8u ? draw(256u) & 0x9Fu : 1u + draw(700u);
                }
                put(&g4mh_wdtb_ops, &g_wd, off, kind == 8u ? 1u : 2u, v);
                wd_setting(&m, kind - 8u, r, v);
            } else if (kind == 11u) { /* the one that is not used, and REF */
                put(&g4mh_wdtb_ops, &g_wd, draw(2u) == 0u ? 0x08u
                                           : m.vac ? 0x00u : 0x04u, 1u,
                    draw(256u));
            }
            /* To where the window opens and where the counter ends. */
            if (draw(3u) == 0u && open > m.cnt && !m.dead) {
                ticks = open - m.cnt - (draw(4u) == 0u);
            } else if (draw(12u) == 0u && m.run && !m.dead) {
                ticks = wd_interval(&m) - m.cnt - draw(2u);
            }
            wd_compare(&m);
            for (uint32_t i = 0u; i < ticks; i++) {
                wd_clock(&m);
            }
            now += ticks;
            irqs += m.irq;
            g4mh_wdtb_set_time(&g_wd, now);
            wd_compare(&m);
        }
        errors += m.errors;
        CHECK(m.errors == 0u || g_unit == run % 3u);
        CHECK(m.errors <= 1u);
    }
    CHECK(irqs > 1000u);
    CHECK(errors > 1000u);
    CHECK(kept > 5000u);
}

/* Table 33.23, "expected variable activation code development". */
static void test_wdtb_codes(void)
{
    static const uint8_t k_code[3] = {0xACu, 0x53u, 0x06u};
    static const uint8_t k_ref[3] = {0x59u, 0xA6u, 0x0Cu};
    static const g4mh_wdtb_options_t k_opts = {
        .vac = true, .md = G4MH_WDTB_MD_RESET, .wost = 0x10u};

    controller();
    g_errors = 0u;
    g4mh_wdtb_init(&g_wd, 0u, NULL, &k_opts, on_error, &g_errors);
    for (unsigned i = 0u; i < 3u; i++) {
        put(&g4mh_wdtb_ops, &g_wd, G4MH_WDTB_EVAC, 1u, k_code[i]);
        CHECK_EQ(reg(&g4mh_wdtb_ops, &g_wd, G4MH_WDTB_REF, 1u), k_ref[i]);
    }
    CHECK_EQ(g_errors, 0u);
    /* A unit of no core here: nobody to interrupt, and it still fails. */
    g4mh_wdtb_set_time(&g_wd, 65535u);
    CHECK_EQ(g_errors, 0u);
    g4mh_wdtb_set_time(&g_wd, 65536u);
    CHECK_EQ(g_errors, 1u);
    g4mh_wdtb_init(&g_wd, 0u, NULL, &k_opts, NULL, NULL);
    put(&g4mh_wdtb_ops, &g_wd, G4MH_WDTB_EVAC, 1u, 0u);
}

/* ------------------------------------------------------------------ */
/* LTSC                                                                */
/* ------------------------------------------------------------------ */

static void test_ltsc_model(void)
{
    static g4mh_ltsc_t l;
    unsigned wraps = 0u;
    uint32_t v = 0u;

    for (unsigned run = 0u; run < 2000u; run++) {
        uint64_t cnt = 0u, now = 0u;
        uint32_t low = 0u, high = 0u, mask = 0u;
        bool on = false;

        g_seed = run * 6151u + 5u;
        memset(&l, 0xA5, sizeof(l));
        g4mh_ltsc_init(&l);
        CHECK_EQ(reg(&g4mh_ltsc_ops, &l, G4MH_LTSC_CNTH, 4u), 0u);
        for (unsigned op = 0u; op < 40u; op++) {
            const uint32_t size = draw(2u) == 0u ? 1u : 4u;
            const uint32_t bits = draw(256u);
            uint64_t ticks = draw(1000u);

            v = draw(3u) == 0u ? 0xFFFFFFFFu - draw(draw(2u) == 0u ? 600u : 2u)
                               : draw(0x100000u) << 12 ^ draw(0x100000u);
            switch (draw(8u)) {
            case 0:
                put(&g4mh_ltsc_ops, &l, G4MH_LTSC_TCS, size, bits);
                on = on || (bits & 1u) != 0u;
                break;
            case 1:
                put(&g4mh_ltsc_ops, &l, G4MH_LTSC_TCT, size, bits);
                on = on && (bits & 1u) == 0u;
                break;
            case 2:
                put(&g4mh_ltsc_ops, &l, G4MH_LTSC_RMSK, size, bits);
                mask = bits & 1u;
                break;
            case 3:
                put(&g4mh_ltsc_ops, &l, G4MH_LTSC_CNTL, 4u, v);
                low = on ? low : v;
                break;
            case 4:
                put(&g4mh_ltsc_ops, &l, G4MH_LTSC_CNTH, 4u, v);
                cnt = on ? cnt : (uint64_t)v << 32 | low;
                break;
            case 5: /* the status, what is not there, and the wrong size */
                put(&g4mh_ltsc_ops, &l, G4MH_LTSC_CSTR, size, bits);
                put(&g4mh_ltsc_ops, &l, 0x20u, size, bits);
                put(&g4mh_ltsc_ops, &l, G4MH_LTSC_TCS + 1u, 1u, bits);
                for (uint32_t s = 1u; s <= 4u; s++) {
                    const uint32_t at = s == 4u ? 0x42u : 0x40u + 4u * draw(2u);

                    CHECK_EQ(g4mh_ltsc_ops.write(&l, at, s == 3u ? 2u : s, v),
                             EMU_FAULT_STORE);
                    CHECK_EQ(g4mh_ltsc_ops.read(&l, at, s == 3u ? 2u : s, &v),
                             EMU_FAULT_LOAD);
                }
                CHECK_EQ(g4mh_ltsc_ops.write(&l, G4MH_LTSC_TCS, 2u, 1u),
                         EMU_FAULT_STORE);
                CHECK_EQ(g4mh_ltsc_ops.write(&l, G4MH_LTSC_TCS + 2u, 4u, 1u),
                         EMU_FAULT_STORE);
                break;
            case 6:
                ticks = 0x100000000ull * draw(3u) + draw(5000u);
                break;
            default:
                break;
            }
            if (draw(2u) == 0u) {
                CHECK_EQ(reg(&g4mh_ltsc_ops, &l, G4MH_LTSC_CNTL, 4u),
                         (uint32_t)cnt);
                high = (uint32_t)(cnt >> 32);
            }
            CHECK_EQ(reg(&g4mh_ltsc_ops, &l, G4MH_LTSC_CNTH, 4u), high);
            CHECK_EQ(reg(&g4mh_ltsc_ops, &l, G4MH_LTSC_CSTR, size), on);
            CHECK_EQ(reg(&g4mh_ltsc_ops, &l, G4MH_LTSC_RMSK, size), mask);
            CHECK_EQ(reg(&g4mh_ltsc_ops, &l, G4MH_LTSC_TCS, size), 0u);
            CHECK_EQ(reg(&g4mh_ltsc_ops, &l, G4MH_LTSC_TCT, size), 0u);
            wraps += on && cnt + ticks < cnt;
            cnt += on ? ticks : 0u;
            now += ticks;
            g4mh_ltsc_set_time(&l, now);
        }
    }
    CHECK(wraps > 10u);
}

void test_g4mh_timers(void)
{
    test_ostm_figures();
    test_ostm_model();
    test_wdtb_model();
    test_wdtb_codes();
    test_ltsc_model();
}
