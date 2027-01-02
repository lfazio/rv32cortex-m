/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_mp.c - two cores: what they share, and how one reaches the other.
 *
 * What the RP2350 does is what it answered: tests/armv7m-diff/mp.c, which
 * the questions named here are of. Its datasheet's chapters are in brackets.
 *
 * Everything here is under one lock, taken at each way in. In turns it is
 * nothing (emu_lock.h), and a core's slice sees the other standing still.
 * As threads (EMU_SMP) a core's own registers are its thread's: another
 * writes them only while the core is held at reset, and otherwise leaves
 * what it has to say in `raise`, `line` and armv7m_cpu_t::mail, which the
 * core reads for itself (armv7m_mp_mail).
 */

#include "armv7m_mp.h"

#if ARMV7M_CORE_COUNT > 1

#include "armv7m/armv7m_backend.h"
#include "armv7m_exc.h"
#include "emu/emu_jit.h"
#if ARMV8M_TZ_ANY
#include "armv8m_tz.h"
#endif

#include <string.h>

#define CORES ARMV7M_CORE_COUNT
#define WORDS (ARMV7M_NIRQ / 32u)

/* ------------------------------------------------------------------ */
/* What they share                                                     */
/* ------------------------------------------------------------------ */

EMU_PER_CORE uint32_t armv7m_code_gen;

/* The block between the cores, one security state's (3.1). The RP2350's
 * FIFOs hold four words, and the RP2040's, a Cortex-M0+'s, eight. */
#define FIFO_DEPTH 8u
typedef struct {
    uint32_t word[CORES][FIFO_DEPTH]; /* by the core that reads them */
    uint8_t first[CORES];
    uint8_t count[CORES];
    bool wof[CORES]; /* a write to a full one, by the core that wrote  */
    bool roe[CORES]; /* a read of an empty one, by the core that read  */
    uint32_t claimed; /* the spinlocks                                  */
    uint32_t bell[CORES];
} sio_t;

/* A reservation of the global monitor: 16 bytes, for one kind of access. */
typedef struct {
    bool open;
    uint32_t at;   /* the granule's address            */
    uint32_t kind; /* its size, security and privilege */
#if ARMV7M_CORES_PARALLEL
    /*
     * As threads, the other core's store may have asked before the
     * reservation was there and land after: only the memory says so. So what
     * it held is kept, from before the LDREX read it, and the STREX is a
     * compare and swap. One that writes a value and writes the old one back
     * in that moment is not seen.
     */
    uint32_t was[4];
    uint32_t *mem; /* where that is, or NULL for what is no RAM */
#endif
} resv_t;
#define GRANULE 16u

static struct {
    emu_lock_t lock;
    armv7m_cpu_t *core[CORES];
    bool over; /* one of them has stopped at a BKPT: the program's end */

    sio_t sio[2]; /* the Secure state's, and the Non-secure one's */
    /* What core 1 has heard in the boot ROM: how many words behind the 1 that
     * begins, or that it waits for that one, or that it has left. */
    uint32_t heard;
#define HEARD_NOTHING 8u
#define HEARD_ALL 9u
    uint32_t launch[3];

    resv_t resv[CORES];

    /* Pages that translated code of either came from: as the fields of
     * armv7m_cpu_t that are for a core alone. */
    uint32_t code_lo;
    uint32_t code_span;
    uint32_t base;
    uint32_t bits[32];
    bool wide;

    /* The interrupt lines as they are, and those that have risen since a
     * core last looked. */
    uint32_t line[CORES][WORDS];
    uint32_t raise[CORES][WORDS];
} g;

static void lock(void)
{
    emu_lock(&g.lock);
}

static void unlock(void)
{
    emu_unlock(&g.lock);
}

/* ------------------------------------------------------------------ */
/* Interrupts                                                          */
/* ------------------------------------------------------------------ */

/* Something is there for core k to read: its next look finds it. */
static void post(uint32_t k)
{
    armv7m_cpu_t *const c = g.core[k];

    if (c != NULL) {
        __atomic_store_n(&c->mail, true, __ATOMIC_SEQ_CST);
        __atomic_store_n(&c->pending_any, true, __ATOMIC_SEQ_CST);
        c->irq_maybe = true;
    }
}

/* Under the lock. */
static void drive(uint32_t k, uint32_t source, bool level)
{
    const uint32_t w = source >> 5;
    const uint32_t bit = 1u << (source & 31u);

    if (source >= ARMV7M_NIRQ || ((g.line[k][w] & bit) != 0u) == level) {
        return;
    }
    g.line[k][w] ^= bit;
    if (level) {
        g.raise[k][w] |= bit;
    }
    post(k);
}

void armv7m_mp_line(uint32_t source, bool level)
{
    lock();
    for (uint32_t k = 0u; k < CORES; k++) {
        drive(k, source, level);
    }
    unlock();
}

void armv7m_mp_mail(armv7m_cpu_t *c)
{
    const uint32_t k = c->coreid;
    uint32_t up[WORDS];
    uint32_t now[WORDS];

    lock();
    __atomic_store_n(&c->mail, false, __ATOMIC_SEQ_CST);
    memcpy(up, g.raise[k], sizeof(up));
    memcpy(now, g.line[k], sizeof(now));
    memset(g.raise[k], 0, sizeof(g.raise[k]));
    unlock();
    for (uint32_t w = 0u; w < WORDS; w++) {
        for (uint32_t s = up[w] | (c->line[w] ^ now[w]); s != 0u; s &= s - 1u) {
            const uint32_t n = 32u * w + (uint32_t)__builtin_ctz(s);

            if (((up[w] >> (n & 31u)) & 1u) != 0u) {
                armv7m_set_irq(c, n, true);
            }
            if (((now[w] >> (n & 31u)) & 1u) == 0u) {
                armv7m_set_irq(c, n, false);
            }
        }
    }
    pending_put(c, 0u, false); /* for `pending_any`, which post() raised */
}

/* ------------------------------------------------------------------ */
/* The block between them                                              */
/* ------------------------------------------------------------------ */

#define SIO_CPUID 0x000u
#define SIO_FIFO_ST 0x050u
#define SIO_FIFO_WR 0x054u
#define SIO_FIFO_RD 0x058u
#define SIO_SPINLOCK_ST 0x05Cu
#define SIO_SPINLOCK0 0x100u
#define SIO_DOORBELL 0x180u /* OUT_SET, OUT_CLR, IN_SET, IN_CLR */

#define ST_VLD 1u
#define ST_RDY 2u
#define ST_WOF 4u
#define ST_ROE 8u

/*
 * Which line a block's interrupt is (Table 95): 25 and 26 are the Secure
 * state's FIFO and doorbells, 27 and 28 the other's. A Cortex-M0+ has the
 * RP2040's instead, a FIFO's alone and a line of its own for each core.
 */
static uint32_t line_of(uint32_t k, bool ns, bool bell)
{
    if (armv7m_is_v6(g.core[k])) {
        return 15u + k;
    }
    return 25u + (ns ? 2u : 0u) + (bell ? 1u : 0u);
}

static uint32_t depth(void)
{
    return armv7m_is_v6(g.core[0]) ? 8u : 4u;
}

static uint32_t status(const sio_t *s, uint32_t k)
{
    return (s->count[k] != 0u ? ST_VLD : 0u) |
           (s->count[k ^ 1u] < depth() ? ST_RDY : 0u) |
           (s->wof[k] ? ST_WOF : 0u) | (s->roe[k] ? ST_ROE : 0u);
}

static void tell_fifo(const sio_t *s, uint32_t k)
{
    drive(k, line_of(k, s != &g.sio[0], false), (status(s, k) & ~ST_RDY) != 0u);
}

static void tell_bell(const sio_t *s, uint32_t k)
{
    if (!armv7m_is_v6(g.core[k])) {
        drive(k, line_of(k, s != &g.sio[0], true), s->bell[k] != 0u);
    }
}

/* A word for core `to`: false if there is no room for it. */
static bool put_word(sio_t *s, uint32_t to, uint32_t v)
{
    if (s->count[to] == depth()) {
        return false;
    }
    s->word[to][(s->first[to] + s->count[to]) % depth()] = v;
    s->count[to]++;
    tell_fifo(s, to);
    return true;
}

/*
 * Core 1 in the boot ROM (5.3), as the RP2350's answers and as its code
 * reads: a nought is said back and is the beginning again, wherever it
 * comes; so is any word but a 1 at the beginning, answered by a nought; and
 * behind the 1 each of three is said back, the vector table, the stack and
 * the address to run from. The program's own two noughts in front of the 1
 * empty the FIFOs and mean nothing else (mp.c `rom-wrong`).
 */
static void boot_rom(uint32_t v)
{
    armv7m_cpu_t *const c = g.core[1];

    if (v == 0u || (g.heard == HEARD_NOTHING && v != 1u)) {
        g.heard = HEARD_NOTHING;
        (void)put_word(&g.sio[0], 0u, 0u);
        return;
    }
    (void)put_word(&g.sio[0], 0u, v);
    if (g.heard == HEARD_NOTHING) {
        g.heard = 0u;
        return;
    }
    g.launch[g.heard++] = v;
    if (g.heard < 3u) {
        return;
    }
    g.heard = HEARD_ALL;
    c->vtor = g.launch[0] & 0xFFFFFF80u;
    c->msp = g.launch[1] & ~3u;
    c->r[ARMV7M_SP] = c->msp;
    c->r[ARMV7M_PC] = g.launch[2] & ~1u;
    c->xpsr = (g.launch[2] & 1u) != 0u ? ARMV7M_T : 0u;
    /* Last, and a release: its thread runs with what it reads after. */
    __atomic_store_n(&c->state, EMU_STATE_RUNNING, __ATOMIC_RELEASE);
}

static uint32_t sio_word(sio_t *s, uint32_t k, uint32_t off, bool *ok)
{
    uint32_t v = 0u;

    if (off >= SIO_SPINLOCK0 && off < SIO_SPINLOCK0 + 128u) {
        const uint32_t bit = 1u << ((off - SIO_SPINLOCK0) >> 2);

        v = bit & ~s->claimed; /* the lock's own bit, or 0 */
        s->claimed |= bit;
        return v;
    }
    switch (off) {
    case SIO_CPUID:
        return k;
    case SIO_FIFO_ST:
        return status(s, k);
    case SIO_FIFO_WR:
        return 0u;
    case SIO_FIFO_RD:
        v = s->word[k][s->first[k]];
        if (s->count[k] == 0u) {
            s->roe[k] = true;
        } else {
            s->first[k] = (uint8_t)((s->first[k] + 1u) % depth());
            s->count[k]--;
        }
        tell_fifo(s, k);
        return v;
    case SIO_SPINLOCK_ST:
        return s->claimed;
    case SIO_DOORBELL:
    case SIO_DOORBELL + 4u:
        return s->bell[k ^ 1u];
    case SIO_DOORBELL + 8u:
    case SIO_DOORBELL + 12u:
        return s->bell[k];
    default:
        *ok = false;
        return 0u;
    }
}

static bool sio_put(sio_t *s, uint32_t k, uint32_t off, uint32_t v)
{
    const uint32_t o = k ^ 1u;

    if ((off & ~0xFFu) == SIO_SPINLOCK0) {
        /* By bit 8 alone, so a write of a doorbell gives up a lock 128
         * bytes below it: the RP2350's erratum E2. */
        s->claimed &= ~(1u << ((off >> 2) & 31u));
    }
    if (off >= SIO_SPINLOCK0 && off < SIO_SPINLOCK0 + 128u) {
        return true;
    }
    switch (off) {
    case SIO_CPUID:
    case SIO_FIFO_RD:
    case SIO_SPINLOCK_ST:
        return true; /* read only */
    case SIO_FIFO_ST: /* whatever is written: mp.c `fifo-flags` */
        s->wof[k] = false;
        s->roe[k] = false;
        tell_fifo(s, k);
        return true;
    case SIO_FIFO_WR:
        if (s == &g.sio[0] && k == 0u && g.heard != HEARD_ALL) {
            boot_rom(v);
        } else if (!put_word(s, o, v)) {
            s->wof[k] = true;
        }
        tell_fifo(s, k);
        return true;
    case SIO_DOORBELL:
        s->bell[o] |= v & 0xFFu;
        tell_bell(s, o);
        return true;
    case SIO_DOORBELL + 4u:
        s->bell[o] &= ~v;
        tell_bell(s, o);
        return true;
    case SIO_DOORBELL + 8u:
        s->bell[k] |= v & 0xFFu;
        tell_bell(s, k);
        return true;
    case SIO_DOORBELL + 12u:
        s->bell[k] &= ~v;
        tell_bell(s, k);
        return true;
    default:
        return false;
    }
}

static bool doorbell(const armv7m_cpu_t *c, uint32_t off)
{
    (void)c; /* whose answer is known, in a build of one */
    return armv7m_is_v6(c) && off >= SIO_DOORBELL; /* the RP2040 has none */
}

static emu_fault_t sio_read(void *ctx, bool ns, uint32_t off, uint32_t size,
                            uint32_t *out)
{
    armv7m_cpu_t *const c = ctx;
    bool ok = !doorbell(c, off);
    uint32_t v = 0u;

    if (ok) {
        lock();
        v = sio_word(&g.sio[ns ? 1 : 0], c->coreid, off & ~3u, &ok);
        unlock();
        ARMV7M_READ_MAIL(c); /* its own line may have moved */
    }
    v >>= 8u * (off & 3u);
    *out = size == 4u ? v : v & ((1u << (8u * size)) - 1u);
    return ok ? EMU_FAULT_NONE : EMU_FAULT_LOAD;
}

static emu_fault_t sio_write(void *ctx, bool ns, uint32_t off, uint32_t size,
                             uint32_t v)
{
    armv7m_cpu_t *const c = ctx;
    bool ok = !doorbell(c, off);

    if (ok) {
        /* A narrow one is every byte's, or both halfwords' (2.1.5). */
        v = size == 1u ? (v & 0xFFu) * 0x01010101u
            : size == 2u ? (v & 0xFFFFu) * 0x00010001u
                         : v;
        lock();
        ok = sio_put(&g.sio[ns ? 1 : 0], c->coreid, off & ~3u, v);
        unlock();
        ARMV7M_READ_MAIL(c);
    }
    return ok ? EMU_FAULT_NONE : EMU_FAULT_STORE;
}

static bool non_secure(const armv7m_cpu_t *c)
{
#if ARMV8M_TZ_ANY
    return armv7m_is_tz(c) && !c->secure;
#else
    (void)c;
    return false;
#endif
}

static emu_fault_t own_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    return sio_read(ctx, non_secure(ctx), off, size, out);
}

static emu_fault_t own_write(void *ctx, uint32_t off, uint32_t size, uint32_t v)
{
    return sio_write(ctx, non_secure(ctx), off, size, v);
}

static const emu_dev_ops_t k_sio = {.read = own_read, .write = own_write};

#if ARMV8M_TZ_ANY
static emu_fault_t ns_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    return non_secure(ctx) ? EMU_FAULT_LOAD : sio_read(ctx, true, off, size, out);
}

static emu_fault_t ns_write(void *ctx, uint32_t off, uint32_t size, uint32_t v)
{
    return non_secure(ctx) ? EMU_FAULT_STORE
                           : sio_write(ctx, true, off, size, v);
}

static const emu_dev_ops_t k_sio_ns = {.read = ns_read, .write = ns_write};
#endif

/* Is this core one of a machine that has two? */
static bool one_of_two(const armv7m_cpu_t *c)
{
    return g.core[1] != NULL && c->coreid < CORES && g.core[c->coreid] == c;
}

/* From the FIFO to the doorbells, on a bus of its own. */
static emu_fault_t part_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    return own_read(ctx, off + SIO_FIFO_ST, size, out);
}

static emu_fault_t part_write(void *ctx, uint32_t off, uint32_t size, uint32_t v)
{
    return own_write(ctx, off + SIO_FIFO_ST, size, v);
}

static const emu_dev_ops_t k_sio_part = {.read = part_read, .write = part_write};

/*
 * On an RP2350 the platform has given the guest the part's own block: its
 * pins stay the guest's, and what is between two cores is between these two.
 */
static bool map_block(armv7m_cpu_t *c, emu_bus_t *bus)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c) &&
        !emu_bus_add_mmio(bus, "sio-ns", ARMV7M_SIO_NS_BASE, ARMV7M_SIO_SIZE,
                          &k_sio_ns, c)) {
        return false;
    }
#endif
    if (emu_bus_find(bus, ARMV7M_SIO_BASE) == NULL) {
        return emu_bus_add_mmio(bus, "sio", ARMV7M_SIO_BASE, ARMV7M_SIO_SIZE,
                                &k_sio, c);
    }
    const uint32_t part = ARMV7M_SIO_BASE + SIO_FIFO_ST;
    const uint32_t size = SIO_DOORBELL + 16u - SIO_FIFO_ST;

    return emu_bus_clear(bus, ARMV7M_SIO_BASE, 4u) &&
           emu_bus_clear(bus, part, size) &&
           emu_bus_add_mmio(bus, "sio-cpuid", ARMV7M_SIO_BASE, 4u, &k_sio, c) &&
           emu_bus_add_mmio(bus, "sio-cores", part, size, &k_sio_part, c);
}

/* On both cores' buses once there are two: core 0's is made before anybody
 * knows of core 1. */
bool armv7m_mp_devices(armv7m_cpu_t *c, emu_bus_t *bus)
{
    if (!one_of_two(c) || c->coreid == 0u) {
        return true;
    }
    return map_block(g.core[0], g.core[0]->bus) && map_block(c, bus);
}

/* ------------------------------------------------------------------ */
/* What a store is asked about                                         */
/* ------------------------------------------------------------------ */

/*
 * A store asks its own core one question, is the address between smc_lo and
 * smc_lo + smc_span, and a translated one another, is smc_watch set: the
 * two that a core alone asks about code. So a reservation of the other
 * core's is put in the same three fields, which widen to take it in, and
 * nothing is asked that was not.
 */
static void publish(void)
{
    for (uint32_t k = 0u; k < CORES; k++) {
        armv7m_cpu_t *const c = g.core[k];
        uint32_t lo = g.code_lo;
        uint32_t hi = g.code_lo + g.code_span;

        if (c == NULL) {
            continue;
        }
        for (uint32_t o = 0u; o < CORES; o++) {
            /* As threads its own too, for resv_t::was. */
            if ((o != k || ARMV7M_CORES_PARALLEL) && g.resv[o].open) {
                const uint32_t at = g.resv[o].at;

                if (hi == lo) {
                    lo = at;
                    hi = at + GRANULE;
                } else {
                    lo = (at < lo) ? at : lo;
                    hi = (at + GRANULE > hi) ? at + GRANULE : hi;
                }
            }
        }
        __atomic_store_n(&c->smc_lo, lo, __ATOMIC_RELAXED);
        __atomic_store_n(&c->smc_span, hi - lo, __ATOMIC_RELAXED);
        __atomic_store_n(&c->smc_watch, hi != lo ? 1u : 0u, __ATOMIC_RELAXED);
    }
}

static uint32_t kind(const armv7m_cpu_t *c, uint32_t size)
{
    return size | (armv7m_privileged(c) ? 8u : 0u) | (non_secure(c) ? 16u : 0u);
}

/*
 * Does an exclusive at `addr` go to the global monitor? On an M33 if the
 * MPU calls the address shareable, or ACTLR.EXTEXCLALL says that all are:
 * without either the core asks nobody, and two of them both succeed. The
 * others have no such bit and are taken to ask always.
 */
bool armv7m_mp_monitored(const armv7m_cpu_t *c, uint32_t addr)
{
#if ARMV8M_ANY
    if (armv7m_is_v8(c) && !armv7m_is_v81(c)) {
        return (c->actlr & ARMV8M_ACTLR_EXTEXCLALL) != 0u ||
               armv8m_shareable(c, addr);
    }
#endif
    (void)c;
    (void)addr;
    return true;
}

#if ARMV7M_CORES_PARALLEL
static void look(resv_t *r)
{
    for (uint32_t i = 0u; r->mem != NULL && i < 4u; i++) {
        r->was[i] = __atomic_load_n(&r->mem[i], __ATOMIC_SEQ_CST);
    }
}

/* The STREX itself: false if the memory is not what it was. */
static bool swap(const resv_t *r, uint32_t addr, uint32_t size, uint32_t v)
{
    uint32_t was;
    uint8_t *const p = (uint8_t *)r->mem + (addr & (GRANULE - 1u));

    memcpy(&was, (const uint8_t *)r->was + (addr & (GRANULE - 1u)), size);
    if (size == 4u) {
        return __atomic_compare_exchange_n((uint32_t *)(void *)p, &was, v, false,
                                           __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    if (size == 2u) {
        uint16_t half;

        memcpy(&half, &was, 2u);
        return __atomic_compare_exchange_n((uint16_t *)(void *)p, &half,
                                           (uint16_t)v, false, __ATOMIC_SEQ_CST,
                                           __ATOMIC_SEQ_CST);
    }
    {
        uint8_t byte;

        memcpy(&byte, &was, 1u);
        return __atomic_compare_exchange_n(p, &byte, (uint8_t)v, false,
                                           __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
}
#endif

/*
 * The reservation before the read, so that the other core's store is seen
 * by the one or by the other. It is dropped by the next exclusive of this
 * core and by a store of the other's, and by nothing this core does else:
 * its own monitor is what a CLREX or an exception closes.
 */
void armv7m_mp_ldrex(armv7m_cpu_t *c, uint32_t addr, uint32_t size)
{
    resv_t *const r = &g.resv[c->coreid];

    lock();
    r->open = armv7m_mp_monitored(c, addr);
    r->at = addr & ~(GRANULE - 1u);
    r->kind = kind(c, size);
    publish();
#if ARMV7M_CORES_PARALLEL
    {
        const emu_region_t *const m = emu_bus_find(c->bus, r->at);

        armv7m_fence_all(c);
        r->mem = (r->open && m != NULL && m->kind == (uint8_t)EMU_MEM_RAM &&
                  m->host != NULL && m->size - (r->at - m->base) >= GRANULE)
                     ? (uint32_t *)(void *)((uint8_t *)m->host + (r->at - m->base))
                     : NULL;
        look(r);
    }
#endif
    unlock();
    armv7m_fence_all(c);
}

/* This core's own monitor is closed, so nobody asks again: and the other's
 * stores need not be looked at for it. */
void armv7m_mp_clrex(armv7m_cpu_t *c)
{
    lock();
    if (g.resv[c->coreid].open) {
        g.resv[c->coreid].open = false;
        publish();
    }
    unlock();
}

/*
 * A STREX, at the bus: armv7m_cpu_t::strex says that it is one, and that it
 * failed when it did. The permissions have been asked by then, as they are
 * of a store that is refused nothing.
 */
emu_fault_t armv7m_mp_strex_bus(armv7m_cpu_t *c, uint32_t addr, uint32_t size,
                                uint32_t v)
{
    resv_t *const r = &g.resv[c->coreid];
    const emu_region_t *const m = emu_bus_find(c->bus, addr);
    emu_fault_t f = EMU_FAULT_NONE;
    bool ok;

    if (m == NULL || (m->perm & EMU_PERM_W) == 0u) {
        return emu_bus_write(c->bus, addr, size, v); /* the error it makes */
    }
    lock();
    ok = r->open && r->at == (addr & ~(GRANULE - 1u)) && r->kind == kind(c, size);
    r->open = false;
    for (uint32_t o = 0u; ok && o < CORES; o++) {
        g.resv[o].open = g.resv[o].open && g.resv[o].at != r->at;
    }
    publish();
    if (ok) {
#if ARMV7M_CORES_PARALLEL
        if (r->mem != NULL) {
            ok = swap(r, addr, size, v);
        } else
#endif
        {
            f = emu_bus_write(c->bus, addr, size, v);
        }
    }
    unlock();
    if (!ok) {
        c->strex = ARMV7M_STREX_FAILED;
    }
    return f;
}

/* ------------------------------------------------------------------ */
/* Translated code                                                     */
/* ------------------------------------------------------------------ */

#define MAP_BYTES (32u * 4096u * 32u)

static bool marked(uint32_t page)
{
    return !g.wide && page < 1024u && ((g.bits[page >> 5] >> (page & 31u)) & 1u) != 0u;
}

void armv7m_mp_mark(armv7m_cpu_t *c, uint32_t lo, uint32_t hi)
{
    bool news = false;

    lo &= ~0xFFFu;
    hi = (hi + 0xFFFu) & ~0xFFFu;
    lock();
    if (g.code_span == 0u) {
        g.base = lo & ~(MAP_BYTES - 1u);
        g.code_lo = lo;
        g.code_span = hi - lo;
        g.wide = false;
        memset(g.bits, 0, sizeof(g.bits));
        news = true;
    } else {
        const uint32_t end = g.code_lo + g.code_span;
        const uint32_t new_lo = (lo < g.code_lo) ? lo : g.code_lo;
        const uint32_t new_hi = (hi > end) ? hi : end;

        news = new_lo != g.code_lo || new_hi != end;
        g.code_lo = new_lo;
        g.code_span = new_hi - new_lo;
    }
    if (g.code_lo < g.base || g.code_lo + g.code_span > g.base + MAP_BYTES) {
        g.wide = true;
    } else {
        for (uint32_t a = lo; a < hi; a += 4096u) {
            const uint32_t page = (a - g.base) >> 12;

            news = news || !marked(page);
            g.bits[page >> 5] |= 1u << (page & 31u);
        }
    }
    if (news) {
        publish();
#if ARMV7M_CORES_PARALLEL
        /* A store of the other core's that asked before this and lands
         * after the block was read: armv7m_mp_synchronise. */
        const armv7m_cpu_t *const o = g.core[c->coreid ^ 1u];

        armv7m_fence_all(c);
        c->fresh_at = __atomic_load_n(&o->passes, __ATOMIC_SEQ_CST);
        c->fresh = (c->fresh_at & 1u) != 0u; /* inside a slice */
#endif
    }
    unlock();
    (void)c;
}

/*
 * What an ISB owes a core whose instructions another has written: to fetch
 * them again. In turns there is nothing left to do, the store having
 * discarded what both translated. As threads there are two things.
 *
 * A store the other core made to a page that was watched has asked for the
 * cache to go, and each core throws its own away: the dispatcher looks at
 * the beginning of a slice, which may be long after this.
 *
 * And one to a page that this core was the first to translate from may have
 * asked just before the page was watched and landed just after the block was
 * read. Nobody noticed, and by the architecture nobody has to before this
 * core's next ISB, or an exception's entry or return: which therefore
 * discards once more, for as long as the other core is in the slice it was
 * in when the page was first watched. Nothing it does in a later one can have
 * asked before.
 */
void armv7m_mp_synchronise(armv7m_cpu_t *c)
{
#if EMU_HAVE_JIT
    emu_jit_flush_pending();
    if (EMU_UNLIKELY(c->fresh)) {
        const armv7m_cpu_t *const o = g.core[c->coreid ^ 1u];

        c->fresh = __atomic_load_n(&o->passes, __ATOMIC_SEQ_CST) == c->fresh_at;
        emu_jit_flush();
    }
    c->smc_stop = true; /* in the middle of a block, that is its end */
#else
    (void)c;
#endif
}

void armv7m_mp_hit(armv7m_cpu_t *c, uint32_t addr)
{
    bool code = false;
    bool gone = false;

    if (c->strex == ARMV7M_STREX_FAILED) {
        return; /* it wrote nothing */
    }
    lock();
    for (uint32_t o = 0u; o < CORES; o++) {
        if (o != c->coreid && g.resv[o].open && addr - g.resv[o].at < GRANULE) {
            g.resv[o].open = false;
            gone = true;
        }
    }
#if ARMV7M_CORES_PARALLEL
    if (g.resv[c->coreid].open && addr - g.resv[c->coreid].at < GRANULE) {
        look(&g.resv[c->coreid]); /* its own store, which breaks nothing */
    }
#endif
    if (addr - g.code_lo < g.code_span &&
        (g.wide || marked((addr - g.base) >> 12))) {
        g.code_span = 0u; /* the next mark begins again */
        code = true;
    }
    if (gone || code) {
        publish();
    }
    unlock();
    if (code) {
        c->smc_stop = true; /* for a store from inside a block */
        if (armv7m_backend->invalidate != NULL) {
            armv7m_backend->invalidate((emu_cpu_t *)c, addr, 4u);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Starting, and a slice                                               */
/* ------------------------------------------------------------------ */

void armv7m_mp_join(armv7m_cpu_t *c)
{
    if (c->coreid == 0u) {
        memset(g.core, 0, sizeof(g.core));
    }
    if (c->coreid < CORES) {
        g.core[c->coreid] = c;
    }
}

/* Core 0's first, and then core 1's: the machine's own state is begun with
 * the one, and with the other what its half of the boot ROM leaves. */
void armv7m_mp_reset(armv7m_cpu_t *c)
{
    c->mp = one_of_two(c);
    c->mail = false;
    c->wfe = false;
    c->strex = ARMV7M_STREX_NONE;
    c->fresh = false;
    c->smc_stop = false;
    c->smc_lo = 0u; /* of a span of nothing: the last machine's */
    if (!c->mp) {
        return;
    }
    if (c->coreid == 0u) {
        g.over = false;
        memset(g.sio, 0, sizeof(g.sio));
        memset(g.resv, 0, sizeof(g.resv));
        memset(g.line, 0, sizeof(g.line));
        memset(g.raise, 0, sizeof(g.raise));
        g.heard = HEARD_NOTHING;
        g.code_span = 0u;
        return;
    }
    c->state = EMU_STATE_HELD;
    /* It has emptied its FIFO, by a read more than there were words, and
     * said that it is there. */
    g.sio[0].roe[1] = true;
    tell_fifo(&g.sio[0], 1u);
    (void)put_word(&g.sio[0], 0u, 0u);
}

void armv7m_mp_begin(armv7m_cpu_t *c)
{
    (void)__atomic_fetch_add(&c->passes, 1u, __ATOMIC_SEQ_CST);
    if (c->state == EMU_STATE_WFI) {
        c->state = EMU_STATE_RUNNING;
    }
    ARMV7M_READ_MAIL(c);
}

/* The time that passes for a core that sleeps. */
static void ticks(armv7m_cpu_t *c, uint32_t n)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c) && (c->o.systick_ctrl & 1u) != 0u) {
        if ((c->o.systick_value & ARMV7M_SYSTICK_COUNT) <= n) {
            for (uint32_t i = 0u; i < n; i++) {
                tz_systick_tick(c, 1u);
            }
            return;
        }
        c->o.systick_value -= n;
    }
#endif
    if ((c->systick_ctrl & 1u) == 0u) {
        return;
    }
    if ((c->systick_value & ARMV7M_SYSTICK_COUNT) > n) {
        c->systick_value -= n;
    } else {
        armv7m_systick_tick(c, n);
    }
}

/*
 * A core that slept: its slice ended at the WFI or the WFE, and the time
 * the other core works is time to it too, so its SysTick counts what was
 * left. And one that reached a BKPT, or asked for a reset, has ended the
 * program for both; one that locked up has stopped by itself, as on the part.
 */
void armv7m_mp_end(armv7m_cpu_t *c, uint32_t left)
{
    if (c->state == EMU_STATE_WFI) {
        ticks(c, left);
    } else if (c->state == EMU_STATE_HALTED && !c->lockup) {
        __atomic_store_n(&g.over, true, __ATOMIC_RELEASE);
    }
    (void)__atomic_fetch_add(&c->passes, 1u, __ATOMIC_SEQ_CST);
}

/* Its reservation goes with it: a core asleep would have every store of the
 * other's looked at for an exclusive that nobody is going to finish. */
void armv7m_mp_sleep(armv7m_cpu_t *c, bool wfe)
{
    c->wfe = wfe;
    c->excl_open = false;
    armv7m_mp_clrex(c);
    c->state = EMU_STATE_WFI;
}

bool armv7m_mp_over(const armv7m_cpu_t *c)
{
    return c->mp && __atomic_load_n(&g.over, __ATOMIC_ACQUIRE);
}

/* Can anything end this core's sleep? A WFE may always end by itself. */
bool armv7m_mp_wakeable(const armv7m_cpu_t *c)
{
    uint32_t any = (c->systick_ctrl & 1u) |
                   (__atomic_load_n(&c->pending_any, __ATOMIC_ACQUIRE) || c->wfe
                        ? 1u
                        : 0u);

    for (uint32_t w = 0u; w < WORDS; w++) {
        any |= c->enabled[w];
    }
#if ARMV8M_TZ_ANY
    any |= c->o.systick_ctrl & 1u;
#endif
    return any != 0u;
}

#endif
