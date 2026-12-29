/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ppc_spe.c - the Signal Processing Extension APU, version 1.1.
 *
 * Chapter 6 of the e200z759n3 Core Reference Manual (Rev. 2,
 * docs/ppc/e200z759CRM.pdf): each GPR is 64 bits, as two 32-bit
 * elements, and these instructions are the ones that see both. Every
 * rule below is that chapter's, with its page's RTL beside it where the
 * reading is not obvious; no e200 has run any of it, and no second
 * model exists to ask (docs/frontend/ppc.md), so a misreading here is a
 * misreading the tests share.
 *
 * Bit numbering is the manual's, 0 the most significant: of a GPR, bits
 * 0:31 are the upper half (gprh) and 32:63 the lower (r). Of the
 * accumulator likewise. The halfwords are "even" at 0:15 and 32:47, the
 * top of each word, and "odd" at 16:31 and 48:63.
 *
 * Where the manual contradicts itself, the reading taken is the one the
 * page's own legend and prose give, and the comment says so:
 * evmwsmi and evmwumi, A=0, whose RTL writes ACC; evmwssf, whose RTL
 * saturates on a `movh` it never defines.
 *
 * This runs from the interpreter only: under the JIT a block reaches it
 * through the step helper, so both backends share every line, and a
 * fuzzer comparing them cannot see a mistake here. That is what
 * tests/unit/test_ppc_spe.c is for.
 */

#include "ppc/ppc_cpu.h"
#include "ppc/ppc_decode.h"
#include "ppc/ppc_spe2.h"

#include "emu/emu_bus.h"

typedef ppc_insn_t I;

/* ------------------------------------------------------------------ */
/* The register file's halves, and SPEFSCR's integer overflow          */
/* ------------------------------------------------------------------ */

static uint32_t hi(const ppc_cpu_t *c, uint32_t n)
{
    return c->gprh[n];
}

static uint32_t lo(const ppc_cpu_t *c, uint32_t n)
{
    return c->r[n];
}

static void put(ppc_cpu_t *c, uint32_t n, uint32_t h, uint32_t l)
{
    c->gprh[n] = h;
    c->r[n] = l;
}

static void put64(ppc_cpu_t *c, uint32_t n, uint64_t v)
{
    put(c, n, (uint32_t)(v >> 32), (uint32_t)v);
}

static uint64_t join(uint32_t h, uint32_t l)
{
    return ((uint64_t)h << 32) | l;
}

/*
 * OVH and OV are written, the summary bits accumulated: "SPEFSCR[OVH] =
 * ovh ... SPEFSCR[SOVH] = SPEFSCR[SOVH] | ovh", every page that sets
 * them. An instruction that can overflow clears the bit when it does
 * not.
 */
static void overflow(ppc_cpu_t *c, bool ovh, bool ovl)
{
    uint32_t f = c->spefscr & ~(PPC_SPEFSCR_OVH | PPC_SPEFSCR_OV);

    if (ovh) {
        f |= PPC_SPEFSCR_OVH | PPC_SPEFSCR_SOVH;
    }
    if (ovl) {
        f |= PPC_SPEFSCR_OV | PPC_SPEFSCR_SOV;
    }
    c->spefscr = f;
}

/* ------------------------------------------------------------------ */
/* Saturating arithmetic on one element                                */
/* ------------------------------------------------------------------ */

/*
 * A signed 32-bit sum or difference, saturated: the pages' 33-bit
 * {ACC0, ACC0:31} + {t0, t0:31}, overflow where bits 0 and 1 differ,
 * and then 0x80000000 if bit 0 says negative, 0x7FFFFFFF if positive
 * (SATURATE_ACC).
 */
static uint32_t sat_s32(int64_t v, bool *ov)
{
    if (v > INT32_MAX) {
        *ov = true;
        return 0x7FFFFFFFu;
    }
    if (v < INT32_MIN) {
        *ov = true;
        return 0x80000000u;
    }
    *ov = false;
    return (uint32_t)v;
}

/*
 * Unsigned, from the carry or borrow out of 33 bits: a sum past
 * 0xFFFFFFFF saturates to it, a difference below 0 to 0 (the usiaaw
 * and usianw pages: "ovh = temp3_0", SATURATE_ACC(ovh, 0xFFFFFFFF ...)
 * and (ovh, 0x00000000 ...)).
 */
static uint32_t sat_u32(int64_t v, bool *ov)
{
    if (v > (int64_t)UINT32_MAX) {
        *ov = true;
        return 0xFFFFFFFFu;
    }
    if (v < 0) {
        *ov = true;
        return 0u;
    }
    *ov = false;
    return (uint32_t)v;
}

/* The same, over 64 bits: evmwssfaa and evmwssfan. */
static uint64_t sat_s64(uint64_t a, uint64_t b, bool sub, bool *ov)
{
    const uint64_t r = sub ? a - b : a + b;
    const uint64_t s = sub ? (a ^ b) & (a ^ r) : ~(a ^ b) & (a ^ r);

    *ov = (s >> 63) != 0u;
    if (!*ov) {
        return r;
    }
    return ((a >> 63) != 0u) ? 0x8000000000000000ull : 0x7FFFFFFFFFFFFFFFull;
}

/* ------------------------------------------------------------------ */
/* The multiplies, by the mnemonic's parts                             */
/* ------------------------------------------------------------------ */

/*
 * evmh<e|o><s|u><m|s><i|f><""|a|aaw|anw>, the halfword multiplies that
 * keep two words (6.3, "evmhessf" to "evmhousianw"). `odd` picks the
 * halfwords, and the rest are the pages' columns: S signed, F
 * fractional (the product shifted left one, "|| 0"), sat the saturating
 * forms, and acc what is done with the accumulator.
 */
enum { ACC_NONE, ACC_SET, ACC_ADD, ACC_SUB };

typedef struct {
    bool odd, s, f, sat;
    uint8_t acc;
} mh_t;

static uint32_t half(uint32_t w, bool odd)
{
    return odd ? (w & 0xFFFFu) : (w >> 16);
}

/*
 * One element's product, as the word the page puts in temp1 before any
 * accumulation, and whether it saturated: the only fractional product
 * that does is -1.0 * -1.0, 0x8000 * 0x8000, whose 0x80000000 has bits
 * 0 and 1 of its 33 different ("movh = temp1_0 xor temp1_1").
 */
static uint32_t mh_product(const mh_t *m, uint32_t a, uint32_t b, bool *mov)
{
    *mov = false;
    if (!m->s) {
        return a * b; /* 16 x 16 unsigned: fits */
    }
    const int32_t p = (int32_t)(int16_t)a * (int32_t)(int16_t)b;

    if (!m->f) {
        return (uint32_t)p;
    }
    if (m->sat && a == 0x8000u && b == 0x8000u) {
        *mov = true;
        return 0x7FFFFFFFu;
    }
    return (uint32_t)p << 1;
}

static uint32_t mh_element(const mh_t *m, uint32_t acc, uint32_t a, uint32_t b,
                           bool *ov)
{
    bool mov;
    const uint32_t p = mh_product(m, half(a, m->odd), half(b, m->odd), &mov);
    bool aov = false;
    uint32_t r;
    switch (m->acc) {
    case ACC_ADD:
    case ACC_SUB: {
        const bool sub = m->acc == ACC_SUB;

        if (!m->sat) {
            r = sub ? acc - p : acc + p;
        } else if (m->s) {
            const int64_t v = sub ? (int64_t)(int32_t)acc - (int32_t)p
                                  : (int64_t)(int32_t)acc + (int32_t)p;
            r = sat_s32(v, &aov);
        } else {
            const int64_t v = sub ? (int64_t)acc - (int64_t)p : (int64_t)acc + (int64_t)p;
            r = sat_u32(v, &aov);
        }
        break;
    }
    default:
        r = p;
        break;
    }
    *ov = mov || aov;
    return r;
}

static void ev_mh(ppc_cpu_t *c, const I *d, mh_t m)
{
    bool ovh;
    bool ovl;
    const uint32_t h = mh_element(&m, (uint32_t)(c->acc >> 32), hi(c, d->ra),
                                  hi(c, d->rb), &ovh);
    const uint32_t l = mh_element(&m, (uint32_t)c->acc, lo(c, d->ra), lo(c, d->rb),
                                  &ovl);

    put(c, d->rd, h, l);
    if (m.acc != ACC_NONE) {
        c->acc = join(h, l);
    }
    if (m.sat) {
        overflow(c, ovh, ovl);
    }
}

/*
 * evmh<e|o>g<smf|smi|umi><aa|an>: the "guarded" forms, one halfword
 * pair from the lower word into the whole 64-bit accumulator, modulo
 * (rD0:63 = ACC0:63 = ACC0:63 +/- EXTS or EXTZ(prod)).
 */
static void ev_mhg(ppc_cpu_t *c, const I *d, bool odd, bool s, bool f, bool sub)
{
    const uint32_t a = half(lo(c, d->ra), odd);
    const uint32_t b = half(lo(c, d->rb), odd);
    uint64_t p;

    if (s) {
        /* EXTS(prod || 0) for the fractional pair: -1.0 * -1.0 is +1.0
         * here, 0x0000000080000000, kept by the guard bits. */
        const int64_t q = (int64_t)((int32_t)(int16_t)a * (int32_t)(int16_t)b);

        p = (uint64_t)(f ? q * 2 : q);
    } else {
        p = (uint64_t)(a * b);
    }
    c->acc = sub ? c->acc - p : c->acc + p;
    put64(c, d->rd, c->acc);
}

/*
 * evmwh<s|u><m|s><i|f>[a]: the high word of each element's 64-bit
 * product, or for the fractional forms bits 1:32 of it -- the product
 * shifted left one -- saturating -1.0 * -1.0 to 0x7FFFFFFF in the ssf
 * pair.
 */
static uint32_t mwh_element(uint32_t a, uint32_t b, bool s, bool f, bool *mov)
{
    *mov = false;
    if (!s) {
        return (uint32_t)(((uint64_t)a * b) >> 32);
    }
    const int64_t p = (int64_t)(int32_t)a * (int32_t)b;

    if (!f) {
        return (uint32_t)((uint64_t)p >> 32);
    }
    if (a == 0x80000000u && b == 0x80000000u) {
        *mov = true; /* ssf; the smf pages have no saturation */
    }
    return (uint32_t)(((uint64_t)p << 1) >> 32);
}

static void ev_mwh(ppc_cpu_t *c, const I *d, bool s, bool f, bool sat, bool a)
{
    bool movh;
    bool movl;
    uint32_t h = mwh_element(hi(c, d->ra), hi(c, d->rb), s, f, &movh);
    uint32_t l = mwh_element(lo(c, d->ra), lo(c, d->rb), s, f, &movl);

    if (sat) {
        h = movh ? 0x7FFFFFFFu : h;
        l = movl ? 0x7FFFFFFFu : l;
    }
    put(c, d->rd, h, l);
    if (a) {
        c->acc = join(h, l);
    }
    if (sat) {
        overflow(c, movh, movl);
    }
}

/*
 * evmwl<umi|smiaaw|smianw|umiaaw|umianw|ssiaaw|ssianw|usiaaw|usianw>
 * [a]: the low word of each element's product, alone or into the
 * accumulator's word. The low word of a product is the same signed or
 * not, which is why there is no evmwlsmi; the saturating forms differ
 * in reading that word as signed (ssi: "{temp1_32, temp1_32:63}") or
 * not.
 */
static void ev_mwl(ppc_cpu_t *c, const I *d, uint8_t acc, bool sat, bool s)
{
    const uint32_t ph = hi(c, d->ra) * hi(c, d->rb);
    const uint32_t pl = lo(c, d->ra) * lo(c, d->rb);
    const uint32_t ah = (uint32_t)(c->acc >> 32);
    const uint32_t al = (uint32_t)c->acc;
    bool ovh = false;
    bool ovl = false;
    uint32_t h = ph;
    uint32_t l = pl;

    if (acc == ACC_ADD || acc == ACC_SUB) {
        const bool sub = acc == ACC_SUB;

        if (!sat) {
            h = sub ? ah - ph : ah + ph;
            l = sub ? al - pl : al + pl;
        } else if (s) {
            h = sat_s32(sub ? (int64_t)(int32_t)ah - (int32_t)ph
                            : (int64_t)(int32_t)ah + (int32_t)ph, &ovh);
            l = sat_s32(sub ? (int64_t)(int32_t)al - (int32_t)pl
                            : (int64_t)(int32_t)al + (int32_t)pl, &ovl);
        } else {
            h = sat_u32(sub ? (int64_t)ah - ph : (int64_t)ah + ph, &ovh);
            l = sat_u32(sub ? (int64_t)al - pl : (int64_t)al + pl, &ovl);
        }
    }
    put(c, d->rd, h, l);
    if (acc != ACC_NONE) {
        c->acc = join(h, l);
    }
    if (sat) {
        overflow(c, ovh, ovl);
    }
}

/*
 * evmw<s|u><m|s><i|f><""|a|aa|an>: one 64-bit product of the lower
 * words. The saturating fractional forms write OVH as 0 and OV as the
 * saturation; the page of evmwssf saturates on "movh", which it never
 * defines -- the movl it computes is the only reading.
 *
 * evmwsmi and evmwumi are A=0 in their legends and "placed in rD" in
 * their prose, and list no other register altered, while their RTL
 * reads "ACC0:63 = rD0:63 = temp" like the a forms beside them: the
 * accumulator is left alone, as every other A=0 instruction leaves it.
 */
static void ev_mw(ppc_cpu_t *c, const I *d, bool s, bool f, bool sat, uint8_t acc)
{
    const uint32_t a = lo(c, d->ra);
    const uint32_t b = lo(c, d->rb);
    uint64_t p;
    bool mov = false;
    bool ov = false;

    if (s) {
        const int64_t q = (int64_t)(int32_t)a * (int32_t)b;

        p = (uint64_t)q;
        if (f) {
            mov = sat && a == 0x80000000u && b == 0x80000000u;
            p = mov ? 0x7FFFFFFFFFFFFFFFull : p << 1;
        }
    } else {
        p = (uint64_t)a * b;
    }
    switch (acc) {
    case ACC_ADD:
    case ACC_SUB:
        p = sat ? sat_s64(c->acc, p, acc == ACC_SUB, &ov)
                : (acc == ACC_SUB ? c->acc - p : c->acc + p);
        break;
    default:
        break;
    }
    put64(c, d->rd, p);
    if (acc != ACC_NONE) {
        c->acc = p;
    }
    if (sat) {
        const bool o = mov || ov;
        uint32_t fs = c->spefscr & ~(PPC_SPEFSCR_OVH | PPC_SPEFSCR_OV);

        if (o) {
            fs |= PPC_SPEFSCR_OV | PPC_SPEFSCR_SOV;
        }
        c->spefscr = fs;
    }
}

/*
 * ev<add|subf><s|u><m|s>iaaw: rA's words into the accumulator's, rD
 * and ACC both written. subf is ACC - rA.
 */
static void ev_acc(ppc_cpu_t *c, const I *d, bool sub, bool sat, bool s)
{
    const uint32_t ah = (uint32_t)(c->acc >> 32);
    const uint32_t al = (uint32_t)c->acc;
    const uint32_t bh = hi(c, d->ra);
    const uint32_t bl = lo(c, d->ra);
    bool ovh = false;
    bool ovl = false;
    uint32_t h;
    uint32_t l;

    if (!sat) {
        h = sub ? ah - bh : ah + bh;
        l = sub ? al - bl : al + bl;
    } else if (s) {
        h = sat_s32(sub ? (int64_t)(int32_t)ah - (int32_t)bh
                        : (int64_t)(int32_t)ah + (int32_t)bh, &ovh);
        l = sat_s32(sub ? (int64_t)(int32_t)al - (int32_t)bl
                        : (int64_t)(int32_t)al + (int32_t)bl, &ovl);
    } else {
        h = sat_u32(sub ? (int64_t)ah - bh : (int64_t)ah + bh, &ovh);
        l = sat_u32(sub ? (int64_t)al - bl : (int64_t)al + bl, &ovl);
    }
    put(c, d->rd, h, l);
    c->acc = join(h, l);
    if (sat) {
        overflow(c, ovh, ovl);
    }
}

/* ------------------------------------------------------------------ */
/* The simple instructions, one element at a time                      */
/* ------------------------------------------------------------------ */

static uint32_t clz32(uint32_t v)
{
    return (v == 0u) ? 32u : (uint32_t)__builtin_clz(v);
}

/* The leading bits equal to the sign bit, the sign bit among them. */
static uint32_t cls32(uint32_t v)
{
    return clz32(((v >> 31) != 0u) ? ~v : v);
}

static uint32_t rotl(uint32_t v, uint32_t n)
{
    n &= 31u;
    return (n == 0u) ? v : (v << n) | (v >> (32u - n));
}

/* Six-bit amounts (RB26:31): 32 to 63 shift everything out. */
static uint32_t sl(uint32_t v, uint32_t n)
{
    return (n > 31u) ? 0u : v << n;
}

static uint32_t sru(uint32_t v, uint32_t n)
{
    return (n > 31u) ? 0u : v >> n;
}

static uint32_t srs(uint32_t v, uint32_t n)
{
    return (uint32_t)((int32_t)v >> ((n > 31u) ? 31u : n));
}

/*
 * The signed divide's answers where there is no quotient: a dividend
 * over 0 is the largest value of its sign, 0x80000000 / -1 the largest
 * positive, and each sets the element's overflow (evdivws's
 * implementation details).
 */
static uint32_t divws(uint32_t a, uint32_t b, bool *ov)
{
    *ov = true;
    if (b == 0u) {
        return ((int32_t)a < 0) ? 0x80000000u : 0x7FFFFFFFu;
    }
    if (a == 0x80000000u && b == 0xFFFFFFFFu) {
        return 0x7FFFFFFFu;
    }
    *ov = false;
    return (uint32_t)((int32_t)a / (int32_t)b);
}

static uint32_t divwu(uint32_t a, uint32_t b, bool *ov)
{
    *ov = b == 0u;
    return *ov ? 0xFFFFFFFFu : a / b;
}

/* The two compares that make a CR field: ch || cl || ch|cl || ch&cl. */
static void cmp_field(ppc_cpu_t *c, uint32_t f, bool ch, bool cl)
{
    c->crf[f] = ((uint32_t)ch << 3) | ((uint32_t)cl << 2) |
                ((uint32_t)(ch || cl) << 1) | (uint32_t)(ch && cl);
}

/*
 * The bit-reversed increment of the low 16 bits under a mask (n = 16 on
 * this core): d = bitreverse(1 + bitreverse(a | ~mask)), and rD's lower
 * word rA's top 16 bits with d & mask below them. The page prints
 * "a | (mask)"; the negation is the operation's, without which the
 * increment would never carry past the mask.
 */
static uint32_t rev16(uint32_t v)
{
    v = ((v & 0x5555u) << 1) | ((v >> 1) & 0x5555u);
    v = ((v & 0x3333u) << 2) | ((v >> 2) & 0x3333u);
    v = ((v & 0x0F0Fu) << 4) | ((v >> 4) & 0x0F0Fu);
    v = ((v & 0x00FFu) << 8) | ((v >> 8) & 0x00FFu);
    return v & 0xFFFFu;
}

static uint32_t brinc(uint32_t a, uint32_t b)
{
    const uint32_t mask = b & 0xFFFFu;
    const uint32_t d = rev16((rev16((a & 0xFFFFu) | (~mask & 0xFFFFu)) + 1u) & 0xFFFFu);

    return (a & 0xFFFF0000u) | (d & mask);
}

/* ------------------------------------------------------------------ */
/* The loads and stores                                                */
/* ------------------------------------------------------------------ */

/*
 * The interrupt an access raised, with ESR[SPE] beside [ST]: tables
 * 7-4 (data storage), 7-17 (alignment) and 7-29 (data TLB) each list
 * [SPE] for these instructions.
 */
static bool fault(ppc_cpu_t *c, uint32_t pc, bool store, ppc_ivor_t x)
{
    ppc_cpu_raise(c, x, pc, PPC_ESR_SPE | (store ? PPC_ESR_ST : 0u));
    return false;
}

/*
 * The core runs an unaligned Book E access (3.4), but "a SPE APU load
 * or store instruction that is not properly aligned" is an alignment
 * interrupt (7.7.6). Properly is taken as the access's whole width --
 * eight bytes for the doubleword forms, four for the word ones, two for
 * the halfword splats -- which is the only width every element of it is
 * aligned to.
 */
static bool aligned(ppc_cpu_t *c, uint32_t pc, uint32_t ea, uint32_t size, bool store)
{
#if PPC_SPE2
    /*
     * The e200z760n3's rule is another (6.2.10.2): evldd, evldw, evldh and
     * the stores beside them "not aligned to a 32-bit boundary", and no
     * other access.
     */
    if (size != 8u || (ea & 3u) == 0u) {
        return true;
    }
#endif
    if ((ea & (size - 1u)) == 0u) {
        return true;
    }
    c->dear = ea;
    (void)fault(c, pc, store, PPC_IVOR_ALIGNMENT);
    return false;
}

/*
 * The physical address of an aligned access, and whether its page is
 * little-endian: in one, every element is reversed in its own width
 * (figures 6-103 to 6-137), so a doubleword's two words trade places
 * and a word's do not. An aligned access of at most eight bytes is in
 * one page, so this one translation answers for all of it.
 */
static ppc_exc_t page_of(ppc_cpu_t *c, uint32_t ea, bool store, uint32_t *pa, bool *le)
{
    *pa = ea;
    *le = false;
    if (!c->mmu_on) {
        return PPC_EXC_NONE;
    }
    return ppc_mmu_xlate(c, ea, store ? PPC_ACC_WRITE : PPC_ACC_READ, pa, NULL, le);
}

/*
 * A store must not have happened if it is refused (7.7.3: the
 * instruction is suppressed), so every word of a doubleword is asked of
 * the bus before the first is written: a region that would refuse one
 * -- none there, or not writable, or not at this width -- refuses the
 * instruction with DEAR at that word. What a device answers to the write
 * itself it answers once the earlier words are written, as a bus that
 * splits the access would.
 */
static bool store_refused(ppc_cpu_t *c, uint32_t ea, uint32_t pa0, uint32_t size,
                          uint32_t width)
{
    const uint8_t wbit = (width == 1u) ? EMU_W8 : (width == 2u) ? EMU_W16 : EMU_W32;

    for (uint32_t off = 0u; off < size; off += width) {
        const uint32_t pa = pa0 + off;
        const emu_region_t *const r = emu_bus_find(c->bus, pa);


        if (r == NULL || (r->perm & EMU_PERM_W) == 0u || (r->widths & wbit) == 0u ||
            pa + width - 1u > r->base + (r->size - 1u)) {
            c->dear = ea + off;
            return true;
        }
    }
    return false;
}

#if PPC_SPE2
/*
 * The same for an access that may be unaligned, and so in two pages: a
 * unit at a time, an element where they are aligned and otherwise a
 * byte, as ppc_store splits them.
 */
bool ppc_spe_store_ok(ppc_cpu_t *c, uint32_t pc, uint32_t ea, uint32_t size,
                      uint32_t width, bool *le)
{
    const uint32_t unit = ((ea & (width - 1u)) == 0u) ? width : 1u;

    for (uint32_t off = 0u; off < size; off += unit) {
        uint32_t pa;
        bool e;
        const ppc_exc_t x = page_of(c, ea + off, true, &pa, &e);

        if (x != PPC_EXC_NONE) {
            return fault(c, pc, true, (ppc_ivor_t)x);
        }
        if (off == 0u) {
            *le = e;
        }
        if (store_refused(c, ea + off, pa, unit, unit)) {
            return fault(c, pc, true, PPC_IVOR_DATA_STORAGE);
        }
    }
    return true;
}

bool ppc_spe_aligned(ppc_cpu_t *c, uint32_t pc, uint32_t ea, uint32_t size,
                     uint32_t el, bool store)
{
    return el == 1u || aligned(c, pc, ea, size, store);
}

bool ppc_spe_page(ppc_cpu_t *c, uint32_t pc, uint32_t ea, bool *le)
{
    uint32_t pa;
    const ppc_exc_t x = page_of(c, ea, false, &pa, le);

    return x == PPC_EXC_NONE || fault(c, pc, false, (ppc_ivor_t)x);
}

bool ppc_spe_fault(ppc_cpu_t *c, uint32_t pc, bool store, ppc_ivor_t x)
{
    return fault(c, pc, store, x);
}

void ppc_spe_overflow(ppc_cpu_t *c, bool ovh, bool ovl)
{
    overflow(c, ovh, ovl);
}
#endif

static bool ev_load(ppc_cpu_t *c, const I *d, uint32_t pc)
{
    const uint32_t base = (d->ra == 0u) ? 0u : c->r[d->ra];
    const uint32_t ea = base + (d->idx ? c->r[d->rb] : d->imm);
    uint32_t v[4] = {0u, 0u, 0u, 0u};
    uint32_t n;
    uint32_t width;
    uint32_t pa;
    bool le;
    ppc_exc_t x;

    switch (d->id) {
    case PPC_M_EVLDD:
    case PPC_M_EVLDDX:
    case PPC_M_EVLDW:
    case PPC_M_EVLDWX:
        n = 2u;
        width = 4u;
        break;
    case PPC_M_EVLDH:
    case PPC_M_EVLDHX:
        n = 4u;
        width = 2u;
        break;
    case PPC_M_EVLWWSPLAT:
    case PPC_M_EVLWWSPLATX:
        n = 1u;
        width = 4u;
        break;
    case PPC_M_EVLHHESPLAT:
    case PPC_M_EVLHHESPLATX:
    case PPC_M_EVLHHOUSPLAT:
    case PPC_M_EVLHHOUSPLATX:
    case PPC_M_EVLHHOSSPLAT:
    case PPC_M_EVLHHOSSPLATX:
        n = 1u;
        width = 2u;
        break;
    default: /* evlwhe, evlwhou, evlwhos, evlwhsplat: two halfwords */
        n = 2u;
        width = 2u;
        break;
    }
    if (!aligned(c, pc, ea, d->size, false)) {
        return false;
    }
    if ((x = page_of(c, ea, false, &pa, &le)) != PPC_EXC_NONE) {
        return fault(c, pc, false, (ppc_ivor_t)x);
    }
    for (uint32_t i = 0u; i < n; i++) {
        if ((x = ppc_load(c, ea + i * width, width, false, &v[i])) != PPC_EXC_NONE) {
            return fault(c, pc, false, (ppc_ivor_t)x);
        }
    }

    switch (d->id) {
    case PPC_M_EVLDD:
    case PPC_M_EVLDDX:
        /* One doubleword element: in a little-endian page its eight
         * bytes reverse, words and all. */
        put(c, d->rd, le ? v[1] : v[0], le ? v[0] : v[1]);
        break;
    case PPC_M_EVLDW:
    case PPC_M_EVLDWX:
        put(c, d->rd, v[0], v[1]);
        break;
    case PPC_M_EVLDH:
    case PPC_M_EVLDHX:
        put(c, d->rd, (v[0] << 16) | v[1], (v[2] << 16) | v[3]);
        break;
    case PPC_M_EVLWHE:
    case PPC_M_EVLWHEX:
        put(c, d->rd, v[0] << 16, v[1] << 16);
        break;
    case PPC_M_EVLWHOU:
    case PPC_M_EVLWHOUX:
        put(c, d->rd, v[0], v[1]);
        break;
    case PPC_M_EVLWHOS:
    case PPC_M_EVLWHOSX:
        put(c, d->rd, (uint32_t)(int32_t)(int16_t)v[0], (uint32_t)(int32_t)(int16_t)v[1]);
        break;
    case PPC_M_EVLWWSPLAT:
    case PPC_M_EVLWWSPLATX:
        put(c, d->rd, v[0], v[0]);
        break;
    case PPC_M_EVLWHSPLAT:
    case PPC_M_EVLWHSPLATX:
        put(c, d->rd, v[0] * 0x10001u, v[1] * 0x10001u);
        break;
    case PPC_M_EVLHHESPLAT:
    case PPC_M_EVLHHESPLATX:
        put(c, d->rd, v[0] << 16, v[0] << 16);
        break;
    case PPC_M_EVLHHOUSPLAT:
    case PPC_M_EVLHHOUSPLATX:
        put(c, d->rd, v[0], v[0]);
        break;
    default: /* evlhhossplat */
        put(c, d->rd, (uint32_t)(int32_t)(int16_t)v[0], (uint32_t)(int32_t)(int16_t)v[0]);
        break;
    }
    return true;
}

static bool ev_store(ppc_cpu_t *c, const I *d, uint32_t pc)
{
    const uint32_t base = (d->ra == 0u) ? 0u : c->r[d->ra];
    const uint32_t ea = base + (d->idx ? c->r[d->rb] : d->imm);
    const uint32_t h = hi(c, d->rd);
    const uint32_t l = lo(c, d->rd);
    uint32_t v[4];
    uint32_t n = 2u;
    uint32_t width = 4u;
    uint32_t pa;
    bool le;
    ppc_exc_t x;

    switch (d->id) {
    case PPC_M_EVSTDD:
    case PPC_M_EVSTDDX:
    case PPC_M_EVSTDW:
    case PPC_M_EVSTDWX:
        v[0] = h;
        v[1] = l;
        break;
    case PPC_M_EVSTDH:
    case PPC_M_EVSTDHX:
        n = 4u;
        width = 2u;
        v[0] = h >> 16;
        v[1] = h & 0xFFFFu;
        v[2] = l >> 16;
        v[3] = l & 0xFFFFu;
        break;
    case PPC_M_EVSTWWE:
    case PPC_M_EVSTWWEX:
        n = 1u;
        v[0] = h;
        break;
    case PPC_M_EVSTWWO:
    case PPC_M_EVSTWWOX:
        n = 1u;
        v[0] = l;
        break;
    case PPC_M_EVSTWHE:
    case PPC_M_EVSTWHEX:
        width = 2u;
        v[0] = h >> 16;
        v[1] = l >> 16;
        break;
    default: /* evstwho */
        width = 2u;
        v[0] = h & 0xFFFFu;
        v[1] = l & 0xFFFFu;
        break;
    }
    if (!aligned(c, pc, ea, d->size, true)) {
        return false;
    }
#if PPC_SPE2
    (void)pa;
    if (!ppc_spe_store_ok(c, pc, ea, n * width, width, &le)) {
        return false;
    }
#else
    if ((x = page_of(c, ea, true, &pa, &le)) != PPC_EXC_NONE) {
        return fault(c, pc, true, (ppc_ivor_t)x);
    }
    if (store_refused(c, ea, pa, n * width, width)) {
        return fault(c, pc, true, PPC_IVOR_DATA_STORAGE);
    }
#endif
    if (le && (d->id == PPC_M_EVSTDD || d->id == PPC_M_EVSTDDX)) {
        const uint32_t t = v[0];

        v[0] = v[1];
        v[1] = t;
    }
    for (uint32_t i = 0u; i < n; i++) {
        if ((x = ppc_store(c, ea + i * width, width, v[i])) != PPC_EXC_NONE) {
            return fault(c, pc, true, (ppc_ivor_t)x);
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* One instruction                                                     */
/* ------------------------------------------------------------------ */

/* The halfword multiplies, from their names' parts. */
/*
 * One byte a mnemonic, indexed by it: the search over these forty was
 * a tenth of spebench's time on the F746 once the rest was translated.
 * The translator reads the same bits (ppc_spe_mh_flags, lower_ev_mh).
 */
#define MH(id, odd, s, f, sat, acc)                                            \
    [id] = (uint8_t)(PPC_SPE_MH_VALID | ((odd) ? PPC_SPE_MH_ODD : 0u) |        \
                     ((s) ? PPC_SPE_MH_S : 0u) | ((f) ? PPC_SPE_MH_F : 0u) |   \
                     ((sat) ? PPC_SPE_MH_SAT : 0u) | ((uint32_t)(acc) << PPC_SPE_MH_ACC_SHIFT))
static const uint8_t k_mh[PPC_M_COUNT] = {
    MH(PPC_M_EVMHESMF, 0, 1, 1, 0, ACC_NONE),
    MH(PPC_M_EVMHESMFA, 0, 1, 1, 0, ACC_SET),
    MH(PPC_M_EVMHESMFAAW, 0, 1, 1, 0, ACC_ADD),
    MH(PPC_M_EVMHESMFANW, 0, 1, 1, 0, ACC_SUB),
    MH(PPC_M_EVMHESMI, 0, 1, 0, 0, ACC_NONE),
    MH(PPC_M_EVMHESMIA, 0, 1, 0, 0, ACC_SET),
    MH(PPC_M_EVMHESMIAAW, 0, 1, 0, 0, ACC_ADD),
    MH(PPC_M_EVMHESMIANW, 0, 1, 0, 0, ACC_SUB),
    MH(PPC_M_EVMHESSF, 0, 1, 1, 1, ACC_NONE),
    MH(PPC_M_EVMHESSFA, 0, 1, 1, 1, ACC_SET),
    MH(PPC_M_EVMHESSFAAW, 0, 1, 1, 1, ACC_ADD),
    MH(PPC_M_EVMHESSFANW, 0, 1, 1, 1, ACC_SUB),
    MH(PPC_M_EVMHESSIAAW, 0, 1, 0, 1, ACC_ADD),
    MH(PPC_M_EVMHESSIANW, 0, 1, 0, 1, ACC_SUB),
    MH(PPC_M_EVMHEUMI, 0, 0, 0, 0, ACC_NONE),
    MH(PPC_M_EVMHEUMIA, 0, 0, 0, 0, ACC_SET),
    MH(PPC_M_EVMHEUMIAAW, 0, 0, 0, 0, ACC_ADD),
    MH(PPC_M_EVMHEUMIANW, 0, 0, 0, 0, ACC_SUB),
    MH(PPC_M_EVMHEUSIAAW, 0, 0, 0, 1, ACC_ADD),
    MH(PPC_M_EVMHEUSIANW, 0, 0, 0, 1, ACC_SUB),
    MH(PPC_M_EVMHOSMF, 1, 1, 1, 0, ACC_NONE),
    MH(PPC_M_EVMHOSMFA, 1, 1, 1, 0, ACC_SET),
    MH(PPC_M_EVMHOSMFAAW, 1, 1, 1, 0, ACC_ADD),
    MH(PPC_M_EVMHOSMFANW, 1, 1, 1, 0, ACC_SUB),
    MH(PPC_M_EVMHOSMI, 1, 1, 0, 0, ACC_NONE),
    MH(PPC_M_EVMHOSMIA, 1, 1, 0, 0, ACC_SET),
    MH(PPC_M_EVMHOSMIAAW, 1, 1, 0, 0, ACC_ADD),
    MH(PPC_M_EVMHOSMIANW, 1, 1, 0, 0, ACC_SUB),
    MH(PPC_M_EVMHOSSF, 1, 1, 1, 1, ACC_NONE),
    MH(PPC_M_EVMHOSSFA, 1, 1, 1, 1, ACC_SET),
    MH(PPC_M_EVMHOSSFAAW, 1, 1, 1, 1, ACC_ADD),
    MH(PPC_M_EVMHOSSFANW, 1, 1, 1, 1, ACC_SUB),
    MH(PPC_M_EVMHOSSIAAW, 1, 1, 0, 1, ACC_ADD),
    MH(PPC_M_EVMHOSSIANW, 1, 1, 0, 1, ACC_SUB),
    MH(PPC_M_EVMHOUMI, 1, 0, 0, 0, ACC_NONE),
    MH(PPC_M_EVMHOUMIA, 1, 0, 0, 0, ACC_SET),
    MH(PPC_M_EVMHOUMIAAW, 1, 0, 0, 0, ACC_ADD),
    MH(PPC_M_EVMHOUMIANW, 1, 0, 0, 0, ACC_SUB),
    MH(PPC_M_EVMHOUSIAAW, 1, 0, 0, 1, ACC_ADD),
    MH(PPC_M_EVMHOUSIANW, 1, 0, 0, 1, ACC_SUB),
};
#undef MH

_Static_assert(ACC_NONE == PPC_SPE_MH_ACC_NONE && ACC_SET == PPC_SPE_MH_ACC_SET &&
                   ACC_ADD == PPC_SPE_MH_ACC_ADD && ACC_SUB == PPC_SPE_MH_ACC_SUB,
               "the translator reads the accumulator's use by these numbers");

uint32_t ppc_spe_mh_flags(uint32_t id)
{
    return (id < (uint32_t)PPC_M_COUNT) ? k_mh[id] : 0u;
}

static bool mh_of(uint32_t id, mh_t *m)
{
    const uint32_t f = ppc_spe_mh_flags(id);

    if (f == 0u) {
        return false;
    }
    m->odd = (f & PPC_SPE_MH_ODD) != 0u;
    m->s = (f & PPC_SPE_MH_S) != 0u;
    m->f = (f & PPC_SPE_MH_F) != 0u;
    m->sat = (f & PPC_SPE_MH_SAT) != 0u;
    m->acc = (uint8_t)((f >> PPC_SPE_MH_ACC_SHIFT) & 3u);
    return true;
}

/*
 * Run one SPE instruction, MSR[SPE] already checked by the caller --
 * brinc runs with it clear (6.2.4). False means an interrupt was
 * entered and nothing happened.
 */
EMU_NOINLINE bool ppc_spe_exec(ppc_cpu_t *c, const ppc_insn_t *d, uint32_t pc)
{
    const uint32_t ah = hi(c, d->ra);
    const uint32_t al = lo(c, d->ra);
    const uint32_t bh = hi(c, d->rb);
    const uint32_t bl = lo(c, d->rb);
    bool ovh;
    bool ovl;
    mh_t m;

    switch (d->id) {
    case PPC_M_BRINC:
        c->r[d->rd] = brinc(al, bl); /* the upper half untouched (6.2.4) */
        return true;
    case PPC_M_EVABS:
        put(c, d->rd, ((int32_t)ah < 0) ? 0u - ah : ah, ((int32_t)al < 0) ? 0u - al : al);
        return true;
    case PPC_M_EVNEG:
        put(c, d->rd, 0u - ah, 0u - al);
        return true;
    case PPC_M_EVADDW:
        put(c, d->rd, ah + bh, al + bl);
        return true;
    case PPC_M_EVSUBFW:
        put(c, d->rd, bh - ah, bl - al);
        return true;
    case PPC_M_EVADDIW:
        put(c, d->rd, bh + d->ui, bl + d->ui);
        return true;
    case PPC_M_EVSUBIFW:
        put(c, d->rd, bh - d->ui, bl - d->ui);
        return true;
    case PPC_M_EVAND:
        put(c, d->rd, ah & bh, al & bl);
        return true;
    case PPC_M_EVANDC:
        put(c, d->rd, ah & ~bh, al & ~bl);
        return true;
    case PPC_M_EVEQV:
        put(c, d->rd, ~(ah ^ bh), ~(al ^ bl));
        return true;
    case PPC_M_EVNAND:
        put(c, d->rd, ~(ah & bh), ~(al & bl));
        return true;
    case PPC_M_EVNOR:
        put(c, d->rd, ~(ah | bh), ~(al | bl));
        return true;
    case PPC_M_EVOR:
        put(c, d->rd, ah | bh, al | bl);
        return true;
    case PPC_M_EVORC:
        put(c, d->rd, ah | ~bh, al | ~bl);
        return true;
    case PPC_M_EVXOR:
        put(c, d->rd, ah ^ bh, al ^ bl);
        return true;
    case PPC_M_EVCNTLZW:
        put(c, d->rd, clz32(ah), clz32(al));
        return true;
    case PPC_M_EVCNTLSW:
        put(c, d->rd, cls32(ah), cls32(al));
        return true;
    case PPC_M_EVEXTSB:
        put(c, d->rd, (uint32_t)(int32_t)(int8_t)ah, (uint32_t)(int32_t)(int8_t)al);
        return true;
    case PPC_M_EVEXTSH:
        put(c, d->rd, (uint32_t)(int32_t)(int16_t)ah, (uint32_t)(int32_t)(int16_t)al);
        return true;
    case PPC_M_EVRNDW:
        put(c, d->rd, (ah + 0x8000u) & 0xFFFF0000u, (al + 0x8000u) & 0xFFFF0000u);
        return true;
    case PPC_M_EVMERGEHI:
        put(c, d->rd, ah, bh);
        return true;
    case PPC_M_EVMERGELO:
        put(c, d->rd, al, bl);
        return true;
    case PPC_M_EVMERGEHILO:
        put(c, d->rd, ah, bl);
        return true;
    case PPC_M_EVMERGELOHI:
        put(c, d->rd, al, bh);
        return true;
    case PPC_M_EVRLW:
        put(c, d->rd, rotl(ah, bh & 31u), rotl(al, bl & 31u));
        return true;
    case PPC_M_EVRLWI:
        put(c, d->rd, rotl(ah, d->ui), rotl(al, d->ui));
        return true;
    case PPC_M_EVSLW:
        put(c, d->rd, sl(ah, bh & 63u), sl(al, bl & 63u));
        return true;
    case PPC_M_EVSLWI:
        put(c, d->rd, sl(ah, d->ui), sl(al, d->ui));
        return true;
    case PPC_M_EVSRWU:
        put(c, d->rd, sru(ah, bh & 63u), sru(al, bl & 63u));
        return true;
    case PPC_M_EVSRWS:
        put(c, d->rd, srs(ah, bh & 63u), srs(al, bl & 63u));
        return true;
    case PPC_M_EVSRWIU:
        put(c, d->rd, sru(ah, d->ui), sru(al, d->ui));
        return true;
    case PPC_M_EVSRWIS:
        put(c, d->rd, srs(ah, d->ui), srs(al, d->ui));
        return true;
    case PPC_M_EVSPLATI:
        put(c, d->rd, d->ui, d->ui);
        return true;
    case PPC_M_EVSPLATFI:
        /* SIMM || 27 zeros: the five bits at the top of each word */
        put(c, d->rd, d->ui << 27, d->ui << 27);
        return true;
    case PPC_M_EVCMPEQ:
        cmp_field(c, d->crf, ah == bh, al == bl);
        return true;
    case PPC_M_EVCMPGTS:
        cmp_field(c, d->crf, (int32_t)ah > (int32_t)bh, (int32_t)al > (int32_t)bl);
        return true;
    case PPC_M_EVCMPGTU:
        cmp_field(c, d->crf, ah > bh, al > bl);
        return true;
    case PPC_M_EVCMPLTS:
        cmp_field(c, d->crf, (int32_t)ah < (int32_t)bh, (int32_t)al < (int32_t)bl);
        return true;
    case PPC_M_EVCMPLTU:
        cmp_field(c, d->crf, ah < bh, al < bl);
        return true;
    case PPC_M_EVSEL: {
        /* ch is the field's first bit, cl its second */
        const uint32_t f = c->crf[d->crf];

        put(c, d->rd, ((f & 8u) != 0u) ? ah : bh, ((f & 4u) != 0u) ? al : bl);
        return true;
    }
    case PPC_M_EVDIVWS: {
        const uint32_t h = divws(ah, bh, &ovh);
        const uint32_t l = divws(al, bl, &ovl);

        put(c, d->rd, h, l);
        overflow(c, ovh, ovl);
        return true;
    }
    case PPC_M_EVDIVWU: {
        const uint32_t h = divwu(ah, bh, &ovh);
        const uint32_t l = divwu(al, bl, &ovl);

        put(c, d->rd, h, l);
        overflow(c, ovh, ovl);
        return true;
    }
    case PPC_M_EVMRA:
        c->acc = join(ah, al);
        put(c, d->rd, ah, al);
        return true;
    case PPC_M_EVADDSMIAAW:
    case PPC_M_EVADDUMIAAW:
        ev_acc(c, d, false, false, false);
        return true;
    case PPC_M_EVADDSSIAAW:
        ev_acc(c, d, false, true, true);
        return true;
    case PPC_M_EVADDUSIAAW:
        ev_acc(c, d, false, true, false);
        return true;
    case PPC_M_EVSUBFSMIAAW:
    case PPC_M_EVSUBFUMIAAW:
        ev_acc(c, d, true, false, false);
        return true;
    case PPC_M_EVSUBFSSIAAW:
        ev_acc(c, d, true, true, true);
        return true;
    case PPC_M_EVSUBFUSIAAW:
        ev_acc(c, d, true, true, false);
        return true;

    /* the guarded halfword forms */
    case PPC_M_EVMHEGSMFAA:
        ev_mhg(c, d, false, true, true, false);
        return true;
    case PPC_M_EVMHEGSMFAN:
        ev_mhg(c, d, false, true, true, true);
        return true;
    case PPC_M_EVMHEGSMIAA:
        ev_mhg(c, d, false, true, false, false);
        return true;
    case PPC_M_EVMHEGSMIAN:
        ev_mhg(c, d, false, true, false, true);
        return true;
    case PPC_M_EVMHEGUMIAA:
        ev_mhg(c, d, false, false, false, false);
        return true;
    case PPC_M_EVMHEGUMIAN:
        ev_mhg(c, d, false, false, false, true);
        return true;
    case PPC_M_EVMHOGSMFAA:
        ev_mhg(c, d, true, true, true, false);
        return true;
    case PPC_M_EVMHOGSMFAN:
        ev_mhg(c, d, true, true, true, true);
        return true;
    case PPC_M_EVMHOGSMIAA:
        ev_mhg(c, d, true, true, false, false);
        return true;
    case PPC_M_EVMHOGSMIAN:
        ev_mhg(c, d, true, true, false, true);
        return true;
    case PPC_M_EVMHOGUMIAA:
        ev_mhg(c, d, true, false, false, false);
        return true;
    case PPC_M_EVMHOGUMIAN:
        ev_mhg(c, d, true, false, false, true);
        return true;

    /* the word multiplies, high */
    case PPC_M_EVMWHSMF:
        ev_mwh(c, d, true, true, false, false);
        return true;
    case PPC_M_EVMWHSMFA:
        ev_mwh(c, d, true, true, false, true);
        return true;
    case PPC_M_EVMWHSMI:
        ev_mwh(c, d, true, false, false, false);
        return true;
    case PPC_M_EVMWHSMIA:
        ev_mwh(c, d, true, false, false, true);
        return true;
    case PPC_M_EVMWHSSF:
        ev_mwh(c, d, true, true, true, false);
        return true;
    case PPC_M_EVMWHSSFA:
        ev_mwh(c, d, true, true, true, true);
        return true;
    case PPC_M_EVMWHUMI:
        ev_mwh(c, d, false, false, false, false);
        return true;
    case PPC_M_EVMWHUMIA:
        ev_mwh(c, d, false, false, false, true);
        return true;

    /* low */
    case PPC_M_EVMWLUMI:
        ev_mwl(c, d, ACC_NONE, false, false);
        return true;
    case PPC_M_EVMWLUMIA:
        ev_mwl(c, d, ACC_SET, false, false);
        return true;
    case PPC_M_EVMWLSMIAAW:
    case PPC_M_EVMWLUMIAAW:
        ev_mwl(c, d, ACC_ADD, false, false);
        return true;
    case PPC_M_EVMWLSMIANW:
    case PPC_M_EVMWLUMIANW:
        ev_mwl(c, d, ACC_SUB, false, false);
        return true;
    case PPC_M_EVMWLSSIAAW:
        ev_mwl(c, d, ACC_ADD, true, true);
        return true;
    case PPC_M_EVMWLSSIANW:
        ev_mwl(c, d, ACC_SUB, true, true);
        return true;
    case PPC_M_EVMWLUSIAAW:
        ev_mwl(c, d, ACC_ADD, true, false);
        return true;
    case PPC_M_EVMWLUSIANW:
        ev_mwl(c, d, ACC_SUB, true, false);
        return true;

    /* one 64-bit product */
    case PPC_M_EVMWSMF:
        ev_mw(c, d, true, true, false, ACC_NONE);
        return true;
    case PPC_M_EVMWSMFA:
        ev_mw(c, d, true, true, false, ACC_SET);
        return true;
    case PPC_M_EVMWSMFAA:
        ev_mw(c, d, true, true, false, ACC_ADD);
        return true;
    case PPC_M_EVMWSMFAN:
        ev_mw(c, d, true, true, false, ACC_SUB);
        return true;
    case PPC_M_EVMWSMI:
        ev_mw(c, d, true, false, false, ACC_NONE);
        return true;
    case PPC_M_EVMWSMIA:
        ev_mw(c, d, true, false, false, ACC_SET);
        return true;
    case PPC_M_EVMWSMIAA:
        ev_mw(c, d, true, false, false, ACC_ADD);
        return true;
    case PPC_M_EVMWSMIAN:
        ev_mw(c, d, true, false, false, ACC_SUB);
        return true;
    case PPC_M_EVMWSSF:
        ev_mw(c, d, true, true, true, ACC_NONE);
        return true;
    case PPC_M_EVMWSSFA:
        ev_mw(c, d, true, true, true, ACC_SET);
        return true;
    case PPC_M_EVMWSSFAA:
        ev_mw(c, d, true, true, true, ACC_ADD);
        return true;
    case PPC_M_EVMWSSFAN:
        ev_mw(c, d, true, true, true, ACC_SUB);
        return true;
    case PPC_M_EVMWUMI:
        ev_mw(c, d, false, false, false, ACC_NONE);
        return true;
    case PPC_M_EVMWUMIA:
        ev_mw(c, d, false, false, false, ACC_SET);
        return true;
    case PPC_M_EVMWUMIAA:
        ev_mw(c, d, false, false, false, ACC_ADD);
        return true;
    case PPC_M_EVMWUMIAN:
        ev_mw(c, d, false, false, false, ACC_SUB);
        return true;

    case PPC_M_EVSTDD:
    case PPC_M_EVSTDDX:
    case PPC_M_EVSTDW:
    case PPC_M_EVSTDWX:
    case PPC_M_EVSTDH:
    case PPC_M_EVSTDHX:
    case PPC_M_EVSTWWE:
    case PPC_M_EVSTWWEX:
    case PPC_M_EVSTWWO:
    case PPC_M_EVSTWWOX:
    case PPC_M_EVSTWHE:
    case PPC_M_EVSTWHEX:
    case PPC_M_EVSTWHO:
    case PPC_M_EVSTWHOX:
        return ev_store(c, d, pc);
    case PPC_M_EVLDD:
    case PPC_M_EVLDDX:
    case PPC_M_EVLDW:
    case PPC_M_EVLDWX:
    case PPC_M_EVLDH:
    case PPC_M_EVLDHX:
    case PPC_M_EVLWHE:
    case PPC_M_EVLWHEX:
    case PPC_M_EVLWHOU:
    case PPC_M_EVLWHOUX:
    case PPC_M_EVLWHOS:
    case PPC_M_EVLWHOSX:
    case PPC_M_EVLWWSPLAT:
    case PPC_M_EVLWWSPLATX:
    case PPC_M_EVLWHSPLAT:
    case PPC_M_EVLWHSPLATX:
    case PPC_M_EVLHHESPLAT:
    case PPC_M_EVLHHESPLATX:
    case PPC_M_EVLHHOUSPLAT:
    case PPC_M_EVLHHOUSPLATX:
    case PPC_M_EVLHHOSSPLAT:
    case PPC_M_EVLHHOSSPLATX:
        return ev_load(c, d, pc);
    default:
        break;
    }
    if (mh_of(d->id, &m)) {
        ev_mh(c, d, m);
        return true;
    }
    /*
     * Every PPC_S_EV mnemonic is a case above or in mh_of's table; one
     * that is neither is a decoder entry with no semantics, and an
     * illegal instruction says so rather than computing nothing.
     */
    ppc_cpu_raise(c, PPC_IVOR_PROGRAM, pc, PPC_ESR_PIL);
    return false;
}
