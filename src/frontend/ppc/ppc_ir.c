/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ppc_ir.c - e200z7 to IR.
 *
 * The frontend half of frontend -> IR -> optimisation -> backend. It
 * knows the guest and nothing about any host, and it works from the
 * same ppc_decode() the interpreter does, so both of the core's
 * encodings arrive here already reduced to one semantic form: there is
 * no VLE in this file and no Book E either.
 *
 * Three outcomes per instruction, counted (ppc_ir_get_stats):
 *
 *   lowered    to IR.
 *   helper     the interpreter's own ppc_exec, called from inside the
 *              block. The block stays whole, which this project has
 *              measured to matter more than how well one instruction is
 *              translated.
 *   declined   the block ends before it and the interpreter runs it
 *              from the dispatcher. Deliberate, and a short list:
 *              whatever changes MSR, takes an interrupt on purpose,
 *              reads a timer, or tells the translator its code moved.
 *              That makes the interpreter the single place those happen,
 *              and it is why a block needs no generation and no
 *              privilege in its context -- see ppc_cpu.h.
 *
 * The condition register and XER
 * ------------------------------
 * CR is one guest word and XER another, and an instruction that writes
 * a CR field or XER[CA] says so in IR: three compares, shifts and an
 * insert. Nothing is lazy. The shared passes forward a field from the
 * compare that wrote it to the branch that tests it, and the ARMv7-M
 * frontend measured the lazy alternative at under 4% -- after building
 * it. If a profile says otherwise it can be done here too, afterwards.
 *
 * Memory, and byte order
 * ----------------------
 * This is the tree's big-endian guest, and the window a backend may
 * access directly (emu_ir_fastmem_t) is bytes on a little-endian host.
 * So an IR LOAD here means *the bytes as the host reads them*, and the
 * translator follows every one with a byte swap -- except lwbrx and its
 * relatives, whose whole meaning is that there is none. The two
 * functions a backend calls outside the window keep the same contract:
 * they swap what the bus gave them, so that the IR's swap undoes it.
 * One rule, on both paths, and a device register read through the bus
 * comes out as the value the device holds.
 */

#include "ppc/ppc_ir.h"

#include "ppc/ppc_cpu.h"
#include "ppc/ppc_decode.h"
#include "ppc/ppc_fpu.h"
#include "ppc/ppc_spe2.h"

#include "emu/emu_ir.h"
#include "emu/emu_jit.h"

#include <stddef.h>
#include <string.h>

#if EMU_HAVE_JIT

/*
 * Guest instructions per block. Interrupts and the decrementer are
 * delivered between blocks, so this is an interrupt-latency bound as
 * much as a size one.
 *
 * **Shorter on a microcontroller, and that was measured rather than
 * argued.** There the code cache is smaller than a guest's translated
 * working set, so blocks are evicted and built again, and a long block
 * is the expensive one to lose: it is more work to translate, and it is
 * the one that overruns the buffer's reserve and has to be translated
 * twice. Nucleo-F746ZG, host cycles per guest instruction:
 *
 *                      cap 64    cap 32    cap 16    cap 8
 *   32 KB  crypto      1567.1     721.7     716.5      --
 *          CoreMark     393.4     388.3     335.1     341.2
 *   96 KB  crypto        33.2       --       35.4      --
 *          CoreMark     167.9       --      125.8      --
 *
 * Sixteen is better wherever the cache is thrashing -- which at the
 * default 32 KB is everywhere -- and 6.6% worse in the one cell where
 * the working set fits (crypto at 96 KB), because a shorter block is
 * one more trip through the dispatcher. A host has 32 MB and never
 * thrashes, so it keeps the long ones.
 *
 * It does not make the JIT a win at 32 KB: the interpreter is 243.4 on
 * crypto and 222.3 on CoreMark. See docs/jit/tuning.md.
 */
#ifndef PPC_MAX_BLOCK_INSNS
#if defined(EMU_HOST_JIT_THUMB2)
#define PPC_MAX_BLOCK_INSNS 16u
#else
#define PPC_MAX_BLOCK_INSNS 64u
#endif
#endif

/*
 * Room an instruction may need. A block that overflows is discarded, so
 * the translator stops while there is still space for the widest
 * lowering -- a carrying add with a record bit -- rather than finding
 * out afterwards.
 */
#define PPC_IR_HEADROOM 96u
#define PPC_TEMP_HEADROOM 96u

/* Guest "registers" beyond r0-r31. */
#define R_XER 33u
#define R_LR 34u
#define R_CTR 35u
#define R_CRF0 36u /* CR's eight fields, one word each: crf[] */
#define R_CRF(f) (R_CRF0 + ((f) & 7u))
#define R_GPRH0 44u /* the SPE's upper halves: gprh[] */
#define R_GPRH(n) (R_GPRH0 + ((n) & 31u))
#define R_ACCL 76u /* ACC, a word at a time (both hosts little-endian) */
#define R_ACCH 77u
#define R_SPEFSCR 78u /* the multiplies' overflow bits (lower_ev_mh) */

/* A frontend bit in a LOAD or STORE's spec: an SPE element (lower_ev_mem). */
#define PPC_MEM_SPE (1u << 4)
/* And with it: a word of evldb's eight bytes, which may be anywhere. */
#define PPC_MEM_SPE_ANY (1u << 5)

_Static_assert(R_SPEFSCR < EMU_IR_MAX_GUEST_REGS, "the passes follow every register");
/* Thumb-2 reaches the core state with LDR's 12-bit offset. */
_Static_assert(offsetof(ppc_cpu_t, gprh) + 32u * 4u <= 4096u &&
                   offsetof(ppc_cpu_t, acc) + 8u <= 4096u,
               "the SPE's registers within an LDR of the core");

#define NOT EMU_IR_NO_TEMP

typedef emu_ir_block_t B;
typedef ppc_insn_t I;

static ppc_ir_stats_t g_stats;

const ppc_ir_stats_t *ppc_ir_get_stats(void)
{
    return &g_stats;
}

const char *ppc_sem_name(uint32_t sem)
{
    static const char *const k[PPC_S_COUNT] = {
#define X(n) #n,
        PPC_SEMANTICS(X)
#undef X
    };

    return (sem < PPC_S_COUNT) ? k[sem] : "?";
}

/* ------------------------------------------------------------------ */
/* What the lowered code calls                                         */
/* ------------------------------------------------------------------ */

static uint32_t swap(uint32_t v, uint32_t size)
{
    if (size == 4u) {
        return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
    }
    if (size == 2u) {
        return ((v >> 8) & 0xFFu) | ((v & 0xFFu) << 8);
    }
    return v;
}

/*
 * An instruction that raised, from inside a block: the interrupt has
 * been entered and the block stops without counting the instruction, as
 * the interpreter does not retire it -- but the interpreter does charge
 * it the cycle every pass of its loop costs, and the time base counts
 * cycles once HID0[TBEN] is set. So the cycle is charged here, on the
 * path only a fault takes. fuzz-ppc-jit found the two a cycle apart for
 * every interrupt a block raised. And the budget unit the interpreter's
 * loop charges with it, through ir_traps: the run's total was one short
 * for each (emu_jit_hot_t::charged).
 */
static uint32_t raised(ppc_cpu_t *c)
{
    c->cycles++;
    c->ir_traps++;
    return 1u;
}

static bool fetch(const ppc_cpu_t *c, uint32_t pc, uint32_t *insn, uint32_t *len);
static void ppc_jit_count(emu_cpu_t *cpu, uint32_t n);

/*
 * **An SPE access the block could not make inline** -- misaligned, past
 * the window, or a host that sent it here -- runs whole in the
 * interpreter, and the block stops after it (lower_ev_mem): alignment
 * over the whole access, every word of a store asked before the first
 * lands, DEAR and ESR[SPE], all as ppc_spe_exec has them. Raised, it
 * is not counted, as any trap; completed, it is counted here and the
 * budget charged (emu_jit_hot_t::charged), and pc is the next
 * instruction's. The element that comes here is the instruction's
 * first access: its address is the one the IR moved out of the window.
 */
static uint32_t spe_whole(ppc_cpu_t *c)
{
    const uint32_t pc = c->pc;
    uint32_t insn;
    uint32_t len;
    I d;

    if (!fetch(c, pc, &insn, &len)) {
        ppc_cpu_raise(c, PPC_IVOR_PROGRAM, pc, PPC_ESR_PIL); /* cannot happen */
        return raised(c);
    }
    ppc_decode(insn, len, c->vle, &d);
    if (!ppc_exec(c, &d, pc)) {
        return raised(c);
    }
    ppc_jit_count((emu_cpu_t *)c, 1u);
    c->ir_traps++;
    return 1u;
}

#if PPC_SPE2
/*
 * evldb from an odd address, the ordinary case of a search or of a
 * block compared with a picture: four bytes of memory as they lie, which
 * is what the block swaps, and the block goes on. Translation is off in
 * every block with one. False where it is not all memory to read.
 */
static bool spe_any(ppc_cpu_t *c, uint32_t addr, uint32_t *out)
{
    const emu_region_t *const r = emu_bus_find(c->bus, addr);

    if (r == NULL || r->host == NULL || (r->perm & EMU_PERM_R) == 0u ||
        addr - r->base > r->size - 4u) {
        return false;
    }
    memcpy(out, (const uint8_t *)r->host + (addr - r->base), 4u);
    return true;
}
#endif

/*
 * Outside the window. pc already names the instruction: the translator
 * writes it after every one, so it is this one's until this one is
 * done. The value goes back byte-swapped -- see the note at the top.
 */
static uint32_t ppc_ir_load(emu_cpu_t *cpu, uint32_t addr, uint32_t spec,
                            uint32_t *out)
{
    ppc_cpu_t *const c = (ppc_cpu_t *)cpu;
    const uint32_t size = EMU_IR_MEM_SIZE(spec);
    uint32_t v = 0u;

    if (EMU_UNLIKELY((spec & PPC_MEM_SPE) != 0u)) {
#if PPC_SPE2
        if ((spec & PPC_MEM_SPE_ANY) != 0u && spe_any(c, addr, out)) {
            return 0u;
        }
#endif
        return spe_whole(c);
    }

    const ppc_exc_t x = ppc_load(c, addr, size, false, &v);

    if (EMU_UNLIKELY(x != PPC_EXC_NONE)) {
        ppc_cpu_raise(c, (ppc_ivor_t)x, c->pc, 0u);
        return raised(c);
    }
    *out = swap(v, size);
    return 0u;
}

static uint32_t ppc_ir_store(emu_cpu_t *cpu, uint32_t addr, uint32_t spec,
                             uint32_t val)
{
    ppc_cpu_t *const c = (ppc_cpu_t *)cpu;
    const uint32_t size = EMU_IR_MEM_SIZE(spec);

    if (EMU_UNLIKELY((spec & PPC_MEM_SPE) != 0u)) {
        return spe_whole(c);
    }
    const ppc_exc_t x = ppc_store(c, addr, size, swap(val, size));

    if (EMU_UNLIKELY(x != PPC_EXC_NONE)) {
        ppc_cpu_raise(c, (ppc_ivor_t)x, c->pc, PPC_ESR_ST);
        return raised(c);
    }
    return 0u;
}

/*
 * The fallback: one instruction, by the interpreter. `insn` is as the
 * fetch assembled it, first halfword in the high half.
 *
 * Non-zero means it did not complete -- it raised, and the interrupt has
 * been entered -- so the block stops there without counting it, exactly
 * as the interpreter does not count it. Zero means it completed and
 * fell through: nothing that branches is sent here.
 */
static uint32_t ppc_ir_step(emu_cpu_t *cpu, uint32_t insn, uint32_t pc)
{
    ppc_cpu_t *const c = (ppc_cpu_t *)cpu;
    const unsigned len = c->vle ? ppc_vle_len((uint16_t)(insn >> 16)) : 4u;
    ppc_insn_t d;

    ppc_decode(insn, len, c->vle, &d);
    return ppc_exec(c, &d, pc) ? 0u : raised(c);
}

/*
 * One scalar EFPU instruction, already decoded: the translator packs the
 * fields ppc_exec would have read (efs_op), so the call goes straight
 * to the FP unit. ppc_ir_step would decode the word again and pass
 * through the interpreter's switch, and on Quake built for EFPU2 that
 * was a third of the helper's cost -- 11% of host instructions in
 * ppc_decode alone.
 *
 * The unit and the interrupts are exactly the interpreter's: this is
 * the PPC_S_EFS* case of ppc_exec with the decode taken out, and has to
 * stay beside it. A data interrupt names this instruction, a round
 * interrupt the next.
 */
/* In ITCM with the unit it calls: see round_f64 in ppc_fpu.c. */
EMU_HOT_TEXT static uint32_t ppc_ir_efs(emu_cpu_t *cpu, uint32_t op,
                                        uint32_t pc)
{
    ppc_cpu_t *const c = (ppc_cpu_t *)cpu;
    const uint32_t next = pc + ((op >> 26) & 7u);
    const uint32_t e =
        ppc_fpu_exec(c, op & 0xFFu, (op >> 8) & 31u, (op >> 13) & 31u,
                     (op >> 18) & 31u, (op >> 23) & 7u);

    if (e == (uint32_t)PPC_IVOR_FP_DATA) {
        ppc_cpu_raise(c, PPC_IVOR_FP_DATA, pc, PPC_ESR_SPE);
        return raised(c);
    }
    if (e == (uint32_t)PPC_IVOR_FP_ROUND) {
        ppc_cpu_raise(c, PPC_IVOR_FP_ROUND, next, PPC_ESR_SPE);
        return raised(c);
    }
    c->pc = next;
    return 0u;
}

/*
 * The four that are most of an FP program -- Whetstone's 1.27 million
 * EFPU instructions are 98% efsmul, efsadd, efssub and efsdiv -- have a
 * helper each, and nothing to unpack: the operands arrive as values,
 * and `aux`, the helper's third argument (emu_ir.h), is rd, bit 5 for a
 * 16-bit instruction, and bit 7 so that it is never 0. The pc is the
 * block's: the translator puts it before every instruction, and a
 * helper call keeps it there (pass_dead_puts).
 */
#define EFS_AUX_LEN2 0x20u
#define EFS_AUX_SET 0x80u

/* Out of line: the interrupts are what a program almost never takes. */
EMU_NOINLINE static uint32_t efs_raise(ppc_cpu_t *c, uint32_t e, uint32_t aux)
{
    const uint32_t pc = c->pc;

    if (e == (uint32_t)PPC_IVOR_FP_DATA) {
        ppc_cpu_raise(c, PPC_IVOR_FP_DATA, pc, PPC_ESR_SPE);
    } else {
        ppc_cpu_raise(c, PPC_IVOR_FP_ROUND,
                      pc + (((aux & EFS_AUX_LEN2) != 0u) ? 2u : 4u),
                      PPC_ESR_SPE);
    }
    return raised(c);
}

/*
 * The four with a fast case run it here, inlined (ppc_fpu.h), and call
 * into the unit only when it says no: a call level fewer on almost every
 * FP instruction, which the PC profile of Whetstone showed as these
 * wrappers' own share beside the unit's.
 */
#define PPC_IR_EFS_FAST(name, fast, fn)                                        \
    EMU_HOT_TEXT static uint32_t name(emu_cpu_t *cpu, uint32_t a, uint32_t b,  \
                                      uint32_t aux)                            \
    {                                                                          \
        ppc_cpu_t *const c = (ppc_cpu_t *)cpu;                                 \
        uint32_t *const d = &c->r[aux & 31u];                                  \
                                                                               \
        if (EMU_LIKELY(fast(c, a, b, d))) {                                    \
            return 0u;                                                         \
        }                                                                      \
        const uint32_t e = fn(c, a, b, d);                                     \
                                                                               \
        return EMU_LIKELY(e == PPC_EXC_NONE) ? 0u : efs_raise(c, e, aux);      \
    }
PPC_IR_EFS_FAST(ppc_ir_efsadd, ppc_fpu_add_fast, ppc_fpu_add)
PPC_IR_EFS_FAST(ppc_ir_efssub, ppc_fpu_sub_fast, ppc_fpu_sub)
PPC_IR_EFS_FAST(ppc_ir_efsmul, ppc_fpu_mul_fast, ppc_fpu_mul)
PPC_IR_EFS_FAST(ppc_ir_efsdiv, ppc_fpu_div_fast, ppc_fpu_div)
#undef PPC_IR_EFS_FAST

/*
 * **An SPE instruction, decoded at translation** (ev*, evfs*, brinc).
 * Through ppc_ir_step every one was decoded again each time it ran:
 * spebench's profile on the F746 put half of its time in the decoder
 * -- d_ev's search and d_4's scalar table before it -- and the JIT ran
 * it 2.1 times slower than the interpreter, whose decode cache keeps
 * the work. The fields ppc_spe_exec and ppc_fpu_vexec read arrive
 * packed (spe_pack), and the rest is exec_rare's PPC_S_EV and
 * PPC_S_EVFS cases with the decode taken out: MSR[SPE] read when it
 * runs, brinc exempt, an FP data interrupt at this instruction and a
 * round interrupt at the next. SPE instructions are 4 bytes in VLE
 * too.
 */
#define SPE_ID_MASK 0x3FFu
#define SPE_IDX (1u << 28)
#define SPE_EVFS (1u << 29)
#define SPE_UI_NEG (1u << 30)
#define SPE_SPE2 (1u << 31) /* the rest is ppc_spe2.h's op */
#define SPE_AUX_SET 0x80u

/* A compound literal, the rest zero: a memset call was 7% of spebench. */
static void spe_unpack(uint32_t a, uint32_t aux, I *d)
{
    const uint32_t sz = (aux >> 5) & 3u;
    const uint8_t size = (uint8_t)((sz != 0u) ? (1u << sz) : 0u);
    const uint8_t rb = (uint8_t)((a >> 20) & 31u);
    const bool idx = (a & SPE_IDX) != 0u;

    *d = (I){
        .id = (uint16_t)(a & SPE_ID_MASK),
        .sem = (uint8_t)(((a & SPE_EVFS) != 0u) ? PPC_S_EVFS : PPC_S_EV),
        .len = 4u,
        .rd = (uint8_t)((a >> 10) & 31u),
        .ra = (uint8_t)((a >> 15) & 31u),
        .rb = rb,
        .crf = (uint8_t)((a >> 25) & 7u),
        .idx = (uint8_t)(idx ? 1u : 0u),
        .ui = (aux & 31u) | (((a & SPE_UI_NEG) != 0u) ? ~31u : 0u),
        .size = size,
        .ra0 = (uint8_t)((size != 0u) ? 1u : 0u),
        .imm = (size != 0u && !idx) ? (uint32_t)rb * size : 0u,
    };
}

static uint32_t ppc_ir_spe(emu_cpu_t *cpu, uint32_t a, uint32_t pc, uint32_t aux)
{
    ppc_cpu_t *const c = (ppc_cpu_t *)cpu;
    I d;

#if PPC_SPE2
    if ((a & SPE_SPE2) != 0u) {
        if ((c->msr & PPC_MSR_SPE) == 0u) {
            ppc_cpu_raise(c, PPC_IVOR_SPE_UNAVAIL, pc, PPC_ESR_SPE);
            return raised(c);
        }
        if (!ppc_spe2_exec(c, a & PPC_SPE2_OP_MASK, pc)) {
            return raised(c);
        }
        c->pc = pc + 4u;
        return 0u;
    }
#endif
    spe_unpack(a, aux, &d);
    if ((c->msr & PPC_MSR_SPE) == 0u && d.id != PPC_M_BRINC) {
        ppc_cpu_raise(c, PPC_IVOR_SPE_UNAVAIL, pc, PPC_ESR_SPE);
        return raised(c);
    }
    if (d.sem == PPC_S_EV) {
        if (!ppc_spe_exec(c, &d, pc)) {
            return raised(c);
        }
    } else {
        const uint32_t e = ppc_fpu_vexec(c, d.id, d.rd, d.ra, d.rb, d.crf);

        if (e == (uint32_t)PPC_IVOR_FP_DATA) {
            ppc_cpu_raise(c, PPC_IVOR_FP_DATA, pc, PPC_ESR_SPE);
            return raised(c);
        }
        if (e == (uint32_t)PPC_IVOR_FP_ROUND) {
            ppc_cpu_raise(c, PPC_IVOR_FP_ROUND, pc + 4u, PPC_ESR_SPE);
            return raised(c);
        }
        if (e != PPC_EXC_NONE) {
            ppc_cpu_raise(c, PPC_IVOR_PROGRAM, pc, PPC_ESR_PIL);
            return raised(c);
        }
    }
    c->pc = pc + 4u;
    return 0u;
}

static const void *const ppc_ir_helpers[] = {
    (const void *)ppc_ir_step,   (const void *)ppc_ir_efs,
    (const void *)ppc_ir_efsadd, (const void *)ppc_ir_efssub,
    (const void *)ppc_ir_efsmul, (const void *)ppc_ir_efsdiv,
    (const void *)ppc_ir_spe,
};
#define PPC_HELPER_STEP 0u
#define PPC_HELPER_EFS 1u
#define PPC_HELPER_EFSADD 2u
#define PPC_HELPER_EFSSUB 3u
#define PPC_HELPER_EFSMUL 4u
#define PPC_HELPER_EFSDIV 5u
#define PPC_HELPER_SPE 6u

static uint32_t ppc_reg_offset(uint32_t n)
{
    if (n < 32u) {
        return (uint32_t)offsetof(ppc_cpu_t, r) + n * 4u;
    }
    if (n >= R_CRF0 && n < R_CRF0 + 8u) {
        return (uint32_t)offsetof(ppc_cpu_t, crf) + (n - R_CRF0) * 4u;
    }
    if (n >= R_GPRH0 && n < R_GPRH0 + 32u) {
        return (uint32_t)offsetof(ppc_cpu_t, gprh) + (n - R_GPRH0) * 4u;
    }
    if (n == R_ACCL || n == R_ACCH) {
        return (uint32_t)offsetof(ppc_cpu_t, acc) + ((n == R_ACCH) ? 4u : 0u);
    }
    if (n == R_SPEFSCR) {
        return (uint32_t)offsetof(ppc_cpu_t, spefscr);
    }
    switch (n) {
    case R_XER:
        return (uint32_t)offsetof(ppc_cpu_t, xer);
    case R_LR:
        return (uint32_t)offsetof(ppc_cpu_t, lr);
    default:
        return (uint32_t)offsetof(ppc_cpu_t, ctr);
    }
}

static bool ppc_reg_zero(uint32_t n)
{
    (void)n;
    return false; /* r0 is a real register; "rA|0" is the decoder's */
}

static uint32_t ppc_jit_count_horizon(emu_cpu_t *cpu);

const emu_ir_target_t ppc_ir_target = {
    .reg_offset = ppc_reg_offset,
    /*
     * No EMU_IR_SETF is ever emitted, so no flag has a home: CR and XER
     * are guest registers and their bits are computed in the open.
     */
    .flags_offset = (uint32_t)offsetof(ppc_cpu_t, crf),
    .flag_bit = {0u, 0u, 0u, 0u},
    .count_events = true, /* ppc_jit_count advances the time base and its devices */
    .count_horizon = ppc_jit_count_horizon, /* how far the next of them is */
    .reg_is_zero = ppc_reg_zero,
    .pc_offset = (uint32_t)offsetof(ppc_cpu_t, pc),
    .helpers = ppc_ir_helpers,
    .helper_count = (uint32_t)(sizeof(ppc_ir_helpers) / sizeof(ppc_ir_helpers[0])),
    .load = ppc_ir_load,
    .store = ppc_ir_store,
};

/*
 * The window: the RAM the stack is in, which is where a compiled
 * program's loads and stores overwhelmingly go, found by asking the bus
 * where r1 points so that no memory map is written down here.
 *
 * On the identity map there is nothing to say no for. This core performs
 * unaligned accesses, so an access to RAM is a move -- once it has been
 * byte-swapped, which needs the host to have the instruction. A store
 * needs no guard while one core runs: the reservation holds no address
 * (the e200 compares none), so a store cannot break one. Once a second
 * core has been started it must break that core's reservation on the
 * word, which the helper does, so the guard is smp_live -- tested by the
 * inlined store each time, not decided here, because core 1 can start
 * after a block was built.
 *
 * Under a programmed TLB the window is the *page* r1 is on, where
 * ppc_mmu_data_page says loads and stores may treat it as plain memory
 * -- read and write for the mode, big-endian, no lower entry overlapping
 * -- clipped to the RAM region its real address lies in. Every address
 * in it then translates the same way, so the inlined access is the
 * helper's answer without the call; anything outside goes to the helper
 * as before. What it was built under is all in the key: the TLB moves
 * the generation, and MSR[DS], MSR[PR] and PID0 are in the context.
 * The guards send a misaligned access to the helper, so none straddles
 * the page's end.
 */
/*
 * Remember a window handed out under the MMU, so that a TLB change
 * touching it discards the blocks using it (ppc_mmu.c). The identity
 * map's windows need no record: no TLB change reaches a block built
 * with translation off, whose context says so.
 */
static void note_window(ppc_cpu_t *c, uint32_t lo, uint32_t hi)
{
    for (uint32_t k = 0u; k < c->jit_nwin && k < PPC_JIT_WINDOWS; k++) {
        if (c->jit_win[k].lo == lo && c->jit_win[k].hi == hi) {
            return;
        }
    }
    if (c->jit_nwin < PPC_JIT_WINDOWS) {
        c->jit_win[c->jit_nwin].lo = lo;
        c->jit_win[c->jit_nwin].hi = hi;
    }
    if (c->jit_nwin <= PPC_JIT_WINDOWS) {
        c->jit_nwin++; /* one past the array: no longer all known */
    }
}

static bool ppc_fast_mem(ppc_cpu_t *c, emu_ir_fastmem_t *out)
{
    const uint32_t ea = c->r[1] - 4u;
    uint32_t va = 0u;
    uint32_t pa = 0u;
    uint64_t n = 0x100000000ull;
    emu_region_t *r;

    if (c->bus == NULL || !emu_ir_can_lower(EMU_IR_BSWAP32, 0u) ||
        !emu_ir_can_lower(EMU_IR_BSWAP16, 0u)) {
        return false;
    }
    if (c->mmu_on && !ppc_mmu_data_page(c, ea, &va, &pa, &n)) {
        return false;
    }
    r = emu_bus_find(c->bus, pa + (ea - va));
    if (r == NULL || r->kind != (uint8_t)EMU_MEM_RAM || r->host == NULL ||
        r->size == 0u ||
        (r->perm & (EMU_PERM_R | EMU_PERM_W)) != (EMU_PERM_R | EMU_PERM_W)) {
        return false;
    }

    /* The page's real span, clipped to the region: the identity map's
     * page is the whole 4 GB, which leaves the region itself. */
    const uint64_t lo = (pa > r->base) ? pa : r->base;
    const uint64_t page_end = (uint64_t)pa + n;
    const uint64_t reg_end = (uint64_t)r->base + r->size;
    const uint64_t hi = (page_end < reg_end) ? page_end : reg_end;

    out->base = va + (uint32_t)(lo - pa);
    out->size = (uint32_t)(hi - lo);
    out->host = (uint8_t *)r->host + (lo - r->base);
    out->store_guard_offset = (PPC_CORE_COUNT > 1u)
                                  ? (uint32_t)offsetof(ppc_cpu_t, smp_live)
                                  : EMU_IR_NO_GUARD;
    if (c->mmu_on) {
        note_window(c, out->base, out->base + (out->size - 1u));
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Building blocks                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    B *b;
    ppc_cpu_t *c;
    uint32_t pc;   /* of the instruction being lowered */
    uint32_t next; /* of the one after it              */
    uint32_t insn;
    bool ends;    /* the instruction left the block   */
    bool counted; /* ...or emitted its own RETIRE     */
} T;

static uint16_t K(B *b, uint32_t v)
{
    return emu_ir_const(b, v);
}

static uint16_t G(B *b, uint32_t r)
{
    return emu_ir_get(b, r);
}

static void P(B *b, uint32_t r, uint16_t v)
{
    emu_ir_put(b, r, v);
}

static uint16_t OP(B *b, emu_ir_op_t op, uint16_t x, uint16_t y)
{
    return emu_ir_alu(b, op, x, y);
}

static uint16_t OPI(B *b, emu_ir_op_t op, uint16_t x, uint32_t imm)
{
    return emu_ir_emit(b, op, 0u, x, NOT, imm, 0u);
}

static uint16_t U(B *b, emu_ir_op_t op, uint16_t x)
{
    return emu_ir_emit(b, op, 0u, x, NOT, 0u, 0u);
}

static uint16_t CC(B *b, emu_ir_cond_t cond, uint16_t x, uint16_t y)
{
    return emu_ir_emit(b, EMU_IR_SETCC, (uint8_t)cond, x, y, 0u, 0u);
}

static uint16_t ANDK(B *b, uint16_t x, uint32_t k)
{
    return (k == 0xFFFFFFFFu) ? x : OP(b, EMU_IR_AND, x, K(b, k));
}

static uint16_t XORK(B *b, uint16_t x, uint32_t k)
{
    return OP(b, EMU_IR_XOR, x, K(b, k));
}

static uint16_t ADDK(B *b, uint16_t x, uint32_t k)
{
    return (k == 0u) ? x : OP(b, EMU_IR_ADD, x, K(b, k));
}

static uint16_t SHL(B *b, uint16_t x, uint32_t n)
{
    return (n == 0u) ? x : OPI(b, EMU_IR_SHLI, x, n);
}

static uint16_t SHR(B *b, uint16_t x, uint32_t n)
{
    return (n == 0u) ? x : OPI(b, EMU_IR_SHRI, x, n);
}

static uint16_t INV(B *b, uint16_t x)
{
    return U(b, EMU_IR_NOT, x);
}

static void retire(T *t)
{
    (void)emu_ir_emit(t->b, EMU_IR_RETIRE, 0u, NOT, NOT, 0u, 0u);
    t->counted = true;
}

/* rA|0. */
static uint16_t base_of(T *t, const I *d)
{
    return (d->ra0 && d->ra == 0u) ? K(t->b, 0u) : G(t->b, d->ra);
}

/*
 * Whether this block was built with XER[SO] clear: its context says so
 * (PPC_CTX_SO, ppc_cpu_ctx), and nothing in it may set SO -- it ends
 * before an instruction that may (sets_so). Read from the context the
 * block is keyed on, never from XER, which may differ from it: a context
 * left saying "set" after mtxer cleared SO is one a block must not be
 * built clear under.
 */
static EMU_PER_CORE bool g_so_clear;

/* XER[SO] as the low bit of a CR field. */
static uint16_t so01(B *b)
{
    if (g_so_clear) {
        return K(b, 0u);
    }
    return SHR(b, G(b, R_XER), 31u);
}

static uint16_t ca01(B *b)
{
    return ANDK(b, SHR(b, G(b, R_XER), 29u), 1u);
}

static void put_ca(B *b, uint16_t c01)
{
    P(b, R_XER,
      OP(b, EMU_IR_OR, ANDK(b, G(b, R_XER), ~PPC_XER_CA), SHL(b, c01, 29u)));
}

/* CR bit `bi`, numbered from the left, as 0 or 1: LT is its field's 8. */
static uint16_t crbit(B *b, uint32_t bi)
{
    return ANDK(b, SHR(b, G(b, R_CRF(bi >> 2)), 3u - (bi & 3u)), 1u);
}

/*
 * Write a four-bit value into CR field `f`: a store, where the field in
 * one word was a load, a clear, a merge and the store. `v4` is at most
 * 15 from every caller -- a field word holds nothing else.
 */
static void put_crf(B *b, uint32_t f, uint16_t v4)
{
    P(b, R_CRF(f), v4);
}

/*
 * LT, GT, EQ and SO from a compare: the value a CR field takes.
 *
 * The three bits are 8, 4 or 2 -- `2 << (lt + ne)`, since less implies
 * not equal: two compares, an add and a shift. It was three compares,
 * each shifted to its bit and ORed in, the most of what a `cmpwi` cost
 * on the F746 (backend/thumb2.md, what the dumps found).
 */
static uint16_t cmp4(B *b, uint16_t x, uint16_t y, bool sgn)
{
    const uint8_t c = sgn ? (uint8_t)EMU_IR_C_LT : (uint8_t)EMU_IR_C_LTU;

    if (emu_ir_can_lower(EMU_IR_CMP3, c)) {
        /* one compare and two predicated moves on the hosts that have it */
        return OP(b, EMU_IR_OR, emu_ir_emit(b, EMU_IR_CMP3, c, x, y, 0u, 0u), so01(b));
    }
    const uint16_t lt = CC(b, (emu_ir_cond_t)c, x, y);
    const uint16_t ne = CC(b, EMU_IR_C_NE, x, y);

    return OP(b, EMU_IR_OR, OP(b, EMU_IR_SHL, K(b, 2u), OP(b, EMU_IR_ADD, lt, ne)),
              so01(b));
}

/*
 * The last compare into a CR field in this block, for a branch on it.
 *
 * `cmpwi cr7, r10, 0` then `bne cr7` built the field and then took its
 * EQ bit back out -- a shift, a mask, a compare with zero. A branch on
 * LT, GT or EQ of a field a compare set, with nothing since that may
 * have written the CR, compares the compare's operands instead: one host
 * compare and a branch once the IR's passes are done with it. The field
 * is written all the same; only the branch stops reading it.
 */
static EMU_PER_CORE struct {
    const B *b;      /* the block it is in; NULL for none */
    uint32_t mark;   /* b->count after the field was written */
    uint16_t x, y;
    uint8_t crf;
    bool sgn;
} g_cmp;

/* put_crf of cmp4, remembered for a branch. */
static void put_cmp(B *b, uint32_t f, uint16_t x, uint16_t y, bool sgn)
{
    put_crf(b, f, cmp4(b, x, y, sgn));
    g_cmp.b = b;
    g_cmp.mark = b->count;
    g_cmp.x = x;
    g_cmp.y = y;
    g_cmp.crf = (uint8_t)f;
    g_cmp.sgn = sgn;
}

/*
 * CR bit `bi`, 1 when set or when clear as `set` asks, from the compare
 * that wrote its field -- or NOT, where none did or something since may
 * have written the CR: a PUT of it, or a helper, which may write
 * anything.
 */
static uint16_t crbit_cmp(B *b, uint32_t bi, bool set)
{
    static const emu_ir_cond_t k[2][3][2] = {
        /* unsigned: LT, GT, EQ; each as set and clear */
        {{EMU_IR_C_LTU, EMU_IR_C_GEU}, {EMU_IR_C_GTU, EMU_IR_C_LEU}, {EMU_IR_C_EQ, EMU_IR_C_NE}},
        {{EMU_IR_C_LT, EMU_IR_C_GE}, {EMU_IR_C_GT, EMU_IR_C_LE}, {EMU_IR_C_EQ, EMU_IR_C_NE}},
    };

    if (g_cmp.b != b || bi / 4u != g_cmp.crf || bi % 4u == 3u) {
        return NOT;
    }
    for (uint32_t i = g_cmp.mark; i < b->count; i++) {
        const emu_ir_insn_t *const in = &b->insn[i];

        if ((in->op == (uint8_t)EMU_IR_PUT && in->imm == R_CRF(g_cmp.crf)) ||
            in->op == (uint8_t)EMU_IR_HELPER || in->op == (uint8_t)EMU_IR_HELPER_TRAP) {
            return NOT;
        }
    }
    return CC(b, k[g_cmp.sgn ? 1 : 0][bi % 4u][set ? 0 : 1], g_cmp.x, g_cmp.y);
}

/* The record bit: the result against zero, into CR0. */
static void rc0(B *b, const I *d, uint16_t res)
{
    if (d->rc) {
        put_cmp(b, 0u, res, K(b, 0u), true);
    }
}

/* x + y + cin, and the carry out as 0 or 1. */
static uint16_t add3(B *b, uint16_t x, uint16_t y, uint16_t cin, uint16_t *ca)
{
    const uint16_t t1 = OP(b, EMU_IR_ADD, x, y);
    const uint16_t c1 = CC(b, EMU_IR_C_LTU, t1, x);
    const uint16_t res = OP(b, EMU_IR_ADD, t1, cin);
    const uint16_t c2 = CC(b, EMU_IR_C_LTU, res, t1);

    *ca = OP(b, EMU_IR_OR, c1, c2);
    return res;
}

/* rotl(x, n) for a constant n, on a host with or without the rotate. */
static uint16_t rotl_k(B *b, uint16_t x, uint32_t n)
{
    n &= 31u;
    if (n == 0u) {
        return x;
    }
    if (emu_ir_can_lower(EMU_IR_ROTLI, 0u)) {
        return OPI(b, EMU_IR_ROTLI, x, n);
    }
    return OP(b, EMU_IR_OR, SHL(b, x, n), SHR(b, x, 32u - n));
}

static uint32_t rl_mask(uint32_t mb, uint32_t me)
{
    const uint32_t a = 0xFFFFFFFFu >> mb;
    const uint32_t m = 0xFFFFFFFFu << (31u - me);

    return (mb <= me) ? (a & m) : (a | m);
}

/* ------------------------------------------------------------------ */
/* Leaving a block                                                     */
/* ------------------------------------------------------------------ */

static void exit_const(T *t, uint32_t target)
{
    retire(t);
    (void)emu_ir_emit(t->b, EMU_IR_EXIT, 0u, NOT, NOT, target, 0u);
    t->ends = true;
}

/* A branch through LR or CTR: a plain jump (EMU_IR_EXIT_JUMP). */
static void exit_value(T *t, uint16_t target)
{
    if (!t->counted) {
        retire(t);
    }
    (void)emu_ir_emit(t->b, EMU_IR_EXIT, EMU_IR_EXIT_JUMP, target, NOT, 0u,
                      0u);
    t->ends = true;
}

/* Leave if a 0/1 value is set; fall through otherwise. */
static void exit_if(T *t, uint16_t c01, uint32_t target)
{
    retire(t);
    (void)emu_ir_emit(t->b, EMU_IR_EXIT_IF, EMU_IR_C_NE, c01, K(t->b, 0u), target,
                      0u);
}

/*
 * BO as a 0/1 value, or NOT for "always". Decrements CTR if BO asks,
 * which is why this is called exactly once per branch and after
 * anything that reads CTR as a target.
 */
static uint16_t bo_cond(T *t, uint32_t bo, uint32_t bi)
{
    B *const b = t->b;
    uint16_t cond = NOT;

    if ((bo & 0x04u) == 0u) {
        const uint16_t ctr = OP(b, EMU_IR_SUB, G(b, R_CTR), K(b, 1u));

        P(b, R_CTR, ctr);
        cond = CC(b, ((bo & 0x02u) != 0u) ? EMU_IR_C_EQ : EMU_IR_C_NE, ctr, K(b, 0u));
    }
    if ((bo & 0x10u) == 0u) {
        uint16_t bit = crbit_cmp(b, bi, (bo & 0x08u) != 0u);

        if (bit == NOT) {
            bit = crbit(b, bi);
            if ((bo & 0x08u) == 0u) {
                bit = XORK(b, bit, 1u);
            }
        }
        cond = (cond == NOT) ? bit : OP(b, EMU_IR_AND, cond, bit);
    }
    return cond;
}

/* ------------------------------------------------------------------ */
/* Lowering                                                            */
/* ------------------------------------------------------------------ */

static bool lower_arith(T *t, const I *d)
{
    B *const b = t->b;
    uint16_t res;
    uint16_t ca = NOT;

    /* XER[OV] and SO: the compiler never asks, so the interpreter may. */
    if (d->oe) {
        return false;
    }
    switch (d->sem) {
    case PPC_S_ADD:
        res = OP(b, EMU_IR_ADD, G(b, d->ra), G(b, d->rb));
        break;
    case PPC_S_ADDC: {
        const uint16_t x = G(b, d->ra);

        res = OP(b, EMU_IR_ADD, x, G(b, d->rb));
        ca = CC(b, EMU_IR_C_LTU, res, x);
        break;
    }
    case PPC_S_ADDE:
        res = add3(b, G(b, d->ra), G(b, d->rb), ca01(b), &ca);
        break;
    case PPC_S_ADDME:
        res = add3(b, G(b, d->ra), K(b, 0xFFFFFFFFu), ca01(b), &ca);
        break;
    case PPC_S_ADDZE: {
        const uint16_t x = G(b, d->ra);

        res = OP(b, EMU_IR_ADD, x, ca01(b));
        ca = CC(b, EMU_IR_C_LTU, res, x);
        break;
    }
    case PPC_S_SUBF:
        res = OP(b, EMU_IR_SUB, G(b, d->rb), G(b, d->ra));
        break;
    case PPC_S_SUBFC: {
        /* ~a + b + 1 carries exactly when b >= a. */
        const uint16_t x = G(b, d->ra);
        const uint16_t y = G(b, d->rb);

        res = OP(b, EMU_IR_SUB, y, x);
        ca = CC(b, EMU_IR_C_GEU, y, x);
        break;
    }
    case PPC_S_SUBFE:
        res = add3(b, INV(b, G(b, d->ra)), G(b, d->rb), ca01(b), &ca);
        break;
    case PPC_S_SUBFME:
        res = add3(b, INV(b, G(b, d->ra)), K(b, 0xFFFFFFFFu), ca01(b), &ca);
        break;
    case PPC_S_SUBFZE: {
        const uint16_t x = INV(b, G(b, d->ra));

        res = OP(b, EMU_IR_ADD, x, ca01(b));
        ca = CC(b, EMU_IR_C_LTU, res, x);
        break;
    }
    case PPC_S_NEG:
        res = U(b, EMU_IR_NEG, G(b, d->ra));
        break;
    case PPC_S_MULLW:
        res = OP(b, EMU_IR_MUL, G(b, d->ra), G(b, d->rb));
        break;
    case PPC_S_MULHW:
    case PPC_S_MULHWU: {
        const emu_ir_op_t op = (d->sem == PPC_S_MULHW) ? EMU_IR_MULHS : EMU_IR_MULHU;

        if (!emu_ir_can_lower(op, 0u)) {
            return false;
        }
        res = OP(b, op, G(b, d->ra), G(b, d->rb));
        break;
    }
    case PPC_S_DIVW:
    case PPC_S_DIVWU: {
        /*
         * The IR's divide has the host's corners: it must not be given
         * a zero divisor, nor INT_MIN / -1. This core leaves rD
         * undefined for both and the interpreter writes zero, so the
         * divisor is made 1 wherever the host would trap and the
         * quotient cleared in the same places.
         */
        const bool sgn = d->sem == PPC_S_DIVW;
        const emu_ir_op_t op = sgn ? EMU_IR_DIVS : EMU_IR_DIVU;
        uint16_t n;
        uint16_t m;
        uint16_t bad;
        uint16_t keep;

        if (!emu_ir_can_lower(op, 0u)) {
            return false;
        }
        n = G(b, d->ra);
        m = G(b, d->rb);
        bad = CC(b, EMU_IR_C_EQ, m, K(b, 0u));
        if (sgn) {
            bad = OP(b, EMU_IR_OR, bad,
                     OP(b, EMU_IR_AND, CC(b, EMU_IR_C_EQ, n, K(b, 0x80000000u)),
                        CC(b, EMU_IR_C_EQ, m, K(b, 0xFFFFFFFFu))));
        }
        keep = OP(b, EMU_IR_SUB, bad, K(b, 1u)); /* ~0 where it is fine */
        m = OP(b, EMU_IR_OR, OP(b, EMU_IR_AND, m, keep), bad);
        res = OP(b, EMU_IR_AND, OP(b, op, n, m), keep);
        break;
    }
    case PPC_S_ADDI:
        res = ADDK(b, base_of(t, d), d->imm);
        if (res == NOT) {
            return false;
        }
        break;
    case PPC_S_ADDIC: {
        const uint16_t x = G(b, d->ra);

        res = OP(b, EMU_IR_ADD, x, K(b, d->imm));
        ca = CC(b, EMU_IR_C_LTU, res, x);
        break;
    }
    case PPC_S_SUBFIC: {
        const uint16_t x = G(b, d->ra);
        const uint16_t k = K(b, d->imm);

        res = OP(b, EMU_IR_SUB, k, x);
        ca = CC(b, EMU_IR_C_GEU, k, x);
        break;
    }
    case PPC_S_MULLI:
        res = OP(b, EMU_IR_MUL, G(b, d->ra), K(b, d->imm));
        break;
    default:
        return false;
    }
    if (ca != NOT) {
        put_ca(b, ca);
    }
    P(b, d->rd, res);
    rc0(b, d, res);
    return true;
}

/* rA = f(rS, rB) or f(rS, imm): the destination is the `ra` field. */
static bool lower_logic(T *t, const I *d)
{
    B *const b = t->b;
    const uint16_t s = G(b, d->rd);
    uint16_t res;

    switch (d->sem) {
    case PPC_S_AND:
        res = OP(b, EMU_IR_AND, s, G(b, d->rb));
        break;
    case PPC_S_ANDC:
        res = OP(b, EMU_IR_AND, s, INV(b, G(b, d->rb)));
        break;
    case PPC_S_OR:
        /* `or rA, rS, rS` is how Book E spells a register move. */
        res = (d->rd == d->rb) ? s : OP(b, EMU_IR_OR, s, G(b, d->rb));
        break;
    case PPC_S_ORC:
        res = OP(b, EMU_IR_OR, s, INV(b, G(b, d->rb)));
        break;
    case PPC_S_XOR:
        res = OP(b, EMU_IR_XOR, s, G(b, d->rb));
        break;
    case PPC_S_NAND:
        res = INV(b, OP(b, EMU_IR_AND, s, G(b, d->rb)));
        break;
    case PPC_S_NOR:
        res = INV(b, (d->rd == d->rb) ? s : OP(b, EMU_IR_OR, s, G(b, d->rb)));
        break;
    case PPC_S_EQV:
        res = INV(b, OP(b, EMU_IR_XOR, s, G(b, d->rb)));
        break;
    case PPC_S_ANDI:
        res = ANDK(b, s, d->imm);
        break;
    case PPC_S_ORI:
        res = (d->imm == 0u) ? s : OP(b, EMU_IR_OR, s, K(b, d->imm));
        break;
    case PPC_S_XORI:
        res = (d->imm == 0u) ? s : XORK(b, s, d->imm);
        break;
    case PPC_S_EXTSB:
        res = U(b, EMU_IR_SEXT8, s);
        break;
    case PPC_S_EXTSH:
        res = U(b, EMU_IR_SEXT16, s);
        break;
    case PPC_S_EXTZB:
        res = ANDK(b, s, 0xFFu);
        break;
    case PPC_S_EXTZH:
        res = ANDK(b, s, 0xFFFFu);
        break;
    case PPC_S_CNTLZW:
        if (!emu_ir_can_lower(EMU_IR_CLZ, 0u)) {
            return false;
        }
        res = U(b, EMU_IR_CLZ, s);
        break;
    default:
        return false;
    }
    P(b, d->ra, res);
    rc0(b, d, res);
    return true;
}

static bool lower_shift(T *t, const I *d)
{
    B *const b = t->b;
    const uint16_t s = G(b, d->rd);
    uint16_t res;

    switch (d->sem) {
    case PPC_S_SLW:
    case PPC_S_SRW: {
        /* Six bits of rB: 32 and up shift everything out. */
        const uint16_t n = ANDK(b, G(b, d->rb), 0x3Fu);
        const uint16_t m32 =
            OP(b, EMU_IR_SUB, K(b, 0u), CC(b, EMU_IR_C_LTU, n, K(b, 32u)));

        res = OP(b, EMU_IR_AND,
                 OP(b, (d->sem == PPC_S_SLW) ? EMU_IR_SHL : EMU_IR_SHR, s,
                    ANDK(b, n, 31u)),
                 m32);
        break;
    }
    case PPC_S_SRAWI: {
        const uint32_t n = d->sh;

        if (n == 0u) {
            res = s;
            put_ca(b, K(b, 0u));
        } else {
            /* CA: negative, and a 1 bit shifted out. */
            res = OPI(b, EMU_IR_SARI, s, n);
            put_ca(b, OP(b, EMU_IR_AND, SHR(b, s, 31u),
                         CC(b, EMU_IR_C_NE, ANDK(b, s, (1u << n) - 1u), K(b, 0u))));
        }
        break;
    }
    case PPC_S_SRAW: {
        /*
         * The count held at 31 from 32 up, which gives the all-sign
         * result; and the bits shifted out are then all of them.
         */
        const uint16_t n = ANDK(b, G(b, d->rb), 0x3Fu);
        const uint16_t m32 =
            OP(b, EMU_IR_SUB, K(b, 0u), CC(b, EMU_IR_C_LTU, n, K(b, 32u)));
        const uint16_t big = INV(b, m32);
        const uint16_t amt =
            OP(b, EMU_IR_OR, OP(b, EMU_IR_AND, n, m32), ANDK(b, big, 31u));
        const uint16_t lost = OP(
            b, EMU_IR_OR,
            INV(b, OP(b, EMU_IR_SHL, K(b, 0xFFFFFFFFu), ANDK(b, n, 31u))), big);

        res = OP(b, EMU_IR_SAR, s, amt);
        put_ca(b, OP(b, EMU_IR_AND, SHR(b, s, 31u),
                     CC(b, EMU_IR_C_NE, OP(b, EMU_IR_AND, s, lost), K(b, 0u))));
        break;
    }
    case PPC_S_RLWINM: {
        const uint32_t m = rl_mask(d->mb, d->me);
        const uint32_t sh = d->sh & 31u;

        /* The two shifts hide in here; say so, for hosts with no rotate. */
        if (sh != 0u && d->mb == 0u && d->me == 31u - sh) {
            res = SHL(b, s, sh);
        } else if (sh != 0u && d->me == 31u && d->mb == 32u - sh) {
            res = SHR(b, s, 32u - sh);
        } else {
            res = ANDK(b, rotl_k(b, s, sh), m);
        }
        break;
    }
    case PPC_S_RLWIMI: {
        const uint32_t m = rl_mask(d->mb, d->me);

        res = OP(b, EMU_IR_OR, ANDK(b, rotl_k(b, s, d->sh), m),
                 ANDK(b, G(b, d->ra), ~m));
        break;
    }
    case PPC_S_RLWNM: {
        const uint16_t n = ANDK(b, G(b, d->rb), 31u);
        uint16_t r;

        if (emu_ir_can_lower(EMU_IR_ROTL, 0u)) {
            r = OP(b, EMU_IR_ROTL, s, n);
        } else {
            /* (32 - n) & 31 keeps the n = 0 case a shift by zero. */
            r = OP(b, EMU_IR_OR, OP(b, EMU_IR_SHL, s, n),
                   OP(b, EMU_IR_SHR, s,
                      ANDK(b, OP(b, EMU_IR_SUB, K(b, 32u), n), 31u)));
        }
        res = ANDK(b, r, rl_mask(d->mb, d->me));
        break;
    }
    default:
        return false;
    }
    P(b, d->ra, res);
    rc0(b, d, res);
    return true;
}

static bool cmp_reg(const I *d)
{
    const uint32_t f = ppc_mn_format(d->id);

    return f == PPC_F_A_B || f == PPC_F_CRF_A_B;
}

static bool lower_cr(T *t, const I *d)
{
    B *const b = t->b;

    switch (d->sem) {
    case PPC_S_CMP:
    case PPC_S_CMPL:
        put_cmp(b, d->crf, G(b, d->ra), cmp_reg(d) ? G(b, d->rb) : K(b, d->imm),
                d->sem == PPC_S_CMP);
        return true;
    case PPC_S_CMPH:
        put_cmp(b, d->crf, U(b, EMU_IR_SEXT16, G(b, d->ra)),
                cmp_reg(d) ? U(b, EMU_IR_SEXT16, G(b, d->rb)) : K(b, d->imm), true);
        return true;
    case PPC_S_CMPHL:
        put_cmp(b, d->crf, ANDK(b, G(b, d->ra), 0xFFFFu),
                cmp_reg(d) ? ANDK(b, G(b, d->rb), 0xFFFFu) : K(b, d->imm), false);
        return true;
    case PPC_S_BTST: {
        /* GT if the bit is set, EQ if not, and SO. */
        const uint16_t v =
            CC(b, EMU_IR_C_NE, ANDK(b, G(b, d->ra), d->imm), K(b, 0u));

        put_crf(b, 0u,
                OP(b, EMU_IR_OR,
                   OP(b, EMU_IR_OR, SHL(b, v, 2u), SHL(b, XORK(b, v, 1u), 1u)),
                   so01(b)));
        return true;
    }
    case PPC_S_CRAND:
    case PPC_S_CRANDC:
    case PPC_S_CREQV:
    case PPC_S_CRNAND:
    case PPC_S_CRNOR:
    case PPC_S_CROR:
    case PPC_S_CRORC:
    case PPC_S_CRXOR: {
        const uint32_t sh = 3u - (d->rd & 3u); /* within its field */
        uint16_t v;

        if (d->ra == d->rb && (d->sem == PPC_S_CRXOR || d->sem == PPC_S_CRANDC)) {
            v = K(b, 0u); /* crclr, as a variadic call's prologue has it */
        } else if (d->ra == d->rb && (d->sem == PPC_S_CREQV || d->sem == PPC_S_CRORC)) {
            v = K(b, 1u); /* crset */
        } else {
            const uint16_t x = crbit(b, d->ra);
            const uint16_t y = crbit(b, d->rb);

            switch (d->sem) {
            case PPC_S_CRAND:
                v = OP(b, EMU_IR_AND, x, y);
                break;
            case PPC_S_CRANDC:
                v = OP(b, EMU_IR_AND, x, XORK(b, y, 1u));
                break;
            case PPC_S_CREQV:
                v = XORK(b, OP(b, EMU_IR_XOR, x, y), 1u);
                break;
            case PPC_S_CRNAND:
                v = XORK(b, OP(b, EMU_IR_AND, x, y), 1u);
                break;
            case PPC_S_CRNOR:
                v = XORK(b, OP(b, EMU_IR_OR, x, y), 1u);
                break;
            case PPC_S_CROR:
                v = OP(b, EMU_IR_OR, x, y);
                break;
            case PPC_S_CRORC:
                v = OP(b, EMU_IR_OR, x, XORK(b, y, 1u));
                break;
            default:
                v = OP(b, EMU_IR_XOR, x, y);
                break;
            }
        }
        P(b, R_CRF(d->rd >> 2),
          OP(b, EMU_IR_OR, ANDK(b, G(b, R_CRF(d->rd >> 2)), ~(1u << sh)), SHL(b, v, sh)));
        return true;
    }
    case PPC_S_MCRF:
        put_crf(b, d->crf, G(b, R_CRF(d->crs)));
        return true;
    case PPC_S_MFCR: {
        /* The architectural word, CR0 on top: the eight fields put together. */
        uint16_t v = G(b, R_CRF(7u));

        for (uint32_t f = 7u; f-- > 0u;) {
            v = OP(b, EMU_IR_OR, v, SHL(b, G(b, R_CRF(f)), 4u * (7u - f)));
        }
        P(b, d->rd, v);
        return true;
    }
    case PPC_S_MTCRF:
        for (uint32_t i = 0u; i < 8u; i++) {
            if (((d->imm >> (7u - i)) & 1u) != 0u) {
                P(b, R_CRF(i), ANDK(b, SHR(b, G(b, d->rd), 4u * (7u - i)), 15u));
            }
        }
        return true;
    case PPC_S_ISEL: {
        /* Branch-free: rB, with rA's bits swapped in where the bit is set. */
        const uint16_t mask = OP(b, EMU_IR_SUB, K(b, 0u), crbit(b, d->bi));
        const uint16_t x = base_of(t, d);
        const uint16_t y = G(b, d->rb);

        P(b, d->rd, OP(b, EMU_IR_XOR, y, OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, x, y), mask)));
        return true;
    }
    default:
        return false;
    }
}

static bool lower_mem(T *t, const I *d)
{
    B *const b = t->b;
    const uint8_t spec = EMU_IR_MEM_AUX(d->size, 0u);
    const emu_ir_op_t sw = (d->size == 4u) ? EMU_IR_BSWAP32 : EMU_IR_BSWAP16;
    uint16_t addr;
    uint32_t disp = 0u;

    /* A swap the host cannot do is a load the interpreter does. */
    if (d->size != 1u && !d->rev && !emu_ir_can_lower(sw, 0u)) {
        return false;
    }
    addr = base_of(t, d);
    if (d->idx) {
        addr = OP(b, EMU_IR_ADD, addr, G(b, d->rb));
    } else {
        disp = d->imm;
    }

    if (d->sem == PPC_S_LOAD) {
        uint16_t v = emu_ir_emit(b, EMU_IR_LOAD, spec, addr, NOT, disp, 0u);

        if (d->size != 1u && !d->rev) {
            v = U(b, sw, v);
        }
        if (d->sext) {
            v = U(b, EMU_IR_SEXT16, v);
        }
        /*
         * 3.16.1, as the interpreter has it: rA takes the address and
         * then rD the data, so where they are one register the data is
         * what is left. Both after the load, which may not complete.
         */
        if (d->upd) {
            P(b, d->ra, ADDK(b, addr, disp));
        }
        P(b, d->rd, v);
        return true;
    }
    {
        uint16_t v = G(b, d->rd);

        if (d->size != 1u && !d->rev) {
            v = U(b, sw, v);
        }
        (void)emu_ir_emit(b, EMU_IR_STORE, spec, addr, v, disp, 0u);
        if (d->upd) {
            P(b, d->ra, ADDK(b, addr, disp));
        }
    }
    return true;
}

static bool lower_branch(T *t, const I *d)
{
    B *const b = t->b;
    /*
     * The interpreter's target_mask: under a programmed TLB bit 62 is
     * kept and an odd halfword on a Book E page faults at the fetch.
     * mmu_on is in the context, so baking either answer is safe.
     */
    const uint32_t mask = (t->c->vle || t->c->mmu_on) ? ~1u : ~3u;

    switch (d->sem) {
    case PPC_S_B:
        if (d->lk) {
            P(b, R_LR, K(b, t->next));
        }
        exit_const(t, (d->aa ? 0u : t->pc) + d->imm);
        return true;
    case PPC_S_BC: {
        const uint16_t cond = bo_cond(t, d->bo, d->bi);
        const uint32_t target = (d->aa ? 0u : t->pc) + d->imm;

        if (d->lk) {
            P(b, R_LR, K(b, t->next));
        }
        if (cond == NOT) {
            exit_const(t, target);
        } else {
            exit_if(t, cond, target);
        }
        return true;
    }
    case PPC_S_BCLR:
    case PPC_S_BCCTR: {
        /*
         * The target is read first: bclrl writes LR, and a bcctr that
         * decrements (3.16.3) branches to the value CTR had before.
         */
        const uint16_t tgt =
            ANDK(b, G(b, (d->sem == PPC_S_BCLR) ? R_LR : R_CTR), mask);
        const uint16_t cond = bo_cond(t, d->bo, d->bi);

        if (d->lk) {
            P(b, R_LR, K(b, t->next));
        }
        if (cond != NOT) {
            /* Not taken leaves for the next instruction; a conditional
             * exit's target is a constant, and this one's is not. */
            exit_if(t, XORK(b, cond, 1u), t->next);
        }
        exit_value(t, tgt);
        return true;
    }
    default:
        return false;
    }
}

static bool lower_ev(T *t, const I *d);
#if PPC_SPE2
static bool lower_spe2(T *t, const I *d);
#endif

static bool lower_native(T *t, const I *d)
{
    B *const b = t->b;

    switch ((ppc_sem_t)d->sem) {
    case PPC_S_ADD:
    case PPC_S_ADDC:
    case PPC_S_ADDE:
    case PPC_S_ADDME:
    case PPC_S_ADDZE:
    case PPC_S_SUBF:
    case PPC_S_SUBFC:
    case PPC_S_SUBFE:
    case PPC_S_SUBFME:
    case PPC_S_SUBFZE:
    case PPC_S_NEG:
    case PPC_S_MULLW:
    case PPC_S_MULHW:
    case PPC_S_MULHWU:
    case PPC_S_DIVW:
    case PPC_S_DIVWU:
    case PPC_S_ADDI:
    case PPC_S_ADDIC:
    case PPC_S_SUBFIC:
    case PPC_S_MULLI:
        return lower_arith(t, d);
    case PPC_S_LI:
        P(b, d->rd, K(b, d->imm));
        return true;
    case PPC_S_MR:
        P(b, d->rd, G(b, d->ra));
        return true;
    case PPC_S_AND:
    case PPC_S_ANDC:
    case PPC_S_OR:
    case PPC_S_ORC:
    case PPC_S_XOR:
    case PPC_S_NAND:
    case PPC_S_NOR:
    case PPC_S_EQV:
    case PPC_S_ANDI:
    case PPC_S_ORI:
    case PPC_S_XORI:
    case PPC_S_EXTSB:
    case PPC_S_EXTSH:
    case PPC_S_EXTZB:
    case PPC_S_EXTZH:
    case PPC_S_CNTLZW:
        return lower_logic(t, d);
    case PPC_S_SLW:
    case PPC_S_SRW:
    case PPC_S_SRAW:
    case PPC_S_SRAWI:
    case PPC_S_RLWINM:
    case PPC_S_RLWIMI:
    case PPC_S_RLWNM:
        return lower_shift(t, d);
    case PPC_S_CMP:
    case PPC_S_CMPL:
    case PPC_S_CMPH:
    case PPC_S_CMPHL:
    case PPC_S_BTST:
    case PPC_S_CRAND:
    case PPC_S_CRANDC:
    case PPC_S_CREQV:
    case PPC_S_CRNAND:
    case PPC_S_CRNOR:
    case PPC_S_CROR:
    case PPC_S_CRORC:
    case PPC_S_CRXOR:
    case PPC_S_MCRF:
    case PPC_S_MFCR:
    case PPC_S_MTCRF:
    case PPC_S_ISEL:
        return lower_cr(t, d);
    case PPC_S_LOAD:
    case PPC_S_STORE:
        return lower_mem(t, d);
    case PPC_S_EV:
        return lower_ev(t, d);
#if PPC_SPE2
    case PPC_S_SPE2:
        return lower_spe2(t, d);
#endif
    case PPC_S_B:
    case PPC_S_BC:
    case PPC_S_BCLR:
    case PPC_S_BCCTR:
        return lower_branch(t, d);
    case PPC_S_MFSPR:
        /* The three a compiler touches; the rest end the block. */
        switch (d->imm) {
        case PPC_SPR_LR:
            P(b, d->rd, G(b, R_LR));
            return true;
        case PPC_SPR_CTR:
            P(b, d->rd, G(b, R_CTR));
            return true;
        case PPC_SPR_XER:
            P(b, d->rd, G(b, R_XER));
            return true;
        default:
            return false;
        }
    case PPC_S_MTSPR:
        switch (d->imm) {
        case PPC_SPR_LR:
            P(b, R_LR, G(b, d->rd));
            return true;
        case PPC_SPR_CTR:
            P(b, R_CTR, G(b, d->rd));
            return true;
        case PPC_SPR_XER:
            P(b, R_XER, ANDK(b, G(b, d->rd), PPC_XER_IMPL));
            return true;
        default:
            return false;
        }
    case PPC_S_NOP:
        return true; /* the barriers and the cache hints; icbi is declined */
    default:
        return false;
    }
}

/*
 * What ends a block rather than joining one: the interpreter runs it,
 * from the dispatcher, with the block's instruction count already
 * handed over. Everything that changes MSR is here, so an interrupt that
 * has just been enabled is taken before the next instruction and the
 * translator's context is re-derived in one place; so is everything
 * that reads a timer, because a block reports how many instructions it
 * ran only when it leaves, and a time base read from inside one would
 * be short by the block so far.
 */
static bool must_decline(const I *d)
{
    switch ((ppc_sem_t)d->sem) {
    case PPC_S_SC:
    case PPC_S_RFI:
    case PPC_S_RFCI:
    case PPC_S_RFDI:
    case PPC_S_RFMCI:
    case PPC_S_WAIT:
    case PPC_S_MFMSR:
    case PPC_S_MTMSR:
    case PPC_S_WRTEE:
    case PPC_S_PRIV_NOP:
    case PPC_S_ILLEGAL:
    case PPC_S_PRIV_ILLEGAL:
    /*
     * They change the mapping every block's code was fetched through,
     * or the MAS registers a miss handler reads: the interpreter is the
     * one place that happens, and the generation moves (ppc_mmu.c).
     */
    case PPC_S_TLBRE:
    case PPC_S_TLBWE:
    case PPC_S_TLBSX:
    case PPC_S_TLBIVAX:
        return true;
    case PPC_S_MFSPR:
    case PPC_S_MTSPR:
        return d->imm != PPC_SPR_LR && d->imm != PPC_SPR_CTR && d->imm != PPC_SPR_XER;
    case PPC_S_NOP:
        /*
         * "I rewrote code": the translations of it have to go, and the
         * dispatcher is where that can happen. isync is the other half
         * of the same thing where the cores run at once and have a block
         * table each: the icbi may have been the other core's
         * (ppc_jit_after_interp).
         */
        return d->id == PPC_M_ICBI ||
               (EMU_SMP && (d->id == PPC_M_ISYNC || d->id == PPC_M_SE_ISYNC));
    default:
        return false;
    }
}

/*
 * What may set XER[SO]: an OE=1 instruction, the interpreter's, from
 * inside the block or not, mtxer, the translator's, and e_lmvsprw,
 * which loads CR, LR, CTR and XER (its fourth word) through the step
 * helper -- missed until fuzz-ppc-jit put it before a compare, whose
 * CR0 lost the SO it had loaded (`lmvsprw-sets-so-in-an-so-clear-block`).
 * A block built with SO clear ends before each (g_so_clear): the
 * dispatcher's interpreter runs it and derives the context again after.
 */
static bool sets_so(const I *d)
{
    return d->oe || (d->sem == PPC_S_MTSPR && d->imm == PPC_SPR_XER) ||
           (d->sem == PPC_S_LMV && d->crs == 1u);
}

/* The interpreter, for this instruction, from inside the block. */
static void lower_helper(T *t)
{
    B *const b = t->b;

    (void)emu_ir_emit(b, EMU_IR_HELPER_TRAP, 0u, K(b, t->insn), K(b, t->pc),
                      PPC_HELPER_STEP, 0u);
}

/* The fields ppc_ir_efs unpacks, in one constant. */
_Static_assert(PPC_S_COUNT <= 256u, "efs_op packs the semantics in eight bits");

static uint32_t efs_op(const I *d)
{
    return (uint32_t)d->sem | ((uint32_t)d->rd << 8) | ((uint32_t)d->ra << 13) |
           ((uint32_t)d->rb << 18) | ((uint32_t)d->crf << 23) |
           ((uint32_t)d->len << 26);
}

/*
 * **SPE instructions inline**, in blocks built with MSR[SPE] on
 * (PPC_CTX_SPE): each is two 32-bit operations, one a half, written
 * after both are read -- rD may be rA or rB. The upper halves and ACC
 * are guest registers here (R_GPRH, R_ACCL, R_ACCH); every case is
 * ppc_spe_exec's, line for line, and spe.py holds both to the pages.
 * What saturates or writes SPEFSCR, the multiplies, the divides, brinc,
 * the halfword loads and the splats stay in ppc_ir_spe; spebench says
 * which are worth more.
 */
static uint16_t GH(B *b, uint32_t r)
{
    return G(b, R_GPRH(r));
}

static void put2(B *b, uint32_t rd, uint16_t h, uint16_t l)
{
    P(b, R_GPRH(rd), h);
    P(b, rd, l);
}

/* |x|, 0x80000000 its own: the sign mask XORed in and subtracted. */
static uint16_t ev_abs(B *b, uint16_t x)
{
    const uint16_t s = OPI(b, EMU_IR_SARI, x, 31u);

    return OP(b, EMU_IR_SUB, OP(b, EMU_IR_XOR, x, s), s);
}

/* Six bits of the amount: 32 and up shift everything out, or fill. */
static uint16_t ev_shift(B *b, emu_ir_op_t op, uint16_t x, uint16_t amount)
{
    const uint16_t n = ANDK(b, amount, 0x3Fu);
    const uint16_t m32 = OP(b, EMU_IR_SUB, K(b, 0u), CC(b, EMU_IR_C_LTU, n, K(b, 32u)));

    if (op == EMU_IR_SAR) {
        const uint16_t amt =
            OP(b, EMU_IR_OR, OP(b, EMU_IR_AND, n, m32), ANDK(b, INV(b, m32), 31u));

        return OP(b, EMU_IR_SAR, x, amt);
    }
    return OP(b, EMU_IR_AND, OP(b, op, x, ANDK(b, n, 31u)), m32);
}

static uint16_t ev_rotl(B *b, uint16_t x, uint16_t amount)
{
    const uint16_t n = ANDK(b, amount, 31u);

    if (emu_ir_can_lower(EMU_IR_ROTL, 0u)) {
        return OP(b, EMU_IR_ROTL, x, n);
    }
    return OP(b, EMU_IR_OR, OP(b, EMU_IR_SHL, x, n),
              OP(b, EMU_IR_SHR, x, ANDK(b, OP(b, EMU_IR_SUB, K(b, 32u), n), 31u)));
}

/* ch and cl into a field: ch, cl, either, both. */
static void ev_cmp(B *b, uint32_t f, emu_ir_cond_t cond, uint16_t ah, uint16_t bh,
                   uint16_t al, uint16_t bl)
{
    const uint16_t ch = CC(b, cond, ah, bh);
    const uint16_t cl = CC(b, cond, al, bl);
    const uint16_t v = OP(b, EMU_IR_OR,
                          OP(b, EMU_IR_OR, SHL(b, ch, 3u), SHL(b, cl, 2u)),
                          OP(b, EMU_IR_OR, SHL(b, OP(b, EMU_IR_OR, ch, cl), 1u),
                             OP(b, EMU_IR_AND, ch, cl)));

    put_crf(b, f, v);
}

/*
 * **The halfword multiplies**, ev_mh's element (ppc_spe.c) from the same
 * bits (ppc_spe_mh_flags): the halfwords, the 16 x 16 product -- one MUL
 * either way, its low word the same signed or not -- shifted left one
 * if fractional, where 0x8000 x 0x8000's 0x80000000 is the only
 * product that saturates (to 0x7FFFFFFF, `mov`); then ACC's word plus
 * or minus it, modulo, or saturated signed (an overflow is the sum's
 * sign against the operands', the bound by ACC's sign) or unsigned (a
 * carry to all ones, a borrow to zero). The saturating forms write OVH
 * and OV and accumulate SOVH and SOV, as overflow() does.
 */
static uint16_t mh_half(B *b, uint16_t w, uint32_t f)
{
    const bool s = (f & PPC_SPE_MH_S) != 0u;

    if ((f & PPC_SPE_MH_ODD) != 0u) {
        return s ? U(b, EMU_IR_SEXT16, w) : ANDK(b, w, 0xFFFFu);
    }
    return OPI(b, s ? EMU_IR_SARI : EMU_IR_SHRI, w, 16u);
}

/*
 * The 16 x 16 product of the halfwords f names: for the signed forms one
 * SMUL16 where the backend has it (Thumb-2's SMUL<x><y>), both operands'
 * top halves for the even forms, bottoms for the odd.
 */
static uint16_t mh_prod(B *b, uint16_t x, uint16_t y, uint32_t f)
{
    if ((f & PPC_SPE_MH_S) != 0u) {
        const uint8_t aux = ((f & PPC_SPE_MH_ODD) != 0u)
                                ? 0u
                                : (uint8_t)(EMU_IR_SMUL16_AT | EMU_IR_SMUL16_BT);

        if (emu_ir_can_lower(EMU_IR_SMUL16, aux)) {
            return emu_ir_emit(b, EMU_IR_SMUL16, aux, x, y, 0u, 0u);
        }
    }
    return OP(b, EMU_IR_MUL, mh_half(b, x, f), mh_half(b, y, f));
}

/*
 * A word into an accumulator's word, or out of it: modulo, or saturated
 * signed (an overflow is the sum's sign against the operands', the
 * bound by ACC's sign) or unsigned (a carry to all ones, a borrow to
 * zero) -- sat_s32 and sat_u32 (ppc_spe.c). *aov the overflow when sat.
 * Signed and saturated, QADD or QSUB where the backend has them, and the
 * overflow where the saturated result is not the modulo one.
 */
static uint16_t acc_word(B *b, uint16_t acc, uint16_t p, bool sub, bool sat, bool s,
                         uint16_t *aov)
{
    uint16_t r = OP(b, sub ? EMU_IR_SUB : EMU_IR_ADD, acc, p);

    *aov = NOT;
    if (!sat) {
        return r;
    }
    if (s && emu_ir_can_lower(sub ? EMU_IR_QSUB : EMU_IR_QADD, 0u)) {
        const uint16_t q = OP(b, sub ? EMU_IR_QSUB : EMU_IR_QADD, acc, p);

        *aov = CC(b, EMU_IR_C_NE, q, r);
        return q;
    }
    if (s) {
        const uint16_t x2 = sub ? OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, acc, p),
                                     OP(b, EMU_IR_XOR, acc, r))
                                : OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, acc, r),
                                     OP(b, EMU_IR_XOR, p, r));
        const uint16_t bound = XORK(b, OPI(b, EMU_IR_SARI, acc, 31u), 0x7FFFFFFFu);

        *aov = SHR(b, x2, 31u);
        r = OP(b, EMU_IR_XOR, r,
               OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, r, bound), U(b, EMU_IR_NEG, *aov)));
    } else if (!sub) {
        *aov = CC(b, EMU_IR_C_LTU, r, acc);
        r = OP(b, EMU_IR_OR, r, U(b, EMU_IR_NEG, *aov));
    } else {
        *aov = CC(b, EMU_IR_C_LTU, acc, p);
        r = OP(b, EMU_IR_AND, r, OP(b, EMU_IR_SUB, *aov, K(b, 1u)));
    }
    return r;
}

/* SPEFSCR as overflow() leaves it: OVH and OV written, SOVH and SOV
 * accumulated. */
static void put_ov(B *b, uint16_t ovh, uint16_t ovl)
{
    uint16_t fs = ANDK(b, G(b, R_SPEFSCR), ~(PPC_SPEFSCR_OVH | PPC_SPEFSCR_OV));

    fs = OP(b, EMU_IR_OR, fs, OP(b, EMU_IR_OR, SHL(b, ovh, 30u), SHL(b, ovh, 31u)));
    fs = OP(b, EMU_IR_OR, fs, OP(b, EMU_IR_OR, SHL(b, ovl, 14u), SHL(b, ovl, 15u)));
    P(b, R_SPEFSCR, fs);
}

static uint16_t mh_elem(B *b, uint32_t f, uint16_t acc, uint16_t x, uint16_t y,
                        uint16_t *ov)
{
    const uint32_t use = (f >> PPC_SPE_MH_ACC_SHIFT) & 3u;
    const bool sat = (f & PPC_SPE_MH_SAT) != 0u;
    uint16_t p = mh_prod(b, x, y, f);
    uint16_t mov = K(b, 0u);

    if ((f & PPC_SPE_MH_F) != 0u) {
        if (sat && emu_ir_can_lower(EMU_IR_QADD, 0u)) {
            /* 0x4000_0000, -32768 squared, is the one product whose
             * double saturates */
            mov = CC(b, EMU_IR_C_EQ, p, K(b, 0x40000000u));
            p = OP(b, EMU_IR_QADD, p, p);
        } else {
            p = SHL(b, p, 1u);
            if (sat) {
                mov = CC(b, EMU_IR_C_EQ, p, K(b, 0x80000000u));
                p = OP(b, EMU_IR_SUB, p, mov);
            }
        }
    }
    *ov = mov;
    if (use != PPC_SPE_MH_ACC_ADD && use != PPC_SPE_MH_ACC_SUB) {
        return p;
    }
    uint16_t aov;
    const uint16_t r = acc_word(b, acc, p, use == PPC_SPE_MH_ACC_SUB, sat,
                                (f & PPC_SPE_MH_S) != 0u, &aov);

    if (sat) {
        *ov = OP(b, EMU_IR_OR, mov, aov);
    }
    return r;
}

static bool lower_ev_mh(T *t, const I *d, uint32_t f)
{
    B *const b = t->b;
    const uint32_t use = (f >> PPC_SPE_MH_ACC_SHIFT) & 3u;
    const bool from_acc = use == PPC_SPE_MH_ACC_ADD || use == PPC_SPE_MH_ACC_SUB;
    const uint16_t ah = GH(b, d->ra);
    const uint16_t al = G(b, d->ra);
    const uint16_t bh = GH(b, d->rb);
    const uint16_t bl = G(b, d->rb);
    const uint16_t acch = from_acc ? G(b, R_ACCH) : NOT;
    const uint16_t accl = from_acc ? G(b, R_ACCL) : NOT;
    uint16_t ovh;
    uint16_t ovl;
    const uint16_t h = mh_elem(b, f, acch, ah, bh, &ovh);
    const uint16_t l = mh_elem(b, f, accl, al, bl, &ovl);

    put2(b, d->rd, h, l);
    if (use != PPC_SPE_MH_ACC_NONE) {
        P(b, R_ACCH, h);
        P(b, R_ACCL, l);
    }
    if ((f & PPC_SPE_MH_SAT) != 0u) {
        put_ov(b, ovh, ovl);
    }
    return true;
}

/*
 * The integer word multiplies, modulo (evmw<s|u>mi<""|a|aa|an>): the
 * low words' 64-bit product, MUL and MULHS or MULHU, and ACC plus or
 * minus it with the carry between the halves -- ev_mw with s, neither
 * f nor sat. The fractional and saturating ones stay in ppc_ir_spe.
 */
static bool lower_ev_mw(T *t, const I *d, bool s, uint32_t use)
{
    B *const b = t->b;
    const emu_ir_op_t mh = s ? EMU_IR_MULHS : EMU_IR_MULHU;

    if (!emu_ir_can_lower(EMU_IR_MUL, 0u) || !emu_ir_can_lower(mh, 0u)) {
        return false;
    }
    const uint16_t a = G(b, d->ra);
    const uint16_t y = G(b, d->rb);
    uint16_t l = OP(b, EMU_IR_MUL, a, y);
    uint16_t h = OP(b, mh, a, y);

    if (use == PPC_SPE_MH_ACC_ADD) {
        const uint16_t accl = G(b, R_ACCL);
        const uint16_t sum = OP(b, EMU_IR_ADD, accl, l);

        h = OP(b, EMU_IR_ADD, OP(b, EMU_IR_ADD, G(b, R_ACCH), h),
               CC(b, EMU_IR_C_LTU, sum, accl));
        l = sum;
    } else if (use == PPC_SPE_MH_ACC_SUB) {
        const uint16_t accl = G(b, R_ACCL);

        h = OP(b, EMU_IR_SUB, OP(b, EMU_IR_SUB, G(b, R_ACCH), h),
               CC(b, EMU_IR_C_LTU, accl, l));
        l = OP(b, EMU_IR_SUB, accl, l);
    }
    put2(b, d->rd, h, l);
    if (use != PPC_SPE_MH_ACC_NONE) {
        P(b, R_ACCH, h);
        P(b, R_ACCL, l);
    }
    return true;
}

/* A 64-bit sum or difference of two halves pairs, the carry between. */
static void add64(B *b, uint16_t ah, uint16_t al, uint16_t bh, uint16_t bl, bool sub,
                  uint16_t *rh, uint16_t *rl)
{
    if (sub) {
        *rh = OP(b, EMU_IR_SUB, OP(b, EMU_IR_SUB, ah, bh), CC(b, EMU_IR_C_LTU, al, bl));
        *rl = OP(b, EMU_IR_SUB, al, bl);
    } else {
        const uint16_t sum = OP(b, EMU_IR_ADD, al, bl);

        *rh = OP(b, EMU_IR_ADD, OP(b, EMU_IR_ADD, ah, bh), CC(b, EMU_IR_C_LTU, sum, al));
        *rl = sum;
    }
}

/*
 * ev<add|subf><s|u><m|s>iaaw (ev_acc): rA's words into ACC's, rD and ACC
 * both written, subf ACC - rA; the ssi and usi forms saturate and write
 * the overflow bits.
 */
static bool lower_ev_acc(T *t, const I *d, bool sub, bool sat, bool s)
{
    B *const b = t->b;
    uint16_t ovh;
    uint16_t ovl;
    const uint16_t h = acc_word(b, G(b, R_ACCH), GH(b, d->ra), sub, sat, s, &ovh);
    const uint16_t l = acc_word(b, G(b, R_ACCL), G(b, d->ra), sub, sat, s, &ovl);

    put2(b, d->rd, h, l);
    P(b, R_ACCH, h);
    P(b, R_ACCL, l);
    if (sat) {
        put_ov(b, ovh, ovl);
    }
    return true;
}

/*
 * evmwl<umi|smiaaw|...|usianw>[a] (ev_mwl): the low word of each
 * element's product -- the same signed or not -- alone, or into ACC's
 * word, modulo or saturated as the s bit reads it.
 */
static bool lower_ev_mwl(T *t, const I *d, uint32_t use, bool sat, bool s)
{
    B *const b = t->b;

    if (!emu_ir_can_lower(EMU_IR_MUL, 0u)) {
        return false;
    }
    uint16_t h = OP(b, EMU_IR_MUL, GH(b, d->ra), GH(b, d->rb));
    uint16_t l = OP(b, EMU_IR_MUL, G(b, d->ra), G(b, d->rb));
    uint16_t ovh = NOT;
    uint16_t ovl = NOT;

    if (use == PPC_SPE_MH_ACC_ADD || use == PPC_SPE_MH_ACC_SUB) {
        const bool sub = use == PPC_SPE_MH_ACC_SUB;

        h = acc_word(b, G(b, R_ACCH), h, sub, sat, s, &ovh);
        l = acc_word(b, G(b, R_ACCL), l, sub, sat, s, &ovl);
    }
    put2(b, d->rd, h, l);
    if (use != PPC_SPE_MH_ACC_NONE) {
        P(b, R_ACCH, h);
        P(b, R_ACCL, l);
    }
    if (sat) {
        put_ov(b, ovh, ovl);
    }
    return true;
}

/*
 * The fractional high word of a signed 64-bit product, bits 1:32 -- the
 * product shifted left one -- and whether it was 0x80000000 squared, the
 * one product whose shift leaves the range.
 */
static uint16_t mw_frac_hi(B *b, uint16_t x, uint16_t y, uint16_t *mov)
{
    const uint16_t hi = OP(b, EMU_IR_MULHS, x, y);
    const uint16_t lo = OP(b, EMU_IR_MUL, x, y);

    *mov = OP(b, EMU_IR_AND, CC(b, EMU_IR_C_EQ, x, K(b, 0x80000000u)),
              CC(b, EMU_IR_C_EQ, y, K(b, 0x80000000u)));
    return OP(b, EMU_IR_OR, SHL(b, hi, 1u), SHR(b, lo, 31u));
}

/*
 * evmwh<s|u><m|s><i|f>[a] (ev_mwh): the high word of each element's
 * 64-bit product, or bits 1:32 of it for the fractional forms; the ssf
 * pair saturates 0x80000000 squared to 0x7FFFFFFF and writes the
 * overflow bits.
 */
static bool lower_ev_mwh(T *t, const I *d, bool s, bool f, bool sat, bool a)
{
    B *const b = t->b;
    const emu_ir_op_t mh = s ? EMU_IR_MULHS : EMU_IR_MULHU;

    if (!emu_ir_can_lower(EMU_IR_MUL, 0u) || !emu_ir_can_lower(mh, 0u)) {
        return false;
    }
    const uint16_t ah = GH(b, d->ra);
    const uint16_t al = G(b, d->ra);
    const uint16_t bh = GH(b, d->rb);
    const uint16_t bl = G(b, d->rb);
    uint16_t movh = NOT;
    uint16_t movl = NOT;
    uint16_t h;
    uint16_t l;

    if (f) {
        h = mw_frac_hi(b, ah, bh, &movh);
        l = mw_frac_hi(b, al, bl, &movl);
        if (sat) {
            h = OP(b, EMU_IR_SUB, h, movh); /* 0x80000000 - 1 */
            l = OP(b, EMU_IR_SUB, l, movl);
        }
    } else {
        h = OP(b, mh, ah, bh);
        l = OP(b, mh, al, bl);
    }
    put2(b, d->rd, h, l);
    if (a) {
        P(b, R_ACCH, h);
        P(b, R_ACCL, l);
    }
    if (sat) {
        put_ov(b, movh, movl);
    }
    return true;
}

/*
 * evmw<smf|ssf><""|a|aa|an> (ev_mw with f): one 64-bit product of the
 * lower words shifted left one; ssf saturates 0x80000000 squared to
 * 0x7FFFFFFFFFFFFFFF, and its aa and an forms saturate the 64-bit sum
 * (sat_s64) -- OVH written 0, OV and SOV the saturation.
 */
static bool lower_ev_mwf(T *t, const I *d, bool sat, uint32_t use)
{
    B *const b = t->b;

    if (!emu_ir_can_lower(EMU_IR_MUL, 0u) || !emu_ir_can_lower(EMU_IR_MULHS, 0u)) {
        return false;
    }
    const uint16_t x = G(b, d->ra);
    const uint16_t y = G(b, d->rb);
    uint16_t mov;
    uint16_t h = mw_frac_hi(b, x, y, &mov);
    uint16_t l = SHL(b, OP(b, EMU_IR_MUL, x, y), 1u);
    uint16_t ov = NOT;

    if (sat) {
        /* 0x8000000000000000 less one, where it is the square */
        h = OP(b, EMU_IR_SUB, h, mov);
        l = OP(b, EMU_IR_SUB, l, mov);
    }
    if (use == PPC_SPE_MH_ACC_ADD || use == PPC_SPE_MH_ACC_SUB) {
        const bool sub = use == PPC_SPE_MH_ACC_SUB;
        const uint16_t ah = G(b, R_ACCH);
        uint16_t rh;
        uint16_t rl;

        add64(b, ah, G(b, R_ACCL), h, l, sub, &rh, &rl);
        if (sat) {
            const uint16_t x2 = sub ? OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, ah, h),
                                         OP(b, EMU_IR_XOR, ah, rh))
                                    : OP(b, EMU_IR_AND, INV(b, OP(b, EMU_IR_XOR, ah, h)),
                                         OP(b, EMU_IR_XOR, ah, rh));
            const uint16_t sign = OPI(b, EMU_IR_SARI, ah, 31u);
            const uint16_t m = U(b, EMU_IR_NEG, SHR(b, x2, 31u));

            ov = SHR(b, x2, 31u);
            rh = OP(b, EMU_IR_XOR, rh,
                    OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, rh, XORK(b, sign, 0x7FFFFFFFu)), m));
            rl = OP(b, EMU_IR_XOR, rl, OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, rl, INV(b, sign)), m));
        }
        h = rh;
        l = rl;
    }
    put2(b, d->rd, h, l);
    if (use != PPC_SPE_MH_ACC_NONE) {
        P(b, R_ACCH, h);
        P(b, R_ACCL, l);
    }
    if (sat) {
        const uint16_t o = (ov == NOT) ? mov : OP(b, EMU_IR_OR, mov, ov);
        uint16_t fs = ANDK(b, G(b, R_SPEFSCR), ~(PPC_SPEFSCR_OVH | PPC_SPEFSCR_OV));

        fs = OP(b, EMU_IR_OR, fs, OP(b, EMU_IR_OR, SHL(b, o, 14u), SHL(b, o, 15u)));
        P(b, R_SPEFSCR, fs);
    }
    return true;
}

/*
 * evmh<e|o>g<smf|smi|umi><aa|an> (ev_mhg), the guarded forms: one
 * halfword pair of the lower words, its product extended to 64 bits --
 * signed, doubled for smf, where 0x8000 squared is +1.0 -- into the whole
 * accumulator, modulo; rD and ACC the sum.
 */
static bool lower_ev_mhg(T *t, const I *d, bool odd, bool s, bool f, bool sub)
{
    B *const b = t->b;

    if (!emu_ir_can_lower(EMU_IR_MUL, 0u)) {
        return false;
    }
    const uint16_t q = mh_prod(b, G(b, d->ra), G(b, d->rb),
                               (odd ? PPC_SPE_MH_ODD : 0u) | (s ? PPC_SPE_MH_S : 0u));
    /* the product's high word: its sign for the signed forms (2q's too,
     * since |q| is at most 2^30), nothing for the unsigned */
    const uint16_t ph = s ? OPI(b, EMU_IR_SARI, q, 31u) : K(b, 0u);
    const uint16_t pl = f ? SHL(b, q, 1u) : q;
    uint16_t h;
    uint16_t l;

    add64(b, G(b, R_ACCH), G(b, R_ACCL), ph, pl, sub, &h, &l);
    put2(b, d->rd, h, l);
    P(b, R_ACCH, h);
    P(b, R_ACCL, l);
    return true;
}

/*
 * evdivws and evdivwu (divws, divwu): the IR's divide must not see a zero
 * divisor nor 0x80000000 / -1, so the divisor is made 1 there and the
 * quotient replaced by the SPE's answer -- the largest value of the
 * dividend's sign, 0x7FFFFFFF for the signed overflow, all ones unsigned
 * -- and the element's overflow bit set.
 */
static uint16_t ev_div(B *b, uint16_t n, uint16_t m, bool sgn, uint16_t *bad)
{
    const uint16_t z = CC(b, EMU_IR_C_EQ, m, K(b, 0u));
    uint16_t sv;

    *bad = z;
    if (sgn) {
        *bad = OP(b, EMU_IR_OR, z,
                  OP(b, EMU_IR_AND, CC(b, EMU_IR_C_EQ, n, K(b, 0x80000000u)),
                     CC(b, EMU_IR_C_EQ, m, K(b, 0xFFFFFFFFu))));
        /* 0x7FFFFFFF, plus one where the dividend over 0 is negative */
        sv = ADDK(b, OP(b, EMU_IR_AND, z, SHR(b, n, 31u)), 0x7FFFFFFFu);
    } else {
        sv = K(b, 0xFFFFFFFFu);
    }
    const uint16_t keep = OP(b, EMU_IR_SUB, *bad, K(b, 1u)); /* ~0 where it is fine */
    const uint16_t mm = OP(b, EMU_IR_OR, OP(b, EMU_IR_AND, m, keep), *bad);
    const uint16_t q = OP(b, EMU_IR_AND, OP(b, sgn ? EMU_IR_DIVS : EMU_IR_DIVU, n, mm), keep);

    return OP(b, EMU_IR_OR, q, OP(b, EMU_IR_AND, sv, U(b, EMU_IR_NEG, *bad)));
}

static bool lower_ev_div(T *t, const I *d, bool sgn)
{
    B *const b = t->b;

    if (!emu_ir_can_lower(sgn ? EMU_IR_DIVS : EMU_IR_DIVU, 0u)) {
        return false;
    }
    uint16_t ovh;
    uint16_t ovl;
    const uint16_t h = ev_div(b, GH(b, d->ra), GH(b, d->rb), sgn, &ovh);
    const uint16_t l = ev_div(b, G(b, d->ra), G(b, d->rb), sgn, &ovl);

    put2(b, d->rd, h, l);
    put_ov(b, ovh, ovl);
    return true;
}

/* The low halfword's bits reversed (rev16, ppc_spe.c). */
static uint16_t ev_rev16(B *b, uint16_t v)
{
    static const uint32_t k[4] = {0x5555u, 0x3333u, 0x0F0Fu, 0x00FFu};

    for (uint32_t i = 0u; i < 4u; i++) {
        const uint32_t n = 1u << i;

        v = OP(b, EMU_IR_OR, SHL(b, ANDK(b, v, k[i]), n), ANDK(b, SHR(b, v, n), k[i]));
    }
    return v;
}

/*
 * brinc: the bit-reversed increment of rA's low halfword under rB's,
 * d = rev(rev(a | ~mask) + 1), into the lower word under rA's top half;
 * the upper word is left alone.
 */
static bool lower_brinc(T *t, const I *d)
{
    B *const b = t->b;
    const uint16_t a = G(b, d->ra);
    const uint16_t mask = ANDK(b, G(b, d->rb), 0xFFFFu);
    const uint16_t x = OP(b, EMU_IR_OR, ANDK(b, a, 0xFFFFu), XORK(b, mask, 0xFFFFu));
    const uint16_t inc = ANDK(b, ADDK(b, ev_rev16(b, x), 1u), 0xFFFFu);
    const uint16_t r = ev_rev16(b, inc);

    P(b, d->rd, OP(b, EMU_IR_OR, ANDK(b, a, 0xFFFF0000u), OP(b, EMU_IR_AND, r, mask)));
    return true;
}

/* A field's bit (8 for ch, 4 for cl) as a mask: all ones when set. */
static uint16_t ev_pick(B *b, uint16_t f, uint32_t bit, uint16_t x, uint16_t y)
{
    const uint16_t m = OP(b, EMU_IR_SUB, K(b, 0u),
                          ANDK(b, SHR(b, f, (bit == 8u) ? 3u : 2u), 1u));

    return OP(b, EMU_IR_XOR, y, OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, x, y), m));
}

/*
 * The SPE's loads and stores, with the MMU off, where nothing is
 * little-endian -- under a TLB a page marked E reverses each element in
 * its own width, and evldd's two words with it, which only the access
 * can know, so they stay in ppc_ir_spe. Inline only aligned to the
 * access's whole width (d->size, as ev_load and ev_store ask it) and
 * inside the block's window: anything else takes the slow path at its
 * first element (ev_place), and spe_whole runs the instruction there.
 *
 * In big-endian RAM an aligned access is the same bytes whatever its
 * elements' width, so each is one or two word accesses, or one
 * halfword: evldh and evstdh are evldw and evstdw byte for byte, the
 * word forms one word split or composed by halves, the halfword splats
 * one halfword. The elements' widths matter only to a device, which is
 * the slow path's.
 */
static uint16_t ev_word_load(B *b, uint32_t id, uint16_t w, uint16_t *l)
{
    switch (id) {
    case PPC_M_EVLWHE:
    case PPC_M_EVLWHEX:
        *l = SHL(b, w, 16u);
        return ANDK(b, w, 0xFFFF0000u);
    case PPC_M_EVLWHOU:
    case PPC_M_EVLWHOUX:
        *l = ANDK(b, w, 0xFFFFu);
        return SHR(b, w, 16u);
    case PPC_M_EVLWHOS:
    case PPC_M_EVLWHOSX:
        *l = U(b, EMU_IR_SEXT16, w);
        return OPI(b, EMU_IR_SARI, w, 16u);
    case PPC_M_EVLWHSPLAT:
    case PPC_M_EVLWHSPLATX:
        *l = OP(b, EMU_IR_OR, SHL(b, w, 16u), ANDK(b, w, 0xFFFFu));
        return OP(b, EMU_IR_OR, ANDK(b, w, 0xFFFF0000u), SHR(b, w, 16u));
    default: /* evlwwsplat */
        *l = w;
        return w;
    }
}

static uint16_t ev_word_store(B *b, uint32_t id, uint16_t h, uint16_t l)
{
    switch (id) {
    case PPC_M_EVSTWWE:
    case PPC_M_EVSTWWEX:
        return h;
    case PPC_M_EVSTWWO:
    case PPC_M_EVSTWWOX:
        return l;
    case PPC_M_EVSTWHE:
    case PPC_M_EVSTWHEX:
        return OP(b, EMU_IR_OR, ANDK(b, h, 0xFFFF0000u), SHR(b, l, 16u));
    default: /* evstwho */
        return OP(b, EMU_IR_OR, SHL(b, h, 16u), ANDK(b, l, 0xFFFFu));
    }
}

/*
 * Where `size` bytes at `ea` are asked for. One element's access is its
 * own question: the inlined LOAD or STORE is of an address aligned to it
 * and in the window, and hands the instruction to spe_whole otherwise. A
 * doubleword is two of them, and what the second would refuse has to be
 * refused before the first: its own boundary, which SPE 1.1 wants (SPE
 * 2.1's core a word's, and that is each one's), and for a store the end
 * of the window. A load leaves nothing behind its first. Refused is an
 * address below the window.
 */
static uint16_t ev_place(B *b, uint16_t ea, uint32_t size, bool store)
{
    uint16_t ok;

    if (size != 8u || (PPC_SPE2 && !store)) {
        return ea;
    }
    ok = CC(b, EMU_IR_C_LTU, OP(b, EMU_IR_SUB, ea, K(b, b->fast.base)), K(b, b->fast.size - 7u));
    if (!PPC_SPE2) {
        ok = OP(b, EMU_IR_AND, ok, CC(b, EMU_IR_C_EQ, ANDK(b, ea, 7u), K(b, 0u)));
    }
    const uint16_t m = OP(b, EMU_IR_SUB, ok, K(b, 1u)); /* 0 inline, all ones not */

    return OP(b, EMU_IR_OR, OP(b, EMU_IR_AND, ea, INV(b, m)), ANDK(b, m, b->fast.base - 8u));
}

/* Eight bytes as they are, at what ev_place said; `any`, to load, from
 * wherever they are. */
static void ev_dword(B *b, uint32_t rd, uint16_t acc, bool store, bool any)
{
    const uint8_t spec =
        (uint8_t)(EMU_IR_MEM_AUX(4u, 0u) | PPC_MEM_SPE | (any ? PPC_MEM_SPE_ANY : 0u));

    if (store) {
        const uint16_t h = U(b, EMU_IR_BSWAP32, GH(b, rd));
        const uint16_t l = U(b, EMU_IR_BSWAP32, G(b, rd));

        (void)emu_ir_emit(b, EMU_IR_STORE, spec, acc, h, 0u, 0u);
        (void)emu_ir_emit(b, EMU_IR_STORE, spec, acc, l, 4u, 0u);
    } else {
        const uint16_t h = U(b, EMU_IR_BSWAP32,
                             emu_ir_emit(b, EMU_IR_LOAD, spec, acc, NOT, 0u, 0u));
        const uint16_t l = U(b, EMU_IR_BSWAP32,
                             emu_ir_emit(b, EMU_IR_LOAD, spec, acc, NOT, 4u, 0u));

        put2(b, rd, h, l);
    }
}

static bool lower_ev_mem(T *t, const I *d, bool store)
{
    B *const b = t->b;
    const uint32_t size = d->size;
    const uint8_t spec = (uint8_t)(EMU_IR_MEM_AUX((size == 2u) ? 2u : 4u, 0u) | PPC_MEM_SPE);

    if (t->c->mmu_on || !b->has_fast || b->fast.size < 16u ||
        (size != 2u && size != 4u && size != 8u) ||
        (size == 2u && !emu_ir_can_lower(EMU_IR_BSWAP16, 0u))) {
        return false;
    }
    const uint16_t base = (d->ra == 0u) ? K(b, 0u) : G(b, d->ra);
    const uint16_t ea = d->idx ? OP(b, EMU_IR_ADD, base, G(b, d->rb)) : ADDK(b, base, d->imm);
    const uint16_t acc = ev_place(b, ea, size, store);

    if (size == 8u) {
        ev_dword(b, d->rd, acc, store, false);
        return true;
    }
    if (size == 4u) {
        if (store) {
            const uint16_t v = ev_word_store(b, d->id, GH(b, d->rd), G(b, d->rd));

            (void)emu_ir_emit(b, EMU_IR_STORE, spec, acc, U(b, EMU_IR_BSWAP32, v), 0u, 0u);
        } else {
            const uint16_t w = U(b, EMU_IR_BSWAP32,
                                 emu_ir_emit(b, EMU_IR_LOAD, spec, acc, NOT, 0u, 0u));
            uint16_t l;
            const uint16_t h = ev_word_load(b, d->id, w, &l);

            put2(b, d->rd, h, l);
        }
        return true;
    }
    /* the halfword splats: one halfword, zero-extended by the load */
    const uint16_t hw = U(b, EMU_IR_BSWAP16, emu_ir_emit(b, EMU_IR_LOAD, spec, acc, NOT, 0u, 0u));
    uint16_t v;

    switch (d->id) {
    case PPC_M_EVLHHESPLAT:
    case PPC_M_EVLHHESPLATX:
        v = SHL(b, hw, 16u);
        break;
    case PPC_M_EVLHHOUSPLAT:
    case PPC_M_EVLHHOUSPLATX:
        v = hw;
        break;
    default: /* evlhhossplat */
        v = U(b, EMU_IR_SEXT16, hw);
        break;
    }
    put2(b, d->rd, v, v);
    return true;
}

#if PPC_SPE2
/*
 * SPE 2.1's loads and stores of eight bytes, evldb and the forms that
 * leave the address in rA among them: the same bytes as evldd's. rA is
 * written last, and not at all where the access left the block.
 */
static bool lower_spe2(T *t, const I *d)
{
    B *const b = t->b;
    const uint32_t op = d->imm;
    const uint32_t how = ppc_spe2_dword(op);
    const bool st = (how & PPC_SPE2_DW_STORE) != 0u;
    const uint32_t rd = (op >> 10) & 31u;
    const uint32_t ra = (op >> 15) & 31u;
    const uint32_t rb = (op >> 20) & 31u;

    if ((t->c->jit_ctx & PPC_CTX_SPE) == 0u || how == 0u || t->c->mmu_on ||
        !b->has_fast || b->fast.size < 16u) {
        return false;
    }
    const uint16_t base = (ra == 0u) ? K(b, 0u) : G(b, ra);
    const uint16_t ea = ((how & PPC_SPE2_DW_X) != 0u) ? OP(b, EMU_IR_ADD, base, G(b, rb))
                                                      : ADDK(b, base, rb * 8u);

    ev_dword(b, rd, ev_place(b, ea, 8u, st), st, !st && (how & PPC_SPE2_DW_B) != 0u);
    if ((how & PPC_SPE2_DW_U) != 0u) {
        P(b, ra, ea);
    }
    return true;
}
#endif

static bool lower_ev(T *t, const I *d)
{
    B *const b = t->b;

    if ((t->c->jit_ctx & PPC_CTX_SPE) == 0u || d->sem != PPC_S_EV) {
        return false;
    }
    switch (d->id) {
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
        return lower_ev_mem(t, d, false);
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
        return lower_ev_mem(t, d, true);
    case PPC_M_EVSPLATI:
        put2(b, d->rd, K(b, d->ui), K(b, d->ui));
        return true;
    case PPC_M_EVSPLATFI:
        put2(b, d->rd, K(b, d->ui << 27), K(b, d->ui << 27));
        return true;
    case PPC_M_EVMRA: {
        const uint16_t ah = GH(b, d->ra);
        const uint16_t al = G(b, d->ra);

        P(b, R_ACCH, ah);
        P(b, R_ACCL, al);
        put2(b, d->rd, ah, al);
        return true;
    }
    case PPC_M_EVSEL: {
        const uint16_t f = G(b, R_CRF(d->crf));
        const uint16_t ah = GH(b, d->ra);
        const uint16_t al = G(b, d->ra);
        const uint16_t bh = GH(b, d->rb);
        const uint16_t bl = G(b, d->rb);

        put2(b, d->rd, ev_pick(b, f, 8u, ah, bh), ev_pick(b, f, 4u, al, bl));
        return true;
    }
    case PPC_M_EVMWSMI:
        return lower_ev_mw(t, d, true, PPC_SPE_MH_ACC_NONE);
    case PPC_M_EVMWSMIA:
        return lower_ev_mw(t, d, true, PPC_SPE_MH_ACC_SET);
    case PPC_M_EVMWSMIAA:
        return lower_ev_mw(t, d, true, PPC_SPE_MH_ACC_ADD);
    case PPC_M_EVMWSMIAN:
        return lower_ev_mw(t, d, true, PPC_SPE_MH_ACC_SUB);
    case PPC_M_EVMWUMI:
        return lower_ev_mw(t, d, false, PPC_SPE_MH_ACC_NONE);
    case PPC_M_EVMWUMIA:
        return lower_ev_mw(t, d, false, PPC_SPE_MH_ACC_SET);
    case PPC_M_EVMWUMIAA:
        return lower_ev_mw(t, d, false, PPC_SPE_MH_ACC_ADD);
    case PPC_M_EVMWUMIAN:
        return lower_ev_mw(t, d, false, PPC_SPE_MH_ACC_SUB);
    case PPC_M_EVADDSMIAAW:
    case PPC_M_EVADDUMIAAW:
        return lower_ev_acc(t, d, false, false, false);
    case PPC_M_EVADDSSIAAW:
        return lower_ev_acc(t, d, false, true, true);
    case PPC_M_EVADDUSIAAW:
        return lower_ev_acc(t, d, false, true, false);
    case PPC_M_EVSUBFSMIAAW:
    case PPC_M_EVSUBFUMIAAW:
        return lower_ev_acc(t, d, true, false, false);
    case PPC_M_EVSUBFSSIAAW:
        return lower_ev_acc(t, d, true, true, true);
    case PPC_M_EVSUBFUSIAAW:
        return lower_ev_acc(t, d, true, true, false);
    case PPC_M_EVMWLUMI:
        return lower_ev_mwl(t, d, PPC_SPE_MH_ACC_NONE, false, false);
    case PPC_M_EVMWLUMIA:
        return lower_ev_mwl(t, d, PPC_SPE_MH_ACC_SET, false, false);
    case PPC_M_EVMWLSMIAAW:
    case PPC_M_EVMWLUMIAAW:
        return lower_ev_mwl(t, d, PPC_SPE_MH_ACC_ADD, false, false);
    case PPC_M_EVMWLSMIANW:
    case PPC_M_EVMWLUMIANW:
        return lower_ev_mwl(t, d, PPC_SPE_MH_ACC_SUB, false, false);
    case PPC_M_EVMWLSSIAAW:
        return lower_ev_mwl(t, d, PPC_SPE_MH_ACC_ADD, true, true);
    case PPC_M_EVMWLSSIANW:
        return lower_ev_mwl(t, d, PPC_SPE_MH_ACC_SUB, true, true);
    case PPC_M_EVMWLUSIAAW:
        return lower_ev_mwl(t, d, PPC_SPE_MH_ACC_ADD, true, false);
    case PPC_M_EVMWLUSIANW:
        return lower_ev_mwl(t, d, PPC_SPE_MH_ACC_SUB, true, false);
    case PPC_M_EVMWHSMF:
        return lower_ev_mwh(t, d, true, true, false, false);
    case PPC_M_EVMWHSMFA:
        return lower_ev_mwh(t, d, true, true, false, true);
    case PPC_M_EVMWHSMI:
        return lower_ev_mwh(t, d, true, false, false, false);
    case PPC_M_EVMWHSMIA:
        return lower_ev_mwh(t, d, true, false, false, true);
    case PPC_M_EVMWHSSF:
        return lower_ev_mwh(t, d, true, true, true, false);
    case PPC_M_EVMWHSSFA:
        return lower_ev_mwh(t, d, true, true, true, true);
    case PPC_M_EVMWHUMI:
        return lower_ev_mwh(t, d, false, false, false, false);
    case PPC_M_EVMWHUMIA:
        return lower_ev_mwh(t, d, false, false, false, true);
    case PPC_M_EVMWSMF:
        return lower_ev_mwf(t, d, false, PPC_SPE_MH_ACC_NONE);
    case PPC_M_EVMWSMFA:
        return lower_ev_mwf(t, d, false, PPC_SPE_MH_ACC_SET);
    case PPC_M_EVMWSMFAA:
        return lower_ev_mwf(t, d, false, PPC_SPE_MH_ACC_ADD);
    case PPC_M_EVMWSMFAN:
        return lower_ev_mwf(t, d, false, PPC_SPE_MH_ACC_SUB);
    case PPC_M_EVMWSSF:
        return lower_ev_mwf(t, d, true, PPC_SPE_MH_ACC_NONE);
    case PPC_M_EVMWSSFA:
        return lower_ev_mwf(t, d, true, PPC_SPE_MH_ACC_SET);
    case PPC_M_EVMWSSFAA:
        return lower_ev_mwf(t, d, true, PPC_SPE_MH_ACC_ADD);
    case PPC_M_EVMWSSFAN:
        return lower_ev_mwf(t, d, true, PPC_SPE_MH_ACC_SUB);
    case PPC_M_EVMHEGSMFAA:
        return lower_ev_mhg(t, d, false, true, true, false);
    case PPC_M_EVMHEGSMFAN:
        return lower_ev_mhg(t, d, false, true, true, true);
    case PPC_M_EVMHEGSMIAA:
        return lower_ev_mhg(t, d, false, true, false, false);
    case PPC_M_EVMHEGSMIAN:
        return lower_ev_mhg(t, d, false, true, false, true);
    case PPC_M_EVMHEGUMIAA:
        return lower_ev_mhg(t, d, false, false, false, false);
    case PPC_M_EVMHEGUMIAN:
        return lower_ev_mhg(t, d, false, false, false, true);
    case PPC_M_EVMHOGSMFAA:
        return lower_ev_mhg(t, d, true, true, true, false);
    case PPC_M_EVMHOGSMFAN:
        return lower_ev_mhg(t, d, true, true, true, true);
    case PPC_M_EVMHOGSMIAA:
        return lower_ev_mhg(t, d, true, true, false, false);
    case PPC_M_EVMHOGSMIAN:
        return lower_ev_mhg(t, d, true, true, false, true);
    case PPC_M_EVMHOGUMIAA:
        return lower_ev_mhg(t, d, true, false, false, false);
    case PPC_M_EVMHOGUMIAN:
        return lower_ev_mhg(t, d, true, false, false, true);
    case PPC_M_EVDIVWS:
        return lower_ev_div(t, d, true);
    case PPC_M_EVDIVWU:
        return lower_ev_div(t, d, false);
    case PPC_M_BRINC:
        return lower_brinc(t, d);
    default: {
        const uint32_t f = ppc_spe_mh_flags(d->id);

        if (f != 0u) {
            return emu_ir_can_lower(EMU_IR_MUL, 0u) && lower_ev_mh(t, d, f);
        }
        break;
    }
    }

    const uint16_t ah = GH(b, d->ra);
    const uint16_t al = G(b, d->ra);
    uint16_t bh = NOT;
    uint16_t bl = NOT;
    uint16_t h;
    uint16_t l;

    switch (d->id) {
    case PPC_M_EVABS:
    case PPC_M_EVNEG:
    case PPC_M_EVCNTLZW:
    case PPC_M_EVCNTLSW:
    case PPC_M_EVEXTSB:
    case PPC_M_EVEXTSH:
    case PPC_M_EVRNDW:
    case PPC_M_EVRLWI:
    case PPC_M_EVSLWI:
    case PPC_M_EVSRWIU:
    case PPC_M_EVSRWIS:
        break;
    default:
        bh = GH(b, d->rb);
        bl = G(b, d->rb);
        break;
    }

    switch (d->id) {
    case PPC_M_EVABS:
        h = ev_abs(b, ah);
        l = ev_abs(b, al);
        break;
    case PPC_M_EVNEG:
        h = U(b, EMU_IR_NEG, ah);
        l = U(b, EMU_IR_NEG, al);
        break;
    case PPC_M_EVADDW:
        h = OP(b, EMU_IR_ADD, ah, bh);
        l = OP(b, EMU_IR_ADD, al, bl);
        break;
    case PPC_M_EVSUBFW:
        h = OP(b, EMU_IR_SUB, bh, ah);
        l = OP(b, EMU_IR_SUB, bl, al);
        break;
    case PPC_M_EVADDIW:
        h = ADDK(b, bh, d->ui);
        l = ADDK(b, bl, d->ui);
        break;
    case PPC_M_EVSUBIFW:
        h = OP(b, EMU_IR_SUB, bh, K(b, d->ui));
        l = OP(b, EMU_IR_SUB, bl, K(b, d->ui));
        break;
    case PPC_M_EVAND:
        h = OP(b, EMU_IR_AND, ah, bh);
        l = OP(b, EMU_IR_AND, al, bl);
        break;
    case PPC_M_EVANDC:
        h = OP(b, EMU_IR_AND, ah, INV(b, bh));
        l = OP(b, EMU_IR_AND, al, INV(b, bl));
        break;
    case PPC_M_EVEQV:
        h = INV(b, OP(b, EMU_IR_XOR, ah, bh));
        l = INV(b, OP(b, EMU_IR_XOR, al, bl));
        break;
    case PPC_M_EVNAND:
        h = INV(b, OP(b, EMU_IR_AND, ah, bh));
        l = INV(b, OP(b, EMU_IR_AND, al, bl));
        break;
    case PPC_M_EVNOR:
        h = INV(b, OP(b, EMU_IR_OR, ah, bh));
        l = INV(b, OP(b, EMU_IR_OR, al, bl));
        break;
    case PPC_M_EVOR:
        h = OP(b, EMU_IR_OR, ah, bh);
        l = OP(b, EMU_IR_OR, al, bl);
        break;
    case PPC_M_EVORC:
        h = OP(b, EMU_IR_OR, ah, INV(b, bh));
        l = OP(b, EMU_IR_OR, al, INV(b, bl));
        break;
    case PPC_M_EVXOR:
        h = OP(b, EMU_IR_XOR, ah, bh);
        l = OP(b, EMU_IR_XOR, al, bl);
        break;
    case PPC_M_EVCNTLZW:
    case PPC_M_EVCNTLSW:
        if (!emu_ir_can_lower(EMU_IR_CLZ, 0u)) {
            return false;
        }
        if (d->id == PPC_M_EVCNTLSW) {
            /* the leading bits equal to the sign: zeros of x ^ sign */
            h = U(b, EMU_IR_CLZ, OP(b, EMU_IR_XOR, ah, OPI(b, EMU_IR_SARI, ah, 31u)));
            l = U(b, EMU_IR_CLZ, OP(b, EMU_IR_XOR, al, OPI(b, EMU_IR_SARI, al, 31u)));
        } else {
            h = U(b, EMU_IR_CLZ, ah);
            l = U(b, EMU_IR_CLZ, al);
        }
        break;
    case PPC_M_EVEXTSB:
        h = U(b, EMU_IR_SEXT8, ah);
        l = U(b, EMU_IR_SEXT8, al);
        break;
    case PPC_M_EVEXTSH:
        h = U(b, EMU_IR_SEXT16, ah);
        l = U(b, EMU_IR_SEXT16, al);
        break;
    case PPC_M_EVRNDW:
        h = ANDK(b, ADDK(b, ah, 0x8000u), 0xFFFF0000u);
        l = ANDK(b, ADDK(b, al, 0x8000u), 0xFFFF0000u);
        break;
    case PPC_M_EVMERGEHI:
        h = ah;
        l = bh;
        break;
    case PPC_M_EVMERGELO:
        h = al;
        l = bl;
        break;
    case PPC_M_EVMERGEHILO:
        h = ah;
        l = bl;
        break;
    case PPC_M_EVMERGELOHI:
        h = al;
        l = bh;
        break;
    case PPC_M_EVRLW:
        h = ev_rotl(b, ah, bh);
        l = ev_rotl(b, al, bl);
        break;
    case PPC_M_EVRLWI:
        h = ev_rotl(b, ah, K(b, d->ui));
        l = ev_rotl(b, al, K(b, d->ui));
        break;
    case PPC_M_EVSLW:
        h = ev_shift(b, EMU_IR_SHL, ah, bh);
        l = ev_shift(b, EMU_IR_SHL, al, bl);
        break;
    case PPC_M_EVSRWU:
        h = ev_shift(b, EMU_IR_SHR, ah, bh);
        l = ev_shift(b, EMU_IR_SHR, al, bl);
        break;
    case PPC_M_EVSRWS:
        h = ev_shift(b, EMU_IR_SAR, ah, bh);
        l = ev_shift(b, EMU_IR_SAR, al, bl);
        break;
    case PPC_M_EVSLWI:
        h = SHL(b, ah, d->ui);
        l = SHL(b, al, d->ui);
        break;
    case PPC_M_EVSRWIU:
        h = SHR(b, ah, d->ui);
        l = SHR(b, al, d->ui);
        break;
    case PPC_M_EVSRWIS:
        h = (d->ui == 0u) ? ah : OPI(b, EMU_IR_SARI, ah, d->ui);
        l = (d->ui == 0u) ? al : OPI(b, EMU_IR_SARI, al, d->ui);
        break;
    case PPC_M_EVCMPEQ:
        ev_cmp(b, d->crf, EMU_IR_C_EQ, ah, bh, al, bl);
        return true;
    case PPC_M_EVCMPGTS:
        ev_cmp(b, d->crf, EMU_IR_C_GT, ah, bh, al, bl);
        return true;
    case PPC_M_EVCMPGTU:
        ev_cmp(b, d->crf, EMU_IR_C_GTU, ah, bh, al, bl);
        return true;
    case PPC_M_EVCMPLTS:
        ev_cmp(b, d->crf, EMU_IR_C_LT, ah, bh, al, bl);
        return true;
    case PPC_M_EVCMPLTU:
        ev_cmp(b, d->crf, EMU_IR_C_LTU, ah, bh, al, bl);
        return true;
    default:
        return false;
    }
    put2(b, d->rd, h, l);
    return true;
}

/*
 * The fields of an SPE instruction in the helper's two constants, or
 * false: the step helper for what does not fit, and for anything the
 * unpacked copy would not read back the same -- checked here, field by
 * field, so a packing mistake declines to the slow path rather than
 * running another instruction.
 */
static bool spe_pack(const I *d, uint32_t *a, uint32_t *aux)
{
    const bool neg = (d->ui & 0x80000000u) != 0u;
    uint32_t sz;
    I u;

    if ((d->sem != PPC_S_EV && d->sem != PPC_S_EVFS) || d->len != 4u ||
        d->id > SPE_ID_MASK) {
        return false;
    }
    switch (d->size) {
    case 0u:
        sz = 0u;
        break;
    case 2u:
        sz = 1u;
        break;
    case 4u:
        sz = 2u;
        break;
    case 8u:
        sz = 3u;
        break;
    default:
        return false;
    }
    *a = (uint32_t)d->id | ((uint32_t)d->rd << 10) | ((uint32_t)d->ra << 15) |
         ((uint32_t)d->rb << 20) | ((uint32_t)(d->crf & 7u) << 25) |
         ((d->idx != 0u) ? SPE_IDX : 0u) | ((d->sem == PPC_S_EVFS) ? SPE_EVFS : 0u) |
         (neg ? SPE_UI_NEG : 0u);
    *aux = SPE_AUX_SET | (d->ui & 31u) | (sz << 5);
    spe_unpack(*a, *aux, &u);
    return u.id == d->id && u.sem == d->sem && u.rd == d->rd && u.ra == d->ra &&
           u.rb == d->rb && u.crf == d->crf && u.idx == d->idx && u.ui == d->ui &&
           u.size == d->size && u.imm == d->imm;
}

/* An SPE instruction through ppc_ir_spe, or the step helper. */
static void lower_spe(T *t, const I *d)
{
    uint32_t a;
    uint32_t aux;

    if (d->sem == PPC_S_SPE2) {
        a = SPE_SPE2 | d->imm;
        aux = SPE_AUX_SET;
    } else if (!spe_pack(d, &a, &aux)) {
        lower_helper(t);
        return;
    }
    g_stats.spe_decoded++;
    (void)emu_ir_emit(t->b, EMU_IR_HELPER_TRAP, (uint8_t)aux, K(t->b, a), K(t->b, t->pc),
                      PPC_HELPER_SPE, 0u);
}

static bool is_efs(const I *d)
{
    return d->sem >= PPC_S_EFSADD && d->sem <= PPC_S_EFSCTH;
}

/*
 * A scalar EFPU instruction, through the FP unit's own helpers: one of
 * the four with an entry of its own, its operands as values, or the
 * rest through ppc_ir_efs with the fields packed.
 */
static void lower_efs(T *t, const I *d)
{
    B *const b = t->b;
    uint32_t h;

    switch (d->sem) {
    case PPC_S_EFSADD:
        h = PPC_HELPER_EFSADD;
        break;
    case PPC_S_EFSSUB:
        h = PPC_HELPER_EFSSUB;
        break;
    case PPC_S_EFSMUL:
        h = PPC_HELPER_EFSMUL;
        break;
    case PPC_S_EFSDIV:
        h = PPC_HELPER_EFSDIV;
        break;
    default:
        (void)emu_ir_emit(b, EMU_IR_HELPER_TRAP, 0u, K(b, efs_op(d)),
                          K(b, t->pc), PPC_HELPER_EFS, 0u);
        return;
    }
    /* In this order: two calls as arguments would be in either. */
    const uint16_t a = G(b, d->ra);
    const uint16_t bv = G(b, d->rb);

    (void)emu_ir_emit(b, EMU_IR_HELPER_TRAP,
                      (uint8_t)(EFS_AUX_SET | d->rd |
                                ((d->len == 2u) ? EFS_AUX_LEN2 : 0u)),
                      a, bv, h, 0u);
}

/*
 * An instruction's bytes, as the interpreter would fetch them -- or
 * false, and the block stops before it.
 *
 * Under a programmed TLB through ppc_mmu_probe_exec, which has no side
 * effects: a miss, a page the current mode may not execute, a page of
 * the other encoding, a VLE page marked little-endian, a Book E
 * instruction at an odd halfword, or a 32-bit VLE one straddling into a
 * page that fails any of those -- all stop the block, and the
 * interpreter, arriving there, raises what the manual says. Stopping is
 * enough because every condition here is a property of the page and the
 * context, and the context and the generation say when a block may no
 * longer rely on them. A Book E page marked E is translated, its words
 * reversed as the interpreter reverses them.
 */
static bool fetch_pa(const ppc_cpu_t *c, uint32_t ea, uint32_t *pa, bool *le)
{
    bool vle = false;

    *le = false;
    if (!c->mmu_on) {
        *pa = ea;
        return true;
    }
    return ppc_mmu_probe_exec(c, ea, pa, &vle, le) && vle == c->vle &&
           !(vle && *le);
}

static bool fetch(const ppc_cpu_t *c, uint32_t pc, uint32_t *insn, uint32_t *len)
{
    uint16_t w0;
    uint16_t w1 = 0u;
    uint32_t pa;
    bool le;

    if (c->mmu_on && !c->vle && (pc & 2u) != 0u) {
        return false; /* ISI[MIF] */
    }
    if (!fetch_pa(c, pc, &pa, &le) ||
        emu_bus_fetch16_be(c->bus, pa, &w0) != EMU_FAULT_NONE) {
        return false;
    }
    *len = c->vle ? ppc_vle_len(w0) : 4u;
    if (*len == 4u) {
        /* Pages are at least 1 KB, so only a halfword at a 1 KB boundary
         * can be on another one. */
        if (c->mmu_on && ((pc + 2u) & 0x3FFu) == 0u) {
            bool le2;

            if (!fetch_pa(c, pc + 2u, &pa, &le2)) {
                return false;
            }
        } else {
            pa += 2u;
        }
        if (emu_bus_fetch16_be(c->bus, pa, &w1) != EMU_FAULT_NONE) {
            return false;
        }
    }
    *insn = ((uint32_t)w0 << 16) | w1;
    if (le) {
        *insn = emu_bswap(*insn, 4u); /* Book E: the whole word */
    }
    return true;
}

uint32_t ppc_ir_translate(emu_cpu_t *cpu, uint32_t pc, emu_ir_block_t *b)
{
    ppc_cpu_t *const c = (ppc_cpu_t *)cpu;
    uint32_t cur = pc;
    uint32_t count = 0u;

    emu_ir_reset(b);
    b->start_pc = pc;
    b->has_fast = ppc_fast_mem(c, &b->fast);
    g_cmp.b = NULL; /* the block buffer is reused: its temps are not these */
    g_so_clear = (c->jit_ctx & PPC_CTX_SO) == 0u;

    while (count < PPC_MAX_BLOCK_INSNS && !b->overflow &&
           b->count + PPC_IR_HEADROOM <= EMU_IR_MAX_INSNS &&
           b->next_temp + PPC_TEMP_HEADROOM <= EMU_IR_MAX_TEMPS) {
        uint32_t insn;
        uint32_t len;
        I d;
        T t;

        /*
         * Before a pc a block already begins at, or did: exit to it, which
         * chains, rather than translate a second copy of the code there
         * (emu_jit_entry_known).
         */
        if (count != 0u && emu_jit_entry_known(cur)) {
            (void)emu_ir_emit(b, EMU_IR_EXIT, 0u, NOT, NOT, cur, 0u);
            break;
        }
        if (!fetch(c, cur, &insn, &len)) {
            break;
        }
        ppc_decode(insn, len, c->vle, &d);
        if (must_decline(&d) || (g_so_clear && sets_so(&d))) {
            g_stats.declined++;
            g_stats.declined_by_sem[d.sem]++;
            break;
        }

        memset(&t, 0, sizeof(t));
        t.b = b;
        t.c = c;
        t.pc = cur;
        t.next = cur + len;
        t.insn = insn;
        {
            const uint32_t mark = b->count;
            const uint32_t mark_temp = b->next_temp;

            if (lower_native(&t, &d)) {
                g_stats.native++;
            } else {
                /* Whatever the attempt emitted, discard: a half-lowered
                 * instruction does not fail, it computes something else. */
                b->count = mark;
                b->next_temp = mark_temp;
                if (g_cmp.b == b && g_cmp.mark > mark) {
                    g_cmp.b = NULL; /* its temps were taken back */
                }
                t.ends = false;
                t.counted = false;
                if (is_efs(&d)) {
                    lower_efs(&t, &d);
                } else if (d.sem == PPC_S_EV || d.sem == PPC_S_EVFS ||
                           d.sem == PPC_S_SPE2) {
                    lower_spe(&t, &d);
                } else {
                    lower_helper(&t);
                }
                g_stats.helper++;
                g_stats.helper_by_sem[d.sem]++;
            }
        }

        cur += len;
        count++;
        if (!t.counted) {
            (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, NOT, NOT, 0u, 0u);
        }
        if (t.ends) {
            break;
        }
        /*
         * pc after every instruction, so that a fault, an interrupt or
         * the interpreter picking up where the block stopped sees the
         * right address -- and so that the *next* instruction's fault
         * records its own.
         */
        (void)emu_ir_emit(b, EMU_IR_SETPC, 0u, NOT, NOT, cur, 0u);
    }

    if (b->overflow || count == 0u) {
        return 0u;
    }
    b->guest_insns = count;
    return count;
}

/* ------------------------------------------------------------------ */
/* What the host's jit.c needs from this frontend                      */
/* ------------------------------------------------------------------ */

static bool ppc_jit_is_idle(emu_cpu_t *cpu)
{
    return ((ppc_cpu_t *)cpu)->state == EMU_STATE_WFI;
}

static bool ppc_jit_wake(emu_cpu_t *cpu)
{
    return ppc_cpu_wake((ppc_cpu_t *)cpu);
}

/*
 * An interrupt, between blocks -- the same function the interpreter
 * calls between instructions, and the same cycle it charges for one.
 */
static bool ppc_jit_take_irq(emu_cpu_t *cpu)
{
    ppc_cpu_t *const c = (ppc_cpu_t *)cpu;

    /* Cleared before the look, not after: a line raised by a host
     * interrupt during it must not be lost to the clear. */
    c->irq_dirty = false;
    if (!ppc_cpu_take_irq(c)) {
        return false;
    }
    c->cycles++;
    return true;
}

/*
 * The processor clock, at block granularity. A block reports how many
 * instructions it retired and they become cycles here; the timers are
 * given them only when that reaches the decrementer's expiry, which is
 * one compare for every block that does not. The cost is latency: the
 * interrupt arrives at the end of the chain of blocks that passed the
 * expiry rather than on the instruction, where the interpreter puts it.
 */
/* Once a block, from emu_jit_run: in ITCM beside it (EMU_HOT_TEXT). */
EMU_HOT_TEXT static void ppc_jit_count(emu_cpu_t *cpu, uint32_t n)
{
    ppc_cpu_t *const c = (ppc_cpu_t *)cpu;

    c->retired += n;
    c->cycles += n;
    if (c->cycles - c->clk_synced >= (uint64_t)ppc_cpu_clock_until(c)) {
        ppc_cpu_sync_clock(c);
    }
}

/*
 * How many more instructions may retire before ppc_jit_count syncs the
 * clock, which is where the decrementer and the SoC's timers fire: the
 * outer limit of the cap's check (emu_jit_ops_t::count_horizon). One
 * instruction is one cycle here, as in the hook. A device that moves
 * the SoC's deadline mid-block sets the interrupt flag already
 * (ppc_cpu_soc_changed), which ends the chain at its next check.
 */
static uint32_t ppc_jit_count_horizon(emu_cpu_t *cpu)
{
    const ppc_cpu_t *const c = (const ppc_cpu_t *)cpu;
    const uint64_t until = ppc_cpu_clock_until(c);
    const uint64_t since = c->cycles - c->clk_synced;

    return (since >= until) ? 0u : (uint32_t)(until - since);
}

/*
 * The interpreter ran: an icbi may have asked for the cache to go.
 *
 * Every core's, because icbi reaches every processor's instruction cache
 * and what the others owe is a context synchronisation alone: Power ISA
 * Book II 1.8, case 2, where the program waiting for the writer's flag
 * runs an isync and then the new code. So each looks for the other's
 * request here, which is after its isync -- and its rfi, sc and mtmsr,
 * which synchronise as well and are the interpreter's too. It flushed the
 * calling core's own blocks and the other ran the code it had replaced
 * (tests/guest/ppc/smp.c, rewritten-by-core0: 49 of 50).
 */
static void ppc_jit_after_interp(emu_cpu_t *cpu)
{
    ppc_cpu_t *const c = (ppc_cpu_t *)cpu;

    if (c->jit_flush) {
        c->jit_flush = false;
        emu_jit_flush_all();
        c->jit_nwin = 0u; /* no block holds a window now */
    }
    emu_jit_flush_pending();
    c->jit_ctx = ppc_cpu_ctx(c);
}

static void ppc_jit_bind(emu_cpu_t *cpu, emu_jit_hot_t *out)
{
    ppc_cpu_t *const c = (ppc_cpu_t *)cpu;

    c->jit_ctx = ppc_cpu_ctx(c);
    out->pc = &c->pc;
    out->state = (const uint8_t *)&c->state;
    out->generation = &ppc_jit_gen;
    out->context = &c->jit_ctx;
    out->irq_pending = &c->irq_dirty;
    out->charged = &c->ir_traps;
    /*
     * Nothing blocks. Under a programmed TLB the translator fetches
     * through it, accesses go through a page window or the helper, and
     * the context and the generation keep a block from outliving what
     * it was built under;
     * see docs/frontend/ppc.md. This pointed at mmu_on, which sent the
     * whole run to the interpreter from the first tlbwe.
     */
    out->blocked = NULL;
}

const emu_ir_frontend_t ppc_ir_frontend = {
    .name = "ppc",
    .translate = ppc_ir_translate,
    .target = &ppc_ir_target,
    .bind = ppc_jit_bind,
    .interp = &ppc_backend_interp,
    .is_idle = ppc_jit_is_idle,
    .wake = ppc_jit_wake,
    .take_irq = ppc_jit_take_irq,
    .count = ppc_jit_count,
    .after_interp = ppc_jit_after_interp,
    .code_bytes = EMU_HOST_JIT_CODE_BYTES,
    /* r0-r31, pc, and CR/XER/LR/CTR beyond the bus pointer between. */
    .diff_state_bytes = (uint32_t)offsetof(ppc_cpu_t, msr),
};

#endif /* EMU_HAVE_JIT */
