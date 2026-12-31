/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_ppc.c - the e200z7 frontend.
 *
 * The programs here are **words produced by binutils**, not hand-invented
 * constants: every one was assembled with
 *
 *     scripts/ppc-check-encodings.sh
 *
 * and pasted with the mnemonic beside it. That is the difference between
 * this frontend and G4MH's start, where three real bugs hid behind tests
 * that were self-consistent with a wrong reading of the manual.
 *
 * Note the byte order. A PowerPC image is big-endian, so a program is
 * laid out most-significant byte first and the bus reverses it on fetch.
 * emit() below writes bytes in that order deliberately: writing words
 * would make the test pass against a frontend that had byte order wrong
 * in both directions.
 */

#include "tests.h"

#include "emu/emu_cpu.h"
#include "emu/emu_gdb.h"
#include "emu/emu_jit.h"
#include "emu/emu_memmap.h"
#include "ppc/ppc_cpu.h"
#include "ppc/ppc_decode.h"
#include "ppc/ppc_intc.h"
#include "ppc/ppc_spe2.h"

#include <stdio.h>
#include <string.h>

#define TEST_RAM_SIZE 4096u

static uint8_t g_ram[TEST_RAM_SIZE];
/* Reachable from a 16-bit program: 64 << 6. See load_and_run_vle. */
#define VLE_SCRATCH 0x1000u
static uint8_t g_scratch[256];
static emu_bus_t g_bus;
static emu_core_t g_core;

/* Lay instructions out big-endian, which is how a PowerPC image is. */
static void emit(const uint32_t *w, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        g_ram[i * 4u + 0u] = (uint8_t)(w[i] >> 24);
        g_ram[i * 4u + 1u] = (uint8_t)(w[i] >> 16);
        g_ram[i * 4u + 2u] = (uint8_t)(w[i] >> 8);
        g_ram[i * 4u + 3u] = (uint8_t)(w[i]);
    }
}

static bool load_and_run(const uint32_t *w, unsigned n, uint32_t budget,
                         emu_run_reason_t *why, uint32_t *retired)
{
    const emu_cpu_ops_t *ops = emu_frontend_find("ppc");
    if (ops == NULL) {
        return false;
    }

    memset(g_ram, 0, sizeof(g_ram));
    emit(w, n);

    emu_bus_init(&g_bus);
    if (!emu_bus_add_ram(&g_bus, "ram", EMU_GUEST_RAM_BASE, g_ram,
                         TEST_RAM_SIZE)) {
        return false;
    }
    if (!emu_core_open(&g_core, ops, &g_bus, 0u)) {
        return false;
    }
    emu_core_reset(&g_core, EMU_GUEST_RAM_BASE);
    const emu_boot_info_t boot = {
        .ram_base = EMU_GUEST_RAM_BASE,
        .ram_size = TEST_RAM_SIZE,
        .dtb = 0u, /* no device tree: these guests are compiled for the map */
    };
    emu_core_boot(&g_core, &boot);
    /*
     * Classic Book E, stated rather than inherited.
     *
     * This used to rely on the core's default, which was Book E while
     * the VLE harness below set its mode explicitly -- an asymmetry that
     * made these programs depend on a value no guest could change and
     * that turned out to be the wrong default for a real e200z7. The
     * mode is now VLE by default and *both* harnesses say what they
     * decode, which is what they should always have done: these arrays
     * are 32-bit Book E words and are not VLE.
     */
    ((ppc_cpu_t *)(void *)g_core.cpu)->vle = false;

    *why = emu_core_run(&g_core, budget, retired);
    return true;
}

static uint32_t reg(unsigned r)
{
    return g_core.ops->reg_read(g_core.cpu, r);
}

static const ppc_cpu_t *core(void)
{
    return (const ppc_cpu_t *)(const void *)g_core.cpu;
}

/*
 * The length rule, which everything else stands on. Derived from the
 * assembler across thirteen values of the top four bits, so it is checked
 * against that table rather than against itself.
 *
 * 0x9, 0xB and 0xD are the ones that matter: they have bit 0 set and are
 * *16-bit*, so a `top4 & 1` reading -- which the layout invites --
 * desynchronises on se_lwz (0xC0..) and se_stw (0xD0..).
 */
static void test_vle_length(void)
{
    static const struct {
        uint16_t w0;
        unsigned len;
        const char *what;
    } k[] = {
        {0x0143u, 2u, "se_mr r3,r4"},
        {0x0443u, 2u, "se_add r3,r4"},
        {0x2033u, 2u, "se_addi r3,4"},
        {0x4853u, 2u, "se_li r3,5"},
        {0x6043u, 2u, "se_bclri r3,4"},
        {0xC034u, 2u, "se_lwz r3,0(r4)"},
        {0xD034u, 2u, "se_stw r3,0(r4)"},
        {0xE800u, 2u, "se_b"},
        {0x1C64u, 4u, "e_add16i r3,r4,100"},
        {0x1803u, 4u, "e_cmpi"},
        {0x5064u, 4u, "e_lwz r3,8(r4)"},
        {0x7060u, 4u, "e_li r3,1000"},
        {0x7800u, 4u, "e_b"},
        {0x7C64u, 4u, "add r3,r4,r5"},
    };

    for (unsigned i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        CHECK_EQ(ppc_vle_len(k[i].w0), k[i].len);
    }
}

/*
 * Integer arithmetic and the rA==0 rule.
 *
 * `li r3,100` is `addi r3,0,100`, and rA==0 there means the *literal*
 * zero rather than r0 -- PowerPC's one pervasive irregularity. The test
 * puts a poison value in r0 first, so an implementation that read r[0]
 * gets 0x1234 + 100 instead of 100 and is caught.
 */
static void test_alu(void)
{
    static const uint32_t prog[] = {
        0x38001234u, /* li    r0,0x1234        -- poison r0            */
        0x38600064u, /* li    r3,100                                   */
        0x38800007u, /* li    r4,7                                     */
        0x7CA32214u, /* add   r5,r3,r4         -- 107                  */
        0x7CC32050u, /* subf  r6,r3,r4         -- 7 - 100 = -93        */
        0x7C671B78u, /* or    r7,r3,r3         -- mr r7,r3             */
        0x7C881838u, /* and   r8,r4,r3         -- 7 & 100 = 4          */
        0x44000002u, /* sc                                             */
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 32u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(3), 100u); /* rA==0 is literal zero  */
    CHECK_EQ(reg(4), 7u);
    CHECK_EQ(reg(5), 107u);
    CHECK_EQ(reg(6), (uint32_t)(-93)); /* subf is rB - rA        */
    CHECK_EQ(reg(7), 100u);
    CHECK_EQ(reg(8), 4u);
    /* r0 keeps its poison: nothing above should have written it. */
    CHECK_EQ(reg(0), 0x1234u);
}

/*
 * Loads and stores, which is where byte order becomes visible.
 *
 * The program stores a word and reads back its individual bytes. On a
 * big-endian guest the most significant byte is at the *lowest* address,
 * so lbz from offset 0 must give 0x12 and not 0x78. A frontend that had
 * byte order wrong would still pass a store-then-load-word round trip --
 * that is why the byte reads are here.
 */
static void test_load_store_byte_order(void)
{
    static const uint32_t prog[] = {
        0x3C601234u, /* lis   r3,0x1234                                */
        0x60635678u, /* ori   r3,r3,0x5678  -- r3 = 0x12345678         */
        0x3C808000u, /* lis   r4,0x8000                                */
        0x60840800u, /* ori   r4,r4,0x800   -- guest RAM + 0x800       */
        0x90640000u, /* stw   r3,0(r4)                                 */
        0x88A40000u, /* lbz   r5,0(r4)      -- 0x12 if big-endian      */
        0x88C40003u, /* lbz   r6,3(r4)      -- 0x78                    */
        0xA0E40000u, /* lhz   r7,0(r4)      -- 0x1234                  */
        0x80040000u, /* lwz   r0,0(r4)      -- round trip              */
        0x44000002u, /* sc                                             */
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 32u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(3), 0x12345678u);
    CHECK_EQ(reg(5), 0x12u); /* MSB at the lowest address */
    CHECK_EQ(reg(6), 0x78u);
    CHECK_EQ(reg(7), 0x1234u);
    CHECK_EQ(reg(0), 0x12345678u);

    /* And the bytes really are in that order in guest memory. */
    CHECK_EQ(g_ram[0x800], 0x12u);
    CHECK_EQ(g_ram[0x803], 0x78u);
    (void)retired;
}

/*
 * The condition register, whose fields are numbered from the left: CR0 is
 * the *top* nibble. Writing the shift as 4*n rather than 4*(7-n) puts CR0
 * where CR7 belongs, which no single-field test would notice -- so this
 * one compares two different fields.
 */
static void test_condition_register(void)
{
    static const uint32_t prog[] = {
        0x38600005u, /* li    r3,5                                     */
        0x38800009u, /* li    r4,9                                     */
        0x7C032000u, /* cmpw  cr0,r3,r4     -- 5 < 9  -> LT in CR0     */
        0x7D832000u, /* cmpw  cr3,r3,r4     -- same, into CR3          */
        0x7C041800u, /* cmpw  cr0,r4,r3     -- 9 > 5  -> GT, overwrite */
        0x7CA00026u, /* mfcr  r5                                       */
        0x44000002u, /* sc                                             */
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 32u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    /* CR0 is the top nibble and now holds GT; CR3 still holds LT. */
    CHECK_EQ((reg(5) >> 28) & 0xFu, (uint32_t)PPC_CR_GT);
    CHECK_EQ((reg(5) >> 16) & 0xFu, (uint32_t)PPC_CR_LT);
}

/*
 * mfspr/mtspr, whose SPR number is split and *swapped*: the low five bits
 * come first. LR is SPR 8, which read unswapped is 256 -- so `mflr` on a
 * naive implementation addresses a different register entirely and reads
 * zero, which looks exactly like a link register that was never set.
 */
static void test_spr_number_is_swapped(void)
{
    static const uint32_t prog[] = {
        0x38601234u, /* li    r3,0x1234                                */
        0x7C6803A6u, /* mtlr  r3            -- mtspr 8                 */
        0x7C8802A6u, /* mflr  r4            -- mfspr 8                 */
        0x38A05678u, /* li    r5,0x5678                                */
        0x7CA903A6u, /* mtctr r5            -- mtspr 9                 */
        0x7CC902A6u, /* mfctr r6                                       */
        0x44000002u, /* sc                                             */
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 32u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(4), 0x1234u);
    CHECK_EQ(reg(6), 0x5678u);
    CHECK_EQ(core()->lr, 0x1234u);
    CHECK_EQ(core()->ctr, 0x5678u);
}

/*
 * Branch, and the fact that `bl` sets LR to the *next* instruction.
 *
 * The displacement is a signed 26-bit byte offset whose low two bits are
 * architecturally zero, so it is a field of bits 6:29 already shifted.
 */
static void test_branch(void)
{
    static const uint32_t prog[] = {
        0x38600001u, /* li    r3,1                                     */
        0x48000009u, /* bl    +8  (to the li r5)                       */
        0x38600002u, /* li    r3,2   -- skipped                        */
        0x38A00003u, /* li    r5,3                                     */
        0x44000002u, /* sc                                             */
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 32u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(3), 1u); /* the skipped li did not run */
    CHECK_EQ(reg(5), 3u);
    /* LK set, so LR is the instruction after the branch. */
    CHECK_EQ(core()->lr, EMU_GUEST_RAM_BASE + 8u);
}

/*
 * An unimplemented encoding raises a program interrupt -- and this is
 * the check that it is *reported*, not merely raised. With IVPR and the
 * IVORs zero the handler address is 0, which in a flat guest is the
 * image's own entry: the pc goes back to the start and the instruction
 * does not retire. That is exactly the shape that cost three sessions on
 * G4MH, so it is pinned here rather than discovered later.
 */
static void test_unimplemented_reports(void)
{
    static const uint32_t prog[] = {
        0x38600007u, /* li    r3,7                                     */
        0x7C000268u, /* an X-form extended opcode this core lacks      */
        0x44000002u, /* sc                                             */
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    /*
     * Budget 2: the li, then the bad encoding. Stopping there matters --
     * run on and the vector at address 0 faults in its turn, and that
     * second interrupt overwrites SRR0 with 0. That is the architecture
     * behaving correctly, so the test stops rather than the emulator
     * being changed to suit it.
     */
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 2u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    /* SRR0 holds the faulting pc, not the next one: Book E restarts the
     * instruction after the handler returns. */
    CHECK_EQ(core()->srr0, EMU_GUEST_RAM_BASE + 4u);
    /* Entry clears EE, and the vector really is address zero here. */
    CHECK_EQ(core()->msr & PPC_MSR_EE, 0u);
}

/* ------------------------------------------------------------------ */
/* VLE                                                                 */
/* ------------------------------------------------------------------ */

/* VLE programs are halfwords, so they need their own emitter -- still
 * big-endian, still most significant byte first. */
static bool load_and_run_vle(const uint16_t *hw, unsigned n, uint32_t budget,
                             emu_run_reason_t *why, uint32_t *retired)
{
    const emu_cpu_ops_t *ops = emu_frontend_find("ppc");
    if (ops == NULL) {
        return false;
    }

    memset(g_ram, 0, sizeof(g_ram));
    for (unsigned i = 0; i < n; i++) {
        g_ram[i * 2u + 0u] = (uint8_t)(hw[i] >> 8);
        g_ram[i * 2u + 1u] = (uint8_t)(hw[i]);
    }

    memset(g_scratch, 0, sizeof(g_scratch));

    emu_bus_init(&g_bus);
    if (!emu_bus_add_ram(&g_bus, "ram", EMU_GUEST_RAM_BASE, g_ram,
                         TEST_RAM_SIZE)) {
        return false;
    }
    /*
     * A low scratch region, because the 16-bit forms cannot build a high
     * address: se_li reaches 0..127 and there is no se_lis. A VLE-only
     * program addresses memory through a register something else set up
     * -- in a real guest, the linker's small-data pointer -- so the test
     * gives it somewhere reachable rather than pretending otherwise.
     */
    if (!emu_bus_add_ram(&g_bus, "scratch", VLE_SCRATCH, g_scratch,
                         sizeof(g_scratch))) {
        return false;
    }
    if (!emu_core_open(&g_core, ops, &g_bus, 0u)) {
        return false;
    }
    emu_core_reset(&g_core, EMU_GUEST_RAM_BASE);
    const emu_boot_info_t boot = {
        .ram_base = EMU_GUEST_RAM_BASE,
        .ram_size = TEST_RAM_SIZE,
        .dtb = 0u, /* no device tree: these guests are compiled for the map */
    };
    emu_core_boot(&g_core, &boot);
    /* VLE and Book E are different encodings of the same bytes, so the
     * mode has to be stated before the first fetch. */
    ((ppc_cpu_t *)(void *)g_core.cpu)->vle = true;

    *why = emu_core_run(&g_core, budget, retired);
    return true;
}

/* ------------------------------------------------------------------ */
/* Time base, decrementer and interrupt delivery                       */
/* ------------------------------------------------------------------ */

/*
 * These drive the core through its ops rather than through guest code,
 * because what is under test is what happens *between* instructions --
 * the platform advancing time and the run loop deciding to interrupt.
 * A guest program can only observe the result.
 */
static ppc_cpu_t *ppc_core(void)
{
    return (ppc_cpu_t *)(void *)g_core.cpu;
}

/*
 * The decrementer counts down and raises on the **transition** through
 * zero, not on the value at it.
 *
 * Guest time arrives in slices of a run budget, thousands of ticks at a
 * time, so a decrementer loaded with 10 is stepped far past zero in one
 * call. An implementation testing `dec == 0` misses it entirely and one
 * testing `dec <= ticks` without consuming the remainder raises again
 * on the next slice. Both are the ordinary case here, which is why the
 * advances below are deliberately larger than the reload.
 */
static void test_decrementer_transition(void)
{
    const uint16_t prog[] = {0x4400u}; /* se_nop-ish filler */
    emu_run_reason_t why;
    uint32_t retired = 0;

    if (!load_and_run_vle(prog, 1u, 1u, &why, &retired)) {
        CHECK(false);
        return;
    }
    {
        ppc_cpu_t *c = ppc_core();

        c->tsr = 0u;
        c->tcr = 0u;
        c->dec = 10u;

        /* Short of the transition: nothing. */
        ppc_cpu_advance(c, 9u);
        CHECK_EQ(c->dec, 1u);
        CHECK_EQ(c->tsr & PPC_TSR_DIS, 0u);

        /* Onto it. */
        ppc_cpu_advance(c, 1u);
        CHECK_EQ(c->tsr & PPC_TSR_DIS, PPC_TSR_DIS);
        /* No auto-reload, so it stops rather than wrapping. */
        CHECK_EQ(c->dec, 0u);

        /* And a stopped decrementer does not raise again. */
        c->tsr = 0u;
        ppc_cpu_advance(c, 1000u);
        CHECK_EQ(c->tsr & PPC_TSR_DIS, 0u);

        /* Stepped *past* zero in one slice: still exactly one raise. */
        c->dec = 10u;
        ppc_cpu_advance(c, 5000u);
        CHECK_EQ(c->tsr & PPC_TSR_DIS, PPC_TSR_DIS);

        /* The time base counted every one of those ticks. */
        CHECK_EQ((uint32_t)c->tb, 9u + 1u + 1000u + 5000u);
    }
}

/*
 * Auto-reload, and what a long slice does to it.
 *
 * TCR[ARE] makes the decrementer periodic from DECAR. A plain reload
 * would leave DEC above DECAR when one slice spans several periods --
 * the counter would come back *later* than its own period, which for a
 * scheduler tick means time running slow in proportion to the slice.
 */
static void test_decrementer_autoreload(void)
{
    const uint16_t prog[] = {0x4400u};
    emu_run_reason_t why;
    uint32_t retired = 0;

    if (!load_and_run_vle(prog, 1u, 1u, &why, &retired)) {
        CHECK(false);
        return;
    }
    {
        ppc_cpu_t *c = ppc_core();

        c->tsr = 0u;
        c->tcr = PPC_TCR_ARE;
        c->decar = 100u;
        c->dec = 100u;

        ppc_cpu_advance(c, 250u);
        CHECK_EQ(c->tsr & PPC_TSR_DIS, PPC_TSR_DIS);
        /* 250 into a period of 100 leaves 50 gone, so 50 to run. */
        CHECK_EQ(c->dec, 50u);
        CHECK(c->dec <= c->decar);
    }
}

/*
 * TSR[DIS] is set whether or not TCR[DIE] is, and DIE gates only the
 * *interrupt*. A guest polling TSR with the interrupt disabled is the
 * ordinary way to use a timer without a handler, and an implementation
 * that set the flag only when enabled would break it silently.
 *
 * MSR[EE] gates both sources, which is Book E's whole masking at this
 * level -- there is no per-source enable below it.
 */
static void test_timer_interrupt_gating(void)
{
    const uint16_t prog[] = {0x4400u};
    emu_run_reason_t why;
    uint32_t retired = 0;

    if (!load_and_run_vle(prog, 1u, 1u, &why, &retired)) {
        CHECK(false);
        return;
    }
    {
        ppc_cpu_t *c = ppc_core();

        c->tsr = 0u;
        c->tcr = 0u; /* DIE clear */
        c->dec = 5u;
        c->msr |= PPC_MSR_EE;

        ppc_cpu_advance(c, 10u);
        CHECK_EQ(c->tsr & PPC_TSR_DIS, PPC_TSR_DIS); /* flag set */
        CHECK_EQ(ppc_cpu_pending_irq(c), -1); /* but masked */

        c->tcr = PPC_TCR_DIE;
        CHECK_EQ(ppc_cpu_pending_irq(c), (int)PPC_IVOR_DECREMENTER);

        /* EE clear refuses it however the timer is set up. */
        c->msr &= ~(uint32_t)PPC_MSR_EE;
        CHECK_EQ(ppc_cpu_pending_irq(c), -1);

        /* The external input outranks the tick when both are up. */
        c->msr |= PPC_MSR_EE;
        ppc_cpu_set_ext(c, true);
        CHECK_EQ(ppc_cpu_pending_irq(c), (int)PPC_IVOR_EXTERNAL);
        ppc_cpu_set_ext(c, false);
        CHECK_EQ(ppc_cpu_pending_irq(c), (int)PPC_IVOR_DECREMENTER);
    }
}

/*
 * The interrupt is actually *taken*, which every check above stops
 * short of: they all read ppc_cpu_pending_irq, and a run loop that
 * never consulted it would pass all of them.
 *
 * The handler is at IVPR|IVOR10, and the check that it ran is the
 * register it writes -- plus SRR0, which is where the interrupted pc
 * has to be for rfi to return.
 */
static void test_decrementer_interrupt_taken(void)
{
    /*
     * se_li r7, 1 ; se_li r7, 2 ; ... filler that runs while time
     * passes. The handler at +0x40 does se_li r6, 9 and se_illegal to
     * stop, so r6 says it ran and the stop keeps it from running on.
     */
    uint16_t prog[64];
    emu_run_reason_t why;
    uint32_t retired = 0;
    unsigned k = 0;

    /*
     * Filled with se_li r7, 0 throughout, including *after* the
     * handler. The obvious stop -- se_illegal, an all-zero halfword --
     * is itself an exception, and it overwrote srr0 with the handler's
     * own pc: the test then read 0x...42 where the interrupted address
     * belonged and looked like a bug in the interrupt. Harmless filler
     * lets the budget end the run instead.
     *
     * se_li rX, UI5 is 0x4800 | (UI5 << 4) | rX: the immediate is bits
     * 8:4 and the register the low nibble.
     */
    for (k = 0; k < sizeof(prog) / sizeof(prog[0]); k++) {
        prog[k] = (uint16_t)(0x4800u | 7u); /* se_li r7, 0 */
    }
    prog[0x20] = (uint16_t)(0x4800u | (9u << 4) | 6u); /* se_li r6, 9 */

    if (!load_and_run_vle(prog, sizeof(prog) / sizeof(prog[0]), 4u, &why,
                          &retired)) {
        CHECK(false);
        return;
    }
    {
        ppc_cpu_t *c = ppc_core();

        c->ivpr = EMU_GUEST_RAM_BASE & 0xFFFF0000u;
        c->ivor[PPC_IVOR_DECREMENTER] = (EMU_GUEST_RAM_BASE & 0xFFFFu) + 0x40u;
        c->msr |= PPC_MSR_EE;
        c->tcr = PPC_TCR_DIE;
        c->tsr = 0u;
        c->dec = 2u;
        c->pc = EMU_GUEST_RAM_BASE;
        c->r[6] = 0u;

        ppc_cpu_advance(c, 10u);
        CHECK(c->irq_dirty);

        why = emu_core_run(&g_core, 16u, &retired);

        CHECK_EQ(c->r[6], 9u); /* the handler ran            */
        CHECK_EQ(c->srr0, EMU_GUEST_RAM_BASE); /* and can return     */
        CHECK((c->msr & PPC_MSR_EE) == 0u); /* entry cleared EE   */
        /* TSR[DIS] survives: it is write-1-to-clear by the handler,
         * which is how a guest tells "took a tick" from "one pending". */
        CHECK_EQ(c->tsr & PPC_TSR_DIS, PPC_TSR_DIS);
    }
}

/*
 * The se_ arithmetic, and the compressed register field.
 *
 * That field is four bits and maps 0-7 to r0-r7 and 8-15 to *r24-r31*,
 * not r0-r15. The test uses r24 and r25 for exactly that reason: read as
 * a plain index they become r8 and r9, which are ordinary live registers,
 * so nothing faults and the wrong ones are written.
 *
 * se_sub and se_subf are both here because they are two instructions with
 * opposite senses rather than one with swapped operands, and both write
 * rX -- so a test using only one of them passes either way.
 */
static void test_se_alu(void)
{
    static const uint16_t prog[] = {
        0x4E43u, /* se_li   r3,100                                  */
        0x4874u, /* se_li   r4,7                                    */
        0x0135u, /* se_mr   r5,r3                                   */
        0x0445u, /* se_add  r5,r4      -- 107                       */
        0x0643u, /* se_sub  r3,r4      -- 100 - 7  = 93             */
        0x4896u, /* se_li   r6,9                                    */
        0x0746u, /* se_subf r6,r4      -- 7 - 9    = -2             */
        0x48C7u, /* se_li   r7,12                                   */
        0x6827u, /* se_srwi r7,2       -- 3                         */
        0x4858u, /* se_li   r24,5                                   */
        0x0189u, /* se_mr   r25,r24                                 */
        0x21F9u, /* se_addi r25,32     -- OIM5: 31 encodes 32       */
        0x0002u, /* se_sc                                           */
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run_vle(prog, sizeof(prog) / sizeof(prog[0]), 32u, &why,
                          &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(5), 107u);
    CHECK_EQ(reg(3), 93u);
    CHECK_EQ(reg(6), (uint32_t)(-2)); /* subf is rY - rX */
    CHECK_EQ(reg(7), 3u);
    CHECK_EQ(reg(24), 5u); /* field 8  -> r24, not r8  */
    CHECK_EQ(reg(25), 37u); /* field 9  -> r25, and +32 */
    /* r8 and r9 must be untouched, which is what a plain-index read of
     * the field would have written instead. */
    CHECK_EQ(reg(8), 0u);
    CHECK_EQ(reg(9), 0u);
}

/*
 * SD4-form loads and stores, and the branches.
 *
 * Two traps in one test. The displacement is *scaled by the access size*,
 * so the same nibble is 3 for a byte and 12 for a word. And the operand
 * sense is reversed from every two-register form: the data register is
 * bits[7:4] and the base is bits[3:0], where se_mr has the source in
 * bits[7:4] and the destination in bits[3:0].
 */
static void test_se_memory_and_branch(void)
{
    static const uint16_t prog[] = {
        0x4C04u, /* se_li   r4,64                                   */
        0x6C64u, /* se_slwi r4,6       -- r4 = 0x1000, the scratch  */
        0x4803u, /* se_li   r3,0                                    */
        0xD034u, /* se_stw  r3,0(r4)   -- zero the word             */
        0x4DA5u, /* se_li   r5,90                                   */
        0x9354u, /* se_stb  r5,3(r4)   -- the *last* byte, BE       */
        0x8364u, /* se_lbz  r6,3(r4)   -- 90                        */
        0xC074u, /* se_lwz  r7,0(r4)   -- 90, in the low byte       */
        0x4858u, /* se_li   r24,5                                   */
        0x2A58u, /* se_cmpi r24,5      -- EQ into CR0               */
        0xE602u, /* se_beq  +4         -- taken                     */
        0x4EF9u, /* se_li   r25,111    -- skipped                   */
        0x481Au, /* se_li   r26,1                                   */
        0xE902u, /* se_bl   +4                                      */
        0x4E3Bu, /* se_li   r27,99     -- skipped                   */
        0x008Cu, /* se_mflr r28                                     */
        0x0002u, /* se_sc                                           */
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run_vle(prog, sizeof(prog) / sizeof(prog[0]), 32u, &why,
                          &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(4), VLE_SCRATCH);
    CHECK_EQ(reg(6), 90u);
    /* Big-endian: a byte at offset 3 is the *least* significant of the
     * word, so the word reads as 90 and not 90 << 24. */
    CHECK_EQ(reg(7), 90u);
    CHECK_EQ(g_scratch[3], 90u);

    CHECK_EQ(reg(25), 0u); /* se_beq was taken         */
    CHECK_EQ(reg(26), 1u);
    CHECK_EQ(reg(27), 0u); /* se_bl skipped it         */
    /* se_bl links to the instruction after itself. */
    CHECK_EQ(reg(28), EMU_GUEST_RAM_BASE + 28u);
}

/*
 * SD4 is scaled by the *access size*, so the same nibble means a
 * different byte offset per width.
 *
 * This exists because the first version of the test above could not see
 * it: it used a byte store (scale 1) and a word load at offset 0, and
 * scaled and unscaled agree on both. Reverting the scaling changed
 * nothing and the suite still passed -- which is the recurring failure
 * in this tree, a test that reads as coverage. Here nibble 1 must mean
 * byte 4 for a word and byte 2 for a halfword.
 */
static void test_se_sd4_is_scaled(void)
{
    static const uint16_t prog[] = {
        0x4C04u, /* se_li   r4,64                                   */
        0x6C64u, /* se_slwi r4,6       -- the scratch region        */
        0x4B73u, /* se_li   r3,55                                   */
        0xD134u, /* se_stw  r3,4(r4)   -- nibble 1, *4 = byte 4     */
        0xC164u, /* se_lwz  r6,4(r4)   -- reads it back             */
        0xA174u, /* se_lhz  r7,2(r4)   -- nibble 1, *2 = byte 2     */
        0x0002u, /* se_sc                                           */
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run_vle(prog, sizeof(prog) / sizeof(prog[0]), 32u, &why,
                          &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(6), 55u);
    /* The word really is at byte 4, not byte 1: unscaled it would have
     * landed straddling bytes 1..4 and the halfword read would differ. */
    CHECK_EQ(g_scratch[4], 0u);
    CHECK_EQ(g_scratch[7], 55u); /* big-endian: LSB last */
    /* Halfword at byte 2 is the top half of that word, so zero. */
    CHECK_EQ(reg(7), 0u);
}

/*
 * The 32-bit e_ forms.
 *
 * A real VLE program mixes widths freely, so this one ends on a 16-bit
 * se_sc after 32-bit instructions -- which also exercises the length
 * decoder in the direction that matters, since a 32-bit instruction
 * misread as 16-bit desynchronises everything after it.
 *
 * Three things here are not guessable and are checked deliberately:
 *
 *   - **SCI8 is not a plain immediate.** Eleven bits hold a fill bit and
 *     a two-bit *scale* as well as the eight-bit value, and the scale
 *     picks which byte of the word the value lands in. e_ori r8,r3,7
 *     with the value in byte 0 is 7; the same UI8 at scale 1 is 1792.
 *   - **The logical forms reverse the register sense**, writing rA from
 *     rS where the arithmetic forms write rD from rA.
 *   - **LI20 is split**, five bits above the displacement and fifteen
 *     below, with bit 15 clear -- bit 15 set is a different group.
 */
static void test_e_forms(void)
{
    static const uint16_t prog[] = {
        0x7060u, 0x03E8u, /* e_li     r3,1000                       */
        0x709Fu, 0x7F9Cu, /* e_li     r4,-100    -- LI20 sign        */
        0x1CA3u, 0x0018u, /* e_add16i r5,r3,24   -- 1024            */
        0x18C3u, 0x800Au, /* e_addi   r6,r3,10   -- SCI8, 1010      */
        0x18E4u, 0xB00Au, /* e_subfic r7,r4,10   -- 10 - (-100)     */
        0x1868u, 0xD007u, /* e_ori    r8,r3,7    -- rA<-rS, 1007    */
        0x1869u, 0xC00Cu, /* e_andi   r9,r3,12   -- 1000 & 12 = 8   */
        0x7142u, 0x0000u, /* e_li     r10,4096   -- the scratch     */
        0x546Au, 0x0008u, /* e_stw    r3,8(r10)                     */
        0x516Au, 0x0008u, /* e_lwz    r11,8(r10)                    */
        0x318Au, 0x0008u, /* e_lbz    r12,8(r10) -- MSB, so 0       */
        0x5C8Au, 0x0010u, /* e_sth    r4,16(r10)                    */
        0x59AAu, 0x0010u, /* e_lhz    r13,16(r10)                   */
        0x1803u, 0xA807u, /* e_cmpi   cr0,r3,7   -- 1000 > 7 -> GT  */
        0x7A11u, 0x0008u, /* e_bgt    +8         -- taken           */
        0x71C0u, 0x0037u, /* e_li     r14,55     -- skipped         */
        0x71E0u, 0x0042u, /* e_li     r15,66                        */
        0x7800u, 0x0009u, /* e_bl     +8                            */
        0x7200u, 0x004Du, /* e_li     r16,77     -- skipped         */
        0x0002u, /* se_sc               -- 16-bit          */
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run_vle(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(3), 1000u);
    CHECK_EQ(reg(4), (uint32_t)(-100)); /* LI20 sign-extends       */
    CHECK_EQ(reg(5), 1024u);
    CHECK_EQ(reg(6), 1010u); /* SCI8 scale 0            */
    CHECK_EQ(reg(7), 110u); /* subfic is imm - rA      */
    CHECK_EQ(reg(8), 1000u | 7u); /* rA written from rS      */
    CHECK_EQ(reg(9), 1000u & 12u);

    CHECK_EQ(reg(11), 1000u);
    CHECK_EQ(reg(12), 0u); /* big-endian: MSB of 1000 */
    CHECK_EQ(reg(13), 0xFF9Cu); /* low half of -100        */

    CHECK_EQ(reg(14), 0u); /* e_bgt was taken         */
    CHECK_EQ(reg(15), 66u);
    CHECK_EQ(reg(16), 0u); /* e_bl skipped it         */
    CHECK_EQ(reg(0), 0u);
    /* e_bl links past itself: the bl is at byte 68, so LR is 72. */
    CHECK_EQ(core()->lr, EMU_GUEST_RAM_BASE + 72u);
}

/*
 * SCI8's scale and fill, and e_lha's sign extension.
 *
 * Both exist because the e_ test above could not see either. It used
 * SCI8 only with scale 0 and fill 0 -- where the encoding coincides
 * exactly with a plain 11-bit immediate -- and never used e_lha at all,
 * so reverting the scale logic and the sign extension each changed
 * nothing and the suite still passed.
 *
 * That is the third time in this frontend that an A/B found a test which
 * read as coverage. The pattern is always the same: the case chosen was
 * the one where the right and wrong readings agree.
 */
static void test_e_sci8_and_lha(void)
{
    static const uint16_t prog[] = {
        0x7142u, 0x0000u, /* e_li   r10,4096                        */
        0x709Fu, 0x7F9Cu, /* e_li   r4,-100                         */
        0x5C8Au, 0x0010u, /* e_sth  r4,16(r10)  -- 0xFF9C           */
        0x38AAu, 0x0010u, /* e_lha  r5,16(r10)  -- sign-extends     */
        0x58CAu, 0x0010u, /* e_lhz  r6,16(r10)  -- does not         */
        0x1947u, 0xD201u, /* e_ori  r7,r10,0x10000  -- SCL=2        */
        0x190Au, 0x84FFu, /* e_addi r8,r10,-1       -- F=1          */
        0x1949u, 0xC400u, /* e_andi r9,r10,-256     -- F=1, UI8=0   */
        0x0002u, /* se_sc                                  */
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run_vle(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
        CHECK(false);
        return;
    }

    /* e_lha and e_lhz differ only in the sign, so both are needed. */
    CHECK_EQ(reg(5), (uint32_t)(-100));
    CHECK_EQ(reg(6), 0xFF9Cu);

    /* SCL picks which byte the eight-bit value lands in. */
    CHECK_EQ(reg(7), 4096u | 0x10000u);
    /* F fills the other three bytes, so this is an immediate of -1... */
    CHECK_EQ(reg(8), 4096u - 1u);
    /* ...and here of 0xFFFFFF00, which a plain read would make 0. */
    CHECK_EQ(reg(9), 4096u & 0xFFFFFF00u);
}

/*
 * The I16A/I16L group and the rotate-and-mask forms.
 *
 * Two field traps, both checked with values that discriminate:
 *
 *   - The 16-bit immediate is split across *two* fields, and which two
 *     depends on the form, because the field not carrying the immediate
 *     is the register. 0x8001 is used deliberately: it needs bit 15,
 *     which the low 11-bit field cannot reach, so a single-field reading
 *     produces 1 rather than 32769.
 *   - **Bit 0 of e_rlwinm is not Rc.** It selects insert (0) against
 *     rotate-and-mask (1). Read as a record bit, every e_rlwinm becomes
 *     an insert -- which merges with the old rA instead of replacing it,
 *     so the answer is wrong only when rA held something. r9 is loaded
 *     from a zeroed register and r11 from 0xFFFF0000 for exactly that
 *     reason: one would pass either way, the pair cannot.
 */
static void test_e_i16_and_rotate(void)
{
    static const uint16_t prog[] = {
        0x7070u, 0xE001u, /* e_lis     r3,0x8001  -- needs bit 15   */
        0x7062u, 0xC234u, /* e_or2i    r3,0x1234                    */
        0x7080u, 0x00FFu, /* e_li      r4,255                       */
        0x7080u, 0xC80Fu, /* e_and2i.  r4,0x000F  -- 15             */
        0x70A0u, 0x0001u, /* e_li      r5,1                         */
        0x70A2u, 0xD234u, /* e_or2is   r5,0x1234  -- shifted 16     */
        0x70DFu, 0xE7FFu, /* e_lis     r6,0xFFFF                    */
        0x70C0u, 0xE8FFu, /* e_and2is. r6,0x00FF  -- 0x00FF0000     */
        0x70E0u, 0x0007u, /* e_li      r7,7                         */
        0x73E7u, 0x9FFEu, /* e_cmp16i  r7,-2      -- 7 > -2 -> GT   */
        0x7102u, 0x0234u, /* e_li      r8,0x1234                    */
        0x7509u, 0x442Fu, /* e_rlwinm  r9,r8,8,16,23                */
        0x7141u, 0x070Fu, /* e_li      r10,0xF0F                    */
        0x717Fu, 0xE7FFu, /* e_lis     r11,0xFFFF -- rA is not zero */
        0x754Bu, 0x2536u, /* e_rlwimi  r11,r10,4,20,27              */
        0x719Fu, 0xE7FFu, /* e_lis     r12,0xFFFF -- non-zero dest   */
        0x750Cu, 0x442Fu, /* e_rlwinm  r12,r8,8,16,23                */
        0x0002u, /* se_sc                                  */
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run_vle(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(3), 0x80010000u | 0x1234u);
    CHECK_EQ(reg(4), 255u & 15u);
    CHECK_EQ(reg(5), 1u | (0x1234u << 16));
    CHECK_EQ(reg(6), 0xFFFF0000u & (0x00FFu << 16));
    /* Signed compare: 7 > -2. An unsigned one would say less-than. */
    CHECK_EQ(core()->crf[0], (uint32_t)PPC_CR_GT);

    /* rotl(0x1234, 8) = 0x123400; masked to bits 16..23 -> 0x00003400
     * ... and r9 was zero, so insert and replace agree here. */
    CHECK_EQ(reg(9), 0x00003400u);
    /*
     * ...which is why r11 matters: it holds 0xFFFF0000 and e_rlwimi must
     * *keep* the bits outside the mask. rotl(0xF0F,4) = 0xF0F0; the mask
     * for MB=20,ME=27 is 0x00000FF0, so the inserted part is 0xF0F0 &
     * 0xFF0 = 0x0F0 and the whole of 0xFFFF0000 survives beside it.
     *
     * (0xFFFF00F0, not 0xFFFF0000 -- the first version of this line had
     * the mask arithmetic wrong and the emulator was right.)
     */
    CHECK_EQ(reg(11), 0xFFFF00F0u);
    /*
     * And this is what actually separates rlwinm from rlwimi. r9 above
     * could not: it was zero beforehand, so replacing and inserting give
     * the same answer, and reverting bit 0 to a record bit left the
     * suite green. r12 holds 0xFFFF0000 first, so rlwinm must *discard*
     * it and rlwimi would keep it.
     */
    CHECK_EQ(reg(12), 0x00003400u);
}

/*
 * The SPE through gdb: its feature after the core one -- ev0h..ev31h at
 * 38..69, acc at 70 and the packet's only eight-byte register, spefscr
 * at 71, written as mtspr would write it -- and a `g` packet that fits
 * the stub's buffer, which truncates in silence past it.
 */
const emu_gdb_target_t *ppc_gdb_target(void);

static void test_gdb_spefscr(void)
{
    const uint16_t prog[] = {0x4400u};
    emu_run_reason_t why;
    uint32_t retired = 0;
    unsigned bytes = 0u;

    if (!load_and_run_vle(prog, 1u, 1u, &why, &retired)) {
        CHECK(false);
        return;
    }
    const emu_gdb_target_t *const t = ppc_gdb_target();
    ppc_cpu_t *const c = ppc_core();

    CHECK_EQ(t->g_nregs, 72u);
    CHECK(strstr(t->target_xml, "org.gnu.gdb.power.spe") != NULL);
    CHECK(strstr(t->target_xml, "\"ev31h\"") != NULL);
    CHECK(t->reg_width != NULL);
    for (unsigned r = 0; r < t->g_nregs; r++) {
        bytes += t->reg_width[r];
        CHECK_EQ(t->reg_width[r], (r == 70u) ? 8u : 4u);
    }
    CHECK(2u * bytes < EMU_GDB_MAX_PACKET);

    c->spefscr = 0x00000040u;
    CHECK_EQ64(t->reg_get(g_core.cpu, 71u), 0x40u);
    t->reg_set(g_core.cpu, 71u, 0xFFFFFFFFu);
    CHECK_EQ(c->spefscr, PPC_SPEFSCR_IMPL);

    c->gprh[0] = 0x01234567u;
    c->gprh[31] = 0x89ABCDEFu;
    c->r[31] = 0x55555555u;
    CHECK_EQ64(t->reg_get(g_core.cpu, 38u), 0x01234567u);
    CHECK_EQ64(t->reg_get(g_core.cpu, 69u), 0x89ABCDEFu);
    t->reg_set(g_core.cpu, 69u, 0xFEEDFACEu);
    CHECK_EQ(c->gprh[31], 0xFEEDFACEu);
    CHECK_EQ(c->r[31], 0x55555555u); /* the lower half is r31's */

    t->reg_set(g_core.cpu, 70u, 0x8000000000000001ull);
    CHECK_EQ64(c->acc, 0x8000000000000001ull);
    CHECK_EQ64(t->reg_get(g_core.cpu, 70u), 0x8000000000000001ull);
}

/*
 * The SPRs through gdb. The names and the numbers are the manual's (the
 * e200z759n3's table 2-22 and its mfspr), written here a second time; what a
 * name reads is what mfspr of its number does, and gdb numbers a description's
 * registers in the order they are in. A user program is stopped: every one
 * of them but dec's half of the time base is privileged.
 */
static void test_gdb_sprs(void)
{
    static const struct {
        const char *name;
        uint16_t number;
        uint16_t count; /* so many, from this name's own digit on */
    } k[] = {
        {"dec", 22u, 0u}, {"srr", 26u, 2u}, {"pid", 48u, 1u}, {"decar", 54u, 0u},
        {"csrr", 58u, 2u}, {"dear", 61u, 0u}, {"esr", 62u, 0u}, {"ivpr", 63u, 0u},
        {"usprg", 256u, 1u}, {"tbl", 268u, 0u}, {"tbu", 269u, 0u},
        {"sprg", 272u, 8u}, {"pir", 286u, 0u}, {"pvr", 287u, 0u},
        {"dbsr", 304u, 0u}, {"dbcr", 308u, 3u}, {"iac1", 312u, 0u},
        {"iac2", 313u, 0u}, {"iac3", 314u, 0u}, {"iac4", 315u, 0u},
        {"dac1", 316u, 0u}, {"dac2", 317u, 0u}, {"dvc1", 318u, 0u},
        {"dvc2", 319u, 0u}, {"tsr", 336u, 0u}, {"tcr", 340u, 0u},
        {"ivor", 400u, 16u}, {"l1cfg", 515u, 2u}, {"ivor32", 528u, 0u},
        {"ivor33", 529u, 0u}, {"ivor34", 530u, 0u}, {"ivor35", 531u, 0u},
        {"dbcr3", 561u, 0u}, {"dbcnt", 562u, 0u}, {"dbcr4", 563u, 0u},
        {"dbcr5", 564u, 0u}, {"iac5", 565u, 0u}, {"iac6", 566u, 0u},
        {"iac7", 567u, 0u}, {"iac8", 568u, 0u}, {"dberc0", 569u, 0u},
        {"mcsrr", 570u, 2u}, {"mcsr", 572u, 0u}, {"mcar", 573u, 0u},
        {"dsrr", 574u, 2u}, {"ddam", 576u, 0u}, {"dbcr6", 603u, 0u},
        {"sprg8", 604u, 0u}, {"sprg9", 605u, 0u}, {"mas", 624u, 5u},
        {"mas6", 630u, 0u}, {"tlb0cfg", 688u, 0u}, {"tlb1cfg", 689u, 0u},
        {"l1finv1", 959u, 0u}, {"devent", 975u, 0u}, {"hid", 1008u, 2u},
        {"l1csr", 1010u, 2u}, {"mmucsr0", 1012u, 0u}, {"bucsr", 1013u, 0u},
        {"mmucfg", 1015u, 0u}, {"l1finv0", 1016u, 0u}, {"svr", 1023u, 0u},
    };
    static uint16_t number[1024];
    const uint16_t prog[] = {0x4400u};
    const emu_gdb_target_t *const t = ppc_gdb_target();
    emu_run_reason_t why;
    uint32_t retired = 0;
    unsigned rows = 0u;
    unsigned nregs = 0u;
    unsigned exist = 0u;

    if (!load_and_run_vle(prog, 1u, 1u, &why, &retired)) {
        CHECK(false);
        return;
    }
    ppc_cpu_t *const c = ppc_core();

    /* The description's rows, each by its name's place in it. */
    memset(number, 0, sizeof(number));
    for (const char *p = t->target_xml; (p = strstr(p, "<reg name=\"")) != NULL; nregs++) {
        char name[16];
        unsigned len = 0u;

        p += strlen("<reg name=\"");
        while (p[len] != '"' && len < sizeof(name) - 1u) {
            name[len] = p[len];
            len++;
        }
        name[len] = '\0';
        if (nregs < 72u) {
            continue;
        }
        for (unsigned i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
            for (unsigned j = 0u; j <= k[i].count && (j == 0u || j < k[i].count); j++) {
                char want[16];

                snprintf(want, sizeof(want), (k[i].count != 0u) ? "%s%u" : "%s",
                         k[i].name, j);
                if (strcmp(want, name) == 0) {
                    CHECK_EQ(number[nregs], 0u); /* one number a name */
                    number[nregs] = (uint16_t)(k[i].number + j);
                    rows++;
                }
            }
        }
        if (number[nregs] == 0u) {
            printf("  gdb's %s: not a register of the manual's\n", name);
        }
        CHECK(number[nregs] != 0u);
        CHECK_EQ(t->reg_width[nregs], 4u);
    }
    CHECK_EQ(nregs, t->nregs);
    CHECK_EQ(rows, nregs - 72u);

    /* Each has a value of its own, which is read back by its number; a user
     * program's mfspr would be refused, and its MSR is as it was. */
    for (unsigned r = 72u; r < nregs; r++) {
        if (number[r] != PPC_SPR_HID0 && number[r] != PPC_SPR_TCR) {
            (void)ppc_spr_write(c, number[r], 0xA5000000u + number[r] * 0x101u);
        }
    }
    c->tsr = 0x0C000000u;
    c->dbsr = 0x00300000u;
    c->mcsr = 0x00000007u;
    c->tb = 0x1122334455667788ull;
    c->msr |= PPC_MSR_PR;
    for (unsigned r = 72u; r < nregs; r++) {
        const uint32_t msr = c->msr;
        uint32_t v = 0u;

        c->msr &= ~PPC_MSR_PR;
        CHECK_EQ(ppc_spr_read(c, number[r], &v), PPC_EXC_NONE);
        c->msr = msr;
        CHECK_EQ64(t->reg_get(g_core.cpu, r), v);
        CHECK_EQ(c->msr, msr);
    }
    /* None is left out: each number that mfspr knows is there, but for what
     * the core's feature and the SPE's have, and sprg4..7's second numbers. */
    c->msr &= ~PPC_MSR_PR;
    for (uint32_t spr = 0u; spr < 1024u; spr++) {
        uint32_t v = 0u;
        bool there = false;

        if (ppc_spr_read(c, spr, &v) != PPC_EXC_NONE || spr == 1u || spr == 8u ||
            spr == 9u || spr == 512u || (spr >= 260u && spr <= 263u)) {
            continue;
        }
        exist++;
        for (unsigned r = 72u; r < nregs; r++) {
            there = there || number[r] == spr;
        }
        CHECK(there);
    }
    CHECK_EQ(exist, rows);

    /* Written as mtspr does, from a user program too: a plain one, one whose
     * ones clear, one that is only read, and the time base, whose two numbers
     * to write it are others. */
    c->msr |= PPC_MSR_PR;
    for (unsigned r = 72u; r < nregs; r++) {
        switch (number[r]) {
        case 61u:
            t->reg_set(g_core.cpu, r, 0x12345678u);
            CHECK_EQ(c->dear, 0x12345678u);
            break;
        case 336u:
            t->reg_set(g_core.cpu, r, 0x08000000u);
            CHECK_EQ(c->tsr, 0x04000000u);
            break;
        case 287u:
            t->reg_set(g_core.cpu, r, ~c->pvr);
            CHECK_EQ64(t->reg_get(g_core.cpu, r), c->pvr);
            break;
        case 268u:
            t->reg_set(g_core.cpu, r, 0xCAFEF00Du);
            CHECK_EQ64(c->tb, 0x11223344CAFEF00Dull);
            break;
        case 269u:
            t->reg_set(g_core.cpu, r, 0x01020304u);
            CHECK_EQ64(c->tb, 0x01020304CAFEF00Dull);
            break;
        default:
            break;
        }
    }
    CHECK((c->msr & PPC_MSR_PR) != 0u);
}

/*
 * A wait, and an interrupt that is masked or withdrawn again before it is
 * taken (the e200z759n3's 9.1.2). "The core is waiting for a valid unmasked
 * pending interrupt request": one that is gone before it looks, or that the
 * INTC's priority is above, leaves it waiting, at the instruction after the
 * wait, with nothing retired. One that has ended the wait and is gone before
 * it is taken leaves the core running: it "will not return to the waiting
 * state until another wait instruction is executed".
 */
static uint32_t wait_begin(bool jit)
{
    static const uint32_t prog[32] = {
        0x38600001u, /* 00: li   r3,1 */
        0x7C00007Cu, /* 04: wait      */
        0x38800002u, /* 08: li   r4,2 */
        0x48000000u, /* 0C: b    .    */
        [16] = 0x39080001u, /* 40: addi r8,r8,1 */
        [17] = 0x4C000064u, /* 44: rfi */
    };
    emu_run_reason_t why;
    uint32_t retired = 0u;
    ppc_cpu_t *c;

    CHECK(load_and_run(prog, 32u, 0u, &why, &retired));
    c = ppc_core();
    if (g_core.ops->select_backend != NULL) {
        CHECK(g_core.ops->select_backend(g_core.cpu, jit) || jit);
    }
#if EMU_HAVE_JIT
    emu_cpu_status_t st;

    emu_core_status(&g_core, &st);
    CHECK((strstr(st.backend, "jit") != NULL) == jit);
#endif
    c->intc = NULL;
    c->ivpr = EMU_GUEST_RAM_BASE & 0xFFFF0000u;
    c->ivor[PPC_IVOR_EXTERNAL] = (EMU_GUEST_RAM_BASE & 0xFFFFu) + 0x40u;
    c->msr |= PPC_MSR_EE;
    CHECK(emu_core_run(&g_core, 16u, &retired) == EMU_RUN_WFI);
    CHECK_EQ(retired, 2u);
    CHECK_EQ(c->r[3], 1u);
    return EMU_GUEST_RAM_BASE + 8u;
}

/* Still in it: a slice that retires nothing. */
static void still_waits(uint32_t next)
{
    ppc_cpu_t *const c = ppc_core();
    uint32_t retired = 99u;

    CHECK(emu_core_run(&g_core, 16u, &retired) == EMU_RUN_WFI);
    CHECK_EQ(retired, 0u);
    CHECK(c->state == EMU_STATE_WFI);
    CHECK_EQ(c->pc, next);
    CHECK_EQ(c->r[4], 0u);
    CHECK_EQ(c->r[8], 0u);
    CHECK((c->msr & PPC_MSR_EE) != 0u);
}

/* Taken once, before the instruction after the wait, and come back from. */
static void is_taken(uint32_t next, ppc_intc_t *ic)
{
    ppc_cpu_t *const c = ppc_core();
    uint32_t retired = 0u;

    /* The interrupt's own unit and the handler's first instruction. */
    (void)emu_core_run(&g_core, 2u, &retired);
    CHECK_EQ(c->r[8], 1u);
    CHECK_EQ(c->srr0, next);
    CHECK_EQ(c->r[4], 0u);
    if (ic != NULL) { /* as a handler does: 32.4.3.1.2 */
        uint32_t vec = 0u;

        CHECK(ppc_intc_ops.read(ic, PPC_INTC_IACKR, 4u, &vec) == EMU_FAULT_NONE);
        CHECK_EQ(vec, 3u << 2);
        CHECK(ppc_intc_ops.write(ic, PPC_INTC_SSCIR0_3 + 3u, 1u,
                                 PPC_INTC_SSCIR_CLR) == EMU_FAULT_NONE);
        CHECK(ppc_intc_ops.write(ic, PPC_INTC_EOIR, 4u, 0u) == EMU_FAULT_NONE);
    }
    (void)emu_core_run(&g_core, 16u, &retired);
    CHECK_EQ(c->r[8], 1u);
    CHECK_EQ(c->r[4], 2u);
    CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 0xCu);
}

static void test_wait_masked_again(void)
{
    static ppc_intc_t ic;

    for (unsigned jit = 0u; jit < 2u; jit++) {
        uint32_t next = wait_begin(jit != 0u);
        ppc_cpu_t *c = ppc_core();
        uint32_t retired = 0u;

        /* gone before the core looks, then there to stay */
        ppc_cpu_set_ext(c, true);
        ppc_cpu_set_ext(c, false);
        still_waits(next);
        ppc_cpu_set_ext(c, true);
        is_taken(next, NULL);

        /* the wait ended, and the request gone before it was taken */
        next = wait_begin(jit != 0u);
        c = ppc_core();
        ppc_cpu_set_ext(c, true);
        CHECK(ppc_cpu_wake(c));
        ppc_cpu_set_ext(c, false);
        CHECK(emu_core_run(&g_core, 4u, &retired) == EMU_RUN_BUDGET);
        CHECK(retired >= 4u);
        CHECK_EQ(c->r[4], 2u);
        CHECK_EQ(c->r[8], 0u);
        CHECK_EQ(c->srr0, 0u);
        CHECK(c->state == EMU_STATE_RUNNING);

        /* by the INTC's priority: a request of 5 under a current 7 */
        next = wait_begin(jit != 0u);
        c = ppc_core();
        ppc_intc_reset(&ic);
        ic.core = c;
        c->intc = &ic;
        CHECK(ppc_intc_ops.write(&ic, PPC_INTC_PSR0 + 3u, 1u, 5u) == EMU_FAULT_NONE);
        CHECK(ppc_intc_ops.write(&ic, PPC_INTC_CPR, 4u, 0u) == EMU_FAULT_NONE);
        CHECK(ppc_intc_ops.write(&ic, PPC_INTC_SSCIR0_3 + 3u, 1u,
                                 PPC_INTC_SSCIR_SET) == EMU_FAULT_NONE);
        CHECK(ic.req);
        CHECK(ppc_intc_ops.write(&ic, PPC_INTC_CPR, 4u, 7u) == EMU_FAULT_NONE);
        CHECK(!ic.req);
        still_waits(next);
        CHECK(ppc_intc_ops.write(&ic, PPC_INTC_CPR, 4u, 0u) == EMU_FAULT_NONE);
        is_taken(next, &ic);
        c->intc = NULL;
    }
    if (g_core.ops->select_backend != NULL) {
        (void)g_core.ops->select_backend(g_core.cpu, false);
    }
}

/*
 * ppc_decode clears the whole record before filling it, and the
 * interpreter depends on it: the decode cache decodes over the entry's
 * previous instruction, so a byte left behind is a field the last
 * instruction set. The clear is word stores rather than memset
 * (ppc_decode.c), so each word is decoded into a record full of 0xFF
 * and into one full of zeros, and the two must come out the same. The
 * illegal word is the one that matters: it sets almost nothing.
 */
static void test_decode_clears_everything(void)
{
    static const struct {
        uint32_t insn;
        unsigned len;
        bool vle;
    } k[] = {
        {0x00000000u, 4u, false}, /* illegal: id, sem and len only */
        {0x7C642A14u, 4u, false}, /* add r3,r4,r5 */
        {0x106422C0u, 4u, false}, /* efsadd r3,r4,r5 */
        {0x01430000u, 2u, true}, /* se_mr r3,r4 */
    };

    for (unsigned i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        ppc_insn_t dirty;
        ppc_insn_t clean;

        memset(&dirty, 0xFF, sizeof(dirty));
        memset(&clean, 0, sizeof(clean));
        ppc_decode(k[i].insn, k[i].len, k[i].vle, &dirty);
        ppc_decode(k[i].insn, k[i].len, k[i].vle, &clean);
        CHECK(memcmp(&dirty, &clean, sizeof(dirty)) == 0);
    }
}

/* ------------------------------------------------------------------ */
/* SPE                                                                 */
/* ------------------------------------------------------------------ */

/*
 * The SPE's interrupts and refusals: what tests/ppc-check/spe.py cannot
 * ask, since its cases stop at the first interrupt. The arithmetic is
 * spe.py's -- every instruction against a model written from the pages'
 * RTL, in four builds.
 *
 * Each program starts with a nop, run alone, so the state a case needs
 * is set before the next word runs; the handler address is one no case
 * reaches, and each run stops at the instruction that raised.
 */
#define SPE_HANDLER 0xF00u

static ppc_cpu_t *spe_start(const uint32_t *prog, unsigned n, bool spe)
{
    emu_run_reason_t why;
    uint32_t retired = 0;
    ppc_cpu_t *c;

    if (!load_and_run(prog, n, 1u, &why, &retired)) {
        CHECK(false);
        return NULL;
    }
    c = ppc_core();
    c->msr = spe ? (c->msr | PPC_MSR_SPE) : (c->msr & ~PPC_MSR_SPE);
    c->ivpr = EMU_GUEST_RAM_BASE & 0xFFFF0000u;
    c->ivor[PPC_IVOR_ALIGNMENT] = (EMU_GUEST_RAM_BASE & 0xFFFFu) + SPE_HANDLER;
    c->ivor[PPC_IVOR_DATA_STORAGE] = (EMU_GUEST_RAM_BASE & 0xFFFFu) + SPE_HANDLER;
    c->ivor[PPC_IVOR_PROGRAM] = (EMU_GUEST_RAM_BASE & 0xFFFFu) + SPE_HANDLER;
    c->ivor[PPC_IVOR_SPE_UNAVAIL] = (EMU_GUEST_RAM_BASE & 0xFFFFu) + SPE_HANDLER;
    c->ivor[PPC_IVOR_FP_DATA] = (EMU_GUEST_RAM_BASE & 0xFFFFu) + SPE_HANDLER;
    c->ivor[PPC_IVOR_FP_ROUND] = (EMU_GUEST_RAM_BASE & 0xFFFFu) + SPE_HANDLER;
    c->esr = 0u;
    c->dear = 0u;
    return c;
}

static void spe_step(ppc_cpu_t *c, uint32_t at)
{
    uint32_t retired = 0;

    c->pc = EMU_GUEST_RAM_BASE + at;
    (void)emu_core_run(&g_core, 1u, &retired);
}

/* Where the run went: the handler, with SRR0 at the instruction. */
static bool spe_trapped(const ppc_cpu_t *c, uint32_t at)
{
    return c->pc == EMU_GUEST_RAM_BASE + SPE_HANDLER && c->srr0 == EMU_GUEST_RAM_BASE + at;
}

/*
 * MSR[SPE] clear: SPE-unavailable, ESR[SPE], the instruction suppressed
 * -- for everything but brinc, which runs (6.2.4). brinc's answers are
 * worked by hand on a three-bit index: 3 (011) reversed is 6, plus one
 * 7, reversed 7; 1 goes to 5; 7 carries out of the mask to 0. rA's bits
 * above the mask stay, and the upper half is not written.
 */
static void test_spe_unavailable(void)
{
    static const uint32_t prog[] = {
        0x60000000u, /* nop                */
        0x10642A00u, /* evaddw r3,r4,r5    */
        0x10C7420Fu, /* brinc  r6,r7,r8    */
    };
    static const struct {
        uint32_t a, want;
    } k[] = {
        {0x12340003u, 0x12340007u},
        {0x12340001u, 0x12340005u},
        {0x12340007u, 0x12340000u},
    };
    ppc_cpu_t *c = spe_start(prog, 3u, false);

    if (c == NULL) {
        return;
    }
    c->gprh[3] = 0x11111111u;
    c->r[3] = 0x22222222u;
    c->gprh[4] = 1u;
    c->r[4] = 2u;
    c->gprh[5] = 3u;
    c->r[5] = 4u;
    spe_step(c, 4u);
    CHECK(spe_trapped(c, 4u));
    CHECK_EQ(c->esr, PPC_ESR_SPE);
    CHECK_EQ(c->gprh[3], 0x11111111u); /* suppressed */
    CHECK_EQ(c->r[3], 0x22222222u);

    for (unsigned i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        c->msr &= ~PPC_MSR_SPE;
        c->gprh[6] = 0xA5A5A5A5u;
        c->r[7] = k[i].a;
        c->r[8] = 7u; /* eight byte-sized samples */
        spe_step(c, 8u);
        CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 12u); /* it ran */
        CHECK_EQ(c->r[6], k[i].want);
        CHECK_EQ(c->gprh[6], 0xA5A5A5A5u);
    }
}

/*
 * Not properly aligned is an alignment interrupt (7.7.6) with ESR[SPE],
 * [ST] for a store, and DEAR at the address; aligned to less than the
 * access is not aligned. A word access at 4 mod 8 is.
 */
static void test_spe_alignment(void)
{
    static const uint32_t prog[] = {
        0x60000000u, /* nop                   */
        0x10640301u, /* evldd   r3,0(r4)      */
        0x10640321u, /* evstdd  r3,0(r4)      */
        0x10640311u, /* evlwhe  r3,0(r4)      */
        0x10640309u, /* evlhhesplat r3,0(r4)  */
        0x10640319u, /* evlwwsplat r3,0(r4)   */
    };
    static const struct {
        uint32_t at, off;
        bool trap, store;
    } k[] = {
        /* The e200z760n3 (6.2.10.2) refuses only the doubleword forms, and
         * those only off a word's boundary. */
        {4u, 0x804u, !PPC_SPE2, false},  /* evldd at 4 mod 8  */
        {4u, 0x802u, true, false},       /* evldd at 2 mod 4  */
        {4u, 0x801u, true, false},       /* evldd odd         */
        {8u, 0x804u, !PPC_SPE2, true},   /* evstdd at 4 mod 8 */
        {8u, 0x802u, true, true},        /* evstdd at 2 mod 4 */
        {8u, 0x800u, false, true},       /* evstdd aligned    */
        {12u, 0x802u, !PPC_SPE2, false}, /* evlwhe at 2 mod 4 */
        {16u, 0x801u, !PPC_SPE2, false}, /* evlhhesplat odd   */
        {16u, 0x802u, false, false},
        {20u, 0x804u, false, false}, /* evlwwsplat at 4 mod 8 */
    };
    ppc_cpu_t *c = spe_start(prog, 6u, true);

    if (c == NULL) {
        return;
    }
    for (unsigned i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        c->msr |= PPC_MSR_SPE;
        c->esr = 0u;
        c->dear = 0u;
        c->r[4] = EMU_GUEST_RAM_BASE + k[i].off;
        c->gprh[3] = 0xCAFEF00Du;
        c->r[3] = 0x12345678u;
        spe_step(c, k[i].at);
        if (k[i].trap) {
            CHECK(spe_trapped(c, k[i].at));
            CHECK_EQ(c->esr, PPC_ESR_SPE | (k[i].store ? PPC_ESR_ST : 0u));
            CHECK_EQ(c->dear, EMU_GUEST_RAM_BASE + k[i].off);
            CHECK_EQ(c->gprh[3], 0xCAFEF00Du);
        } else {
            CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + k[i].at + 4u);
            CHECK_EQ(c->esr, 0u);
        }
    }
}

/*
 * A doubleword whose second word the bus refuses: a region of twelve
 * bytes, so an aligned doubleword at its eighth byte is half outside.
 * The store is refused before its first word lands -- 7.7.3 suppresses
 * the instruction -- with DEAR at the word refused; the load leaves rD
 * as it was. evstdw is the same shape with two word elements.
 */
static uint8_t g_spe_tail[12];

static void test_spe_refused_doubleword(void)
{
    static const uint32_t prog[] = {
        0x60000000u, /* nop               */
        0x10640321u, /* evstdd r3,0(r4)   */
        0x10640323u, /* evstdw r3,0(r4)   */
        0x10A40303u, /* evldw  r5,0(r4)   */
    };
    const uint32_t tail = EMU_GUEST_RAM_BASE + 0x2000u;
    ppc_cpu_t *c = spe_start(prog, 4u, true);

    if (c == NULL) {
        return;
    }
    memset(g_spe_tail, 0x5A, sizeof(g_spe_tail));
    CHECK(emu_bus_add_ram(&g_bus, "tail", tail, g_spe_tail, sizeof(g_spe_tail)));
    for (uint32_t at = 4u; at <= 8u; at += 4u) {
        c->msr |= PPC_MSR_SPE;
        c->esr = 0u;
        c->r[4] = tail + 8u;
        c->gprh[3] = 0x01020304u;
        c->r[3] = 0x05060708u;
        spe_step(c, at);
        CHECK(spe_trapped(c, at));
        CHECK_EQ(c->esr, PPC_ESR_SPE | PPC_ESR_ST);
        CHECK_EQ(c->dear, tail + 12u);
        CHECK_EQ(g_spe_tail[8], 0x5Au); /* the first word never landed */
        CHECK_EQ(g_spe_tail[11], 0x5Au);
    }
    /* Whole, it lands -- the same instruction a doubleword lower. The
     * interrupts above cleared MSR[SPE] on entry. */
    c->msr |= PPC_MSR_SPE;
    c->r[4] = tail;
    spe_step(c, 4u);
    CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 8u);
    CHECK_EQ(g_spe_tail[0], 0x01u);
    CHECK_EQ(g_spe_tail[7], 0x08u);

    c->msr |= PPC_MSR_SPE;
    c->esr = 0u;
    c->r[4] = tail + 8u;
    c->gprh[5] = 0x77777777u;
    c->r[5] = 0x88888888u;
    spe_step(c, 12u);
    CHECK(spe_trapped(c, 12u));
    CHECK_EQ(c->esr, PPC_ESR_SPE);
    CHECK_EQ(c->gprh[5], 0x77777777u);
    CHECK_EQ(c->r[5], 0x88888888u);
}

/*
 * A non-zero field the diagram makes zero is an illegal instruction
 * (3.16.4): evabs with rB = 1 is a program interrupt, ESR[PIL], with
 * MSR[SPE] set -- and SPE-unavailable with it clear, as every SPE
 * opcode is.
 */
static void test_spe_reserved_field(void)
{
    static const uint32_t prog[] = {
        0x60000000u, /* nop                              */
        0x10640A08u, /* evabs r3,r4 with rB = 1: reserved */
        0x10640208u, /* evabs r3,r4                       */
    };
    ppc_insn_t d;
    ppc_cpu_t *c = spe_start(prog, 3u, true);

    if (c == NULL) {
        return;
    }
    ppc_decode(prog[2], 4u, false, &d);
    CHECK_EQ(d.id, PPC_M_EVABS);
    ppc_decode(prog[1], 4u, false, &d);
    CHECK_EQ(d.id, PPC_M_SPE);

    spe_step(c, 4u);
    CHECK(spe_trapped(c, 4u));
    CHECK_EQ(c->esr, PPC_ESR_PIL);
    c->msr &= ~PPC_MSR_SPE;
    c->esr = 0u;
    spe_step(c, 4u);
    CHECK(spe_trapped(c, 4u));
    CHECK_EQ(c->esr, PPC_ESR_SPE);
}

#if PPC_SPE2
/* ------------------------------------------------------------------ */
/* SPE 2.1                                                             */
/* ------------------------------------------------------------------ */

/*
 * What each instruction answers is tests/ppc-check/spe2.py's, from the
 * manual's own pseudo-code, and which word is which is spe2enc.py's.
 * Here is what neither can ask: that the table is whole, and what is
 * refused, with nothing of it done.
 */

/* rD = 3 and rA = 4: every row is some word's, and no word is past them. */
static void test_spe2_rows(void)
{
    static bool seen[1024];
    uint32_t words = 0u;

    memset(seen, 0, sizeof(seen));
    for (uint32_t low = 0u; low < 0x10000u; low++) {
        const uint32_t w = 0x10600000u | (4u << 16) | low;
        /* The doubleword compares have 01 under their CR field. */
        const int32_t row = ppc_spe2_find(w);
        const int32_t cr = ppc_spe2_find(0x10A00000u | (4u << 16) | low);
        const int32_t mar = ppc_spe2_find(0x10600000u | low);

        CHECK(row >= PPC_SPE2_RESERVED && row < (int32_t)ppc_spe2_rows());
        if (row >= 0) {
            seen[row] = true;
            words++;
        }
        if (cr >= 0) {
            seen[cr] = true;
        }
        if (mar >= 0) {
            seen[mar] = true;
        }
    }
    CHECK(words > 20000u);
    CHECK_EQ(ppc_spe2_rows(), 792u);
    for (uint32_t i = 0u; i < ppc_spe2_rows(); i++) {
        CHECK(seen[i]);
    }
    /* crfD's two low bits, evmar's rA and its rB. */
    CHECK(ppc_spe2_find(0x10A42A34u) >= 0); /* evcmpeqd cr1,r4,r5 */
    CHECK_EQ(ppc_spe2_find(0x10842A34u), PPC_SPE2_RESERVED);
    CHECK_EQ(ppc_spe2_find(0x10C42A34u), PPC_SPE2_RESERVED);
    CHECK(ppc_spe2_find(0x10600CC4u) >= 0); /* evmar r3 */
    CHECK_EQ(ppc_spe2_find(0x10640CC4u), PPC_SPE2_RESERVED);
    CHECK_EQ(ppc_spe2_find(0x10601CC4u), PPC_SPE2_RESERVED);
    CHECK_EQ(ppc_spe2_find(0x10642A17u), -1); /* evor: SPE 1.1's */
}

#define TWO_VA (EMU_GUEST_RAM_BASE + 0x4000u)
#define TWO_PA (EMU_GUEST_RAM_BASE + 0x8000u)
static uint8_t g_two[0x2000];

/* r3 = 0x01020304_05060708, r4 = the control word and the address. */
static void spe2_set(ppc_cpu_t *c, uint32_t ctl, uint32_t ea, uint32_t rb)
{
    c->msr |= PPC_MSR_SPE;
    c->esr = 0u;
    c->dear = 0x11111111u;
    c->gprh[3] = 0x01020304u;
    c->r[3] = 0x05060708u;
    c->gprh[4] = ctl;
    c->r[4] = ea;
    c->gprh[5] = 0x22222222u;
    c->r[5] = rb;
}

/* Refused: the interrupt, and none of the instruction. */
static void spe2_refused(const ppc_cpu_t *c, uint32_t at, uint32_t esr, uint32_t dear,
                         uint32_t ea)
{
    CHECK(spe_trapped(c, at));
    CHECK_EQ(c->esr, esr);
    CHECK_EQ(c->dear, dear);
    CHECK_EQ(c->gprh[3], 0x01020304u);
    CHECK_EQ(c->r[3], 0x05060708u);
    CHECK_EQ(c->r[4], ea);
    for (unsigned i = 0u; i < sizeof(g_two); i++) {
        if (g_two[i] != (uint8_t)(i ^ (i >> 5))) {
            CHECK_EQ(i, sizeof(g_two)); /* something was stored */
            break;
        }
    }
}

static void two_fill(void)
{
    for (unsigned i = 0u; i < sizeof(g_two); i++) {
        g_two[i] = (uint8_t)(i ^ (i >> 5));
    }
}

static uint32_t two_word(uint32_t i)
{
    return ((uint32_t)g_two[i] << 24) | ((uint32_t)g_two[i + 1u] << 16) |
           ((uint32_t)g_two[i + 2u] << 8) | g_two[i + 3u];
}

static void test_spe2_refusals(void)
{
    static const uint32_t prog[] = {
        0x60000000u, /* nop                              */
        0x10642B40u, /*  4: evlddmx   r3,r4,r5           */
        0x10642B60u, /*  8: evstddmx  r3,r4,r5           */
        0x10642B46u, /* 12: evldbmx   r3,r4,r5           */
        0x10642B72u, /* 16: evstwbemx r3,r4,r5           */
        0x10640B41u, /* 20: evlddu    r3,8(r4)           */
        0x10640B61u, /* 24: evstddu   r3,8(r4)           */
        0x10640341u, /* 28: evlddu    r3,0(r4): illegal  */
        0x10600B41u, /* 32: evlddu    r3,8(0): illegal   */
        0x10602B40u, /* 36: evlddmx   r3,0,r5: illegal   */
        0x10602B60u, /* 40: evstddmx  r3,0,r5: illegal   */
        0x10840B41u, /* 44: evlddu    r4,8(r4)           */
    };
    ppc_cpu_t *c = spe_start(prog, sizeof(prog) / 4u, true);

    if (c == NULL) {
        return;
    }
    two_fill();
    CHECK(emu_bus_add_ram(&g_bus, "two", TWO_PA, g_two, sizeof(g_two)));

    /* The sixteen modes: linear, circular and bit-reversed, and the
     * thirteen that are reserved. */
    for (uint32_t mode = 0u; mode < 16u; mode++) {
        const bool good = mode == 0u || mode == 8u || mode == 10u;

        for (uint32_t at = 4u; at <= 16u; at += 4u) {
            const uint32_t ctl = (mode << 28) | 0x0008003Fu;
            const uint32_t before = two_word(0x40u);

            spe2_set(c, ctl, 0x10u, TWO_PA + 0x40u);
            if (mode == 0u) {
                c->r[4] = 0u; /* rA + rB is the next, and rB the address */
            }
            const uint32_t ea = c->r[4];

            spe_step(c, at);
            if (!good) {
                spe2_refused(c, at, PPC_ESR_PUO, 0x11111111u, ea);
                continue;
            }
            CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + at + 4u);
            CHECK_EQ(c->esr, 0u);
            /* Linear leaves the sum; a circular 0x10 goes on by 8; and
             * bit-reversed under 0x3F, 0x10 is followed by 0x30. */
            CHECK_EQ(c->r[4], (mode == 0u)   ? TWO_PA + 0x40u
                              : (mode == 8u) ? 0x18u
                                             : 0x30u);
            CHECK_EQ(c->gprh[4], ctl);
            if (at == 4u || at == 12u) {
                CHECK_EQ(c->gprh[3], (mode == 0u) ? before : two_word(0x50u));
            }
            two_fill();
        }
    }

    /* A circular buffer off a doubleword, or not a number of them. */
    for (uint32_t off = 1u; off < 8u; off++) {
        for (uint32_t at = 4u; at <= 16u; at += 4u) {
            const uint32_t st = (at == 8u || at == 16u) ? PPC_ESR_ST : 0u;

            spe2_set(c, 0x8008003Fu, 0x10u - off, TWO_PA + 0x40u + off);
            spe_step(c, at);
            spe2_refused(c, at, PPC_ESR_SPE | st, TWO_PA + 0x50u, 0x10u - off);
            spe2_set(c, 0x80080000u | (0x3Fu - off), 0x10u, TWO_PA + 0x40u);
            spe_step(c, at);
            spe2_refused(c, at, PPC_ESR_SPE | st, TWO_PA + 0x50u, 0x10u);
        }
    }

    /* Off a word's boundary: a doubleword's, and rA is not moved. */
    for (uint32_t off = 1u; off < 8u; off++) {
        for (uint32_t at = 20u; at <= 24u; at += 4u) {
            spe2_set(c, 0u, TWO_PA + 0x40u + off, 0u);
            spe_step(c, at);
            if (off == 4u) {
                CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + at + 4u);
                CHECK_EQ(c->r[4], TWO_PA + 0x4Cu);
                CHECK_EQ(c->gprh[3], (at == 20u) ? two_word(0x4Cu) : 0x01020304u);
                CHECK_EQ(two_word(0x4Cu), c->gprh[3]);
                CHECK_EQ(two_word(0x50u), c->r[3]);
                two_fill();
            } else {
                spe2_refused(c, at, PPC_ESR_SPE | ((at == 24u) ? PPC_ESR_ST : 0u),
                             TWO_PA + 0x48u + off, TWO_PA + 0x40u + off);
            }
        }
    }

    /* The bus says no: at the word it refuses, and rA is not moved. */
    spe2_set(c, 0u, TWO_PA + sizeof(g_two) - 12u, 0u);
    spe_step(c, 20u);
    spe2_refused(c, 20u, PPC_ESR_SPE, TWO_PA + sizeof(g_two),
                 TWO_PA + sizeof(g_two) - 12u);
    spe2_set(c, 0u, TWO_PA + sizeof(g_two) - 12u, 0u);
    spe_step(c, 24u);
    spe2_refused(c, 24u, PPC_ESR_SPE | PPC_ESR_ST, TWO_PA + sizeof(g_two),
                 TWO_PA + sizeof(g_two) - 12u);

    /* The illegal forms: PIL, and SPE-unavailable where the SPE is off. */
    for (uint32_t at = 28u; at <= 40u; at += 4u) {
        spe2_set(c, 0u, TWO_PA + 0x40u, 8u);
        spe_step(c, at);
        spe2_refused(c, at, PPC_ESR_PIL, 0x11111111u, TWO_PA + 0x40u);
    }
    for (uint32_t at = 4u; at <= 40u; at += 4u) {
        spe2_set(c, 0u, TWO_PA + 0x40u, 8u);
        c->msr &= ~PPC_MSR_SPE;
        spe_step(c, at);
        spe2_refused(c, at, PPC_ESR_SPE, 0x11111111u, TWO_PA + 0x40u);
        CHECK_EQ(c->ivor[PPC_IVOR_SPE_UNAVAIL] & 0xFFFFu, c->pc & 0xFFFFu);
    }

    /* rD is rA: the address is what is left in the lower word. */
    spe2_set(c, 0u, TWO_PA + 0x40u, 0u);
    spe_step(c, 44u);
    CHECK_EQ(c->gprh[4], two_word(0x48u));
    CHECK_EQ(c->r[4], TWO_PA + 0x48u);
}

/*
 * An access may be off its size, so it may be in two pages: here one after
 * the other in the program's space and the other way round in memory. A
 * store that the second refuses has not stored in the first.
 */
static void test_spe2_two_pages(void)
{
    static const uint32_t prog[] = {
        0x60000000u, /* nop                      */
        0x10640301u, /*  4: evldd   r3,0(r4)     */
        0x10640321u, /*  8: evstdd  r3,0(r4)     */
        0x10640315u, /* 12: evlwhou r3,0(r4)     */
        0x10640331u, /* 16: evstwhe r3,0(r4)     */
        0x10640B41u, /* 20: evlddu  r3,8(r4)     */
        0x10640B61u, /* 24: evstddu r3,8(r4)     */
    };
    static const struct {
        uint32_t va, pa, perms;
    } k_page[] = {
        {EMU_GUEST_RAM_BASE, EMU_GUEST_RAM_BASE, PPC_MAS3_PERMS},
        {TWO_VA, TWO_PA + 0x1000u, PPC_MAS3_PERMS},
        {TWO_VA + 0x1000u, TWO_PA, PPC_MAS3_PERMS},
        {TWO_VA + 0x2000u, TWO_PA + 0x1000u, PPC_MAS3_SR | PPC_MAS3_UR},
    };
    const uint32_t end = TWO_VA + 0x1000u;
    ppc_cpu_t *c = spe_start(prog, sizeof(prog) / 4u, true);

    if (c == NULL) {
        return;
    }
    two_fill();
    CHECK(emu_bus_add_ram(&g_bus, "two", TWO_PA, g_two, sizeof(g_two)));
    for (unsigned i = 0u; i < 4u; i++) {
        c->mas0 = PPC_MAS0_TLBSEL1 | ((i + 1u) << PPC_MAS0_ESEL_SHIFT);
        c->mas1 = PPC_MAS1_V | (2u << PPC_MAS1_TSIZE_SHIFT); /* 4 KB */
        c->mas2 = k_page[i].va;
        c->mas3 = k_page[i].pa | k_page[i].perms;
        ppc_tlbwe(c);
    }
    c->mas0 = PPC_MAS0_TLBSEL1; /* and entry 0, which is everything */
    c->mas1 = 0u;
    ppc_tlbwe(c);
    CHECK(c->mmu_on);

    spe2_set(c, 0u, end - 4u, 0u);
    spe_step(c, 4u);
    CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 8u);
    CHECK_EQ(c->gprh[3], two_word(0x1FFCu));
    CHECK_EQ(c->r[3], two_word(0u));

    /* A halfword of two bytes, and they are in two pages. */
    spe2_set(c, 0u, end - 1u, 0u);
    spe_step(c, 12u);
    CHECK_EQ(c->gprh[3], ((uint32_t)g_two[0x1FFFu] << 8) | g_two[0u]);
    CHECK_EQ(c->r[3], ((uint32_t)g_two[1u] << 8) | g_two[2u]);

    spe2_set(c, 0u, end - 4u, 0u);
    spe_step(c, 8u);
    CHECK_EQ(two_word(0x1FFCu), 0x01020304u);
    CHECK_EQ(two_word(0u), 0x05060708u);
    two_fill();
    spe2_set(c, 0u, end - 1u, 0u);
    spe_step(c, 16u);
    CHECK_EQ(g_two[0x1FFFu], 0x01u);
    CHECK_EQ(g_two[0u], 0x02u);
    CHECK_EQ(g_two[1u], 0x05u);
    CHECK_EQ(g_two[2u], 0x06u);
    CHECK_EQ(g_two[3u], (uint8_t)3u);
    two_fill();

    /* The third page may be read and not written, the fourth is none. */
    spe2_set(c, 0u, end + 0x1000u - 12u, 0u);
    spe_step(c, 24u);
    spe2_refused(c, 24u, PPC_ESR_SPE | PPC_ESR_ST, end + 0x1000u, end + 0x1000u - 12u);
    CHECK_EQ(c->pc & 0xFFFFu, c->ivor[PPC_IVOR_DATA_STORAGE] & 0xFFFFu);
    spe2_set(c, 0u, end + 0x2000u - 12u, 0u);
    c->ivor[PPC_IVOR_DTLB_ERROR] = c->ivor[PPC_IVOR_DATA_STORAGE];
    spe_step(c, 20u);
    spe2_refused(c, 20u, PPC_ESR_SPE, end + 0x2000u, end + 0x2000u - 12u);
    /* And from its first word on: refused where the page is asked for its
     * byte order, before anything is read. */
    spe2_set(c, 0u, end + 0x2000u - 8u, 0u);
    c->ivor[PPC_IVOR_DTLB_ERROR] = c->ivor[PPC_IVOR_DATA_STORAGE];
    spe_step(c, 20u);
    spe2_refused(c, 20u, PPC_ESR_SPE, end + 0x2000u, end + 0x2000u - 8u);
}
#endif /* PPC_SPE2 */

/*
 * The EFPU's vector half and its interrupts, with answers worked by hand
 * (efpu.py holds the arithmetic over 12,700 vectors). Unavailable with
 * MSR[SPE] clear (5.2.3). An enabled invalid in one element suppresses
 * both, its status in that element's bits only: +Inf + 1.0 in the high
 * element is FINVH, the low 1.0 + 1.0 sets nothing. An enabled inexact
 * in one element writes both truncated and names the next instruction:
 * 4.0 / 2.0 is exact, 1.0 / 3.0 is 0x2AAAAA with guard and sticky set,
 * 0x3EAAAAAA truncated -- FG and FX, the low element's, and not FGH.
 */
static void test_evfs_interrupts(void)
{
    static const uint32_t prog[] = {
        0x60000000u, /* nop              */
        0x10642A80u, /* evfsadd r3,r4,r5 */
        0x10642A89u, /* evfsdiv r3,r4,r5 */
    };
    ppc_cpu_t *c = spe_start(prog, 3u, false);

    if (c == NULL) {
        return;
    }
    c->gprh[3] = 0x11111111u;
    c->r[3] = 0x22222222u;
    spe_step(c, 4u);
    CHECK(spe_trapped(c, 4u));
    CHECK_EQ(c->esr, PPC_ESR_SPE);

    c->msr |= PPC_MSR_SPE;
    c->esr = 0u;
    c->spefscr = PPC_SPEFSCR_FINVE;
    c->gprh[4] = 0x7F800000u; /* +Inf */
    c->r[4] = 0x3F800000u;
    c->gprh[5] = 0x3F800000u;
    c->r[5] = 0x3F800000u;
    spe_step(c, 4u);
    CHECK(spe_trapped(c, 4u)); /* the data interrupt names this one */
    CHECK_EQ(c->esr, PPC_ESR_SPE);
    CHECK_EQ(c->spefscr,
             PPC_SPEFSCR_FINVE | PPC_SPEFSCR_FINVH | PPC_SPEFSCR_FINVS);
    CHECK_EQ(c->gprh[3], 0x11111111u); /* neither element written */
    CHECK_EQ(c->r[3], 0x22222222u);

    c->msr |= PPC_MSR_SPE;
    c->esr = 0u;
    c->spefscr = PPC_SPEFSCR_FINXE; /* round to nearest */
    c->gprh[4] = 0x40800000u; /* 4.0 */
    c->r[4] = 0x3F800000u;    /* 1.0 */
    c->gprh[5] = 0x40000000u; /* 2.0 */
    c->r[5] = 0x40400000u;    /* 3.0 */
    spe_step(c, 8u);
    CHECK(spe_trapped(c, 12u)); /* the round interrupt names the next */
    CHECK_EQ(c->esr, PPC_ESR_SPE);
    CHECK_EQ(c->gprh[3], 0x40000000u);
    CHECK_EQ(c->r[3], 0x3EAAAAAAu);
    CHECK_EQ(c->spefscr, PPC_SPEFSCR_FINXE | PPC_SPEFSCR_FG | PPC_SPEFSCR_FX |
                             PPC_SPEFSCR_FINXS);
}

void test_ppc(void)
{
    test_evfs_interrupts();
    test_spe_unavailable();
    test_spe_alignment();
    test_spe_refused_doubleword();
    test_spe_reserved_field();
#if PPC_SPE2
    test_spe2_rows();
    test_spe2_refusals();
    test_spe2_two_pages();
#endif
    test_gdb_spefscr();
    test_gdb_sprs();
    test_wait_masked_again();
    test_decode_clears_everything();
    test_vle_length();
    test_alu();
    test_load_store_byte_order();
    test_condition_register();
    test_spr_number_is_swapped();
    test_branch();
    test_unimplemented_reports();
    test_se_alu();
    test_se_memory_and_branch();
    test_se_sd4_is_scaled();
    test_e_forms();
    test_e_sci8_and_lha();
    test_e_i16_and_rotate();
    test_decrementer_transition();
    test_decrementer_autoreload();
    test_timer_interrupt_gating();
    test_decrementer_interrupt_taken();
}
