/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_bus.c - Region lookup and access control.
 *
 * The passthrough window is what lets a guest fault reach real ARM
 * hardware, so the checks that stop it going somewhere it should not are
 * worth testing directly rather than only through a guest.
 */

#include "tests.h"

#include "emu/emu_bus.h"

#include <string.h>

static uint8_t ram_buf[256];
static uint8_t rom_buf[256];
static uint32_t passthru_target[16];

/*
 * Guest byte order.
 *
 * The whole difficulty is *which* region kinds it applies to. Byte order
 * describes how bytes in memory compose into a value, so RAM and ROM
 * reverse and MMIO and passthrough do not -- a device callback hands
 * back a value and a passthrough read takes a real register's value, and
 * neither composed any bytes.
 *
 * Both halves are checked here, because both failure modes are silent
 * and neither is a crash: swap everything and every peripheral register
 * reads byte-reversed, swap nothing and a big-endian guest's own data is
 * garbage.
 *
 * Compiled only when a big-endian frontend is in the build, because
 * otherwise emu_bus_set_big_endian has no flag to set -- and that is
 * itself the point of the #if: a little-endian build pays nothing.
 */
#if EMU_BUS_ANY_BE
static emu_fault_t be_dev_read(void *ctx, uint32_t off, uint32_t size,
                               uint32_t *out)
{
    (void)ctx;
    (void)off;
    (void)size;
    *out = 0x11223344u;
    return EMU_FAULT_NONE;
}

static uint32_t g_be_dev_wrote;

static emu_fault_t be_dev_write(void *ctx, uint32_t off, uint32_t size,
                                uint32_t val)
{
    (void)ctx;
    (void)off;
    (void)size;
    g_be_dev_wrote = val;
    return EMU_FAULT_NONE;
}

static const emu_dev_ops_t k_be_dev = {be_dev_read, be_dev_write, NULL};

static void test_bus_big_endian(void)
{
    static uint8_t ram[64];
    static volatile uint32_t periph = 0x11223344u;
    emu_bus_t bus;
    uint32_t v;

    emu_bus_init(&bus);
    CHECK(emu_bus_add_ram(&bus, "ram", 0x80000000u, ram, sizeof(ram)));
    CHECK(emu_bus_add_mmio(&bus, "dev", 0x10000000u, 0x100u, &k_be_dev, NULL));
    CHECK(emu_bus_add_passthru(&bus, "pt", 0x40000000u, 4u, (uintptr_t)&periph,
                               EMU_PERM_RW, EMU_WANY));

    /* Little-endian first, so the comparison below means something. */
    CHECK_EQ(emu_bus_write(&bus, 0x80000000u, 4u, 0x11223344u), EMU_FAULT_NONE);
    CHECK_EQ(ram[0], 0x44u);
    CHECK_EQ(ram[3], 0x11u);

    emu_bus_set_big_endian(&bus, true);

    /* --- RAM: bytes compose in the guest's order --- */
    CHECK_EQ(emu_bus_write(&bus, 0x80000000u, 4u, 0x11223344u), EMU_FAULT_NONE);
    CHECK_EQ(ram[0], 0x11u); /* most significant byte first */
    CHECK_EQ(ram[3], 0x44u);
    CHECK_EQ(emu_bus_read(&bus, 0x80000000u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x11223344u); /* and reads back as written   */

    /* Halfwords too, and bytes are unaffected by definition. */
    CHECK_EQ(emu_bus_write(&bus, 0x80000008u, 2u, 0xABCDu), EMU_FAULT_NONE);
    CHECK_EQ(ram[8], 0xABu);
    CHECK_EQ(ram[9], 0xCDu);
    CHECK_EQ(emu_bus_read(&bus, 0x80000008u, 2u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0xABCDu);
    CHECK_EQ(emu_bus_write(&bus, 0x8000000Cu, 1u, 0x5Au), EMU_FAULT_NONE);
    CHECK_EQ(ram[12], 0x5Au);

    /* --- MMIO: a value, not bytes. Must NOT be reversed --- */
    CHECK_EQ(emu_bus_read(&bus, 0x10000000u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x11223344u);
    CHECK_EQ(emu_bus_write(&bus, 0x10000000u, 4u, 0xDEADBEEFu), EMU_FAULT_NONE);
    CHECK_EQ(g_be_dev_wrote, 0xDEADBEEFu);

    /* --- passthrough: a real register. Also not reversed --- */
    CHECK_EQ(emu_bus_read(&bus, 0x40000000u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x11223344u);
    CHECK_EQ(emu_bus_write(&bus, 0x40000000u, 4u, 0xCAFEF00Du), EMU_FAULT_NONE);
    CHECK_EQ(periph, 0xCAFEF00Du);

    /* --- instruction fetch follows the image, so it reverses --- */
    ram[16] = 0x7Cu;
    ram[17] = 0x08u;
    uint16_t parcel = 0u;
    CHECK(emu_bus_add_rom(&bus, "rom", 0x20000000u, ram, sizeof(ram)));
    CHECK_EQ(emu_bus_fetch16(&bus, 0x20000010u, &parcel), EMU_FAULT_NONE);
    CHECK_EQ(parcel, 0x7C08u);

    /* And back: the flag is not one-way. */
    emu_bus_set_big_endian(&bus, false);
    CHECK_EQ(emu_bus_read(&bus, 0x80000000u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x44332211u);
}
#endif /* EMU_BUS_ANY_BE */

/*
 * The read-only cache, which serves reads of ROM -- the guest's image --
 * without the region walk.
 *
 * Every case starts from the cache *armed*, because an empty cache sends
 * everything to the slow path and passes any test whatever the cache does.
 * And one case shows the cache answered at all: with the region's
 * permission removed behind its back, the slow path would refuse the
 * read, so a read that still succeeds was served by the cache.
 */
static void test_bus_rodata(void)
{
    static uint8_t ram[64];
    static uint8_t rom[64] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    static const uint8_t k_rom_was[8] = {0x11, 0x22, 0x33, 0x44,
                                         0x55, 0x66, 0x77, 0x88};
    emu_bus_t bus;
    uint32_t v;

    emu_bus_init(&bus);
    CHECK(emu_bus_add_ram(&bus, "ram", 0x80000000u, ram, sizeof(ram)));
    CHECK(emu_bus_add_rom(&bus, "rom", 0x20000000u, rom, sizeof(rom)));

    /* A read of the image arms it, and leaves the RAM cache to RAM. */
    CHECK_EQ(emu_bus_write(&bus, 0x80000000u, 4u, 0xA5A5A5A5u), EMU_FAULT_NONE);
    CHECK_EQ(emu_bus_read(&bus, 0x20000000u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x44332211u);
    CHECK_EQ(bus.rodata_span, (uint32_t)sizeof(rom));
    CHECK_EQ(bus.data_base, 0x80000000u);

    /* --- it answers, and the slow path did not --- */
    emu_region_t *const r = emu_bus_find(&bus, 0x20000000u);
    CHECK(r != NULL);
    const uint8_t perm = r->perm;
    r->perm = 0u;
    CHECK_EQ(emu_bus_read(&bus, 0x20000004u, 2u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x6655u);
    CHECK_EQ(emu_bus_read(&bus, 0x20000007u, 1u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x88u);
    r->perm = perm;

    /* --- armed, a write to the image is still refused, and changes
           nothing: no write path consults this cache --- */
    CHECK_EQ(emu_bus_write(&bus, 0x20000000u, 4u, 0xDEADBEEFu), EMU_FAULT_STORE);
    CHECK_EQ(emu_bus_write(&bus, 0x20000006u, 1u, 0u), EMU_FAULT_STORE);
    for (unsigned i = 0; i < sizeof(k_rom_was); i++) {
        CHECK_EQ(rom[i], k_rom_was[i]);
    }
    CHECK_EQ(emu_bus_read(&bus, 0x20000000u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x44332211u);

    /* --- armed, an access off the end of the image still faults --- */
    CHECK_EQ(emu_bus_read(&bus, 0x2000003Eu, 4u, &v), EMU_FAULT_LOAD);
    CHECK_EQ(emu_bus_read(&bus, 0x2000003Cu, 4u, &v), EMU_FAULT_NONE);

    /* --- RAM and the image interleaved: each stays in its own --- */
    CHECK_EQ(emu_bus_read(&bus, 0x80000000u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0xA5A5A5A5u);
    CHECK_EQ(emu_bus_read(&bus, 0x20000000u, 1u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x11u);
    CHECK_EQ(bus.rodata_span, (uint32_t)sizeof(rom));
    CHECK_EQ(bus.data_span, (uint32_t)sizeof(ram));

    /* --- adding a region drops it, with the other caches --- */
    static uint8_t more[16];
    CHECK(emu_bus_add_ram(&bus, "more", 0x90000000u, more, sizeof(more)));
    CHECK_EQ(bus.rodata_span, 0u);
    CHECK_EQ(bus.data_span, 0u);

    /* --- a read-only region with a width rule is not cached: the cache
           has no width test, so a word read must not let a byte through.
           A passthrough region would not be cached either way; this is a
           ROM region built by hand, which is the case the rule is for. --- */
    emu_bus_t wb;
    static uint8_t w32[16] = {0xEF, 0xBE, 0xAD, 0xDE};
    const emu_region_t w32_rom = {
        .base = 0x20000000u,
        .size = sizeof(w32),
        .host = w32,
        .host_base = 0,
        .ops = NULL,
        .ctx = NULL,
        .name = "w32rom",
        .kind = EMU_MEM_ROM,
        .perm = EMU_PERM_RX,
        .widths = EMU_W32,
        .flags = 0,
    };
    emu_bus_init(&wb);
    CHECK(emu_bus_add(&wb, &w32_rom));
    CHECK_EQ(emu_bus_read(&wb, 0x20000000u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0xDEADBEEFu);
    CHECK_EQ(emu_bus_read(&wb, 0x20000000u, 1u, &v), EMU_FAULT_LOAD);
    CHECK_EQ(emu_bus_read(&wb, 0x20000002u, 2u, &v), EMU_FAULT_LOAD);

#if EMU_BUS_ANY_BE
    /* --- a big-endian guest's image composes in its order, from the
           slow path and from the cache alike --- */
    emu_bus_t be;
    emu_bus_init(&be);
    CHECK(emu_bus_add_rom(&be, "rom", 0x20000000u, rom, sizeof(rom)));
    emu_bus_set_big_endian(&be, true);
    CHECK_EQ(emu_bus_read_be(&be, 0x20000000u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x11223344u);
    CHECK_EQ(be.rodata_be_span, (uint32_t)sizeof(rom));
    CHECK_EQ(be.rodata_span, 0u);
    emu_region_t *const rb = emu_bus_find(&be, 0x20000000u);
    CHECK(rb != NULL);
    rb->perm = 0u; /* as above: only the cache can answer now */
    CHECK_EQ(emu_bus_read_be(&be, 0x20000004u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x55667788u);
    CHECK_EQ(emu_bus_read(&be, 0x20000004u, 2u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x5566u);
    rb->perm = EMU_PERM_RX;
#endif
}

/*
 * Nothing wraps past 4 GB. A region at 0xFFFFF000 of 8 KB was accepted:
 * its end, computed in 32 bits, was 0x00000FFF, below its base, so the
 * overlap test saw no overlap with a region at 0 -- and in_region()
 * then matched it at 0x0..0xFFF too. And a load or dump that ran past
 * 0xFFFFFFFF went on at 0: an ELF segment at 0xFFFFFFEA with 2 KB of
 * .bss zeroed the start of the address space (fuzz-elf).
 */
static void test_bus_no_wrap(void)
{
    static uint8_t low[0x1000], top[0x2000];
    static const uint8_t zeros[0x40];
    emu_bus_t bus;
    uint8_t got[0x40];

    emu_bus_init(&bus);
    CHECK(emu_bus_add_ram(&bus, "low", 0x00000000u, low, sizeof(low)));
    CHECK(!emu_bus_add_ram(&bus, "wraps", 0xFFFFF000u, top, 0x2000u));
    CHECK(!emu_bus_add_rom(&bus, "wraps", 0xFFFFFFFCu, top, 8u));
    /* Ending exactly at 4 GB is not wrapping. */
    CHECK(emu_bus_add_ram(&bus, "top", 0xFFFFF000u, top, 0x1000u));

    memset(low, 0xA5, sizeof(low));
    CHECK(!emu_bus_load(&bus, 0xFFFFFFE0u, zeros, sizeof(zeros)));
    CHECK_EQ(low[0], 0xA5u); /* nothing landed at 0 */
    CHECK(!emu_bus_dump(&bus, 0xFFFFFFE0u, got, sizeof(got)));
    CHECK(emu_bus_load(&bus, 0xFFFFFFC0u, zeros, sizeof(zeros)));
    CHECK(emu_bus_dump(&bus, 0xFFFFFFC0u, got, sizeof(got)));
}

/*
 * A range given up by whatever is there, against a map kept by the word: 24
 * words, each a region's or nobody's, and the byte of the region's memory
 * that it must still be.
 */
static void test_bus_clear(void)
{
    enum { WORDS = 24, NONE = 0xFF };
    static uint32_t mem[4][WORDS];
    uint32_t seed = 0x1234567u;
    unsigned refused = 0u, cut = 0u;

    for (unsigned r = 0u; r < 4u; r++) {
        for (unsigned w = 0u; w < WORDS; w++) {
            mem[r][w] = (r << 8) | w;
        }
    }
    for (unsigned turn = 0u; turn < 20000u; turn++) {
        uint8_t owner[WORDS], off[WORDS], first[4], last[4];
        const uint32_t base = (turn & 1u) != 0u ? 0xFFFFFFA0u : 0x1000u;
        emu_bus_t bus;
        unsigned n = 0u;
        bool spans = false;

        memset(owner, NONE, sizeof(owner));
        emu_bus_init(&bus);
        for (unsigned w = 0u; w < WORDS && n < 4u;) {
            seed = seed * 1103515245u + 12345u;
            const unsigned gap = (seed >> 16) % 4u;
            unsigned len = 1u + (seed >> 20) % 8u;

            w += gap;
            if (w >= WORDS) {
                break;
            }
            len = w + len > WORDS ? WORDS - w : len;
            /* In turn a memory, and one that is somewhere in the host. */
            CHECK((n & 1u) == 0u
                      ? emu_bus_add_ram(&bus, "ram", base + 4u * w, mem[n], 4u * len)
                      : emu_bus_add_passthru(&bus, "pt", base + 4u * w, 4u * len,
                                             (uintptr_t)mem[n], EMU_PERM_RW,
                                             EMU_WANY));
            first[n] = (uint8_t)w;
            last[n] = (uint8_t)(w + len - 1u);
            for (unsigned i = 0u; i < len; i++) {
                owner[w + i] = (uint8_t)n;
                off[w + i] = (uint8_t)i;
            }
            n++;
            w += len;
        }
        seed = seed * 1103515245u + 12345u;
        const unsigned at = (seed >> 16) % WORDS;
        const unsigned size = 1u + (seed >> 22) % (WORDS - at);

        for (unsigned r = 0u; r < n; r++) {
            spans = spans || (first[r] < at && last[r] >= at + size);
        }
        { /* the bus remembers where it was last, and has to forget */
            const unsigned w = (seed >> 10) % WORDS;
            uint32_t v = 0u;

            CHECK_EQ(emu_bus_read(&bus, base + 4u * w, 4u, &v),
                     owner[w] == NONE ? EMU_FAULT_LOAD : EMU_FAULT_NONE);
        }
        CHECK_EQ(emu_bus_clear(&bus, base + 4u * at, 4u * size), !spans);
        refused += spans ? 1u : 0u;
        for (unsigned w = 0u; w < WORDS; w++) {
            const bool gone = !spans && w >= at && w < at + size;
            uint32_t v = 0u;

            if (owner[w] == NONE || gone) {
                cut += owner[w] != NONE ? 1u : 0u;
                CHECK_EQ(emu_bus_read(&bus, base + 4u * w, 4u, &v), EMU_FAULT_LOAD);
            } else {
                CHECK_EQ(emu_bus_read(&bus, base + 4u * w, 4u, &v), EMU_FAULT_NONE);
                CHECK_EQ(v, ((uint32_t)owner[w] << 8) | off[w]);
            }
        }
        if (!spans) { /* and there is room for another */
            CHECK(emu_bus_add_ram(&bus, "new", base + 4u * at, mem[0], 4u * size));
        }
    }
    CHECK(refused > 100u && cut > 10000u);

    /* One that is gone is not in the way, though it was the last there was. */
    emu_bus_t bus;
    emu_bus_init(&bus);
    CHECK(emu_bus_add_ram(&bus, "gone", 0x1000u, mem[0], 4u * WORDS));
    CHECK(!emu_bus_clear(&bus, 0x1004u, 4u));
    CHECK(emu_bus_remove(&bus, 0x1000u));
    CHECK(emu_bus_clear(&bus, 0x1004u, 4u));
}

/* A ROM that hears what is written to it, and is what it was. */
static uint32_t g_heard[3];

static emu_fault_t hears(void *ctx, uint32_t off, uint32_t size, uint32_t v)
{
    CHECK(ctx == g_heard);
    g_heard[0] = off;
    g_heard[1] = size;
    g_heard[2] = v;
    return (off == 0x40u) ? EMU_FAULT_STORE : EMU_FAULT_NONE;
}

static void test_bus_heard_rom(void)
{
    static const emu_dev_ops_t k_hears = {.write = hears};
    static uint8_t rom[256];
    emu_region_t r = {.base = 0x1000u,
                      .size = sizeof(rom),
                      .host = rom,
                      .ops = &k_hears,
                      .ctx = g_heard,
                      .name = "rom",
                      .kind = EMU_MEM_ROM,
                      .perm = EMU_PERM_RWX,
                      .widths = EMU_WANY};
    emu_bus_t bus;
    uint32_t v;

    emu_bus_init(&bus);
    CHECK(emu_bus_add(&bus, &r));
    for (uint32_t i = 0u; i < sizeof(rom); i++) {
        rom[i] = (uint8_t)(i ^ 0x5Au);
    }
    for (uint32_t size = 1u; size <= 4u; size *= 2u) {
        CHECK_EQ(emu_bus_read(&bus, 0x1010u, size, &v), EMU_FAULT_NONE);
        CHECK_EQ(emu_bus_write(&bus, 0x1010u + size, size, 0x11u * size), EMU_FAULT_NONE);
        CHECK_EQ(g_heard[0], 0x10u + size);
        CHECK_EQ(g_heard[1], size);
        CHECK_EQ(g_heard[2], 0x11u * size);
        CHECK_EQ(emu_bus_write(&bus, 0x1040u, size, 0u), EMU_FAULT_STORE);
    }
    for (uint32_t i = 0u; i < sizeof(rom); i++) {
        CHECK_EQ(rom[i], (uint8_t)(i ^ 0x5Au));
    }
    r.base = 0x2000u;
    r.perm = EMU_PERM_RX; /* and none who may not */
    CHECK(emu_bus_add(&bus, &r));
    CHECK_EQ(emu_bus_write(&bus, 0x2010u, 4u, 0u), EMU_FAULT_STORE);
    CHECK_EQ(emu_bus_read(&bus, 0x2010u, 1u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x4Au);
}

void test_bus(void)
{
    emu_bus_t bus;
    uint32_t v;

    test_bus_no_wrap();
    test_bus_clear();
    test_bus_heard_rom();
    emu_bus_init(&bus);

    CHECK(emu_bus_add_ram(&bus, "ram", 0x80000000u, ram_buf, sizeof(ram_buf)));
    CHECK(emu_bus_add_rom(&bus, "rom", 0x20000000u, rom_buf, sizeof(rom_buf)));

    /* --- overlap must be rejected at configuration time --- */
    CHECK(!emu_bus_add_ram(&bus, "overlap", 0x80000080u, ram_buf, 0x100u));
    /* Adjacent but non-overlapping is fine. */
    CHECK(emu_bus_add_ram(&bus, "adjacent", 0x80000100u, ram_buf, 0x100u));

    /* --- basic read/write --- */
    CHECK_EQ(emu_bus_write(&bus, 0x80000000u, 4u, 0xDEADBEEFu), EMU_FAULT_NONE);
    CHECK_EQ(emu_bus_read(&bus, 0x80000000u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0xDEADBEEFu);

    /* Sub-word access must hit the right bytes (little-endian). */
    CHECK_EQ(emu_bus_read(&bus, 0x80000000u, 1u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0xEFu);
    CHECK_EQ(emu_bus_read(&bus, 0x80000002u, 2u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0xDEADu);

    /* --- unmapped addresses fault, and with the right cause --- */
    CHECK_EQ(emu_bus_read(&bus, 0x90000000u, 4u, &v), EMU_FAULT_LOAD);
    CHECK_EQ(emu_bus_write(&bus, 0x90000000u, 4u, 0u), EMU_FAULT_STORE);

    /* --- ROM rejects writes but allows reads and fetches --- */
    CHECK_EQ(emu_bus_write(&bus, 0x20000000u, 4u, 1u), EMU_FAULT_STORE);
    CHECK_EQ(emu_bus_read(&bus, 0x20000000u, 4u, &v), EMU_FAULT_NONE);
    uint16_t parcel;
    CHECK_EQ(emu_bus_fetch16(&bus, 0x20000000u, &parcel), EMU_FAULT_NONE);

    /* --- an access must not straddle the end of its region --- */
    CHECK_EQ(emu_bus_read(&bus, 0x800000FDu, 4u, &v), EMU_FAULT_LOAD);
    CHECK_EQ(emu_bus_read(&bus, 0x800000FCu, 4u, &v), EMU_FAULT_NONE);

    /* --- passthrough --- */
    emu_bus_t pt;
    emu_bus_init(&pt);
    CHECK(emu_bus_add_passthru(
        &pt, "periph", 0x40000000u, sizeof(passthru_target),
        (uintptr_t)passthru_target, EMU_PERM_RW, EMU_WANY));

    passthru_target[0] = 0x12345678u;
    CHECK_EQ(emu_bus_read(&pt, 0x40000000u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x12345678u);

    CHECK_EQ(emu_bus_write(&pt, 0x40000004u, 4u, 0xCAFEBABEu), EMU_FAULT_NONE);
    CHECK_EQ(passthru_target[1], 0xCAFEBABEu);

    /* Execution out of a peripheral window is never legitimate. */
    CHECK_EQ(emu_bus_fetch16(&pt, 0x40000000u, &parcel), EMU_FAULT_FETCH);

    /* --- per-region width restriction --- */
    emu_bus_t wb;
    emu_bus_init(&wb);
    /* A 32-bit-only peripheral: byte and halfword accesses must fault. */
    CHECK(emu_bus_add_passthru(
        &wb, "w32only", 0x40000000u, sizeof(passthru_target),
        (uintptr_t)passthru_target, EMU_PERM_RW, EMU_W32));
    CHECK_EQ(emu_bus_read(&wb, 0x40000000u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(emu_bus_read(&wb, 0x40000000u, 1u, &v), EMU_FAULT_LOAD);
    CHECK_EQ(emu_bus_read(&wb, 0x40000000u, 2u, &v), EMU_FAULT_LOAD);
    CHECK_EQ(emu_bus_write(&wb, 0x40000000u, 1u, 0u), EMU_FAULT_STORE);

    /* --- read-only passthrough (e.g. a peripheral the guest may observe
           but must not reconfigure) --- */
    emu_bus_t ro;
    emu_bus_init(&ro);
    CHECK(emu_bus_add_passthru(&ro, "ro", 0x40000000u, sizeof(passthru_target),
                               (uintptr_t)passthru_target, EMU_PERM_R,
                               EMU_WANY));
    CHECK_EQ(emu_bus_read(&ro, 0x40000000u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(emu_bus_write(&ro, 0x40000000u, 4u, 0u), EMU_FAULT_STORE);

    /* --- bulk load/dump --- */
    static const uint8_t pattern[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    uint8_t back[8] = {0};
    CHECK(emu_bus_load(&bus, 0x80000010u, pattern, sizeof(pattern)));
    CHECK(emu_bus_dump(&bus, 0x80000010u, back, sizeof(back)));
    for (unsigned i = 0; i < sizeof(pattern); i++) {
        CHECK_EQ(back[i], pattern[i]);
    }
    /* Bulk access to an unmapped address must fail rather than truncate. */
    CHECK(!emu_bus_load(&bus, 0x90000000u, pattern, sizeof(pattern)));

#if EMU_BUS_ANY_BE
    test_bus_big_endian();
#endif
    test_bus_rodata();
}
