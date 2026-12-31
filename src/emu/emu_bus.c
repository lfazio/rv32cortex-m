/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_bus.c - Guest physical address space.
 */

#include "emu/emu_bus.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Region lookup                                                       */
/* ------------------------------------------------------------------ */

/*
 * The unsigned subtraction below is the standard range test: if addr is
 * below base it wraps to a huge value and fails the compare, so one
 * comparison covers both ends. A disabled region has size 0 and can never
 * match.
 */
static EMU_ALWAYS_INLINE bool in_region(const emu_region_t *r, uint32_t addr)
{
    return (uint32_t)(addr - r->base) < r->size;
}

emu_region_t *emu_bus_find(emu_bus_t *bus, uint32_t addr)
{
    /* Guest code has strong spatial locality; check last hit first. */
    emu_region_t *r = &bus->regions[bus->last];
    if (EMU_LIKELY(bus->count != 0u && in_region(r, addr))) {
        return r;
    }

    for (uint32_t i = 0; i < bus->count; i++) {
        r = &bus->regions[i];
        if (in_region(r, addr)) {
            bus->last = i;
            return r;
        }
    }
    return NULL;
}

/* Map an access size to its EMU_W* bit. */
static EMU_ALWAYS_INLINE uint32_t width_bit(uint32_t size)
{
    /* 1 -> EMU_W8, 2 -> EMU_W16, 4 -> EMU_W32 */
    return (size == 4u) ? EMU_W32 : ((size == 2u) ? EMU_W16 : EMU_W8);
}

/*
 * Common prologue: resolve the region, verify the whole access fits inside
 * it, and check permission plus width. Returns NULL and leaves *off
 * untouched on failure.
 */
static emu_region_t *check(emu_bus_t *bus, uint32_t addr, uint32_t size,
                           uint32_t perm, uint32_t *off)
{
    emu_region_t *r = emu_bus_find(bus, addr);
    if (EMU_UNLIKELY(r == NULL)) {
        return NULL;
    }
    const uint32_t o = addr - r->base;
    /* r->size >= 4 is enforced by emu_bus_add, so this cannot underflow. */
    if (EMU_UNLIKELY(o > r->size - size)) {
        return NULL; /* access straddles the end of the region */
    }
    if (EMU_UNLIKELY((r->perm & perm) == 0u)) {
        return NULL;
    }
    if (EMU_UNLIKELY((r->widths & width_bit(size)) == 0u)) {
        return NULL;
    }
    *off = o;
    return r;
}

/* ------------------------------------------------------------------ */
/* Setup                                                               */
/* ------------------------------------------------------------------ */

/* See emu_bus_t::epoch. Bring-up is single-threaded, as is a reload. */
static uint32_t g_bus_epoch;

void emu_bus_init(emu_bus_t *bus)
{
    memset(bus, 0, sizeof(*bus));
    bus->epoch = ++g_bus_epoch;
}

unsigned emu_bus_region_count(const emu_bus_t *bus)
{
    return (unsigned)bus->count;
}

bool emu_bus_add(emu_bus_t *bus, const emu_region_t *r)
{
    /*
     * A region past 4 GB wraps: in_region() would match it at address 0
     * too, and the overlap test below, computing its end in 32 bits,
     * would see none -- so it would shadow whatever is there.
     */
    if (bus->count >= EMU_MAX_REGIONS || r->size < 4u ||
        (uint64_t)r->base + r->size > 0x100000000ull) {
        return false;
    }
    bus->epoch = ++g_bus_epoch;
    /* Overlaps are a configuration bug: reject rather than pick a winner. */
    for (uint32_t i = 0; i < bus->count; i++) {
        const emu_region_t *e = &bus->regions[i];
        const uint32_t a0 = r->base, a1 = r->base + r->size - 1u;
        const uint32_t b0 = e->base, b1 = e->base + e->size - 1u;
        if (a0 <= b1 && b0 <= a1) {
            return false;
        }
    }
    bus->regions[bus->count++] = *r;
    /* The new region may shadow whatever the caches point at. */
    emu_bus_flush(bus);
    return true;
}

bool emu_bus_remove(emu_bus_t *bus, uint32_t base)
{
    for (uint32_t i = 0; i < bus->count; i++) {
        if (bus->regions[i].base == base) {
            bus->count--;
            bus->regions[i] = bus->regions[bus->count];
            bus->last = 0u;
            bus->epoch = ++g_bus_epoch;
            emu_bus_flush(bus);
            return true;
        }
    }
    return false;
}

bool emu_bus_clear(emu_bus_t *bus, uint32_t base, uint32_t size)
{
    const uint64_t end = (uint64_t)base + size;

    for (uint32_t i = 0u; i < bus->count; i++) {
        const emu_region_t *const r = &bus->regions[i];

        if (r->base < base && (uint64_t)r->base + r->size > end) {
            return false;
        }
    }
    for (uint32_t i = 0u; i < bus->count;) {
        emu_region_t *const r = &bus->regions[i];
        const uint64_t stop = (uint64_t)r->base + r->size;

        if (r->base >= end || stop <= base) {
            i++;
        } else if (r->base >= base && stop <= end) {
            (void)emu_bus_remove(bus, r->base); /* the last one is here now */
        } else if (r->base < base) {
            r->size = base - r->base;
            i++;
        } else {
            const uint32_t cut = (uint32_t)(end - r->base);

            r->base += cut;
            r->size -= cut;
            r->host = r->host != NULL ? (uint8_t *)r->host + cut : NULL;
            r->host_base += cut;
            i++;
        }
    }
    bus->last = 0u;
    bus->epoch = ++g_bus_epoch;
    emu_bus_flush(bus);
    return true;
}

bool emu_bus_add_ram(emu_bus_t *bus, const char *name, uint32_t base, void *buf,
                     uint32_t size)
{
    const emu_region_t r = {
        .base = base,
        .size = size,
        .host = buf,
        .host_base = 0,
        .ops = NULL,
        .ctx = NULL,
        .name = name,
        .kind = EMU_MEM_RAM,
        .perm = EMU_PERM_RWX,
        .widths = EMU_WANY,
        .flags = 0,
    };
    return emu_bus_add(bus, &r);
}

bool emu_bus_add_rom(emu_bus_t *bus, const char *name, uint32_t base,
                     const void *buf, uint32_t size)
{
    const emu_region_t r = {
        .base = base,
        .size = size,
        /* The cast drops const; the ROM kind is what actually blocks writes. */
        .host = (void *)(uintptr_t)buf,
        .host_base = 0,
        .ops = NULL,
        .ctx = NULL,
        .name = name,
        .kind = EMU_MEM_ROM,
        .perm = EMU_PERM_RX,
        .widths = EMU_WANY,
        .flags = 0,
    };
    return emu_bus_add(bus, &r);
}

bool emu_bus_add_mmio(emu_bus_t *bus, const char *name, uint32_t base,
                      uint32_t size, const emu_dev_ops_t *ops, void *ctx)
{
    const emu_region_t r = {
        .base = base,
        .size = size,
        .host = NULL,
        .host_base = 0,
        .ops = ops,
        .ctx = ctx,
        .name = name,
        .kind = EMU_MEM_MMIO,
        .perm = EMU_PERM_RW,
        .widths = EMU_WANY,
        .flags = 0,
    };
    return emu_bus_add(bus, &r);
}

bool emu_bus_add_passthru(emu_bus_t *bus, const char *name, uint32_t base,
                          uint32_t size, uintptr_t host_base, uint8_t perm,
                          uint8_t widths)
{
    const emu_region_t r = {
        .base = base,
        .size = size,
        .host = NULL,
        .host_base = host_base,
        .ops = NULL,
        .ctx = NULL,
        .name = name,
        .kind = EMU_MEM_PASSTHRU,
        .perm = perm,
        .widths = widths,
        .flags = 0,
    };
    return emu_bus_add(bus, &r);
}

/* ------------------------------------------------------------------ */
/* Data access                                                         */
/* ------------------------------------------------------------------ */

/*
 * Declare the guest big-endian.
 *
 * Set once, by the frontend, before anything runs. It is a property of
 * the guest architecture, not of a region or a platform.
 */
void emu_bus_set_big_endian(emu_bus_t *bus, bool on)
{
#if EMU_BUS_ANY_BE
    bus->big_endian = on;
#else
    /*
     * No big-endian frontend in this build, so there is no flag and
     * nothing to do. This is not a silent failure waiting to happen:
     * EMU_BUS_ANY_BE is derived from the same EMU_GUEST_ARCH_PPC that
     * compiles the only caller that would pass true, so `on` is
     * structurally false here. If a second big-endian frontend is ever
     * added, it goes in that derivation too -- and forgetting would show
     * up immediately as a guest whose every word is byte-reversed.
     */
    (void)bus;
    (void)on;
#endif
    emu_bus_flush(bus);
}

void emu_bus_flush(emu_bus_t *bus)
{
    bus->fetch_span = 0u;
    bus->data_span = 0u;
    bus->rodata_span = 0u;
    bus->fetch_host = NULL;
    bus->data_host = NULL;
    bus->rodata_host = NULL;
#if EMU_BUS_ANY_BE
    bus->fetch_be_span = 0u;
    bus->data_be_span = 0u;
    bus->rodata_be_span = 0u;
    bus->fetch_be_host = NULL;
    bus->data_be_host = NULL;
    bus->rodata_be_host = NULL;
#endif
}

#if EMU_BUS_ANY_BE
/* Which order a bus's caches are in: see emu_bus_t::fetch_be_base. */
static bool bus_is_be(const emu_bus_t *bus)
{
    return bus->big_endian;
}
#endif

/*
 * Arm the data fast path for a read-write RAM region.
 *
 * Only RAM goes here, because this cache serves writes as well as reads:
 * a ROM region in it would let the inline store path write the image.
 * This comment used to say ROM was cached here "for reads only", which
 * the code never did -- one cache cannot be read-only for one region and
 * not for another -- so every read of the image took the region walk.
 * ROM has a cache of its own now, below.
 */
static void arm_data_cache(emu_bus_t *bus, const emu_region_t *r)
{
#if EMU_BUS_ANY_BE
    if (bus_is_be(bus)) {
        bus->data_be_base = r->base;
        bus->data_be_span = r->size;
        bus->data_be_host = (uint8_t *)r->host;
        return;
    }
#endif
    bus->data_base = r->base;
    bus->data_span = r->size;
    bus->data_host = (uint8_t *)r->host;
}

/*
 * Arm the read-only cache for a ROM region, which only the read slow
 * path consults -- no write path looks at it, so a write to the image
 * still reaches emu_bus_write_slow and is refused there.
 *
 * Only for a region every read of which the slow path would serve the
 * same way, which means at any width: check() refuses a byte read of a
 * word-only region per access, and a cache in front of it must not
 * answer for that. Readability needs no test here -- the caller is the
 * read slow path, after check() has passed EMU_PERM_R.
 */
static void arm_rodata_cache(emu_bus_t *bus, const emu_region_t *r)
{
    if (r->widths != EMU_WANY) {
        return;
    }
#if EMU_BUS_ANY_BE
    if (bus_is_be(bus)) {
        bus->rodata_be_base = r->base;
        bus->rodata_be_span = r->size;
        bus->rodata_be_host = (const uint8_t *)r->host;
        return;
    }
#endif
    bus->rodata_base = r->base;
    bus->rodata_span = r->size;
    bus->rodata_host = (const uint8_t *)r->host;
}

/*
 * The read-only cache's two hits. Here and not in emu_bus.h: they are the
 * slow path's front, and an inline copy at every emu_bus_read would be
 * paid by every interpreter loop that inlines it -- see emu_bus_t.
 */
static bool rodata_hit(const emu_bus_t *bus, uint32_t addr, uint32_t size,
                       uint32_t *out)
{
    const uint32_t off = addr - bus->rodata_base;

    if (off < bus->rodata_span && (bus->rodata_span - off) >= size) {
        const uint8_t *p = bus->rodata_host + off;
        switch (size) {
        case 1:
            *out = *p;
            break;
        case 2:
            *out = emu_host_ld16(p);
            break;
        default:
            *out = emu_host_ld32(p);
            break;
        }
        return true;
    }
    return false;
}

#if EMU_BUS_ANY_BE
static bool rodata_be_hit(const emu_bus_t *bus, uint32_t addr, uint32_t size,
                          uint32_t *out)
{
    const uint32_t off = addr - bus->rodata_be_base;

    if (off < bus->rodata_be_span && (bus->rodata_be_span - off) >= size) {
        const uint8_t *p = bus->rodata_be_host + off;
        switch (size) {
        case 1:
            *out = *p;
            break;
        case 2:
            *out = emu_bswap(emu_host_ld16(p), 2u);
            break;
        default:
            *out = emu_bswap(emu_host_ld32(p), 4u);
            break;
        }
        return true;
    }
    return false;
}
#endif

emu_fault_t emu_bus_read_slow(emu_bus_t *bus, uint32_t addr, uint32_t size,
                              uint32_t *out)
{
    if (rodata_hit(bus, addr, size, out)) {
        return EMU_FAULT_NONE;
    }
#if EMU_BUS_ANY_BE
    if (rodata_be_hit(bus, addr, size, out)) {
        return EMU_FAULT_NONE;
    }
#endif

    uint32_t off;
    emu_region_t *r = check(bus, addr, size, EMU_PERM_R, &off);
    if (EMU_UNLIKELY(r == NULL)) {
#if EMU_ENABLE_STATS
        bus->fault_count++;
#endif
        return EMU_FAULT_LOAD;
    }

    switch (r->kind) {
    case EMU_MEM_RAM:
    case EMU_MEM_ROM: {
        const uint8_t *p = (const uint8_t *)r->host + off;
        /* Any alignment: a misaligned guest access arrives as one access. */
        switch (size) {
        case 1:
            *out = *p;
            break;
        case 2:
            *out = emu_host_ld16(p);
            break;
        default:
            *out = emu_host_ld32(p);
            break;
        }
        /*
         * RAM and ROM compose bytes, so they are the byte-order case. The
         * PASSTHRU and MMIO arms below deliberately do not: see the note
         * by EMU_BUS_ORDER in emu_bus.h.
         */
        *out = EMU_BUS_ORDER(bus, *out, size);
        /* RAM in the cache writes use too, ROM in its own: see both. */
        if (r->kind == EMU_MEM_RAM && r->perm == EMU_PERM_RWX) {
            arm_data_cache(bus, r);
        } else if (r->kind == EMU_MEM_ROM) {
            arm_rodata_cache(bus, r);
        }
        return EMU_FAULT_NONE;
    }

    case EMU_MEM_PASSTHRU: {
        if (bus->pt_accesses != UINT32_MAX) {
            bus->pt_accesses++;
        }
        volatile const uint8_t *p =
            (volatile const uint8_t *)(r->host_base + off);
        switch (size) {
        case 1:
            *out = *p;
            break;
        case 2:
            *out = *(volatile const uint16_t *)(volatile const void *)p;
            break;
        default:
            *out = *(volatile const uint32_t *)(volatile const void *)p;
            break;
        }
        return EMU_FAULT_NONE;
    }

    default: /* EMU_MEM_MMIO */
        return r->ops->read(r->ctx, off, size, out);
    }
}

emu_fault_t emu_bus_write_slow(emu_bus_t *bus, uint32_t addr, uint32_t size,
                               uint32_t val)
{
    uint32_t off;
    emu_region_t *r = check(bus, addr, size, EMU_PERM_W, &off);
    if (EMU_UNLIKELY(r == NULL)) {
#if EMU_ENABLE_STATS
        bus->fault_count++;
#endif
        return EMU_FAULT_STORE;
    }

    switch (r->kind) {
    case EMU_MEM_RAM: {
        uint8_t *p = (uint8_t *)r->host + off;
        /* RAM composes bytes; PASSTHRU and MMIO below take a value. */
        val = EMU_BUS_ORDER(bus, val, size);
        switch (size) {
        case 1:
            *p = (uint8_t)val;
            break;
        case 2:
            emu_host_st16(p, val);
            break;
        default:
            emu_host_st32(p, val);
            break;
        }
        if (r->perm == EMU_PERM_RWX) {
            arm_data_cache(bus, r);
        }
        return EMU_FAULT_NONE;
    }

    case EMU_MEM_PASSTHRU: {
        if (bus->pt_accesses != UINT32_MAX) {
            bus->pt_accesses++;
        }
        volatile uint8_t *p = (volatile uint8_t *)(r->host_base + off);
        switch (size) {
        case 1:
            *p = (uint8_t)val;
            break;
        case 2:
            *(volatile uint16_t *)(volatile void *)p = (uint16_t)val;
            break;
        default:
            *(volatile uint32_t *)(volatile void *)p = val;
            break;
        }
        return EMU_FAULT_NONE;
    }

    case EMU_MEM_MMIO:
        return r->ops->write(r->ctx, off, size, val);

    default: /* EMU_MEM_ROM: refused above, unless somebody hears of them */
        return (r->ops != NULL) ? r->ops->write(r->ctx, off, size, val)
                                : EMU_FAULT_STORE;
    }
}

emu_fault_t emu_bus_fetch16_slow(emu_bus_t *bus, uint32_t addr, uint16_t *out)
{
    uint32_t off;
    emu_region_t *r = check(bus, addr, 2u, EMU_PERM_X, &off);
    if (EMU_UNLIKELY(r == NULL)) {
#if EMU_ENABLE_STATS
        bus->fault_count++;
#endif
        return EMU_FAULT_FETCH;
    }

    switch (r->kind) {
    case EMU_MEM_RAM:
    case EMU_MEM_ROM:
        *out =
            *(const uint16_t *)(const void *)((const uint8_t *)r->host + off);
        *out = (uint16_t)EMU_BUS_ORDER(bus, *out, 2u);
        /*
         * span is size-1, not size: a 16-bit fetch at the final byte of the
         * region would read one byte past its end.
         */
#if EMU_BUS_ANY_BE
        if (bus_is_be(bus)) {
            bus->fetch_be_base = r->base;
            bus->fetch_be_span = r->size - 1u;
            bus->fetch_be_host = (const uint8_t *)r->host;
            return EMU_FAULT_NONE;
        }
#endif
        bus->fetch_base = r->base;
        bus->fetch_span = r->size - 1u;
        bus->fetch_host = (const uint8_t *)r->host;
        return EMU_FAULT_NONE;

    case EMU_MEM_PASSTHRU:
        *out =
            *(volatile const uint16_t *)(volatile const void *)(r->host_base +
                                                                off);
        return EMU_FAULT_NONE;

    default: {
        /*
         * A device a program may run in is memory with something to say
         * about each access -- an Atari ST's first 2 KB, which user mode
         * may not touch -- and is mapped with EMU_PERM_X, which
         * emu_bus_add_mmio never gives: check() has refused every other.
         */
        uint32_t v;

        if (r->ops->read(r->ctx, off, 2u, &v) != EMU_FAULT_NONE) {
            return EMU_FAULT_FETCH;
        }
        *out = (uint16_t)v;
        return EMU_FAULT_NONE;
    }
    }
}

void *emu_bus_host_ptr(emu_bus_t *bus, uint32_t addr, uint32_t len)
{
    emu_region_t *r = emu_bus_find(bus, addr);
    if (r == NULL) {
        return NULL;
    }
    const uint32_t off = addr - r->base;
    if (len > r->size - off) {
        return NULL;
    }

    switch (r->kind) {
    case EMU_MEM_RAM:
    case EMU_MEM_ROM:
        return (uint8_t *)r->host + off;
    case EMU_MEM_PASSTHRU:
        return (void *)(r->host_base + off);
    default:
        /* A virtual device has no backing memory to maintain. */
        return NULL;
    }
}

/* ------------------------------------------------------------------ */
/* Host-side bulk access (image loading, debug monitor)                */
/* ------------------------------------------------------------------ */

bool emu_bus_load(emu_bus_t *bus, uint32_t addr, const void *src, uint32_t len)
{
    const uint8_t *s = (const uint8_t *)src;

    /* A range past 4 GB is not one range: the copy would go on at 0. */
    if ((uint64_t)addr + len > 0x100000000ull) {
        return false;
    }

    /* Writing guest memory behind the emulator's back invalidates any
     * cached instruction mapping. */
    emu_bus_flush(bus);

    while (len != 0u) {
        emu_region_t *r = emu_bus_find(bus, addr);
        if (r == NULL || (r->kind != EMU_MEM_RAM && r->kind != EMU_MEM_ROM)) {
            return false;
        }
        const uint32_t off = addr - r->base;
        uint32_t n = r->size - off;
        if (n > len) {
            n = len;
        }
        memcpy((uint8_t *)r->host + off, s, n);
        addr += n;
        s += n;
        len -= n;
    }
    return true;
}

bool emu_bus_dump(emu_bus_t *bus, uint32_t addr, void *dst, uint32_t len)
{
    uint8_t *d = (uint8_t *)dst;

    if ((uint64_t)addr + len > 0x100000000ull) {
        return false;
    }

    while (len != 0u) {
        emu_region_t *r = emu_bus_find(bus, addr);
        if (r == NULL || (r->kind != EMU_MEM_RAM && r->kind != EMU_MEM_ROM)) {
            return false;
        }
        const uint32_t off = addr - r->base;
        uint32_t n = r->size - off;
        if (n > len) {
            n = len;
        }
        memcpy(d, (const uint8_t *)r->host + off, n);
        addr += n;
        d += n;
        len -= n;
    }
    return true;
}
