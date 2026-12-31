/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_bus.h - Guest physical address space.
 *
 * The bus is a small sorted-by-nothing table of regions. Each access walks
 * the table, but a one-entry "last hit" cache makes the common case (the
 * region you touched last time) a single compare, which is what matters in
 * a tight interpreter loop.
 *
 * Four region kinds:
 *
 *   EMU_MEM_RAM       backed by a host buffer, read/write
 *   EMU_MEM_ROM       backed by a host buffer, writes fault, unless a
 *                     device's `write` was given to hear of them
 *   EMU_MEM_MMIO      handled by a device callback (virtual devices)
 *   EMU_MEM_PASSTHRU  translated onto real ARM addresses and accessed
 *                     directly, subject to the region's perm/width mask
 *
 * PASSTHRU is what lets the guest drive the STM32's own peripherals.
 * Because guest 0x40000000..0x5FFFFFFF happens to be exactly where the
 * STM32 puts its APB/AHB peripherals, that window is an identity map.
 *
 * Nothing here knows what instruction set the guest runs. Accesses report
 * an emu_fault_t -- which *kind* of access was refused -- and the frontend
 * turns that into a trap cause of its own; see rv_exc_from_fault.
 */
#ifndef EMU_BUS_H
#define EMU_BUS_H

#include "emu_types.h"
#include "emu_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The core an MMIO device may need to poke (to raise an interrupt line, or
 * read the time). Opaque here: devices that need frontend state cast it,
 * and the ISA-agnostic ones never look.
 */
struct emu_cpu;

/* ------------------------------------------------------------------ */
/* Region description                                                  */
/* ------------------------------------------------------------------ */

typedef enum {
    EMU_MEM_RAM = 0,
    EMU_MEM_ROM,
    EMU_MEM_MMIO,
    EMU_MEM_PASSTHRU,
} emu_region_kind_t;

/* ------------------------------------------------------------------ */
/* Guest byte order                                                    */
/* ------------------------------------------------------------------ */
/*
 * Byte order is a property of how bytes *in memory* compose into a
 * value, and that is the whole of what it changes here:
 *
 *   RAM, ROM        the guest's image is in the guest's byte order, so a
 *                   big-endian guest on a little-endian host needs the
 *                   bytes reversed. This is the only case.
 *   MMIO            a device callback hands back a *value*. No bytes are
 *                   composed, so there is nothing to reverse -- swapping
 *                   here would corrupt every register access.
 *   PASSTHRU        a real peripheral register holds a value and the
 *                   emulator reads it natively. Same argument.
 *
 * Getting that split wrong is not a subtle wrong answer: swap the whole
 * bus and every timer and UART register reads byte-reversed, while
 * swapping nothing makes a big-endian guest's own data garbage.
 *
 * The host is assumed little-endian, which every host this runs on is --
 * x86-64, and Cortex-M in its normal LE configuration.
 *
 * Cost: none unless a big-endian frontend is compiled in. CLAUDE.md is
 * emphatic that anything on the access path is paid by every guest
 * whether it uses the feature or not, so the test compiles away entirely
 * for a build with no big-endian frontend, and is one predictable branch
 * on a flag otherwise.
 */
#if EMU_GUEST_ARCH_PPC || EMU_GUEST_ARCH_M68K
#define EMU_BUS_ANY_BE 1
#else
#define EMU_BUS_ANY_BE 0
#endif

/*
 * A RAM or ROM access through a host pointer, at any alignment.
 *
 * With RV32_MISALIGNED on -- the default -- a guest's misaligned load or
 * store reaches the bus as one access at an odd address, and a cast to
 * uint16_t * or uint32_t * is then undefined behaviour: harmless on
 * x86-64 and on the M4 and M7, whose LDRH and LDR take any alignment,
 * and a fault on ARMv6-M, which src/emu/ also builds for. The comment
 * that stood here said callers guaranteed natural alignment; an FLH at
 * an odd address under UBSan said otherwise (fuzz-rv32-jit).
 *
 * Through a uint16_t or uint32_t whose alignment is 1, not memcpy. The
 * type is unchanged, so the compiler's aliasing rules are too: memcpy
 * is a byte access, which may alias anything, and would change what
 * every interpreter may keep in registers across a guest store. With
 * the type kept, the F746 firmware's code is what it was but for four
 * compare-and-branches that became CBNZ in rv_hart_load and
 * rv_hart_store; where a host does not take unaligned accesses this
 * becomes bytes. (A 1.07% callgrind rise on ARMv7-M's interpreter was
 * first put down to memcpy. It stayed with the old bus put back: LTO
 * partitioning, docs/fuzzing.md.) Not for passthrough or MMIO: a
 * device register is accessed at exactly its width, through a volatile
 * pointer.
 */
typedef uint16_t emu_u16_any __attribute__((aligned(1)));
typedef uint32_t emu_u32_any __attribute__((aligned(1)));

static EMU_ALWAYS_INLINE uint32_t emu_host_ld16(const uint8_t *p)
{
    return *(const emu_u16_any *)(const void *)p;
}

static EMU_ALWAYS_INLINE uint32_t emu_host_ld32(const uint8_t *p)
{
    return *(const emu_u32_any *)(const void *)p;
}

static EMU_ALWAYS_INLINE void emu_host_st16(uint8_t *p, uint32_t v)
{
    *(emu_u16_any *)(void *)p = (uint16_t)v;
}

static EMU_ALWAYS_INLINE void emu_host_st32(uint8_t *p, uint32_t v)
{
    *(emu_u32_any *)(void *)p = v;
}

static EMU_ALWAYS_INLINE uint32_t emu_bswap(uint32_t v, uint32_t size)
{
    switch (size) {
    case 1:
        return v;
    case 2:
        return (uint32_t)(uint16_t)(((v & 0xFFu) << 8) | ((v >> 8) & 0xFFu));
    default:
        return __builtin_bswap32(v);
    }
}

#if EMU_BUS_ANY_BE
#define EMU_BUS_ORDER(bus, v, size)                                            \
    (((bus)->big_endian) ? emu_bswap((v), (size)) : (v))
#else
#define EMU_BUS_ORDER(bus, v, size) (v)
#endif

/* Access permissions. */
#define EMU_PERM_R 0x1u
#define EMU_PERM_W 0x2u
#define EMU_PERM_X 0x4u
#define EMU_PERM_RW (EMU_PERM_R | EMU_PERM_W)
#define EMU_PERM_RX (EMU_PERM_R | EMU_PERM_X)
#define EMU_PERM_RWX (EMU_PERM_R | EMU_PERM_W | EMU_PERM_X)

/* Permitted access widths. Some ARM peripherals fault on the wrong width. */
#define EMU_W8 0x1u
#define EMU_W16 0x2u
#define EMU_W32 0x4u
#define EMU_WANY (EMU_W8 | EMU_W16 | EMU_W32)

/*
 * Access kind, for the frontend's own protection checks (RISC-V PMP and
 * Sdtrig, RH850's MPU). Distinct from emu_fault_t, which reports what the
 * *bus* refused; this says what was being attempted.
 */
typedef enum {
    EMU_ACC_FETCH = 0,
    EMU_ACC_LOAD,
    EMU_ACC_STORE,
} emu_access_t;

typedef struct emu_dev_ops {
    /* off is the byte offset within the region; size is 1, 2 or 4. */
    emu_fault_t (*read)(void *ctx, uint32_t off, uint32_t size, uint32_t *out);
    emu_fault_t (*write)(void *ctx, uint32_t off, uint32_t size, uint32_t val);
    /* Optional: advance device time / raise interrupts. May be NULL. */
    void (*tick)(void *ctx, struct emu_cpu *cpu);
} emu_dev_ops_t;

typedef struct emu_region {
    uint32_t base; /* guest base address                        */
    uint32_t size; /* bytes; 0 disables the entry               */
    void *host; /* RAM/ROM: backing buffer                   */
    uintptr_t host_base; /* PASSTHRU: host address of guest `base`    */
    const emu_dev_ops_t *ops; /* MMIO; and a ROM's, whose `write` hears of the
                               * writes to it, if it has EMU_PERM_W: some
                               * machines refuse one and some do not mind */
    void *ctx; /* the same                              */
    const char *name;
    uint8_t kind; /* emu_region_kind_t                          */
    uint8_t perm; /* EMU_PERM_*                                 */
    uint8_t widths; /* EMU_W*                                     */
    uint8_t flags;
} emu_region_t;

/* ------------------------------------------------------------------ */
/* Bus                                                                 */
/* ------------------------------------------------------------------ */

typedef struct emu_bus {
    /*
     * Fast-path caches come first so they sit at small offsets from the
     * bus pointer, which keeps the inline paths below to single-instruction
     * loads on Thumb-2.
     *
     * Each caches the last plain-memory region used for a given access
     * kind. They are the difference between a region walk plus permission
     * and width checks on every access, and a compare-and-load: at one
     * instruction fetch and up to one data access per emulated
     * instruction, that walk was the single largest cost in the
     * interpreter.
     *
     * A span of 0 means "empty", so the unsigned compare fails and control
     * falls into the slow path. Anything that can invalidate the mapping
     * (adding a region, loading an image, a debugger write) calls
     * emu_bus_flush().
     */
    uint32_t fetch_base;
    uint32_t fetch_span; /* bytes where a 16-bit fetch fits entirely */
    const uint8_t *fetch_host;

    uint32_t data_base;
    uint32_t data_span; /* region size; callers guarantee alignment */
    uint8_t *data_host;

    /*
     * Reads of a region that may not be written: in practice the guest's
     * image, where `.rodata` lives. The cache above serves writes as well
     * as reads, so a ROM region can never be put in it -- an inlined
     * store would then write the image -- and until this one existed
     * every read of a constant took the region walk. On Dhrystone under
     * the x86-64 JIT that was 38.9% of host instructions, and 19,867 of
     * 19,870 loads sampled there were string literals.
     *
     * **It is the slow path's first test, not an inline one.** Testing it
     * in emu_bus_read cost every interpreter that inlines that function:
     * ARMv7-M's CoreMark, which barely reads its image, took 0.85% more
     * host instructions, all of them in its run loop -- the inline paths
     * grew and the loop's code changed around them. Behind the call the
     * inline paths are what they were, and a read of the image costs a
     * call and a compare where it cost the walk.
     */
    uint32_t rodata_base;
    uint32_t rodata_span;
    const uint8_t *rodata_host;

#if EMU_BUS_ANY_BE
    /*
     * The same two caches for a big-endian bus, which only it fills.
     *
     * **Byte order lives in which cache an access hits, not in a test on
     * it.** The fast paths below try the caches above first and reorder
     * nothing; only on a miss there do they try these, which reorder. So
     * a little-endian guest's hit costs exactly what it did before a
     * big-endian frontend existed, and the big-endian guest pays a failed
     * compare before its own. The alternative was a test of big_endian on
     * every fetch and every RAM access, which put RV32's interpreter 6.1%
     * behind in any build with PowerPC compiled in -- every host build,
     * once the host built every frontend.
     */
    uint32_t fetch_be_base;
    uint32_t fetch_be_span;
    const uint8_t *fetch_be_host;
    uint32_t data_be_base;
    uint32_t data_be_span;
    uint8_t *data_be_host;
    uint32_t rodata_be_base;
    uint32_t rodata_be_span;
    const uint8_t *rodata_be_host;
#endif

    emu_region_t regions[EMU_MAX_REGIONS];
    uint32_t count;
    uint32_t last; /* index of the last region that matched */
#if EMU_ENABLE_STATS
    uint32_t fault_count;
#endif

    /*
     * Passthrough accesses that went through this bus -- every one the
     * interpreter makes, and every one a translated block leaves to the
     * helper. A JIT inlines the window only once a guest is seen to drive
     * peripherals, because the inlined test costs code in every block that
     * touches memory; this is what it is seen by. Saturates.
     */
    uint32_t pt_accesses;

    /*
     * Changes whenever the region table does (emu_bus_init, emu_bus_add),
     * process-wide, so anything derived from the table can be cached
     * against (bus, epoch) and never against a table that has since been
     * rebuilt with the same number of entries.
     */
    uint32_t epoch;

#if EMU_BUS_ANY_BE
    /*
     * Guest byte order, set once by the frontend at init. Not per region:
     * it describes the *guest*, and a guest does not change its mind. The
     * region kind is what decides whether it applies -- see the note by
     * EMU_BUS_ORDER above.
     */
    bool big_endian;
#endif
} emu_bus_t;

/*
 * Declare the guest big-endian. Called by a frontend's init, before any
 * access; emu_bus_init() leaves it little-endian.
 *
 * A function rather than a field write so that a little-endian-only build
 * -- where the field does not exist -- still compiles anything that calls
 * it, which is what keeps the frontends symmetric.
 */
void emu_bus_set_big_endian(emu_bus_t *bus, bool on);

/* Drop the fast-path caches. Cheap; call whenever the map may have moved. */
void emu_bus_flush(emu_bus_t *bus);

void emu_bus_init(emu_bus_t *bus);

/*
 * Append a region. Returns false if the table is full or the region
 * overlaps one already present (overlaps are a configuration bug, not a
 * runtime condition, so they are rejected up front rather than resolved by
 * priority).
 */
bool emu_bus_add(emu_bus_t *bus, const emu_region_t *r);

/*
 * Take the region that starts at `base` off the bus. False if none does.
 * For a machine whose map a register moves -- an Atari ST's memory
 * controller -- or whose devices sit where the platform put RAM.
 */
bool emu_bus_remove(emu_bus_t *bus, uint32_t base);

/*
 * Nothing at [base, base + size) any more: a region that reaches into it is
 * cut short at that end, and one inside it goes. False, with nothing done, if
 * one goes on at both ends. For a device that stands in for a part of what
 * the platform passed through.
 */
bool emu_bus_clear(emu_bus_t *bus, uint32_t base, uint32_t size);

/*
 * How many regions this bus holds. For diagnostics only: a platform that
 * failed to build its map wants to say whether the table was the reason,
 * and emu_bus_add returns a bare bool.
 */
unsigned emu_bus_region_count(const emu_bus_t *bus);

/* Convenience constructors. */
bool emu_bus_add_ram(emu_bus_t *bus, const char *name, uint32_t base, void *buf,
                     uint32_t size);
bool emu_bus_add_rom(emu_bus_t *bus, const char *name, uint32_t base,
                     const void *buf, uint32_t size);
bool emu_bus_add_mmio(emu_bus_t *bus, const char *name, uint32_t base,
                      uint32_t size, const emu_dev_ops_t *ops, void *ctx);
/*
 * host_base is a host address, so it is uintptr_t rather than uint32_t:
 * on the target the two are the same width, but the host build needs the
 * full pointer to reach a simulated peripheral buffer.
 */
bool emu_bus_add_passthru(emu_bus_t *bus, const char *name, uint32_t base,
                          uint32_t size, uintptr_t host_base, uint8_t perm,
                          uint8_t widths);

/*
 * Whether `addr` is in the region the read-only cache holds now -- in
 * practice, whether a read just served at `addr` was a read of the image.
 * For a JIT's load helper, which counts those to decide whether to inline
 * the image (EMU_JIT_ROM_ARM_AT). Not for any path an interpreter takes:
 * the counting used to be in the read slow path itself, and cost every
 * interpreter's image reads -- 0.31% on RV32 Dhrystone, and 1.39% on
 * ARMv7-M's JIT, whose frontend never asks.
 */
static inline bool emu_bus_in_rodata(const emu_bus_t *bus, uint32_t addr)
{
    if (addr - bus->rodata_base < bus->rodata_span) {
        return true;
    }
#if EMU_BUS_ANY_BE
    if (addr - bus->rodata_be_base < bus->rodata_be_span) {
        return true;
    }
#endif
    return false;
}

/* Look up the region containing addr, or NULL. Updates the hit cache. */
emu_region_t *emu_bus_find(emu_bus_t *bus, uint32_t addr);

/*
 * Slow paths. These do the full region walk with permission and width
 * checks, and refill the caches above when the target turns out to be
 * plain memory. Call the inline wrappers below instead.
 */
emu_fault_t emu_bus_read_slow(emu_bus_t *bus, uint32_t addr, uint32_t size,
                              uint32_t *out);
emu_fault_t emu_bus_write_slow(emu_bus_t *bus, uint32_t addr, uint32_t size,
                               uint32_t val);
emu_fault_t emu_bus_fetch16_slow(emu_bus_t *bus, uint32_t addr, uint16_t *out);

/*
 * Data accesses. size is 1, 2 or 4, and the address must already be
 * naturally aligned -- the frontend's load/store helpers enforce that, so
 * a misalignment can be reported with the cause its architecture defines
 * for it and the fast paths below need no alignment test. On success
 * returns EMU_FAULT_NONE and stores to *out; on failure returns the fault
 * kind and leaves *out untouched. Loads are zero-extended; sign extension
 * is the caller's job.
 */
/*
 * The fast paths, one per cache. A hit returns true with the access done;
 * a miss returns false and the caller goes on to the next cache or to the
 * slow path, which handles every region kind and both byte orders.
 *
 * Both halves of each range test matter. `off < span` rejects the empty
 * cache (span 0) and anything below the region; `span - off >= size`
 * keeps the access from running off the end. Writing it as
 * `off <= span - size` would underflow when span is 0 and wave every
 * address through to a NULL host pointer.
 */
static EMU_ALWAYS_INLINE bool emu_bus_read_le_hit(emu_bus_t *bus, uint32_t addr,
                                                  uint32_t size, uint32_t *out)
{
    const uint32_t off = addr - bus->data_base;

    if (EMU_LIKELY(off < bus->data_span && (bus->data_span - off) >= size)) {
        const uint8_t *p = bus->data_host + off;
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

static EMU_ALWAYS_INLINE bool emu_bus_write_le_hit(emu_bus_t *bus,
                                                   uint32_t addr, uint32_t size,
                                                   uint32_t val)
{
    const uint32_t off = addr - bus->data_base;

    if (EMU_LIKELY(off < bus->data_span && (bus->data_span - off) >= size)) {
        uint8_t *p = bus->data_host + off;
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
        return true;
    }
    return false;
}

static EMU_ALWAYS_INLINE bool emu_bus_fetch16_le_hit(emu_bus_t *bus,
                                                     uint32_t addr,
                                                     uint16_t *out)
{
    const uint32_t off = addr - bus->fetch_base;

    if (EMU_LIKELY(off < bus->fetch_span)) {
        *out = *(const uint16_t *)(const void *)(bus->fetch_host + off);
        return true;
    }
    return false;
}

#if EMU_BUS_ANY_BE
static EMU_ALWAYS_INLINE bool emu_bus_read_be_hit(emu_bus_t *bus, uint32_t addr,
                                                  uint32_t size, uint32_t *out)
{
    const uint32_t off = addr - bus->data_be_base;

    if (EMU_LIKELY(off < bus->data_be_span &&
                   (bus->data_be_span - off) >= size)) {
        const uint8_t *p = bus->data_be_host + off;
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

static EMU_ALWAYS_INLINE bool emu_bus_write_be_hit(emu_bus_t *bus,
                                                   uint32_t addr, uint32_t size,
                                                   uint32_t val)
{
    const uint32_t off = addr - bus->data_be_base;

    if (EMU_LIKELY(off < bus->data_be_span &&
                   (bus->data_be_span - off) >= size)) {
        uint8_t *p = bus->data_be_host + off;
        switch (size) {
        case 1:
            *p = (uint8_t)val;
            break;
        case 2:
            emu_host_st16(p, emu_bswap(val, 2u));
            break;
        default:
            emu_host_st32(p, emu_bswap(val, 4u));
            break;
        }
        return true;
    }
    return false;
}

/* Instructions are in the guest's byte order like anything else in its
 * image. A VLE parcel read little-endian on a big-endian guest decodes as
 * a different instruction, not as an error. */
static EMU_ALWAYS_INLINE bool emu_bus_fetch16_be_hit(emu_bus_t *bus,
                                                     uint32_t addr,
                                                     uint16_t *out)
{
    const uint32_t off = addr - bus->fetch_be_base;

    if (EMU_LIKELY(off < bus->fetch_be_span)) {
        *out = (uint16_t)emu_bswap(
            *(const uint16_t *)(const void *)(bus->fetch_be_host + off), 2u);
        return true;
    }
    return false;
}
#endif

/*
 * Any bus: the little-endian cache, then -- in a build with a big-endian
 * frontend -- the big-endian one, then the slow path. A little-endian
 * guest's hit is the first test and nothing else. The read-only cache is
 * the slow path's first test, not one more here: see emu_bus_t.
 */
static EMU_ALWAYS_INLINE emu_fault_t emu_bus_read(emu_bus_t *bus, uint32_t addr,
                                                  uint32_t size, uint32_t *out)
{
    if (emu_bus_read_le_hit(bus, addr, size, out)) {
        return EMU_FAULT_NONE;
    }
#if EMU_BUS_ANY_BE
    if (emu_bus_read_be_hit(bus, addr, size, out)) {
        return EMU_FAULT_NONE;
    }
#endif
    return emu_bus_read_slow(bus, addr, size, out);
}

static EMU_ALWAYS_INLINE emu_fault_t emu_bus_write(emu_bus_t *bus,
                                                   uint32_t addr, uint32_t size,
                                                   uint32_t val)
{
    if (emu_bus_write_le_hit(bus, addr, size, val)) {
        return EMU_FAULT_NONE;
    }
#if EMU_BUS_ANY_BE
    if (emu_bus_write_be_hit(bus, addr, size, val)) {
        return EMU_FAULT_NONE;
    }
#endif
    return emu_bus_write_slow(bus, addr, size, val);
}

/* Instruction fetch of a 16-bit parcel. Requires EMU_PERM_X. */
static EMU_ALWAYS_INLINE emu_fault_t emu_bus_fetch16(emu_bus_t *bus,
                                                     uint32_t addr,
                                                     uint16_t *out)
{
    if (emu_bus_fetch16_le_hit(bus, addr, out)) {
        return EMU_FAULT_NONE;
    }
#if EMU_BUS_ANY_BE
    if (emu_bus_fetch16_be_hit(bus, addr, out)) {
        return EMU_FAULT_NONE;
    }
#endif
    return emu_bus_fetch16_slow(bus, addr, out);
}

/*
 * For a frontend that is big-endian by construction: its own cache first
 * and only, so it does not pay for the little-endian test the generic
 * accessors make on its behalf. Correct on a little-endian bus as well --
 * that bus never fills these caches, so every access takes the slow path,
 * which orders by the bus's flag.
 */
#if EMU_BUS_ANY_BE
static EMU_ALWAYS_INLINE emu_fault_t emu_bus_read_be(emu_bus_t *bus,
                                                     uint32_t addr,
                                                     uint32_t size,
                                                     uint32_t *out)
{
    if (emu_bus_read_be_hit(bus, addr, size, out)) {
        return EMU_FAULT_NONE;
    }
    return emu_bus_read_slow(bus, addr, size, out);
}

static EMU_ALWAYS_INLINE emu_fault_t emu_bus_write_be(emu_bus_t *bus,
                                                      uint32_t addr,
                                                      uint32_t size,
                                                      uint32_t val)
{
    if (emu_bus_write_be_hit(bus, addr, size, val)) {
        return EMU_FAULT_NONE;
    }
    return emu_bus_write_slow(bus, addr, size, val);
}

static EMU_ALWAYS_INLINE emu_fault_t emu_bus_fetch16_be(emu_bus_t *bus,
                                                        uint32_t addr,
                                                        uint16_t *out)
{
    if (emu_bus_fetch16_be_hit(bus, addr, out)) {
        return EMU_FAULT_NONE;
    }
    return emu_bus_fetch16_slow(bus, addr, out);
}
#endif

/*
 * Translate a guest address to the host address backing it, for regions
 * where that is meaningful (RAM, ROM and passthrough). Returns NULL for
 * unmapped addresses and for virtual devices, which have no backing store.
 * Used by the cache-block operations so ARM cache maintenance is applied
 * to the memory that actually holds the guest's data.
 */
void *emu_bus_host_ptr(emu_bus_t *bus, uint32_t addr, uint32_t len);

/*
 * Host-side bulk access, used to load guest images and to implement the
 * debug monitor. These bypass permission checks by design.
 */
bool emu_bus_load(emu_bus_t *bus, uint32_t addr, const void *src, uint32_t len);
bool emu_bus_dump(emu_bus_t *bus, uint32_t addr, void *dst, uint32_t len);

#ifdef __cplusplus
}
#endif

#endif /* EMU_BUS_H */
