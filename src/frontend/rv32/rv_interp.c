/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rv_interp.c - Threaded RV32 interpreter.
 *
 * One instruction per loop iteration:
 *
 *   1. take a pending interrupt, if any
 *   2. fetch (one or two 16-bit parcels)
 *   3. expand compressed encodings to their 32-bit equivalent
 *   4. execute
 *
 * Dispatch is a switch on inst[6:2]. Because the low two bits of a 32-bit
 * instruction are always 0b11, dropping them yields a dense 0..31 index
 * that GCC lowers to a jump table, which is what a hand-written computed
 * goto would produce anyway.
 *
 * Traps unwind through the TRAP() macro rather than by returning error
 * codes up a call chain: it restores pc to the faulting instruction (so
 * mepc is right), enters the trap, and continues the loop.
 */

#include "rv32/rv_backend.h"
#include "rv32/rv_decode.h"
#include "rv32/rv_hart.h"
#include "rv32/rv_trace.h"
#include "rv32/rv_vec.h"

#if EMU_PAIR_STATS
#include "rv32/rv_pairstats.h"
#endif

/* ------------------------------------------------------------------ */
/* Register file helpers                                               */
/* ------------------------------------------------------------------ */

/*
 * x0 reads as zero and discards writes. Writing unconditionally and then
 * clearing x0 costs one extra store but avoids a mispredictable branch on
 * every register write, which is the better trade on an in-order M-class
 * core.
 */
static EMU_ALWAYS_INLINE void wr(rv_hart_t *h, uint32_t rd, uint32_t v)
{
    h->x[rd] = v;
    h->x[0] = 0u;
}

/* ------------------------------------------------------------------ */
/* M extension helpers                                                 */
/* ------------------------------------------------------------------ */

#if RV_EXT_M
static EMU_ALWAYS_INLINE uint32_t mulh_ss(int32_t a, int32_t b)
{
    return (uint32_t)(((int64_t)a * (int64_t)b) >> 32);
}

static EMU_ALWAYS_INLINE uint32_t mulh_su(int32_t a, uint32_t b)
{
    /* b is zero-extended before the multiply, so the product fits in 64 bits. */
    return (uint32_t)(((int64_t)a * (int64_t)(uint64_t)b) >> 32);
}

static EMU_ALWAYS_INLINE uint32_t mulh_uu(uint32_t a, uint32_t b)
{
    return (uint32_t)(((uint64_t)a * (uint64_t)b) >> 32);
}

#endif /* RV_EXT_M */

/* ------------------------------------------------------------------ */
/* Zbb and Zbc helpers                                                 */
/* ------------------------------------------------------------------ */

/* clz, ctz, the rotates, orc.b and the carry-less multiplies: shared
 * with the translator's helper, so they live in a header. */
#include "rv32/rv_bitmanip.h"
#include "rv32/rv_crypto.h"

/* ------------------------------------------------------------------ */
/* Control-transfer target validation                                  */
/* ------------------------------------------------------------------ */

/* With C, targets need 2-byte alignment; without it, 4-byte. */
#if RV_EXT_C
#define TARGET_ALIGN_MASK 1u
#else
#define TARGET_ALIGN_MASK 3u
#endif

/* ------------------------------------------------------------------ */
/* The interpreter                                                     */
/* ------------------------------------------------------------------ */

/*
 * When RV_INTERP_RAMFUNC is set the run loop is placed in .ramfunc, which
 * the link script maps into SRAM with a load address in flash. noinline
 * keeps it from being folded back into a caller that lives in flash.
 * Otherwise it goes where the platform puts interpreter loops
 * (EMU_INTERP_TEXT: the F746's ITCM), which is nothing elsewhere.
 */
#if RV_INTERP_RAMFUNC
#define RV_INTERP_SECTION __attribute__((section(".ramfunc"), noinline))
#else
#define RV_INTERP_SECTION EMU_INTERP_TEXT
#endif

#if RV_HAVE_DTLB
/*
 * The walk and PMP for a fetch's first halfword, answered from the fetch
 * table when it holds the page, and the table offered the page when not.
 *
 * One call where the loop made two, and nothing else about the loop
 * changed -- which is the point. A version that read instructions from
 * the table's host pointer inside the loop, with labels into its decode
 * to share the 16-bit expansion, cost M-mode CoreMark 7.7% on the F746
 * (102.28 to 110.16 host cycles an instruction) with the loop the same
 * size, its placement making no difference, and an instruction count on
 * x86-64 calling it free. The bus's own RAM cache serves the bytes.
 */
static EMU_NOINLINE rv_exc_t fetch_check(rv_hart_t *h, uint32_t pc,
                                         uint32_t *fpc)
{
    const emu_dtlb_entry_t *const e = rv_itlb_entry(h, pc);
    const uint32_t vpn = pc >> EMU_DTLB_PAGE_SHIFT;

    if (e != NULL && e->read == vpn) {
        *fpc = pc + (uint32_t)e->addend;
        return RV_EXC_NONE;
    }
#if RV_EXT_SV32
    if (h->vm_active) {
        const rv_exc_t t = rv_mmu_translate(h, pc, EMU_ACC_FETCH, fpc);
        if (t != RV_EXC_NONE) {
            return t;
        }
    }
#endif
#if RV_EXT_PMP
    if (h->pmp_active && !rv_pmp_check(h, *fpc, 2u, EMU_ACC_FETCH)) {
        return RV_EXC_INSN_ACCESS_FAULT;
    }
#endif
    /*
     * Allowed the slow way: offer the page, unless the fill has refused
     * it already -- for code it cannot hold, that is every instruction.
     */
    if (e != NULL && e->write != vpn) {
        rv_itlb_fill(h, pc, *fpc);
    }
    return RV_EXC_NONE;
}

#if RV_EXT_PMP
/*
 * PMP for a 32-bit instruction's second halfword: nothing to ask when
 * the table holds the page and the halfword is in it.
 */
static EMU_NOINLINE bool fetch_pmp2(const rv_hart_t *h, uint32_t pc,
                                    uint32_t fpc2)
{
    uint32_t pa;

    if ((pc & (RV_PAGE_SIZE - 1u)) != RV_PAGE_SIZE - 2u &&
        rv_itlb_lookup(h, pc, &pa)) {
        return true;
    }
    return rv_pmp_check(h, fpc2, 2u, EMU_ACC_FETCH);
}
#endif /* RV_EXT_PMP */
#endif

static RV_INTERP_SECTION emu_run_reason_t interp_run(rv_hart_t *h,
                                                     uint32_t budget,
                                                     uint32_t *retired)
{
    uint32_t done = 0;
    emu_run_reason_t reason = EMU_RUN_BUDGET;

    /*
     * pc is kept in a local across the loop and written back to the hart
     * only on exit or on a trap. `pc` is the address of the instruction
     * being executed; `next` is where control goes if it completes.
     */
    uint32_t pc = h->pc;
    uint32_t next;

    /*
     * A parked hart is handled once here rather than tested inside the
     * dispatch loop: it has nothing to execute, so carrying the test
     * through the loop would cost a load per instruction to serve a case
     * that cannot occur while the loop is running.
     */
    if (EMU_UNLIKELY(h->state == EMU_STATE_WFI)) {
        if (!rv_hart_wfi_wake(h)) {
            if (retired != NULL) {
                *retired = 0u;
            }
            return EMU_RUN_WFI;
        }
        h->state = EMU_STATE_RUNNING;
#if RV_LAZY_IRQ_CHECK
        h->irq_dirty = true; /* let the loop below deliver it */
#endif
    }

/*
 * Enter a trap. mepc must be the faulting instruction, so restore pc.
 * The instruction has not retired: see rv_hart_trap_unretire.
 */
#define TRAP(cause_, tval_)                                                    \
    do {                                                                       \
        h->pc = pc;                                                            \
        rv_hart_trap_unretire(h, (cause_), (tval_));                           \
        pc = h->pc;                                                            \
        goto retired_insn;                                                     \
    } while (0)

    while (done < budget) {
        /*
         * Set when this instruction wrote mcycle or minstret. The spec is
         * explicit that for counters updated as a side effect of execution,
         * "if a CSR access instruction writes such a CSR, the write is done
         * instead of the increment" -- so a write has to suppress this
         * instruction's own increment, or `csrw minstret, 0` would read
         * back as 1.
         */
        uint32_t ctr_written = 0u;
#define CTR_CYCLE 1u
#define CTR_INSTRET 2u

        /*
         * x0 is hardwired zero, and this is where that is guaranteed.
         *
         * wr() clears it after every register write, which keeps it
         * canonical for as long as the interpreter is the only thing
         * running. It is not: a JIT block may leave the slot dirty, and
         * it costs nothing to notice because the translated code never
         * *reads* it -- EMU_IR_GET of x0 emits an immediate zero rather
         * than a load, and EMU_IR_PUT to x0 is declined. So a block can
         * scribble on x[0] and run perfectly, and the damage appears
         * only once control falls back here and an interpreted
         * instruction reads x0 as a source.
         *
         * That is exactly how it presented: I-add-00 failed on its first
         * check, on `add x28, x0, x29`, with the result too large by the
         * garbage sitting in the slot. Clearing after the write is one
         * instruction too late for the instruction that reads it first.
         *
         * One unconditional store per instruction, for the same reason
         * wr() makes the same trade: a branch here would be
         * mispredictable and this is not.
         */
        h->x[0] = 0u;

        /* One test covers both halt and WFI; neither can continue here. */
        if (EMU_UNLIKELY(h->state != EMU_STATE_RUNNING)) {
            reason =
                (h->state == EMU_STATE_HALTED) ? EMU_RUN_HALTED : EMU_RUN_WFI;
            break;
        }

        /* --- 1. interrupts ------------------------------------------- */
        /*
         * Evaluating delivery means reading mstatus, mip and mie and
         * combining them; doing that per instruction was measurable. The
         * dirty flag reduces it to one load and a predictable branch in
         * the common case.
         *
         * The flag is cleared before evaluating, not after: a device or an
         * ARM interrupt handler can set it while the evaluation runs, and
         * clearing afterwards would discard that.
         */
#if RV_LAZY_IRQ_CHECK
        if (EMU_UNLIKELY(h->irq_dirty))
#endif
        {
#if RV_LAZY_IRQ_CHECK
            rv_hart_irq_look(h);
#endif
            const rv_exc_t irq = rv_hart_pending_irq(h);
            if (EMU_UNLIKELY(irq != RV_EXC_NONE)) {
                /*
                 * An interrupt resumes a WFI-parked hart, and mepc must
                 * point at the instruction *after* the WFI so it is not
                 * re-executed on mret.
                 */
                h->state = EMU_STATE_RUNNING;
                h->pc = pc;
                /* Nothing retired: see rv_hart_trap_unretire. */
                rv_hart_trap_unretire(h, RV_CAUSE_INTERRUPT | irq, 0u);
                pc = h->pc;
                goto retired_insn;
            }
        }

        /* --- 2. fetch ------------------------------------------------ */
        uint32_t insn;
        unsigned len;
        {
            if (EMU_UNLIKELY((pc & TARGET_ALIGN_MASK) != 0u)) {
                /* Every control transfer validates its target, so this can
                 * only happen if something wrote a bad pc directly. */
                TRAP(RV_EXC_INSN_MISALIGNED, pc);
            }

            /*
             * Everything that can refuse a fetch, behind one test.
             *
             * Both of these are almost always false, and this is the
             * hottest sequence in the emulator -- one instruction pays it
             * per fetch whether or not the guest uses either feature.
             * Testing them separately measured 9.3% on CoreMark, which arms
             * neither; folding them into one flag puts the second feature
             * on the first one's branch for nothing.
             */
            /*
             * The address the bus is actually given. It differs from pc
             * only under translation, but it has to be a separate variable
             * even so: every fault below reports the *virtual* address in
             * mtval, so pc must survive untouched.
             */
            uint32_t fpc = pc;

            if (EMU_UNLIKELY(h->fetch_guard)) {
#if RV_EXT_SDTRIG
                /*
                 * An execute trigger fires before the instruction runs, so
                 * mepc points at it rather than past it -- the handler is
                 * expected to step over or resume it deliberately. It
                 * watches virtual addresses, so it goes before the walk.
                 * First the trace actions of the instruction before,
                 * which has retired (rv_trig.c).
                 */
                if (h->trig_active && rv_trig_fetch(h, pc)) {
                    TRAP(RV_EXC_BREAKPOINT, pc);
                }
#endif
#if RV_HAVE_DTLB
                /* The walk and PMP, through the fetch table. */
                {
                    const rv_exc_t t = fetch_check(h, pc, &fpc);
                    if (EMU_UNLIKELY(t != RV_EXC_NONE)) {
                        TRAP(t, pc);
                    }
                }
#else
#if RV_EXT_SV32
                if (h->vm_active) {
                    const rv_exc_t t =
                        rv_mmu_translate(h, pc, EMU_ACC_FETCH, &fpc);
                    if (EMU_UNLIKELY(t != RV_EXC_NONE)) {
                        TRAP(t, pc);
                    }
                }
#endif
#if RV_EXT_PMP
                /* PMP describes physical memory, so it sees the translated
                 * address, not the one the guest branched to. */
                if (h->pmp_active && !rv_pmp_check(h, fpc, 2u, EMU_ACC_FETCH)) {
                    TRAP(RV_EXC_INSN_ACCESS_FAULT, pc);
                }
#endif
#endif
                /* E-Trace: the instruction at its fetch (rv_trace.c). */
                if (h->etrace != 0u) {
                    rv_trace_fetch(h, pc, fpc);
                }
            }

            uint16_t lo;
            emu_fault_t f = emu_bus_fetch16(h->bus, fpc, &lo);
            if (EMU_UNLIKELY(f != EMU_FAULT_NONE)) {
                TRAP(rv_exc_from_fault(f), pc);
            }

            if (rv_is_32bit(lo)) {
                uint16_t hi;
                uint32_t fpc2 = fpc + 2u;
#if RV_EXT_SV32
                /*
                 * A 32-bit instruction two bytes from the end of a page has
                 * its halves in two different pages, and the second may be
                 * unmapped while the first is fine. Translating it
                 * separately is not defensive -- it is the only way the
                 * second half is reachable at all once the pages stop being
                 * adjacent in physical memory.
                 */
                if (EMU_UNLIKELY(h->vm_active && (pc & (RV_PAGE_SIZE - 1u)) ==
                                                     RV_PAGE_SIZE - 2u)) {
                    const rv_exc_t t =
                        rv_mmu_translate(h, pc + 2u, EMU_ACC_FETCH, &fpc2);
                    if (EMU_UNLIKELY(t != RV_EXC_NONE)) {
                        TRAP(t, pc + 2u);
                    }
                }
#endif
#if RV_EXT_PMP
                /*
                 * The second halfword needs its own check only when it can
                 * fall in a different entry from the first. Every PMP bound
                 * is a multiple of four bytes, so that is exactly when the
                 * instruction is not 4-byte aligned -- which C code almost
                 * never is, so this costs an already-live register test
                 * rather than a second walk.
                 */
#if RV_HAVE_DTLB
                if (EMU_UNLIKELY(h->pmp_active && (pc & 2u) != 0u) &&
                    !fetch_pmp2(h, pc, fpc2)) {
#else
                if (EMU_UNLIKELY(h->pmp_active && (pc & 2u) != 0u) &&
                    !rv_pmp_check(h, fpc2, 2u, EMU_ACC_FETCH)) {
#endif
                    TRAP(RV_EXC_INSN_ACCESS_FAULT, pc + 2u);
                }
#endif
                f = emu_bus_fetch16(h->bus, fpc2, &hi);
                if (EMU_UNLIKELY(f != EMU_FAULT_NONE)) {
                    TRAP(rv_exc_from_fault(f), pc + 2u);
                }
                insn = (uint32_t)lo | ((uint32_t)hi << 16);
                len = 4u;
            } else {
#if RV_EXT_C
                insn = rv_decode_expand_c(lo);
                len = 2u;
                if (EMU_UNLIKELY(insn == 0u)) {
                    /* Reserved or unsupported encoding. mtval carries the
                     * original 16-bit instruction, not the expansion. */
                    TRAP(RV_EXC_ILLEGAL_INSN, lo);
                }
#else
                TRAP(RV_EXC_ILLEGAL_INSN, lo);
#endif
            }
        }

#if EMU_ENABLE_TRACE
        if (h->trace != NULL) {
            h->trace((emu_cpu_t *)h, pc, insn, len, h->trace_user);
        }
#endif

#if EMU_PAIR_STATS
        /*
         * Measurement scaffolding, like RV_JIT_HOT_REG_STATS: histogram
         * adjacent executed instruction pairs, to decide whether fusing
         * any of them in the translator could pay. Off by default; it
         * costs a table update per instruction.
         */
        emu_pair_note(&rv_pair_ops, pc, insn, len);
        rv_ext_note(insn, len);
#endif

        next = pc + len;

        /* --- 3. execute ---------------------------------------------- */
        switch ((insn >> 2) & 0x1Fu) {

        /* ---------------- LUI / AUIPC ---------------- */
        case OP_LUI >> 2:
            wr(h, rv_rd(insn), rv_imm_u(insn));
            break;

        case OP_AUIPC >> 2:
            wr(h, rv_rd(insn), pc + rv_imm_u(insn));
            break;

        /* ---------------- jumps ---------------- */
        case OP_JAL >> 2: {
            const uint32_t target = pc + (uint32_t)rv_imm_j(insn);
            if (EMU_UNLIKELY((target & TARGET_ALIGN_MASK) != 0u)) {
                TRAP(RV_EXC_INSN_MISALIGNED, target);
            }
            wr(h, rv_rd(insn), next);
            next = target;
            break;
        }

        case OP_JALR >> 2: {
            if (EMU_UNLIKELY(rv_funct3(insn) != 0u)) {
                TRAP(RV_EXC_ILLEGAL_INSN, insn);
            }
            /* The low bit of the computed target is cleared, not faulted. */
            const uint32_t target =
                (h->x[rv_rs1(insn)] + (uint32_t)rv_imm_i(insn)) & ~1u;
            if (EMU_UNLIKELY((target & TARGET_ALIGN_MASK) != 0u)) {
                TRAP(RV_EXC_INSN_MISALIGNED, target);
            }
            /* rd is written after rs1 is read: they may be the same register. */
            wr(h, rv_rd(insn), next);
            next = target;
            break;
        }

        /* ---------------- branches ---------------- */
        case OP_BRANCH >> 2: {
            const uint32_t a = h->x[rv_rs1(insn)];
            const uint32_t b = h->x[rv_rs2(insn)];
            bool taken;

            switch (rv_funct3(insn)) {
            case 0:
                taken = (a == b);
                break; /* BEQ  */
            case 1:
                taken = (a != b);
                break; /* BNE  */
            case 4:
                taken = ((int32_t)a < (int32_t)b);
                break; /* BLT  */
            case 5:
                taken = ((int32_t)a >= (int32_t)b);
                break; /* BGE  */
            case 6:
                taken = (a < b);
                break; /* BLTU */
            case 7:
                taken = (a >= b);
                break; /* BGEU */
            default:
                TRAP(RV_EXC_ILLEGAL_INSN, insn);
            }

            if (taken) {
                const uint32_t target = pc + (uint32_t)rv_imm_b(insn);
                if (EMU_UNLIKELY((target & TARGET_ALIGN_MASK) != 0u)) {
                    TRAP(RV_EXC_INSN_MISALIGNED, target);
                }
                next = target;
            }
            break;
        }

        /* ---------------- loads ---------------- */
        case OP_LOAD >> 2: {
            const uint32_t addr = h->x[rv_rs1(insn)] + (uint32_t)rv_imm_i(insn);
            uint32_t size, v;
            bool sx;

            switch (rv_funct3(insn)) {
            case 0:
                size = 1u;
                sx = true;
                break; /* LB  */
            case 1:
                size = 2u;
                sx = true;
                break; /* LH  */
            case 2:
                size = 4u;
                sx = false;
                break; /* LW  */
            case 4:
                size = 1u;
                sx = false;
                break; /* LBU */
            case 5:
                size = 2u;
                sx = false;
                break; /* LHU */
            default:
                TRAP(RV_EXC_ILLEGAL_INSN, insn);
            }

            const rv_exc_t exc = rv_hart_load(h, addr, size, sx, &v);
            if (EMU_UNLIKELY(exc != RV_EXC_NONE)) {
                TRAP(exc, addr);
            }
            wr(h, rv_rd(insn), v);
            break;
        }

        /* ---------------- stores ---------------- */
        case OP_STORE >> 2: {
            const uint32_t addr = h->x[rv_rs1(insn)] + (uint32_t)rv_imm_s(insn);
            const uint32_t v = h->x[rv_rs2(insn)];
            uint32_t size;

            switch (rv_funct3(insn)) {
            case 0:
                size = 1u;
                break; /* SB */
            case 1:
                size = 2u;
                break; /* SH */
            case 2:
                size = 4u;
                break; /* SW */
            default:
                TRAP(RV_EXC_ILLEGAL_INSN, insn);
            }

            const rv_exc_t exc = rv_hart_store(h, addr, size, v);
            if (EMU_UNLIKELY(exc != RV_EXC_NONE)) {
                TRAP(exc, addr);
            }
            break;
        }

        /* ---------------- register-immediate ALU ---------------- */
        case OP_IMM >> 2: {
            const uint32_t a = h->x[rv_rs1(insn)];
            const int32_t imm = rv_imm_i(insn);
            const uint32_t rd = rv_rd(insn);

            switch (rv_funct3(insn)) {
            case 0:
                wr(h, rd, a + (uint32_t)imm);
                break; /* ADDI  */
            case 2:
                wr(h, rd, (int32_t)a < imm);
                break; /* SLTI  */
            case 3:
                wr(h, rd, a < (uint32_t)imm);
                break; /* SLTIU */
            case 4:
                wr(h, rd, a ^ (uint32_t)imm);
                break; /* XORI  */
            case 6:
                wr(h, rd, a | (uint32_t)imm);
                break; /* ORI   */
            case 7:
                wr(h, rd, a & (uint32_t)imm);
                break; /* ANDI  */

            case 1: { /* SLLI, and the Zbb unary ops sharing its slot */
                /*
                 * SLLI is tested first because it is overwhelmingly the
                 * common case: putting the Zbb decode ahead of it made
                 * every shift pay an extra funct7 compare, which cost more
                 * than Zbb saved.
                 */
                const uint32_t f7i = rv_funct7(insn);
                if (EMU_LIKELY(f7i == 0u)) {
                    wr(h, rd, a << rv_rs2(insn));
                    break;
                }
#if RV_EXT_ZBB
                if (f7i == 0x30u) {
                    switch (rv_rs2(insn)) {
                    case 0:
                        wr(h, rd, zbb_clz(a));
                        break; /* clz    */
                    case 1:
                        wr(h, rd, zbb_ctz(a));
                        break; /* ctz    */
                    case 2:
                        wr(h, rd, (uint32_t)__builtin_popcount(a));
                        break;
                    case 4:
                        wr(h, rd, (uint32_t)(int8_t)a);
                        break; /* sext.b */
                    case 5:
                        wr(h, rd, (uint32_t)(int16_t)a);
                        break; /* sext.h */
                    default:
                        TRAP(RV_EXC_ILLEGAL_INSN, insn);
                    }
                    break;
                }
#endif
#if RV_EXT_ZBS
                /* Single-bit immediate forms; shamt is the rs2 field. */
                if (f7i == 0x14u) {
                    wr(h, rd, a | (1u << rv_rs2(insn)));
                    break;
                }
                if (f7i == 0x24u) {
                    wr(h, rd, a & ~(1u << rv_rs2(insn)));
                    break;
                }
                if (f7i == 0x34u) {
                    wr(h, rd, a ^ (1u << rv_rs2(insn)));
                    break;
                }
#endif
#if RV_EXT_ZK
                { /* zip, sha256*, sm3p*: rs2 part of the encoding */
                    uint32_t v;

                    if (rv_crypto_exec(insn, a, 0u, &v)) {
                        wr(h, rd, v);
                        break;
                    }
                }
#endif
                TRAP(RV_EXC_ILLEGAL_INSN, insn);
            }

            case 5: { /* SRLI / SRAI, plus Zbb rori / orc.b / rev8 */
                const uint32_t f7i = rv_funct7(insn);
                if (EMU_LIKELY(f7i == 0u)) {
                    wr(h, rd, a >> rv_rs2(insn));
                    break;
                }
                if (f7i == 0x20u) {
                    wr(h, rd, (uint32_t)((int32_t)a >> rv_rs2(insn)));
                    break;
                }
#if RV_EXT_ZBB
                /* orc.b is imm 0x287 and rev8 is 0x698; neither collides
                 * with the shift funct7 values, so one compare each. */
                if (f7i == 0x30u) {
                    wr(h, rd, zbb_ror(a, rv_rs2(insn))); /* rori  */
                    break;
                }
                if (f7i == 0x14u && rv_rs2(insn) == 7u) {
                    wr(h, rd, zbb_orcb(a)); /* orc.b */
                    break;
                }
                if (f7i == 0x34u && rv_rs2(insn) == 24u) {
                    wr(h, rd, __builtin_bswap32(a)); /* rev8  */
                    break;
                }
#endif
#if RV_EXT_ZBS
                if (f7i == 0x24u) {
                    wr(h, rd, (a >> rv_rs2(insn)) & 1u); /* bexti */
                    break;
                }
#endif
#if RV_EXT_ZK
                { /* brev8, unzip */
                    uint32_t v;

                    if (rv_crypto_exec(insn, a, 0u, &v)) {
                        wr(h, rd, v);
                        break;
                    }
                }
#endif
                TRAP(RV_EXC_ILLEGAL_INSN, insn);
            }

            default:
                TRAP(RV_EXC_ILLEGAL_INSN, insn);
            }
            break;
        }

        /* ---------------- register-register ALU ---------------- */
        case OP_OP >> 2: {
            const uint32_t a = h->x[rv_rs1(insn)];
            const uint32_t b = h->x[rv_rs2(insn)];
            const uint32_t rd = rv_rd(insn);
            const uint32_t f7 = rv_funct7(insn);
            const uint32_t f3 = rv_funct3(insn);

            if (f7 == 0u) {
                switch (f3) {
                case 0:
                    wr(h, rd, a + b);
                    break; /* ADD  */
                case 1:
                    wr(h, rd, a << (b & 0x1Fu));
                    break; /* SLL  */
                case 2:
                    wr(h, rd, (int32_t)a < (int32_t)b);
                    break; /* SLT  */
                case 3:
                    wr(h, rd, a < b);
                    break; /* SLTU */
                case 4:
                    wr(h, rd, a ^ b);
                    break; /* XOR  */
                case 5:
                    wr(h, rd, a >> (b & 0x1Fu));
                    break; /* SRL  */
                case 6:
                    wr(h, rd, a | b);
                    break; /* OR   */
                default:
                    wr(h, rd, a & b);
                    break; /* AND  */
                }
            } else if (f7 == 0x20u) {
                if (f3 == 0u) {
                    wr(h, rd, a - b); /* SUB */
                } else if (f3 == 5u) {
                    wr(h, rd, (uint32_t)((int32_t)a >> (b & 0x1Fu))); /* SRA */
                }
#if RV_EXT_ZBB
                else if (f3 == 7u) {
                    wr(h, rd, a & ~b);
                } /* andn */
                else if (f3 == 6u) {
                    wr(h, rd, a | ~b);
                } /* orn  */
                else if (f3 == 4u) {
                    wr(h, rd, ~(a ^ b));
                } /* xnor */
#endif
                else {
                    TRAP(RV_EXC_ILLEGAL_INSN, insn);
                }
            }
#if RV_EXT_ZBB || RV_EXT_ZBC
            else if (f7 == 0x05u) {
                /* Zbb's min/max and Zbc's clmul share this funct7, so they
                 * are decoded together: a separate branch further down the
                 * chain would never be reached.
                 *
                 * Together, but each under its own gate. The whole
                 * switch used to sit inside RV_EXT_ZBB, so a build with
                 * Zbc and without Zbb advertised carry-less multiply in
                 * its ISA string and trapped on every one. */
                switch (f3) {
#if RV_EXT_ZBB
                case 4:
                    wr(h, rd, ((int32_t)a < (int32_t)b) ? a : b);
                    break; /* min  */
                case 5:
                    wr(h, rd, (a < b) ? a : b);
                    break; /* minu */
                case 6:
                    wr(h, rd, ((int32_t)a > (int32_t)b) ? a : b);
                    break; /* max  */
                case 7:
                    wr(h, rd, (a > b) ? a : b);
                    break; /* maxu */
#endif
#if RV_EXT_ZBC
                case 1:
                    wr(h, rd, zbc_clmul(a, b));
                    break;
                case 2:
                    wr(h, rd, zbc_clmulr(a, b));
                    break;
                case 3:
                    wr(h, rd, zbc_clmulh(a, b));
                    break;
#endif
                default:
                    TRAP(RV_EXC_ILLEGAL_INSN, insn);
                }
            }
#endif
#if RV_EXT_ZBB
            else if (f7 == 0x30u) {
                if (f3 == 1u) {
                    wr(h, rd, zbb_rol(a, b));
                } /* rol */
                else if (f3 == 5u) {
                    wr(h, rd, zbb_ror(a, b));
                } /* ror */
                else {
                    TRAP(RV_EXC_ILLEGAL_INSN, insn);
                }
            } else if (f7 == 0x04u && f3 == 4u && rv_rs2(insn) == 0u) {
                wr(h, rd, a & 0xFFFFu); /* zext.h */
            }
#endif
#if RV_EXT_ZBA
            else if (f7 == 0x10u && (f3 == 2u || f3 == 4u || f3 == 6u)) {
                /* sh1add / sh2add / sh3add: rd = (rs1 << n) + rs2 */
                wr(h, rd, (a << (f3 >> 1)) + b);
            }
#endif
#if RV_EXT_ZBS
            else if (f7 == 0x14u && f3 == 1u) {
                wr(h, rd, a | (1u << (b & 31u)));
            } else if (f7 == 0x24u && f3 == 1u) {
                wr(h, rd, a & ~(1u << (b & 31u)));
            } else if (f7 == 0x34u && f3 == 1u) {
                wr(h, rd, a ^ (1u << (b & 31u)));
            } else if (f7 == 0x24u && f3 == 5u) {
                wr(h, rd, (a >> (b & 31u)) & 1u);
            }
#endif
#if RV_EXT_ZICOND
            else if (f7 == 0x07u && (f3 == 5u || f3 == 7u)) {
                /*
                 * czero.eqz (f3 5) and czero.nez (f3 7): rd is rs1, or
                 * zero when rs2 is -- respectively is not -- zero. The
                 * whole of Zicond, and the whole of funct7 0x07: every
                 * other funct3 under it is reserved and falls through
                 * to the illegal-instruction arm below.
                 */
                wr(h, rd, ((b == 0u) == (f3 == 5u)) ? 0u : a);
            }
#endif
#if RV_EXT_M
            else if (f7 == 1u) {
                switch (f3) {
                case 0:
                    wr(h, rd, a * b);
                    break; /* MUL    */
                case 1:
                    wr(h, rd, mulh_ss((int32_t)a, (int32_t)b));
                    break; /* MULH   */
                case 2:
                    wr(h, rd, mulh_su((int32_t)a, b));
                    break; /* MULHSU */
                case 3:
                    wr(h, rd, mulh_uu(a, b));
                    break; /* MULHU  */
                case 4:
                    wr(h, rd, rv_div_s((int32_t)a, (int32_t)b));
                    break; /* DIV    */
                case 5:
                    wr(h, rd, rv_div_u(a, b));
                    break; /* DIVU   */
                case 6:
                    wr(h, rd, rv_rem_s((int32_t)a, (int32_t)b));
                    break; /* REM    */
                default:
                    wr(h, rd, rv_rem_u(a, b));
                    break; /* REMU   */
                }
            }
#endif
            else {
#if RV_EXT_ZK
                /* The scalar crypto, after everything else: what reaches
                 * here was illegal before it, so nothing pays for it. */
                uint32_t v;

                if (rv_crypto_exec(insn, a, b, &v)) {
                    wr(h, rd, v);
                    break;
                }
#endif
                TRAP(RV_EXC_ILLEGAL_INSN, insn);
            }
            break;
        }

        /* ---------------- fences and cache blocks ---------------- */
        case OP_MISC_MEM >> 2: {
            const uint32_t f3 = rv_funct3(insn);

            /*
             * No store buffer and no caches between the core and its
             * devices: FENCE is a no-op but where harts are threads.
             * FENCE.I still matters, because a JIT backend must discard
             * translations for code the guest just wrote.
             */
            if (f3 == 1u) {
                rv_invalidate(h, 0u, 0xFFFFFFFFu);
                break;
            }

#if RV_EXT_ZICBOM || RV_EXT_ZICBOZ
            if (f3 == 2u) {
                /*
                 * CBO.*: the operation is selected by the whole 12-bit
                 * immediate, and rd must be zero. The address is any byte
                 * in the block; the block itself is what is operated on.
                 */
                const uint32_t op = insn >> 20;
                if (EMU_UNLIKELY(rv_rd(insn) != 0u || !rv_cbo_valid(op))) {
                    TRAP(RV_EXC_ILLEGAL_INSN, insn);
                }

                uint32_t fault_addr;
                const rv_exc_t exc =
                    rv_hart_cbo(h, op, h->x[rv_rs1(insn)], &fault_addr);
                if (EMU_UNLIKELY(exc != RV_EXC_NONE)) {
                    /* An operation this privilege may not run reports
                     * itself, as any illegal instruction does. */
                    TRAP(exc, (exc == RV_EXC_ILLEGAL_INSN) ? insn : fault_addr);
                }
                break;
            }
#endif /* RV_EXT_ZICBOM || RV_EXT_ZICBOZ */

            /*
             * A plain FENCE, whatever its other fields say. Any other funct3 is no instruction, and until Spike was asked
             * (fuzz-rv32-spike) ran as one.
             */
            if (EMU_UNLIKELY(f3 != 0u)) {
                TRAP(RV_EXC_ILLEGAL_INSN, insn);
            }
            if (rv_fence_orders(insn)) {
                rv_hart_fence_all();
            }
            break;
        }

        /* ---------------- atomics ---------------- */
#if RV_EXT_A
        case OP_AMO >> 2: {
            /*
             * All of it is rv_hart_atomic: which operation this is,
             * whether the encoding exists, and what a failure reports.
             * The translator's helper calls the same function, so there
             * is one description of an atomic and not two.
             */
            uint32_t atval;
            const rv_exc_t aexc = rv_hart_atomic(h, insn, &atval);

            if (EMU_UNLIKELY(aexc != RV_EXC_NONE)) {
                TRAP(aexc, atval);
            }
            break;
        }
#endif /* RV_EXT_A */

        /* ---------------- system ---------------- */
        case OP_SYSTEM >> 2: {
            const uint32_t f3 = rv_funct3(insn);

            if (f3 == 0u) {
#if RV_EXT_SV32
                /*
                 * SFENCE.VMA, which unlike the rest of this group takes
                 * operands in rs1 and rs2 and so must be matched on funct7
                 * before the rs1-must-be-zero rule below.
                 *
                 * The operands narrow what is flushed; discarding
                 * everything is always a legal answer to a narrower
                 * request, and with a direct-mapped TLB of a few dozen
                 * entries it is also the cheap one.
                 */
                /*
                 * SINVAL.VMA (funct7 0x0B) is the same invalidation with
                 * the same traps -- Svinval only takes the fences out of
                 * it, and with one hart they were nothing.
                 */
                if (((insn >> 25) == 0x09u ||
                     (RV_EXT_SVINVAL && (insn >> 25) == 0x0Bu)) &&
                    rv_rd(insn) == 0u) {
                    if (h->priv < RV_PRIV_S ||
                        (h->priv == RV_PRIV_S &&
                         (h->mstatus & MSTATUS_TVM) != 0u)) {
                        TRAP(RV_EXC_ILLEGAL_INSN, insn);
                    }
                    /*
                     * rs1 names a virtual address, and almost every
                     * SFENCE.VMA does: 131,890 of the 131,898 a Linux
                     * boot issues. Treating them all as global is what
                     * made that boot retranslate its whole working set
                     * a million times.
                     */
                    if (rv_rs1(insn) != 0u) {
                        rv_mmu_flush_page(h, h->x[rv_rs1(insn)]);
                    } else {
                        rv_mmu_flush(h);
                    }
                    break;
                }
#endif
                /* Privileged instructions: rd and rs1 must both be zero. */
                if (EMU_UNLIKELY(rv_rd(insn) != 0u || rv_rs1(insn) != 0u)) {
                    TRAP(RV_EXC_ILLEGAL_INSN, insn);
                }

                switch (insn >> 20) {
                case 0x000u: /* ECALL */
#if RV_ENABLE_ECALL_HOOK
                    /*
                     * **Semihosting is for a guest with no operating
                     * system, so it must not outrank one that has.**
                     *
                     * The hook answers `write` and `exit` for the
                     * bare-metal guests in this tree, which run in
                     * M-mode. Consulting it for *every* ECALL steals
                     * the syscalls of a guest that brought its own
                     * kernel: under Linux, a process calling write(2)
                     * traps from U-mode, and this hook answered it --
                     * returning the full byte count, printing nothing,
                     * and never letting the kernel see the call.
                     *
                     * It printed nothing because the hook reads the
                     * buffer with a *physical* bus access, and the
                     * pointer is a user virtual address under Sv32; the
                     * read faults on the first byte and the loop stops.
                     * So userspace was mute while every write reported
                     * success, and `write(-1, ...)` returned the length
                     * too, because the hook ignores the descriptor.
                     *
                     * M-mode only. An S-mode ECALL is an SBI call and
                     * belongs to the firmware; a U-mode one belongs to
                     * whatever kernel is above it.
                     */
                    if (h->ecall != NULL && h->priv == RV_PRIV_M) {
                        h->pc = pc;
                        /*
                         * The RISC-V half of the syscall convention, which
                         * is the only place in the frontend that knows it:
                         * a7 selects, a0-a3 are the arguments, a0 takes
                         * the result.
                         */
                        emu_syscall_t sc = {
                            .nr = h->x[17],
                            .arg = {h->x[10], h->x[11], h->x[12], h->x[13]},
                            .ret = 0u,
                        };
                        if (h->ecall((emu_cpu_t *)h, &sc, h->ecall_user)) {
                            h->x[10] = sc.ret;
                            /* Consumed by the platform: retire normally. */
                            pc = next;
                            goto retired_insn;
                        }
                    }
#endif
#if RV_EXT_S
                    TRAP((h->priv == RV_PRIV_U)   ? RV_EXC_ECALL_U
                         : (h->priv == RV_PRIV_S) ? RV_EXC_ECALL_S
                                                  : RV_EXC_ECALL_M,
                         0u);
#elif RV_EXT_U
                    TRAP((h->priv == RV_PRIV_U) ? RV_EXC_ECALL_U
                                                : RV_EXC_ECALL_M,
                         0u);
#else
                    TRAP(RV_EXC_ECALL_M, 0u);
#endif

                case 0x001u: /* EBREAK */
                    TRAP(RV_EXC_BREAKPOINT, pc);

#if RV_EXT_SVINVAL
                /*
                 * SFENCE.W.INVAL and SFENCE.INVAL.IR: the orderings
                 * either side of a batch of SINVAL.VMA. Nothing to order
                 * on one hart, so the only thing they do is trap in
                 * U-mode -- and *not* under TVM, which is about the
                 * invalidation and not the fences.
                 */
                case 0x180u: /* SFENCE.W.INVAL  */
                case 0x181u: /* SFENCE.INVAL.IR */
                    if (h->priv == RV_PRIV_U) {
                        TRAP(RV_EXC_ILLEGAL_INSN, insn);
                    }
                    break;
#endif

                case 0x302u: { /* MRET */
#if RV_EXT_U
                    /*
                     * An M-mode instruction, illegal anywhere else. This
                     * test was missing for as long as there was a mode
                     * below M: S-mode and U-mode both ran MRET, returning
                     * to whatever MPP held -- which from U with MPP = M is
                     * machine mode for the asking. No suite runs MRET
                     * below M; tests/arch-test/probes/umode.S and
                     * sstvala.S do, against Sail and Spike.
                     */
                    if (h->priv < RV_PRIV_M) {
                        TRAP(RV_EXC_ILLEGAL_INSN, insn);
                    }
#endif
                    /*
                     * Pop the interrupt-enable stack. MPP selects the
                     * privilege to return to, and is then reset to the
                     * least-privileged supported mode as the spec requires.
                     */
                    const uint32_t mpie =
                        (h->mstatus & MSTATUS_MPIE) ? MSTATUS_MIE : 0u;
                    uint32_t clear =
                        MSTATUS_MIE | MSTATUS_MPIE | MSTATUS_MPP_MASK;
#if RV_EXT_U
                    const uint32_t mpp =
                        (h->mstatus & MSTATUS_MPP_MASK) >> MSTATUS_MPP_SHIFT;
                    /*
                     * MPP is WARL over the modes that exist, and anything
                     * else -- including the reserved encoding 2 -- comes
                     * back as M. Collapsing this to "U or else M" is right
                     * with two privilege levels and silently promotes a
                     * supervisor to machine mode once there are three: the
                     * trap that entered M from S then returns to M, and
                     * every later privilege test answers the wrong
                     * question.
                     */
                    uint32_t back;
                    switch (mpp) {
                    case RV_PRIV_U:
                        back = RV_PRIV_U;
                        break;
#if RV_EXT_S
                    case RV_PRIV_S:
                        back = RV_PRIV_S;
                        break;
#endif
                    default:
                        back = RV_PRIV_M;
                        break;
                    }
                    /*
                     * Returning below M clears MPRV. Without this, M-mode
                     * could leave data accesses borrowing U's privilege and
                     * that setting would outlive the return -- the spec
                     * closes the hole here rather than trusting software to.
                     */
                    if (back != RV_PRIV_M) {
                        clear |= MSTATUS_MPRV;
                    }
#else
                    const uint32_t back = RV_PRIV_M;
#endif
                    h->mstatus = (h->mstatus & ~clear) | mpie | MSTATUS_MPIE |
                                 ((uint32_t)RV_PRIV_LEAST << MSTATUS_MPP_SHIFT);
                    h->priv = (uint8_t)back;
#if RV_EXT_U && RV_EXT_PMP
                    /* See rv_hart_trap: the predicate depends on privilege. */
                    rv_pmp_refresh(h);
#endif
#if RV_EXT_SV32
                    rv_mmu_refresh(h);
#endif
#if RV_LAZY_IRQ_CHECK
                    /* MIE was just restored from MPIE. */
                    h->irq_dirty = true;
#endif
                    next = h->mepc;
                    break;
                }

#if RV_EXT_S
                case 0x102u: { /* SRET */
                    /*
                     * TSR is how M-mode keeps a supervisor from returning
                     * without its knowledge -- the hook a hypervisor needs.
                     * It applies in S-mode only; M-mode is never trapped by
                     * its own control bit.
                     */
                    if (h->priv < RV_PRIV_S ||
                        (h->priv == RV_PRIV_S &&
                         (h->mstatus & MSTATUS_TSR) != 0u)) {
                        TRAP(RV_EXC_ILLEGAL_INSN, insn);
                    }

                    const uint32_t spie =
                        (h->mstatus & MSTATUS_SPIE) ? MSTATUS_SIE : 0u;
                    const uint32_t back =
                        (h->mstatus & MSTATUS_SPP) ? RV_PRIV_S : RV_PRIV_U;
                    /*
                     * SPP resets to U, and MPRV always clears: SRET can
                     * only ever land below M, so the borrowed data
                     * privilege can never survive it.
                     */
                    h->mstatus = (h->mstatus & ~(MSTATUS_SIE | MSTATUS_SPIE |
                                                 MSTATUS_SPP | MSTATUS_MPRV)) |
                                 spie | MSTATUS_SPIE;
                    h->priv = (uint8_t)back;
#if RV_EXT_PMP
                    rv_pmp_refresh(h);
#endif
#if RV_EXT_SV32
                    rv_mmu_refresh(h);
#endif
#if RV_LAZY_IRQ_CHECK
                    h->irq_dirty = true;
#endif
                    next = h->sepc;
                    break;
                }
#endif

                case 0x105u: /* WFI */
                    /*
                     * Implemented as a hint that parks the hart. Retiring
                     * it first means mepc points past the WFI when the
                     * wake-up interrupt is taken.
                     */
#if RV_EXT_S
                    /*
                     * TW makes WFI below M-mode illegal. The spec allows a
                     * bounded wait first; raising immediately is the
                     * degenerate legal choice of that bound, and the honest
                     * one on a core where WFI parks until an interrupt
                     * arrives and so has no bound of its own.
                     *
                     * U-mode is held to the same bound with TW clear:
                     * once S-mode exists, a WFI from U is illegal unless
                     * it completes within it. This one parks, so U-mode
                     * could sleep the hart until M or S chose to wake
                     * it, which is what the rule exists to prevent.
                     */
                    if (h->priv == RV_PRIV_U ||
                        (h->priv < RV_PRIV_M &&
                         (h->mstatus & MSTATUS_TW) != 0u)) {
                        TRAP(RV_EXC_ILLEGAL_INSN, insn);
                    }
#endif
                    h->state = EMU_STATE_WFI;
#if RV_EXT_A && RV_HART_COUNT > 1u
                    h->wrs_wait = false;
                    /*
                     * A reservation goes to sleep with nobody: an LR whose
                     * SC was never reached would have every store of every
                     * hart ask whose it breaks, under a lock, for as long
                     * as this one sleeps. SC may fail for any reason, and
                     * a loop with a WFI in it is none it must not fail in.
                     */
                    if (h->resv_valid) {
                        rv_resv_drop(h);
                    }
#endif
                    break;

#if RV_EXT_ZAWRS
                case 0x00Du: /* WRS.NTO */
                    /*
                     * Wait for the reservation set to be invalidated, or
                     * for an interrupt -- with no timeout.
                     *
                     * **With one hart, those are the same event** (and
                     * another hart's store wakes it besides, wrs_wait).
                     * Nothing else can write the reserved word, so the
                     * only thing that ends the wait is an interrupt; and
                     * rv_hart_trap drops the reservation on the way in,
                     * which is the invalidation the guest was waiting
                     * for. So a WRS.NTO with a live reservation *is* a
                     * WFI, by the spec's own rule that it resumes as WFI
                     * does, and it parks the hart the same way -- which
                     * on a microcontroller is the processor actually
                     * sleeping instead of spinning on LR.
                     *
                     * With no reservation there is nothing to wait for
                     * and it completes at once. That half is not an
                     * optimisation: it is the documented way a guest
                     * falls straight through when the lock was released
                     * between its LR and here.
                     *
                     * TW is WFI's rule too, narrowed to the case that
                     * would actually wait: below M with TW set, an
                     * instruction that will not complete in bounded time
                     * is illegal, and one that completes at once is not.
                     */
                    if (!h->resv_valid) {
                        break;
                    }
#if RV_EXT_S
                    if (h->priv < RV_PRIV_M &&
                        (h->mstatus & MSTATUS_TW) != 0u) {
                        TRAP(RV_EXC_ILLEGAL_INSN, insn);
                    }
#endif
                    h->state = EMU_STATE_WFI;
#if RV_HART_COUNT > 1u
                    h->wrs_wait = true;
#endif
                    break;

                case 0x01Du: /* WRS.STO */
                    /*
                     * The same wait with a short timeout, and the
                     * timeout here is zero: it completes at once and the
                     * guest goes round its loop again. The architecture
                     * leaves the bound to the implementation and lets
                     * the wait end "for any reason", so this is the
                     * degenerate legal choice rather than a shortcut --
                     * a real bound would need a timer the guest has not
                     * programmed. It never traps, whatever TW says:
                     * that rule is about instructions that may not
                     * return.
                     */
                    break;
#endif

                default:
                    TRAP(RV_EXC_ILLEGAL_INSN, insn);
                }
                break;
            }

#if RV_EXT_ZICSR
            if (EMU_UNLIKELY(f3 == 4u)) {
                TRAP(RV_EXC_ILLEGAL_INSN, insn); /* not a CSR encoding */
            }
            {
                const uint32_t csr = insn >> 20;
                const uint32_t rd = rv_rd(insn);
                const uint32_t rs1 = rv_rs1(insn);
                /* The immediate forms take the value from the rs1 field. */
                const uint32_t src = (f3 & 4u) ? rs1 : h->x[rs1];
                const bool is_write = (f3 & 3u) == 1u; /* CSRRW/CSRRWI */
                uint32_t old = 0u;

                /*
                 * CSRRW with rd==x0 must not read the CSR, and CSRRS/CSRRC
                 * with an all-zero source must not write it. Both matter
                 * for CSRs with read or write side effects. The "source is
                 * zero" test is on the rs1 field either way: a register
                 * number for the register forms, the immediate itself for
                 * the immediate forms.
                 */
                const bool do_read = !(is_write && rd == 0u);
                const bool do_write = is_write || (rs1 != 0u);

#if RV_EXT_ZKR
                /*
                 * seed only with a write (Zkr): an access that does not
                 * write is illegal, and is refused before the read,
                 * which would otherwise take sixteen bits from the
                 * source.
                 */
                if (EMU_UNLIKELY(csr == CSR_SEED) && !do_write) {
                    TRAP(RV_EXC_ILLEGAL_INSN, insn);
                }
#endif

                if (do_read) {
                    const rv_exc_t exc = rv_csr_read(h, csr, &old);
                    if (EMU_UNLIKELY(exc != RV_EXC_NONE)) {
                        TRAP(exc, insn);
                    }
                }

                if (do_write) {
                    uint32_t nv;
                    switch (f3 & 3u) {
                    case 1:
                        nv = src;
                        break; /* CSRRW  */
                    case 2:
                        nv = old | src;
                        break; /* CSRRS  */
                    default:
                        nv = old & ~src;
                        break; /* CSRRC  */
                    }
                    const rv_exc_t exc = rv_csr_write(h, csr, nv);
                    if (EMU_UNLIKELY(exc != RV_EXC_NONE)) {
                        TRAP(exc, insn);
                    }
#if RV_EXT_ZICNTR
                    switch (csr) {
                    case CSR_MCYCLE:
                    case CSR_MCYCLEH:
                        ctr_written |= CTR_CYCLE;
                        break;
                    case CSR_MINSTRET:
                    case CSR_MINSTRETH:
                        ctr_written |= CTR_INSTRET;
                        break;
                    default:
                        break;
                    }
#endif
                }

                wr(h, rd, old);
#if RV_ETRACE_DATA_CODE
                /* The data trace: a CSR that was not read is told as 0. */
                if (EMU_UNLIKELY((h->etrace & RV_ETRACE_DATA_WATCH) != 0u)) {
                    rv_trace_data(h, RV_DT_CSR_RW + (f3 & 3u) - 1u, 2u, csr, old, src);
                }
#endif
            }
            break;
#else
            TRAP(RV_EXC_ILLEGAL_INSN, insn);
#endif
        }

#if RV_EXT_F
        /*
         * All of F routes to one place: OP-FP, the four fused multiply-adds
         * and FLW/FSW. Keeping it out of this switch means a JIT helper can
         * share the same implementation rather than restate the rounding
         * and flag rules.
         */
        case 0x07u >> 2: /* OP-LOAD-FP  */
        case 0x27u >> 2: /* OP-STORE-FP */
        case 0x43u >> 2: /* FMADD.S     */
        case 0x47u >> 2: /* FMSUB.S     */
        case 0x4Bu >> 2: /* FNMSUB.S    */
        case 0x4Fu >> 2: /* FNMADD.S    */
        case 0x53u >> 2: { /* OP-FP       */
            uint32_t ftval = insn;
            const rv_exc_t exc = rv_hart_fp(h, insn, &ftval);
            if (EMU_UNLIKELY(exc != RV_EXC_NONE)) {
                TRAP(exc, ftval);
            }
            break;
        }
#endif

#if RV_EXT_ZVE32X
        /*
         * The vector unit (rv_vec.c). Its loads and stores share the FP
         * opcodes and reach it through rv_hart_fp above; without F they
         * come straight here.
         */
#if !RV_EXT_F
        case 0x07u >> 2: /* vector loads  */
        case 0x27u >> 2: /* vector stores */
#endif
        case 0x57u >> 2: { /* OP-V */
            uint32_t vtval = insn;
            const rv_exc_t exc = rv_hart_vec(h, insn, &vtval);
            if (EMU_UNLIKELY(exc != RV_EXC_NONE)) {
                TRAP(exc, vtval);
            }
            break;
        }
#endif

        default:
            TRAP(RV_EXC_ILLEGAL_INSN, insn);
        }

        pc = next;

    retired_insn:
        done++;
#if RV_EXT_ZICNTR
        if (EMU_LIKELY(((h->mcountinhibit & 0x1u) |
                        (ctr_written & CTR_CYCLE)) == 0u)) {
            h->mcycle++;
        }
        if (EMU_LIKELY(((h->mcountinhibit & 0x4u) |
                        ((ctr_written & CTR_INSTRET) >> 1)) == 0u)) {
            h->minstret++;
        }
#endif
#undef CTR_CYCLE
#undef CTR_INSTRET
    }

#undef TRAP

    h->pc = pc;
#if EMU_ENABLE_STATS
    h->insn_retired_lo += done;
#endif
    if (retired != NULL) {
        *retired = done;
    }
    return reason;
}

/* ------------------------------------------------------------------ */
/* Backend plumbing                                                    */
/* ------------------------------------------------------------------ */

static void interp_reset(rv_hart_t *h)
{
    (void)h; /* no translation state to discard */
}

/*
 * Adapters onto emu_backend_t, which deals in emu_cpu_t because a platform
 * can hold any frontend's core. The cast back is paid once per budget --
 * 4096 instructions by default -- so it does not appear in any profile;
 * everything above stays typed as rv_hart_t.
 */
static void interp_reset_cpu(emu_cpu_t *cpu)
{
    interp_reset((rv_hart_t *)cpu);
}

static emu_run_reason_t interp_run_cpu(emu_cpu_t *cpu, uint32_t budget,
                                       uint32_t *retired)
{
    return interp_run((rv_hart_t *)cpu, budget, retired);
}

const emu_backend_t rv_backend_interp = {
    .name = "interp",
    .init = NULL,
    .reset = interp_reset_cpu,
    .run = interp_run_cpu,
    .invalidate = NULL,
};

/* Platforms may override this; the interpreter is the default. */
const emu_backend_t *rv_backend = &rv_backend_interp;

/* One instruction whatever the backend; see emu_backend_t::step. */
emu_run_reason_t rv_step(rv_hart_t *h)
{
    if (rv_backend->step != NULL) {
        return rv_backend->step((emu_cpu_t *)h);
    }
    return rv_backend->run((emu_cpu_t *)h, 1u, NULL);
}
