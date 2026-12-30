/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_rv_vec.c - the vector loads and stores' short ways against the long
 * one (rv_vec.c).
 *
 * An access whose bytes are all plain RAM's is copied (vmem_strided,
 * vmem_indexed), and translated code asks for the copy alone
 * (rv_hart_vec_plain); any other goes an element at a time through
 * rv_hart_load and rv_hart_store. The long way is what Spike agrees with
 * (vecall.c, which locks a PMP entry to take it). Here the same access is
 * made each way, in memory made of edges: RAMs that end beside a ROM, a
 * device or nothing, at address 0 and at the last there is, one smaller
 * than a segment, one that starts in the middle of a doubleword, and one
 * that can only be written.
 *
 * And that the short way is taken where it can be, and that translated code
 * keeps what it can of the instructions: nothing else would say so but the
 * time.
 */
#include "tests.h"

#include "rv32/rv_hart.h"
#include "rv32/rv_vec.h"

#include "emu/emu_bus.h"

#include "rv32/rv_ir.h"

#include <stdbool.h>
#include <string.h>

#if RV_EXT_ZVE32X

#define BYTES 0x240u
#define LOGGED 512u

typedef struct {
    uint32_t base, size;
    uint8_t kind, perm;
} place_t;

static const place_t k_places[] = {
    {0x80000000u, 0x240u, EMU_MEM_RAM, EMU_PERM_RWX},
    {0x80000240u, 0x080u, EMU_MEM_ROM, EMU_PERM_R},
    {0x80000300u, 0x100u, EMU_MEM_MMIO, EMU_PERM_R | EMU_PERM_W},
    {0x90000000u, 0x020u, EMU_MEM_RAM, EMU_PERM_RWX},
    {0x90000044u, 0x100u, EMU_MEM_RAM, EMU_PERM_RWX},
    {0xA0000000u, 0x080u, EMU_MEM_RAM, EMU_PERM_W},
    {0x00000000u, 0x100u, EMU_MEM_RAM, EMU_PERM_RWX},
    {0xFFFFFF80u, 0x080u, EMU_MEM_RAM, EMU_PERM_RWX},
};
#define PLACES (sizeof(k_places) / sizeof(k_places[0]))

/* One way of making the access: a hart, its memory, and what its device was
 * asked, in order. */
typedef struct {
    rv_hart_t h;
    emu_bus_t bus;
    uint8_t mem[PLACES][BYTES] __attribute__((aligned(8)));
    uint32_t log[LOGGED][3];
    uint32_t logged;
} side_t;

static side_t g_side[4];
static uint32_t g_rnd;

static uint32_t rnd(void)
{
    g_rnd ^= g_rnd << 13;
    g_rnd ^= g_rnd >> 17;
    g_rnd ^= g_rnd << 5;
    return g_rnd;
}

static void note(side_t *s, uint32_t off, uint32_t size, uint32_t v)
{
    if (s->logged < LOGGED) {
        s->log[s->logged][0] = off;
        s->log[s->logged][1] = size;
        s->log[s->logged][2] = v;
    }
    s->logged++;
}

/* A read is not the same twice, and the top of the device is refused. */
static emu_fault_t dev_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    side_t *const s = (side_t *)ctx;

    if (off >= 0xC0u) {
        return EMU_FAULT_LOAD;
    }
    note(s, off, size, 0u);
    *out = 0x01020304u * s->logged + off;
    return EMU_FAULT_NONE;
}

static emu_fault_t dev_write(void *ctx, uint32_t off, uint32_t size, uint32_t val)
{
    if (off >= 0xC0u) {
        return EMU_FAULT_STORE;
    }
    note((side_t *)ctx, off, size | 0x100u, val);
    return EMU_FAULT_NONE;
}

static const emu_dev_ops_t k_dev = {dev_read, dev_write, NULL};

static void side_init(side_t *s)
{
    emu_bus_init(&s->bus);
    for (uint32_t i = 0u; i < PLACES; i++) {
        const place_t *const p = &k_places[i];
        const emu_region_t r = {.base = p->base,
                                .size = p->size,
                                .host = (p->kind == EMU_MEM_MMIO) ? NULL : s->mem[i],
                                .ops = (p->kind == EMU_MEM_MMIO) ? &k_dev : NULL,
                                .ctx = s,
                                .name = "place",
                                .kind = p->kind,
                                .perm = p->perm,
                                .widths = EMU_W8 | EMU_W16 | EMU_W32};

        CHECK(emu_bus_add(&s->bus, &r));
    }
    rv_hart_init(&s->h, &s->bus, 0u);
    rv_hart_reset(&s->h, 0x80000000u);
}

/*
 * The place that has every byte of [lo, hi) as plain RAM, or -1. The bus
 * remembers the last RAM an element was read from or written to where all is
 * permitted, which is how it is known that none was; so of the one that can
 * only be written, nothing is asked.
 */
static int32_t ram_of(int64_t lo, int64_t hi)
{
    for (uint32_t i = 0u; i < PLACES; i++) {
        const place_t *const p = &k_places[i];

        if (p->kind == EMU_MEM_RAM && lo >= (int64_t)p->base &&
            hi <= (int64_t)p->base + (int64_t)p->size && p->perm == EMU_PERM_RWX) {
            return (int32_t)i;
        }
    }
    return -1;
}

static uint32_t get(const side_t *s, uint32_t vr, uint32_t i, uint32_t b)
{
    const uint8_t *const p = (const uint8_t *)s->h.v + vr * RV_VLENB + i * b;
    uint32_t v = 0u;

    for (uint32_t k = 0u; k < b; k++) {
        v |= (uint32_t)p[k] << (8u * k);
    }
    return v;
}

static void put(side_t *s, uint32_t vr, uint32_t i, uint32_t b, uint32_t v)
{
    uint8_t *const p = (uint8_t *)s->h.v + vr * RV_VLENB + i * b;

    if (vr * RV_VLENB + (i + 1u) * b <= 32u * RV_VLENB) {
        for (uint32_t k = 0u; k < b; k++) {
            p[k] = (uint8_t)(v >> (8u * k));
        }
    }
}

/* An address near an end of one of the places, or inside it. */
static uint32_t somewhere(uint32_t *in)
{
    const uint32_t i = rnd() % (PLACES + 4u);
    const place_t *const p = &k_places[(i < PLACES) ? i : 0u];
    const uint32_t near = rnd() % 72u;

    *in = p->size;
    switch (rnd() % 4u) {
    case 0u: return p->base + near - 24u;
    case 1u: return p->base + p->size - near;
    default: return p->base + (rnd() % p->size & ~7u);
    }
}

typedef struct {
    uint32_t taken, faults, refused, plain, reserved;
} tally_t;

/* What differs between two sides once both are done, or NULL. */
static const char *differs(const side_t *a, const side_t *b, bool every)
{
    if (memcmp(a->h.v, b->h.v, sizeof(a->h.v)) != 0) {
        return "registers";
    }
    if (a->h.vl != b->h.vl || a->h.vstart != b->h.vstart ||
        a->h.vtype != b->h.vtype || a->h.mstatus != b->h.mstatus) {
        return "vl, vstart, vtype or VS";
    }
    if (memcmp(a->mem, b->mem, sizeof(a->mem)) != 0) {
        return "memory";
    }
    if (a->logged != b->logged || memcmp(a->log, b->log, sizeof(a->log)) != 0) {
        return "what the device was asked";
    }
#if RV_EXT_A
    /* the short way may break a reservation between two elements too */
    if (a->h.resv_valid != b->h.resv_valid && (every || a->h.resv_valid)) {
        return "the reservation";
    }
#endif
    (void)every;
    return NULL;
}

static void one(uint32_t n, tally_t *t)
{
    static const uint32_t k_vtypes = 0x100u;
    side_t *const fast = &g_side[0];
    side_t *const slow = &g_side[1];
    side_t *const plain = &g_side[2];
    uint32_t vt, vlmax;

    do {
        vt = rnd() % k_vtypes;
        vlmax = rv_vec_vlmax(vt);
    } while (vlmax == 0u);

    const uint32_t sew = (vt >> 3) & 7u;
    const int32_t lg = ((vt & 7u) > 4u) ? (int32_t)(vt & 7u) - 8 : (int32_t)(vt & 7u);
    const uint32_t mop = rnd() & 3u;
    const uint32_t eew = rnd() % (((mop & 1u) == 0u && RV_ELEN == 64u) ? 4u : 3u);
    const bool load = (rnd() & 1u) != 0u;
    const bool vm = (rnd() & 1u) != 0u;
    uint32_t nf = ((rnd() & 1u) != 0u) ? 0u : rnd() % 8u;
    const bool indexed = (mop & 1u) != 0u;
    const int32_t emul = lg + (int32_t)eew - (int32_t)sew;
    const uint32_t ig = (emul > 0 && emul < 4) ? 1u << emul : 1u;
    const uint32_t dg = indexed ? ((lg > 0) ? 1u << lg : 1u) : ig;
    const uint32_t eb = 1u << (indexed ? sew : eew);
    uint32_t vd = rnd() % 32u;
    uint32_t r2 = rnd() % 32u;
    uint32_t size;
    uint32_t base = somewhere(&size);
    int32_t stride;

    /* legal, seven times in eight */
    if (rnd() % 8u != 0u) {
        nf %= 8u / dg;
        vd &= ~(dg - 1u);
        vd = (vd + (nf + 1u) * dg > 32u) ? 0u : vd;
        vd = (!vm && load && vd == 0u) ? dg : vd;
        r2 = indexed ? r2 & ~(ig - 1u) : r2;
    }
    stride = (int32_t)((nf + 1u) * eb);
    if (mop == 0u) {
        static const uint8_t k_op[8] = {0u, 0u, 0u, 0u, 0u, 8u, 11u, 16u};

        r2 = k_op[rnd() % 8u];
    } else if (mop == 2u) {
        const uint32_t k = rnd() % 8u;

        r2 = 13u;
        stride = (k == 0u)  ? 0
                 : (k < 3u) ? (int32_t)(rnd() % 97u) - 48
                 : (k < 5u) ? (int32_t)eb * ((int32_t)(rnd() % 9u) - 4)
                 : (k < 6u) ? -stride
                            : stride;
    }
    const uint32_t insn = (nf << 29) | (mop << 26) | ((vm ? 1u : 0u) << 25) |
                          (r2 << 20) | (11u << 15) |
                          (((eew == 0u) ? 0u : eew + 4u) << 12) | (vd << 7) |
                          (load ? 0x07u : 0x27u);
    const uint32_t vl = ((rnd() & 1u) != 0u) ? vlmax : rnd() % (vlmax + 1u);
    const uint32_t vstart = (rnd() % 4u != 0u) ? 0u : rnd() % (vl + 2u);

    for (uint32_t i = 0u; i < sizeof(fast->h.v) / 4u; i++) {
        ((uint32_t *)(void *)fast->h.v)[i] = rnd();
    }
    for (uint32_t i = 0u; i < sizeof(fast->mem); i += 4u) {
        const uint32_t v = rnd();

        memcpy((uint8_t *)fast->mem + i, &v, 4u);
    }
    if (rnd() % 8u == 0u) {
        memset(fast->h.v[0], (rnd() & 1u) ? 0xFF : 0, RV_VLENB);
    }
    if (indexed) {
        const uint32_t reach = (size < 0x60u) ? size : 0x60u;

        for (uint32_t i = 0u; i < vlmax; i++) {
            uint32_t v = rnd() % reach;

            v = ((rnd() & 1u) != 0u) ? v & ~7u : v;
            if (eew == 2u && rnd() % 32u == 0u) { /* somewhere else */
                uint32_t none;

                v = somewhere(&none) - base;
            }
            put(fast, r2, i, 1u << eew, v);
        }
    }
    rv_hart_t *const h = &fast->h;

    h->x[11] = base;
    h->x[13] = (uint32_t)stride;
    h->vtype = vt;
    h->vl = vl;
    h->vstart = vstart;
    h->mstatus = (h->mstatus & ~(uint32_t)MSTATUS_VS_MASK) | (1u << 9); /* Initial */
#if RV_EXT_A
    h->resv_valid = rnd() % 4u == 0u;
    h->resv_addr = (base + (rnd() % 64u) - 16u) & ~3u;
#endif

    /* every byte it touches plain RAM's: which says that it is copied */
    const bool whole = mop == 0u && r2 == 8u;
    const uint32_t evl = whole                       ? (nf + 1u) * RV_VLENB / eb
                         : (mop == 0u && r2 == 11u) ? (vl + 7u) / 8u
                                                    : vl;
    bool ram = vstart < evl;
    bool every = true; /* contiguous, all active: one reservation, one answer */

    if (whole) {
        stride = (int32_t)eb;
    }
    if (!indexed) {
        const int64_t a = (int64_t)base + (int64_t)vstart * stride;
        const int64_t b = (int64_t)base + ((int64_t)evl - 1) * stride;
        const int64_t lo = (a < b) ? a : b;
        const int64_t hi = ((a < b) ? b : a) + (int64_t)(whole ? eb : (nf + 1u) * eb);

        ram = ram && ram_of(lo, hi) >= 0 &&
              (RV_MISALIGNED_OK || (base % eb == 0u && stride % (int32_t)eb == 0));
        /* nor one across two words, which breaks its first alone */
        every = vm && (whole || stride == (int32_t)((nf + 1u) * eb)) && base % eb == 0u;
    } else {
        int32_t in = -1;

        for (uint32_t i = vstart; i < evl; i++) {
            const uint32_t at = base + get(fast, r2, i, 1u << eew);

            if (i == vstart || vm || ((h->v[0][i >> 3] >> (i & 7u)) & 1u) != 0u) {
                const int32_t p = ram_of(at, (int64_t)at + (nf + 1u) * eb);

                ram = ram && p >= 0 && (i == vstart || p == in) &&
                      k_places[(p >= 0) ? p : 0].base % (RV_ELEN / 8u) == 0u &&
                      (RV_MISALIGNED_OK || at % eb == 0u);
                in = p;
            }
        }
#if RV_EXT_A
        ram = ram && (load || !h->resv_valid);
#endif
    }

    /*
     * What neither way may do, asked of neither: an active element off its
     * alignment is a fault where the build refuses those, the first element
     * or not, unless a fault-only-first load ends before it.
     */
    bool off = false;

    for (uint32_t i = vstart; !RV_MISALIGNED_OK && i < evl; i++) {
        const uint32_t at = base + (indexed ? get(fast, r2, i, 1u << eew)
                                            : i * (uint32_t)stride);

        off = off || (at % eb != 0u &&
                      (vm || ((h->v[0][i >> 3] >> (i & 7u)) & 1u) != 0u));
    }
    off = off && !(mop == 0u && r2 == 16u && load);

    slow->h = fast->h;
    slow->h.bus = &slow->bus;
    slow->h.data_guard = true;
    memcpy(slow->mem, fast->mem, sizeof(fast->mem));
    for (uint32_t i = 0u; i < 4u; i++) {
        g_side[i].logged = 0u;
        memset(g_side[i].log, 0, sizeof(g_side[i].log));
    }
    plain->h = fast->h;
    plain->h.bus = &plain->bus;
    memcpy(plain->mem, fast->mem, sizeof(fast->mem));

#if RV_EXT_A
    /*
     * And with no reservation, which a store looks at before anything else:
     * that it breaks one is all that may differ.
     */
    side_t *const free_of = &g_side[3];
    const bool reserved = !load && fast->h.resv_valid;

    if (reserved) {
        free_of->h = slow->h;
        free_of->h.bus = &free_of->bus;
        free_of->h.resv_valid = false;
        memcpy(free_of->mem, fast->mem, sizeof(fast->mem));
    }
#endif

    uint32_t tval[3] = {0u, 0u, 0u};

    emu_bus_flush(&fast->bus);
    const rv_exc_t e = rv_hart_vec(&fast->h, insn, &tval[0]);
    const bool copied = fast->bus.data_span == 0u;
    const rv_exc_t want = rv_hart_vec(&slow->h, insn, &tval[1]);
    const char *why = (e != want)                                  ? "the exception"
                      : (e != RV_EXC_NONE && tval[0] != tval[1]) ? "mtval"
                                                                 : NULL;

    if (why == NULL) {
        why = differs(fast, slow, every);
    }
    if (why == NULL && ram && want == RV_EXC_NONE && !copied) {
        why = "how: an element at a time";
    }
    if (why != NULL) {
        printf("  case %u: insn %08x vtype %02x vl %u vstart %u x11 %08x x13 %d: %s\n",
               (unsigned)n, (unsigned)insn, (unsigned)vt, (unsigned)vl,
               (unsigned)vstart, (unsigned)base, (int)stride, why);
    }
    CHECK(why == NULL);
#if RV_EXT_A
    if (reserved) {
        uint32_t tv = 0u;

        CHECK_EQ(rv_hart_vec(&free_of->h, insn, &tv), want);
        CHECK(want == RV_EXC_NONE || tv == tval[1]);
        free_of->h.resv_valid = slow->h.resv_valid;
        why = differs(free_of, slow, true);
        if (why != NULL) {
            printf("  case %u: insn %08x, with a reservation or not: %s\n",
                   (unsigned)n, (unsigned)insn, why);
        }
        CHECK(why == NULL);
        t->reserved++;
    }
#endif
    CHECK(!off || want != RV_EXC_NONE);
    t->taken += (ram && want == RV_EXC_NONE) ? 1u : 0u;
    t->refused += (want == RV_EXC_ILLEGAL_INSN) ? 1u : 0u;
    t->faults += (want != RV_EXC_NONE && want != RV_EXC_ILLEGAL_INSN) ? 1u : 0u;

    /* and as translated code asks: what it can, and the rest as any other */
    if (want == RV_EXC_ILLEGAL_INSN || !vm || (mop == 0u && r2 != 0u)) {
        return;
    }
    if (rv_hart_vec_plain(&plain->h, insn,
                          RV_VEC_SHAPE(eb, indexed ? 1u << eew : 0u, nf + 1u, dg))) {
        CHECK_EQ(want, RV_EXC_NONE);
        t->plain++;
    } else {
        const rv_exc_t p = rv_hart_vec(&plain->h, insn, &tval[2]);

        CHECK(!(ram && vstart == 0u)); /* one it had to take */
        CHECK_EQ(p, want);
        CHECK(p == RV_EXC_NONE || tval[2] == tval[1]);
    }
    why = differs(plain, slow, every);
    if (why != NULL) {
        printf("  case %u: insn %08x, by rv_hart_vec_plain: %s\n", (unsigned)n,
               (unsigned)insn, why);
    }
    CHECK(why == NULL);
}

static void test_short_ways(void)
{
    tally_t t = {0u, 0u, 0u, 0u, 0u};

    g_rnd = 0x5EC7025Au;
    for (uint32_t i = 0u; i < 4u; i++) {
        side_init(&g_side[i]);
    }
    for (uint32_t n = 0u; n < 60000u; n++) {
        one(n, &t);
    }
    /* it asked: each of these a good part of them */
    CHECK(t.taken > 10000u);
    CHECK(t.faults > 6000u);
    CHECK(t.refused > 1000u);
    CHECK(t.plain > 4000u);
#if RV_EXT_A
    CHECK(t.reserved > 5000u);
#endif
    printf("  vector accesses: %u copied, %u faulted, %u refused, %u by the JIT's call\n",
           (unsigned)t.taken, (unsigned)t.faults, (unsigned)t.refused,
           (unsigned)t.plain);
}
#endif

#if RV_EXT_ZVE32X && EMU_HAVE_JIT
/*
 * What is ordinary stays in translated code. An instruction that the
 * translator gives back to rv_hart_vec has the same answer, so nothing that
 * compares answers can tell; and one that it takes and should not have, of
 * registers there cannot be, is refused by nobody. The words are the
 * assembler's.
 */
static void test_lowered(void)
{
    static const struct {
        uint32_t vtype, insn;
        uint8_t op; /* or 0, for the call */
    } k[] = {
        /* whole registers, whatever vtype is */
        {0xD0u, 0x02858487u, EMU_IR_VMEM}, /* vl1re8.v v9, (a1) */
        {0xD0u, 0x2285d507u, EMU_IR_VMEM}, /* vl2re16.v v10, (a1) */
        {0xD0u, 0x6285e607u, EMU_IR_VMEM}, /* vl4re32.v v12, (a1) */
        {0xD0u, 0x028584a7u, EMU_IR_VMEM}, /* vs1r.v v9, (a1) */
        {0xD0u, 0xe2858827u, EMU_IR_VMEM}, /* vs8r.v v16, (a1) */
#if RV_ELEN == 64
        {0xD0u, 0xe285f407u, EMU_IR_VMEM}, /* vl8re64.v v8, (a1) */
        {0xD0u, 0x0285f487u, EMU_IR_VMEM}, /* vl1re64.v v9, (a1) */
        /* doublewords: e64, m2 */
        {0xD9u, 0x0205f407u, EMU_IR_VMEM}, /* vle64.v v8, (a1) */
        {0xD9u, 0x0205f427u, EMU_IR_VMEM}, /* vse64.v v8, (a1) */
        {0xD9u, 0x270c0457u, EMU_IR_VOP}, /* vand.vv v8, v16, v24 */
        {0xD9u, 0x2b0c0457u, EMU_IR_VOP}, /* vor.vv v8, v16, v24 */
        {0xD9u, 0x2f0c0457u, EMU_IR_VOP}, /* vxor.vv v8, v16, v24 */
        {0xD9u, 0x5e080457u, EMU_IR_VOP}, /* vmv.v.v v8, v16 */
        {0xD9u, 0x270fb457u, EMU_IR_VOP}, /* vand.vi v8, v16, -1 */
        {0xD9u, 0x2b003457u, EMU_IR_VOP}, /* vor.vi v8, v16, 0 */
        {0xD9u, 0x2f0fb457u, EMU_IR_VOP}, /* vxor.vi v8, v16, -1 */
        {0xD9u, 0x5e003457u, EMU_IR_VOP}, /* vmv.v.i v8, 0 */
        {0xD9u, 0x5e0fb457u, EMU_IR_VOP}, /* vmv.v.i v8, -1 */
        {0xD8u, 0x270c04d7u, EMU_IR_VOP}, /* m1: vand.vv v9, v16, v24 */
        {0xD8u, 0x271c0457u, EMU_IR_VOP}, /* m1: vand.vv v8, v17, v24 */
        {0xD8u, 0x270c8457u, EMU_IR_VOP}, /* m1: vand.vv v8, v16, v25 */
        {0xD8u, 0x5e0804d7u, EMU_IR_VOP}, /* m1: vmv.v.v v9, v16 */
        {0xD8u, 0x5e088457u, EMU_IR_VOP}, /* m1: vmv.v.v v8, v17 */
        {0xDBu, 0x270c0457u, EMU_IR_VOP}, /* m8: vand.vv v8, v16, v24 */
        /* what has no two words the same, or none of its own */
        {0xD9u, 0x5e02b457u, 0u}, /* vmv.v.i v8, 5 */
        {0xD9u, 0x2700b457u, 0u}, /* vand.vi v8, v16, 1 */
        {0xD9u, 0x250c0457u, 0u}, /* vand.vv v8, v16, v24, v0.t */
        {0xD9u, 0x030c0457u, 0u}, /* vadd.vv v8, v16, v24 */
        {0xD9u, 0x2705c457u, 0u}, /* vand.vx v8, v16, a1 */
        /* what is no instruction: a register that is no group's first */
        {0xD9u, 0x270c04d7u, 0u}, /* vand.vv v9, v16, v24 */
        {0xD9u, 0x271c0457u, 0u}, /* vand.vv v8, v17, v24 */
        {0xD9u, 0x270c8457u, 0u}, /* vand.vv v8, v16, v25 */
        {0xD9u, 0x5e0804d7u, 0u}, /* vmv.v.v v9, v16 */
        {0xD9u, 0x5e088457u, 0u}, /* vmv.v.v v8, v17 */
        {0xD9u, 0x2b0034d7u, 0u}, /* vor.vi v9, v16, 0 */
        {0xD9u, 0x2b103457u, 0u}, /* vor.vi v8, v17, 0 */
#else
        {0xD0u, 0xe285f407u, 0u}, /* vl8re64.v v8, (a1) */
        {0xD0u, 0x0285f487u, 0u}, /* vl1re64.v v9, (a1) */
#endif
    };
    static emu_ir_block_t b;
    side_t *const s = &g_side[0];

    side_init(s);
    s->h.mstatus = (s->h.mstatus & ~(uint32_t)MSTATUS_VS_MASK) | (1u << 9); /* Initial */
    /*
     * Each after its block's vsetvli, and in a block that began after it and
     * goes by the vtype there is (never the block's first: rv_ir_vec_guess).
     */
    for (uint32_t i = 0u; i < 2u * sizeof(k) / sizeof(k[0]); i++) {
        const uint32_t insn = k[i / 2u].insn, vtype = k[i / 2u].vtype;
        /* where a misaligned access is refused, no access is copied inline */
        const uint8_t op =
            (RV_MISALIGNED_OK || k[i / 2u].op != EMU_IR_VMEM) ? k[i / 2u].op : 0u;
        /* vsetvli zero, a0, vtype, or a nop; the instruction; ecall */
        const uint32_t code[3] = {((i & 1u) != 0u) ? 0x13u : 0x00057057u | (vtype << 20),
                                  insn, 0x73u};
        uint32_t vmem = 0u, vop = 0u, dirty = 0u;
        uint32_t scalar = 0x5u; /* what an immediate form is given */

        memcpy(s->mem[0], code, sizeof(code));
        s->h.vtype = vtype;
        CHECK(rv_ir_translate((emu_cpu_t *)&s->h, 0x80000000u, &b) != 0u);
        for (uint32_t j = 0u; j < b.count; j++) {
            const emu_ir_insn_t *const n = &b.insn[j];

            vmem += (n->op == EMU_IR_VMEM) ? 1u : 0u;
            vop += (n->op == EMU_IR_VOP) ? 1u : 0u;
            dirty += (n->op == EMU_IR_ORI && n->imm == MSTATUS_VS_MASK) ? 1u : 0u;
            for (uint32_t c = 0u; n->op == EMU_IR_VOP && c < j; c++) {
                if (b.insn[c].op == EMU_IR_CONST && b.insn[c].dst == n->a) {
                    scalar = b.insn[c].imm;
                }
            }
            /* a copy is of bytes, halves or words: there is no other */
            CHECK(n->op != EMU_IR_VMEM || EMU_IR_VMEM_EEW(n->imm) < 3u);
        }
        const uint32_t imm = (uint32_t)((int32_t)(insn << 12) >> 27);
        const bool ok = vmem == ((op == EMU_IR_VMEM) ? 1u : 0u) &&
                        vop == ((op == EMU_IR_VOP) ? 1u : 0u) &&
                        (op == 0u || dirty == 1u) &&
                        (vop == 0u || ((insn >> 12) & 7u) != 3u || scalar == imm);

        if (!ok) {
            printf("  %08x under vtype %02x: %u copies, %u operations of %08x, VS %u\n",
                   (unsigned)insn, (unsigned)vtype, (unsigned)vmem, (unsigned)vop,
                   (unsigned)scalar, (unsigned)dirty);
        }
        CHECK(ok);
    }
}
#endif

void test_rv_vec(void)
{
#if RV_EXT_ZVE32X
    test_short_ways();
#endif
#if RV_EXT_ZVE32X && EMU_HAVE_JIT
    test_lowered();
#endif
}
