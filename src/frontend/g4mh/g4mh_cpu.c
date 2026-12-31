/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_cpu.c - Core lifecycle, exception entry, and checked memory.
 */

#include "g4mh/g4mh_decode.h"
#include "g4mh/g4mh_ecm.h"
#include "g4mh/g4mh_cpu.h"
#include "g4mh/g4mh_intc.h"
#include "g4mh/g4mh_memmap.h"

#include "emu/emu_jit.h" /* EMU_HAVE_JIT: where the accessors go */

#include <string.h>

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

#if G4MH_EXT_MPU
/*
 * One MPU per core. Not shared: MPM, MPIDX and the entries are all
 * per-PE state on a real part, and sharing them would make one core's
 * MPIDX select which entry another core's LDSR wrote.
 */
static g4mh_mpu_t g_mpu[G4MH_PE_COUNT];
#endif

/* Read by the JIT once a block, so beside the cores (g4mh_frontend.c). */
uint32_t g4mh_jit_gen EMU_HOT_DATA;

void g4mh_cpu_init(g4mh_cpu_t *c, emu_bus_t *bus, uint32_t coreid)
{
    memset(c, 0, sizeof(*c));
    c->bus = bus;
    c->coreid = coreid;
#if G4MH_EXT_MPU
    c->mpu = &g_mpu[coreid < G4MH_PE_COUNT ? coreid : 0u];
    c->fast_store_never = 1u;
#endif
    g4mh_cpu_reset(c, 0u);
}

void g4mh_cpu_reset(g4mh_cpu_t *c, uint32_t reset_pc)
{
    memset(c->r, 0, sizeof(c->r));
    memset(c->sr, 0, sizeof(c->sr));
    c->pc = reset_pc;

    /*
     * Reset state per the G4MH manual: interrupts disabled, no exception
     * in progress, machine mode. PSW.ID set is the important half -- a
     * core coming out of reset must not take an interrupt before its
     * handler table exists.
     */
    c->psw = G4MH_PSW_ID;
    c->sr[0][G4MH_SR_PSW] = c->psw;
    c->jit_split = false; /* PSW is the copy now (g4mh_flags_pack) */

    /*
     * SPID from the core id, so MPIDn discriminates between PEs rather
     * than every core presenting 0 and the SPID group being a no-op --
     * the product's own reset value, which section 3.10.7 leaves to the
     * part. SVLOCK resets clear, with the rest of sr.
     */
    c->sr[1][G4MH_SR_SPID] = c->coreid & 0x1Fu;
#if G4MH_EXT_MPU
    c->spid = c->sr[1][G4MH_SR_SPID];
#endif
    /* Without virtualization, until HVCFG.HVE says otherwise. */
    g4mh_hv_reset(c);

#if G4MH_EXT_MPU
    /*
     * MPM resets to zero, so protection is off and every entry disabled.
     * Reset here as well as at init because a warm reset must not leave
     * a previous guest's areas in force -- the flag and the entries have
     * to move together or a reset would disable checking while leaving
     * the entries that a later MPM write would suddenly apply.
     */
    if (c->mpu != NULL) {
        g4mh_mpu_reset(c->mpu);
    }
    c->mpu_active = false;
#endif
    g4mh_jit_ctx_refresh(c);
    g4mh_jit_gen_bump();

    /*
     * RBASE is where the reset vector and the exception handlers live.
     * The architecture leaves the reset value to the part; taking it from
     * the reset pc means a guest that never writes RBASE still has its
     * handlers at a defined place -- the top of its own image -- rather
     * than at address zero.
     */
    c->sr[1][G4MH_SR_RBASE] = reset_pc;
    c->sr[1][G4MH_SR_EBASE] = reset_pc;

    /*
     * The PE number, which is what real startup code branches on: every PE
     * comes out of reset at the same address running the same image, so
     * without this a multicore guest cannot tell the cores apart.
     *
     * PE n reports n. The U2B manual §3.2.2.10 has a program identify its
     * core by reading PEID, "a unique number within a multi-processor
     * system", and Table 3.1 numbers the CPUs from 0 -- so the coreid goes
     * in unmodified rather than being placed in a field.
     */
    c->sr[2][G4MH_SR_HTCFG0] = c->coreid;

    /*
     * The priority ceiling comes up permissive-but-bounded: PLMR resets
     * to 16, so priorities 0..15 are acceptable and 16..63 are not, and
     * INTCFG to ULNR = 0xF with EPL and ISPC clear. Leaving PLMR at zero
     * -- which memset would -- masks *every* priority, and a guest that
     * never writes it would take no interrupt at all while every EIC
     * register said it should.
     */
    c->sr[G4MH_SELID_INT][G4MH_SR_PLMR] = G4MH_PLMR_RESET;
    c->sr[G4MH_SELID_INT][G4MH_SR_INTCFG] = G4MH_INTCFG_RESET;
    /* NC15..NC0 set: an interrupt using a bank runs with PSW.ID = 1, as
     * any other does, until software says otherwise (table 3.40). */
    c->sr[G4MH_SELID_INT][G4MH_SR_RBCR1] = G4MH_RBCR1_RESET;

    /* PID, read-only: the FXU on PE0 alone (table 3.256 note 3, for the
     * U2B6's public cores) -- and only where it is built. */
    c->sr[1][G4MH_SR_PID] = (G4MH_EXT_FXU && c->coreid == 0u)
                                ? G4MH_PID_FXU
                                : G4MH_PID_NO_FXU;

    /*
     * FS set and bit 21 reading 1 (tables 3.51 and 3.58). FPSR came out
     * of reset 0, so every subnormal was an E exception until a guest set
     * FS -- while the FPU's comments said FS was set out of reset.
     */
    c->sr[0][G4MH_SR_FPSR] = G4MH_FPSR_RESET;
    c->sr[G4MH_SELID_FXU][G4MH_SR_FXSR] = G4MH_FXSR_RESET;
#if G4MH_EXT_FXU
    memset(c->wr, 0, sizeof(c->wr));
#endif

    g4mh_ll_drop(c);
    c->pt_armed = false;
    c->retired = 0u;
    c->pm_from = 0u;
    c->pm_late = 0u;
    c->pm_active = false;
    c->reset_by = NULL;
    /*
     * **Only PE0 starts at reset release.** The others are held until
     * PE0 asserts their bit in BOOTCTRL (U2B 11.4.79) -- so a multicore
     * guest has a start-up sequence, which is what a real one needs and
     * what this model used to let it skip by starting every PE at once.
     */
    c->state = (c->coreid == 0u) ? EMU_STATE_RUNNING : EMU_STATE_HELD;
    /* Force one evaluation after reset rather than assuming the state. */
    c->irq_dirty = true;

#if EMU_ENABLE_STATS
    c->exc_count = 0u;
#endif
}

void g4mh_cpu_boot(g4mh_cpu_t *c, uint32_t ram_base, uint32_t ram_size)
{
    /*
     * Each PE its own stack. They share the RAM, and handing every PE the
     * same top -- which this did until a guest with real functions ran on
     * three of them -- put each PE's frames on top of the others': a
     * quantum boundary in the middle of a call was enough to corrupt one,
     * and running the cores in parallel made it certain. PE0 keeps the
     * top, so a single-core guest sees no change; PE k starts k strides
     * below it. The bottom half of RAM is left for the image and its
     * data. The RH850 ABI wants 4-byte alignment; 8 costs nothing.
     */
    const uint32_t stride = (ram_size / (2u * G4MH_PE_COUNT)) & ~0xFFFu;

    c->r[G4MH_REG_SP] = (ram_base + ram_size - c->coreid * stride) & ~7u;
    c->r[6] = c->coreid;
    c->r[7] = ram_size;
}

/* ------------------------------------------------------------------ */
/* Exceptions                                                          */
/* ------------------------------------------------------------------ */

/* The MPU's, whichever entries refused and whatever was asked. */
static bool is_protection(uint32_t code)
{
    return G4MH_EXC_IS_MIP(code) || G4MH_EXC_IS_MDP(code) ||
           G4MH_EXC_IS_MDP_TABLE(code);
}

bool g4mh_exc_is_fe(g4mh_exc_t cause)
{
    /*
     * FE-level causes are the ones the core cannot be asked to ignore:
     * a system error, a protection violation, a reserved instruction, a
     * misaligned access, an unusable coprocessor. Everything else --
     * TRAP, SYSCALL, the interrupts, and the FP exceptions -- is EI
     * level.
     *
     * **FPE and FXE are EI level**: table 3.103 of R01UH0923EJ0130 saves
     * them to EIPC/EIPSW/EIIC, and table 4.5 of the virtualization manual
     * R01UH0865EJ0140 to HMEI, with NP kept -- two documents agreeing.
     * This listed FPP here, so an FP exception wrote FEPC and set NP.
     *
     * By the code alone: MIP and MDP carry detail in the top half.
     */
    cause = G4MH_EXC_CODE(cause);
    if (G4MH_EXC_IS_SYSERR(cause) || is_protection(cause)) {
        return true;
    }
    switch (cause) {
    case G4MH_EXC_RIE:
    case G4MH_EXC_MAE:
    case G4MH_EXC_UCPOP:
    case G4MH_EXC_UCPOP + 1u: /* CU1, the FXU             */
    case G4MH_EXC_UCPOP + 2u: /* CU2, reserved            */
    case G4MH_EXC_PIE:
        return true;
    default:
        /* FETRAP is the one *software-raised* FE-level cause: that is the
         * whole point of it beside TRAP, which is EI level. FEINT is the
         * asynchronous one, and is FE level for the reason that makes it
         * useful -- PSW.ID does not reach it. */
        return (cause >= G4MH_EXC_FETRAP && cause < G4MH_EXC_FETRAP + 0x10u) ||
               (cause >= G4MH_EXC_FEINT && cause < G4MH_EXC_FEINT + 0x10u) ||
               cause == G4MH_EXC_FENMI;
    }
}

/*
 * Where a handler lives.
 *
 * RBASE normally, EBASE when PSW.EBV is set -- which is the mechanism a
 * system uses to move its vector table after boot without relocating the
 * reset vector. The offset within the table is 0x10 per exception class
 * for the synchronous causes.
 */

/*
 * The direct vector offset for a user interrupt.
 *
 * **By priority, never by channel.** RBASE.RINT collapses all of them
 * onto 0x100; otherwise they are spaced 0x10 apart by priority, and
 * priorities at or above 16 share priority 15's slot (R01UH0923EJ0130
 * table 3.106, note 2). So this axis gives at most sixteen landing pads
 * however many channels exist -- per-channel granularity is what the
 * table reference method is for, and it is an indirection rather than
 * more vectors.
 */
static uint32_t direct_vector_offset(uint32_t base, unsigned priority)
{
    if ((base & G4MH_BASE_RINT) != 0u) {
        return 0x0100u;
    }
    return 0x0100u + (uint32_t)(priority < 16u ? priority : 15u) * 0x10u;
}

static uint32_t handler_address(const g4mh_cpu_t *c, g4mh_exc_t cause)
{
    const uint32_t base = (c->psw & G4MH_PSW_EBV) ? c->sr[1][G4MH_SR_EBASE]
                                                  : c->sr[1][G4MH_SR_RBASE];

    /* RBASE/EBASE carry flags in the low bits; the table is 512-aligned. */
    const uint32_t table = base & ~0x1FFu;

    cause = G4MH_EXC_CODE(cause); /* MIP and MDP carry detail above */
    if (cause >= G4MH_EXC_EIINT_BASE && cause < G4MH_EXC_SYSCALL) {
        /*
         * Only reached for the direct vector method -- the table
         * reference case is resolved in g4mh_cpu_exception, because it
         * reads memory and can fault, which a pure address computation
         * cannot express. Priority is re-derived rather than passed:
         * this is off the delivery path's hot loop and the alternative
         * is a parameter every other caller would have to invent.
         */
        unsigned pri = 15u;
        if (c->intc != NULL) {
            const uint32_t ch = cause - G4MH_EXC_EIINT_BASE;
            (void)g4mh_intc_chan_priority(c->intc, ch, &pri);
        }
        return table + direct_vector_offset(base, pri);
    }
    if (cause >= G4MH_EXC_TRAP0 && cause < G4MH_EXC_TRAP0 + 0x10u) {
        return table + 0x0040u; /* TRAP 0..15                    */
    }
    if (cause >= G4MH_EXC_TRAP1 && cause < G4MH_EXC_TRAP1 + 0x10u) {
        return table + 0x0050u; /* TRAP 16..31                   */
    }
    if (cause >= G4MH_EXC_FETRAP && cause < G4MH_EXC_FETRAP + 0x10u) {
        return table + 0x0030u; /* FETRAP 1..15                  */
    }
    if (cause >= G4MH_EXC_FEINT && cause < G4MH_EXC_FEINT + 0x10u) {
        return table + 0x00F0u; /* FEINT 0..15                   */
    }
    if (G4MH_EXC_IS_SYSERR(cause)) {
        return table + 0x0010u; /* SYSERR 10H..1FH               */
    }
    if (cause == G4MH_EXC_FENMI) {
        return table + 0x00E0u;
    }
    if (is_protection(cause)) {
        return table + 0x0090u;
    }
    if (G4MH_EXC_IS_HVTRAP(cause)) {
        return table + 0x0020u; /* R01UH0865EJ0140 table 4.13, as is BG*  */
    }
    if (G4MH_EXC_IS_BG(cause)) {
        return table + 0x00D0u;
    }
    /*
     * R01UH0923EJ0130 table 3.106, and confirmed against the vector table
     * in Renesas' own board package, which is the thing a real guest is
     * built around. Three of these were wrong and each sent an exception
     * to a *different exception's* handler rather than nowhere:
     *
     *   MIP/MDP  0x30 -> 0x90    was landing on FETRAP
     *   MAE      0x60 -> 0xC0    was landing on RIE
     *
     * That is the worst shape a vector bug takes: the handler exists, so
     * something runs and the guest carries on reporting the wrong cause,
     * rather than failing where the mistake is. 0xB0 is reserved, and 0x20
     * and 0xD0 are what a hypervisor's guests come back by, above.
     */
    switch (cause) {
    case G4MH_EXC_RIE:
        return table + 0x0060u;
    case G4MH_EXC_FPP:
    case G4MH_EXC_FXE:
        return table + 0x0070u; /* FPE/FXE           */
    case G4MH_EXC_UCPOP: /* 80H-82H, one per CUn (table 3.103) */
    case G4MH_EXC_UCPOP + 1u:
    case G4MH_EXC_UCPOP + 2u:
        return table + 0x0080u;
    case G4MH_EXC_PIE:
        return table + 0x00A0u;
    case G4MH_EXC_MAE:
        return table + 0x00C0u;
    default:
        /*
         * Nothing else reaches here: SYSCALL vectors through SCBP in the
         * interpreter and never asks. An unknown cause is a system error,
         * which is at least a slot a guest is expected to have populated
         * -- 0x90 used to be the fallback, which quietly made every
         * unknown cause look like a protection violation.
         */
        return table + 0x0010u;
    }
}

g4mh_exc_t g4mh_cpu_irq_vector(g4mh_cpu_t *c, uint32_t channel,
                               uint32_t *out)
{
    const uint32_t base = (c->psw & G4MH_PSW_EBV) ? c->sr[1][G4MH_SR_EBASE]
                                                  : c->sr[1][G4MH_SR_RBASE];

    /*
     * Three things have to agree before the table is read: the channel
     * must ask for it, and the base register in force must not have DV
     * set, which overrides the controller (R01UH0923EJ0130, figure 3.22
     * step <1>). Getting the override backwards would make DV *select*
     * the table rather than refuse it.
     */
    if ((base & G4MH_BASE_DV) != 0u ||
        !g4mh_intc_chan_is_table(c->intc, channel)) {
        unsigned pri = 15u;
        (void)g4mh_intc_chan_priority(c->intc, channel, &pri);
        *out = (base & ~0x1FFu) + direct_vector_offset(base, pri);
        return G4MH_EXC_NONE;
    }

    /*
     * "Exception handler address read position = INTBP + channel number
     * x 4 bytes", and the word read from there *is* the handler address
     * -- not a base to add to. INTBP's low nine bits are always zero.
     */
    const uint32_t at = (c->sr[1][G4MH_SR_INTBP] & ~0x1FFu) + channel * 4u;
    uint32_t v;
    const g4mh_exc_t e = g4mh_load_sv(c, at, &v);

    if (e != G4MH_EXC_NONE) {
        /*
         * MDP while reading the table. The manual is specific: acceptance
         * is cancelled, no response goes to the controller, and the
         * request stays pending to be taken again after the handler
         * returns. That is why the caller acknowledges the channel only
         * once this has succeeded -- moving the ack earlier would drop
         * the interrupt on a fault that is meant to be retried.
         *
         * Its own code, 95H, with the detail of a supervisor read: "these
         * are executed only in supervisor mode" (table 3.115 note 6). It
         * was 91H with no detail, the code an instruction's access gets.
         * 9DH where the host's entries refused, 99H's.
         */
        return e + (G4MH_EXC_MDP_TABLE - G4MH_EXC_MDP);
    }
    /*
     * Less bit 0: "PC0 ... is fixed to 0, and branching to an odd number
     * address is disabled" (U2B hardware manual, table 3.8). An odd word
     * here sent the core to an odd pc, which fetched across two
     * halfwords (fuzz-g4mh-jit, interrupt-table-odd-handler).
     */
    *out = v & ~1u;
    return G4MH_EXC_NONE;
}

/*
 * MEI for an MDP or MAE (tables 3.37 and 3.38): read back from the
 * instruction at `pc`, which is the one that faulted -- both are
 * resumable, so FEPC is that instruction -- except for the table read of
 * an interrupt, which has no instruction. On the exception path only, so
 * neither backend pays for it per access; and one decoder for both.
 */
static EMU_NOINLINE uint32_t mei_for(const g4mh_cpu_t *c, g4mh_exc_t cause,
                                     uint32_t pc)
{
    uint16_t hw[4] = {0u, 0u, 0u, 0u};
    uint32_t mei;

    if (G4MH_EXC_IS_MDP_TABLE(G4MH_EXC_CODE(cause))) {
        /* The table read, or the save onto a register bank after it:
         * the same code, 95H, and the same kind of access but for its
         * type and direction (table 3.38). */
        return c->mei_bank ? G4MH_MEI(0u, 0u, 2u, 0u, G4MH_MEI_BANK, 1u)
                           : G4MH_MEI(0u, 0u, 2u, 0u, G4MH_MEI_TABLE, 0u);
    }
    if (c->bus == NULL) { /* a core raised by hand, with no memory */
        return c->sr[2][G4MH_SR_MEI];
    }
    for (unsigned i = 0; i < 4u; i++) {
        if (emu_bus_fetch16(c->bus, pc + 2u * i, &hw[i]) != EMU_FAULT_NONE) {
            break;
        }
    }
    if (!g4mh_mei(hw, c->mei_reg, &mei)) {
        /* Nothing that reaches memory: leave MEI as it was. */
        return c->sr[2][G4MH_SR_MEI];
    }
    return mei;
}

/*
 * `handler` is passed in rather than derived because the table reference
 * method resolves it with a memory read that can fault -- so the caller
 * has to have done it, and been able to give up, before any of the entry
 * state below is written. Everything else calls the wrapper.
 */
static void exception_to(g4mh_cpu_t *c, g4mh_exc_t cause, uint32_t ret_pc,
                         uint32_t handler)
{
    const bool fe = g4mh_exc_is_fe(cause);
    const uint32_t code = G4MH_EXC_CODE(cause);

    if (is_protection(code) || code == G4MH_EXC_MAE) {
        /* The address the access left, in the MEA of who is told. */
        c->sr[2][G4MH_SR_MEA] = c->fault_addr;
        if (!G4MH_EXC_IS_MIP(code)) {
            c->sr[2][G4MH_SR_MEI] = mei_for(c, cause, ret_pc);
        }
    } else if (code == G4MH_EXC_FPP) {
        /* "The PC of the floating-point instruction that caused the
         * exception" (table 3.52); bit 0 reads 0. Nothing wrote it. The
         * FXU has no counterpart. */
        c->sr[0][G4MH_SR_FPEPC] = ret_pc & ~1u;
    }
    if (EMU_UNLIKELY(c->vm == G4MH_VM_HOST)) {
        /* PSWH with the PSW: where from, a guest or the host itself, and
         * this is the host's now. GPID stays as it was. */
        c->sr[0][fe ? G4MH_SR_FEPSWH : G4MH_SR_EIPSWH] = c->sr[0][G4MH_SR_PSWH];
        c->sr[0][G4MH_SR_PSWH] &= ~G4MH_PSWH_GM;
    }

    if (fe) {
        c->sr[0][G4MH_SR_FEPC] = ret_pc;
        c->sr[0][G4MH_SR_FEPSW] = c->psw;
        c->sr[0][G4MH_SR_FEIC] = cause;
        /*
         * NP is what makes an FE exception non-reentrant: with it set, a
         * second FE exception is a system error rather than a silent
         * overwrite of FEPC. EP marks that this is an exception rather
         * than an interrupt, which is what RETI reads to know which pair
         * of save registers to restore from.
         */
        c->psw |= G4MH_PSW_NP | G4MH_PSW_EP | G4MH_PSW_ID;
        c->psw &= ~G4MH_PSW_UM;
        /*
         * Except an interrupt: "the PSW.EP bit is cleared to 0 only when
         * an interrupt (EIINTn, FEINT, or FENMI) is acknowledged"
         * (3.2.4.1; table 3.103). FEINT set it, so its handler ran as if
         * an exception were being serviced.
         */
        if (G4MH_EXC_CODE(cause) == G4MH_EXC_FENMI ||
            (G4MH_EXC_CODE(cause) >= G4MH_EXC_FEINT &&
             G4MH_EXC_CODE(cause) < G4MH_EXC_FEINT + 0x10u)) {
            c->psw &= ~G4MH_PSW_EP;
        }
    } else {
        c->sr[0][G4MH_SR_EIPC] = ret_pc;
        c->sr[0][G4MH_SR_EIPSW] = c->psw;
        c->sr[0][G4MH_SR_EIIC] = cause;
        c->psw |= G4MH_PSW_ID;
        c->psw &= ~G4MH_PSW_UM;
        /*
         * EP distinguishes a synchronous exception from an interrupt at
         * the same level. TRAP sets it; an EI interrupt does not, and
         * that is the only difference in how the two are entered.
         */
        if (cause < G4MH_EXC_EIINT_BASE || cause >= G4MH_EXC_SYSCALL) {
            c->psw |= G4MH_PSW_EP;
        } else {
            c->psw &= ~G4MH_PSW_EP;
        }
    }

    /*
     * **Into supervisor mode, at either level.** "When an exception is
     * acknowledged in User mode, the authority operating mode changes to
     * Supervisor mode" (R01UH0865EJ0140 2.1.3.3), and each instruction
     * that raises one says PSW.UM <- 0. Only SYSCALL did here, so every
     * other exception taken in user mode ran its handler as user -- which
     * a fetch-protection fault turns into the same fault again, in the
     * handler, for ever.
     */
    c->sr[0][G4MH_SR_PSW] = c->psw;
    g4mh_jit_ctx_refresh(c);
    c->pc = handler;
    c->irq_dirty = true;

    /*
     * An exception breaks any outstanding reservation. The architecture
     * permits keeping it, but dropping it is simpler to reason about and
     * guarantees forward progress cannot depend on a handler leaving it
     * intact -- the same call the RISC-V side makes for LR/SC.
     */
    g4mh_ll_drop(c);

    if (EMU_UNLIKELY(c->pm_active)) {
        g4mh_pm_exception(c, cause);
    }
#if EMU_ENABLE_STATS
    c->exc_count++;
#endif
}

/* A guest is left, for something that is the host's. */
static void to_host(g4mh_cpu_t *c)
{
    g4mh_pm_settle(c);
    g4mh_hv_enter(c, G4MH_VM_HOST);
}

/*
 * The ordinary entry point: derive the handler and go. Every cause but a
 * table-reference interrupt resolves without touching memory, so nothing
 * here can fail.
 */
void g4mh_cpu_exception(g4mh_cpu_t *c, g4mh_exc_t cause, uint32_t ret_pc)
{
    /* Before the handler's address, which is by the PSW and the base
     * register of the mode that handles it. */
    if (EMU_UNLIKELY(c->vm == G4MH_VM_GUEST) && g4mh_hv_takes(c, cause)) {
        to_host(c);
    }
    exception_to(c, cause, ret_pc, handler_address(c, cause));
}

void g4mh_cpu_exception_at(g4mh_cpu_t *c, g4mh_exc_t cause, uint32_t ret_pc,
                           uint32_t handler)
{
    exception_to(c, cause, ret_pc, handler);
}

/*
 * The priority ceiling: may an EI interrupt of priority `pri` be
 * acknowledged?
 *
 * Figure 3.17 of the U2B manual is the shape of it -- ISPR *or*
 * PSW.EIMASK, chosen by INTCFG.EPL, and then PLMR, with a mask from
 * either one refusing. Both threshold fields count acceptable levels
 * rather than masked ones, so the test is `pri < value`; reading them
 * the other way is off by one everywhere and admits priority 63, which
 * the architecture never acknowledges.
 */
bool g4mh_ceiling_admits(uint32_t cfg, uint32_t plmr, uint32_t psw,
                         uint32_t ispr, unsigned pri)
{
    /* PLMR applies in both modes. */
    if (pri >= plmr) {
        return false;
    }

    if ((cfg & G4MH_INTCFG_EPL) != 0u) {
        /* 64-priority mode: ISPR is disabled and EIMASK is the ceiling. */
        const uint32_t eimask =
            (psw & G4MH_PSW_EIMASK_MASK) >> G4MH_PSW_EIMASK_SHIFT;
        return pri < eimask;
    }

    /*
     * 16-priority mode. "While a bit in this register is set to 1, same
     * or lower priority interrupts are masked" -- so any ISP bit at a
     * level numerically <= pri refuses.
     *
     * A priority of 16 or above is refused by *any* set bit (note 5 to
     * table 3.44), which falls out of the same mask once every bit below
     * 16 is considered: the mask below is all sixteen when pri >= 15.
     */
    const unsigned n = (pri < G4MH_ISPR_LEVELS) ? (pri + 1u) : G4MH_ISPR_LEVELS;
    const uint32_t blocking = (n >= 32u) ? 0xFFFFFFFFu : ((1u << n) - 1u);

    return (ispr & 0xFFFFu & blocking) == 0u;
}

int g4mh_cpu_pending_irq(const g4mh_cpu_t *c)
{
    unsigned ignored;
    return g4mh_cpu_pending_irq_pri(c, &ignored);
}

int g4mh_cpu_pending_irq_pri(const g4mh_cpu_t *c, unsigned *priority)
{
    if (EMU_UNLIKELY(c->vm == G4MH_VM_GUEST)) {
        int ch;
        const g4mh_hv_irq_t what = g4mh_hv_pending(c, &ch, priority);

        return (what == G4MH_HV_EIINT || what == G4MH_HV_GMEIINT) ? ch : -1;
    }

    /*
     * PSW.ID masks EI interrupts and PSW.NP masks them during an FE
     * exception. Either alone is enough to refuse delivery, and testing
     * them together costs one AND.
     */
    if ((c->psw & (G4MH_PSW_ID | G4MH_PSW_NP)) != 0u) {
        return -1;
    }
    if (c->intc == NULL) {
        return -1;
    }

    /*
     * The controller picks the highest-priority unmasked channel; the
     * ceiling then decides whether the *core* will take it. Asking about
     * the best candidate alone is sufficient rather than a shortcut:
     * every other pending channel has a numerically larger EIP, so a
     * ceiling that refuses this one refuses those too.
     */
    unsigned pri = 64u;
    const int ch = g4mh_intc_pending_pri(c->intc, c->coreid, &pri);

    if (ch < 0 ||
        !g4mh_ceiling_admits(
            c->sr[G4MH_SELID_INT][G4MH_SR_INTCFG],
            c->sr[G4MH_SELID_INT][G4MH_SR_PLMR] & G4MH_PLMR_PLM_MASK, c->psw,
            c->sr[G4MH_SELID_INT][G4MH_SR_ISPR], pri)) {
        return -1;
    }
    *priority = pri;
    return ch;
}

/*
 * Take an interrupt of priority `pri`: raise the ceiling so that nothing
 * of the same or lower priority preempts the handler.
 *
 * Called from the run loop after g4mh_cpu_exception, because the ceiling
 * update is part of *acknowledging* rather than of vectoring -- an
 * exception is not an interrupt and must not touch it.
 */
void g4mh_cpu_ack_priority(g4mh_cpu_t *c, unsigned pri)
{
    const uint32_t cfg = c->sr[G4MH_SELID_INT][G4MH_SR_INTCFG];

    if ((cfg & G4MH_INTCFG_EPL) != 0u) {
        /*
         * 64-priority mode. "When the CPU acknowledges an interrupt, its
         * interrupt priority is stored" -- and since EIMASK admits
         * `p < EIMASK`, storing the priority itself is what blocks the
         * same level as well as lower ones. EIPSW already holds the old
         * PSW, so EIRET restores the previous ceiling for free.
         */
        c->psw = (c->psw & ~G4MH_PSW_EIMASK_MASK) |
                 ((pri & 0x3Fu) << G4MH_PSW_EIMASK_SHIFT);
        c->sr[0][G4MH_SR_PSW] = c->psw;
        return;
    }

    /*
     * 16-priority mode, and only when INTCFG.ISPC leaves the automatic
     * update on -- with ISPC set the guest is doing its own ceiling
     * through PLMR and ISPR becomes its to write.
     *
     * "If the priority of the acknowledged interrupt is 16 to 63,
     * neither bit of the ISP is set to 1." Those interrupts are still
     * acknowledged; they simply record nothing, which is why a later one
     * at the same level is not blocked by this one.
     */
    if ((cfg & G4MH_INTCFG_ISPC) == 0u && pri < G4MH_ISPR_LEVELS) {
        c->sr[G4MH_SELID_INT][G4MH_SR_ISPR] |= 1u << pri;
    }
}

/*
 * EIRET: drop the ceiling this handler raised.
 *
 * "If PSW.EP is 0 when the EIRET instruction is executed, the bit with
 * the highest priority among the ISP15 to ISP0 bits that are set is
 * cleared" -- the *highest*, not one remembered from entry. That is what
 * makes nesting work without the hardware storing a stack: the bits are
 * the stack.
 *
 * EIMASK needs nothing here; EIRET restores the whole PSW from EIPSW and
 * the field comes back with it.
 */
void g4mh_cpu_eiret_priority(g4mh_cpu_t *c)
{
    const uint32_t cfg = c->sr[G4MH_SELID_INT][G4MH_SR_INTCFG];

    if ((cfg & (G4MH_INTCFG_EPL | G4MH_INTCFG_ISPC)) != 0u) {
        return;
    }
    if ((c->psw & G4MH_PSW_EP) != 0u) {
        return; /* returning from an exception, not an int */
    }

    uint32_t ispr = c->sr[G4MH_SELID_INT][G4MH_SR_ISPR] & 0xFFFFu;
    if (ispr == 0u) {
        return;
    }
    /* The lowest set bit is the highest priority. */
    c->sr[G4MH_SELID_INT][G4MH_SR_ISPR] = ispr & (ispr - 1u);
}

/*
 * EIRET is supervisor and restores the whole PSW; FERET is the same from
 * the FE pair. In the host's mode PSWH comes back too, "transferred to
 * PSWH" from EIPSWH or FEPSWH (section 3.10(4)), and with GM set there the
 * guest that GPID names goes on: the PSW just restored is then the host's
 * for as long as the guest runs, whose own ID and NP say which of the
 * host's interrupts are let in, and the guest's own waits in GMPSW, as it
 * was left or as the host wrote it. In a guest, only the guest's.
 */
uint32_t g4mh_cpu_eret(g4mh_cpu_t *c, bool fe)
{
    const uint32_t pc = c->sr[0][fe ? G4MH_SR_FEPC : G4MH_SR_EIPC] & ~1u;

    if (!fe) {
        /*
         * Before PSW is overwritten: whether the ceiling drops depends on
         * PSW.EP *as it was in the handler*, and EIRET is about to replace
         * it with EIPSW.
         */
        g4mh_cpu_eiret_priority(c);
    }
    g4mh_sr_write(c, 0u, G4MH_SR_PSW,
                  c->sr[0][fe ? G4MH_SR_FEPSW : G4MH_SR_EIPSW]);
    if (EMU_UNLIKELY(c->vm == G4MH_VM_HOST)) {
        const uint32_t h =
            c->sr[0][fe ? G4MH_SR_FEPSWH : G4MH_SR_EIPSWH] & G4MH_PSWH_MASK;

        c->sr[0][G4MH_SR_PSWH] = h;
        if ((h & G4MH_PSWH_GM) != 0u) {
            /* The return is an instruction of the host's (3.8, note 2). */
            g4mh_pm_settle_at(c, c->retired + 1u);
            g4mh_hv_enter(c, G4MH_VM_GUEST);
        }
    }
    return pc;
}

bool g4mh_cpu_pending_fe(const g4mh_cpu_t *c)
{
    if (EMU_UNLIKELY(c->vm == G4MH_VM_GUEST)) {
        int ch;
        unsigned pri;
        const g4mh_hv_irq_t what = g4mh_hv_pending(c, &ch, &pri);

        return what != G4MH_HV_NONE && what != G4MH_HV_EIINT &&
               what != G4MH_HV_GMEIINT;
    }

    /*
     * **PSW.ID is not consulted, and that is the whole difference.** An
     * FE-level interrupt is refused only while PSW.NP is set -- that is,
     * while an FE handler is already running -- which is what makes it
     * useful for a timing-protection timer: a guest that has masked EI
     * interrupts still gets it.
     *
     * Checked before the EI path by the run loop, since FE outranks EI.
     */
    if (c->intc == NULL) {
        return false;
    }
    /* FENMI is refused by nothing: not NP, not ID (6.2.2). */
    if (g4mh_intc_fenmi_pending(c->intc)) {
        return true;
    }
    if ((c->psw & G4MH_PSW_NP) != 0u) {
        return false;
    }
    return g4mh_intc_fe_pending(c->intc);
}

bool g4mh_cpu_halt_ends(const g4mh_cpu_t *c)
{
    g4mh_intc_for_t whose;
    unsigned pri;

    return c->intc != NULL &&
           (g4mh_intc_fenmi_pending(c->intc) || g4mh_intc_fe_pending(c->intc) ||
            g4mh_intc_pending_for(c->intc, c->coreid, &pri, &whose) >= 0);
}

/*
 * Take a pending FE-level interrupt at `pc`, FENMI ahead of FEINT, for
 * both backends; false if there is none. The JIT's copy of the FEINT
 * delivery was the first thing to drift from the interpreter's.
 */
bool g4mh_cpu_take_fe(g4mh_cpu_t *c, uint32_t pc)
{
    if (c->intc == NULL) {
        return false;
    }
    if (EMU_UNLIKELY(c->vm == G4MH_VM_GUEST)) {
        int ch;
        unsigned pri;
        const g4mh_hv_irq_t what = g4mh_hv_pending(c, &ch, &pri);

        switch (what) {
        case G4MH_HV_FENMI:
            break; /* as in any mode, below: g4mh_hv_takes knows it */
        case G4MH_HV_FEINT:
            to_host(c);
            g4mh_cpu_exception(c, G4MH_EXC_FEINT, pc);
            return true;
        case G4MH_HV_BGFEINT:
        case G4MH_HV_BGEIINT:
            /* The host is told and nothing is acknowledged: the interrupt
             * is that guest's to take, once the host has let it run. */
            g4mh_cpu_exception(c, g4mh_hv_bg_cause(c, what, ch), pc);
            return true;
        case G4MH_HV_GMFEINT:
            g4mh_cpu_exception(c, G4MH_EXC_FEINT, pc);
            return true;
        default:
            return false;
        }
    }
    if (g4mh_intc_fenmi_pending(c->intc)) {
        g4mh_intc_ack_fenmi(c->intc);
        g4mh_cpu_exception(c, G4MH_EXC_FENMI, pc);
        return true;
    }
    if ((c->psw & G4MH_PSW_NP) == 0u && g4mh_intc_fe_pending(c->intc)) {
        g4mh_cpu_exception(c, G4MH_EXC_FEINT, pc);
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Reservations                                                        */
/* ------------------------------------------------------------------ */

/*
 * Every core, so a store can break the others' reservations. The only
 * cross-core mutable state in the model -- see docs/host/g4mh/multicore.md;
 * if a second one ever appears, that is the moment threading stops being
 * a locking exercise and becomes a redesign.
 */
static g4mh_cpu_t *g_cores[G4MH_PE_COUNT];
static unsigned g_core_count;

emu_lock_t g4mh_sys_lock = EMU_LOCK_INIT;

/*
 * How many cores currently hold one. Kept as a count rather than derived
 * by walking, because g4mh_ll_break is called from the store path and the
 * common answer is "none" -- one predictable branch for a guest that never
 * takes a reservation, which is most of them.
 */
static unsigned g_ll_held;

void g4mh_ll_register(g4mh_cpu_t *c)
{
    /*
     * Indexed by core id, not appended.
     *
     * Appending is only correct if this is called exactly once per core
     * for the life of the program, and it is not: every emu_system_open
     * re-inits every core, and a reload does it again. The table filled
     * with whatever registered first -- including the same core several
     * times over, since most callers open core 0 alone -- and once
     * g_core_count reached G4MH_PE_COUNT every later registration was
     * silently dropped. A core that registered after that point was
     * invisible to g4mh_ll_break, so a store from it broke nobody's
     * reservation and every LL/SC in the guest quietly succeeded.
     *
     * By index it is idempotent, which is what a function called once
     * per core per open has to be.
     */
    if (c->coreid < G4MH_PE_COUNT) {
        g_cores[c->coreid] = c;
        if (c->coreid >= g_core_count) {
            g_core_count = c->coreid + 1u;
        }
    }
}

/*
 * Read without the lock, on every store: a hint, and under threads a
 * stale one is harmless -- a reservation taken a moment ago is checked
 * by STC.W's compare-and-swap whatever this said. Relaxed atomics, which
 * are plain loads and stores on every host here.
 */
bool g4mh_any_reservation(void)
{
    return __atomic_load_n(&g_ll_held, __ATOMIC_RELAXED) != 0u;
}

static void ll_held_add(int d)
{
    __atomic_store_n(
        &g_ll_held, __atomic_load_n(&g_ll_held, __ATOMIC_RELAXED) + (unsigned)d,
        __ATOMIC_RELAXED); /* only ever under the lock */
}

void g4mh_ll_break(uint32_t addr)
{
    const uint32_t word = addr & ~3u;

    emu_lock(&g4mh_sys_lock);
    for (unsigned i = 0; i < g_core_count; i++) {
        g4mh_cpu_t *c = g_cores[i];
        if (c->ll_valid && c->ll_addr == word) {
            c->ll_valid = false;
            ll_held_add(-1);
        }
    }
    emu_unlock(&g4mh_sys_lock);
}

/* Take a reservation on `addr` for `c`, replacing any it already held. */
void g4mh_ll_take(g4mh_cpu_t *c, uint32_t addr)
{
    emu_lock(&g4mh_sys_lock);
    if (!c->ll_valid) {
        ll_held_add(1);
    }
    c->ll_valid = true;
    c->ll_addr = addr & ~3u;
    emu_unlock(&g4mh_sys_lock);
}

/* Drop `c`'s reservation, if it has one. */
void g4mh_ll_drop(g4mh_cpu_t *c)
{
    emu_lock(&g4mh_sys_lock);
    if (c->ll_valid) {
        c->ll_valid = false;
        ll_held_add(-1);
    }
    emu_unlock(&g4mh_sys_lock);
}

/*
 * MDP, with the detail table 3.115 puts in the cause's top half: which
 * permission was refused, in the mode the access was made in, and what
 * kind of instruction made it (`kind`: G4MH_EXC_D_RMW, _BL or 0). An
 * instruction that both reads and writes sets a bit for each it was
 * refused -- the table's notes 1 and 2 say the R bit for "a read
 * violation" and the W bit for "a write violation", and a read-modify-
 * write can be both; that both appear together is this file's reading.
 */
EMU_NOINLINE g4mh_exc_t g4mh_mdp(g4mh_cpu_t *c, uint32_t addr, uint32_t size,
                                 bool rd, bool wr, uint32_t kind)
{
    const bool um = (c->psw & G4MH_PSW_UM) != 0u;
    const uint32_t r = um ? G4MH_EXC_D_UR : G4MH_EXC_D_SR;
    const uint32_t w = um ? G4MH_EXC_D_UW : G4MH_EXC_D_SW;

    c->fault_addr = addr;
#if G4MH_EXT_MPU
    {
        /* A bit under whoever refused it: a guest's own entries come
         * before the host's (R01UH0865EJ0140 table 5.4), so that where
         * one permission was refused by each it is the guest's that is
         * reported, with its own bit. */
        uint32_t d[3] = {0u, 0u, 0u};

        if (rd) {
            d[g4mh_mpu_refuser(c->mpu, addr, size, G4MH_MPU_READ, um,
                               c->spid)] |= r;
        }
        if (wr) {
            d[g4mh_mpu_refuser(c->mpu, addr, size, G4MH_MPU_WRITE, um,
                               c->spid)] |= w;
        }
        return d[G4MH_MPU_BY_OWN] != 0u
                   ? (G4MH_EXC_MDP | kind | d[G4MH_MPU_BY_OWN])
                   : (G4MH_EXC_MDP | G4MH_EXC_BY_HOST | kind |
                      d[G4MH_MPU_BY_HOST]);
    }
#else
    (void)size;
    return G4MH_EXC_MDP | kind | (rd ? r : 0u) | (wr ? w : 0u);
#endif
}

/*
 * A data access that the bus answered with an error, there being nothing at
 * the address or something that refused it. "An error that is detected
 * externally to the CPU does not generate a SYSERR exception" (R01UH0923EJ0130
 * 3.2.4.1(2)(c)), nor is it a protection violation: it is error 255 of the
 * ECM, 287 of PE1 and 319 of PE2 (3.10.12), and the program goes on. What a
 * load reads there the manual does not say; it is 0 here, as it says of the
 * registers of the units that answer so.
 *
 * It was MDP, under a comment that the part has no other name for it.
 */
EMU_NOINLINE void g4mh_access_error(g4mh_cpu_t *c, uint32_t addr)
{
    c->access_errors++;
    c->access_error_at = addr;
    if (c->ecm != NULL) {
        g4mh_ecm_error(c->ecm, G4MH_ECM_ERR_ACCESS(c->coreid));
    }
}

#if G4MH_EXT_MPU
/*
 * May the instruction at `pc` execute: every halfword of it in an area
 * that permits execution, in the mode given.
 *
 * Not one area: "the instruction may be executed if both areas are
 * enabled. If one area is disabled, however, the instruction cannot be
 * executed even if the other area is enabled" (3.2.5.1(3)(d)). Checking
 * the first halfword alone was argued safe because every area bound is
 * 4-byte aligned -- and a 32-bit instruction at ...FE has its second
 * halfword in the next word all the same, so it executed from an area
 * that refused it. A 48-bit one always spans two words.
 *
 * The length comes from the code, so this reads it. Only ever called
 * with the MPU on; a halfword the bus cannot fetch is left to the fetch
 * that follows, which reports it.
 */
static EMU_ALWAYS_INLINE g4mh_mpu_by_t halfword(const g4mh_cpu_t *c,
                                                uint32_t at, bool user,
                                                bool who)
{
    if (who) {
        return g4mh_mpu_refuser(c->mpu, at, 2u, G4MH_MPU_FETCH, user, c->spid);
    }
    return g4mh_mpu_permits(c->mpu, at, 2u, G4MH_MPU_FETCH, user, c->spid)
               ? G4MH_MPU_BY_NONE
               : G4MH_MPU_BY_OWN;
}

/* `who`: say which entries refused, or only that some did, which is asked
 * of every instruction interpreted. */
static EMU_ALWAYS_INLINE g4mh_mpu_by_t fetch_refused(const g4mh_cpu_t *c,
                                                     uint32_t pc, bool user,
                                                     bool who)
{
    uint16_t w0, w1;
    g4mh_mpu_by_t by = halfword(c, pc, user, who);

    if (by != G4MH_MPU_BY_NONE) {
        return by;
    }
    if (emu_bus_fetch16(c->bus, pc, &w0) != EMU_FAULT_NONE ||
        g4mh_insn_len(w0) == 2u ||
        emu_bus_fetch16(c->bus, pc + 2u, &w1) != EMU_FAULT_NONE) {
        return G4MH_MPU_BY_NONE;
    }
    const uint32_t len = !g4mh_insn_is_48(w0, w1) ? 4u
                         : g4mh_insn_is_64(w0, w1) ? 8u
                                                   : 6u;

    for (uint32_t off = 2u; off < len; off += 2u) {
        by = halfword(c, pc + off, user, who);
        if (by != G4MH_MPU_BY_NONE) {
            return by;
        }
    }
    return G4MH_MPU_BY_NONE;
}

EMU_NOINLINE bool g4mh_fetch_permitted(const g4mh_cpu_t *c, uint32_t pc,
                                       bool user)
{
    return fetch_refused(c, pc, user, false) == G4MH_MPU_BY_NONE;
}
#endif

/* The violation is the first refused halfword's, from the lowest up. */
EMU_NOINLINE g4mh_exc_t g4mh_mip(g4mh_cpu_t *c, uint32_t pc)
{
    const bool um = (c->psw & G4MH_PSW_UM) != 0u;
    uint32_t e = G4MH_EXC_MIP | (um ? G4MH_EXC_D_UX : G4MH_EXC_D_SX);

    c->fault_addr = pc;
#if G4MH_EXT_MPU
    if (fetch_refused(c, pc, um, true) == G4MH_MPU_BY_HOST) {
        e |= G4MH_EXC_BY_HOST;
    }
#endif
    return e;
}

uint8_t *g4mh_rmw_ptr(g4mh_cpu_t *c, uint32_t addr, uint32_t size, bool write,
                      g4mh_exc_t *exc)
{
    *exc = G4MH_EXC_NONE;
    if (EMU_UNLIKELY((addr & (size - 1u)) != 0u)) {
        c->fault_addr = addr;
        *exc = G4MH_EXC_MAE;
        return NULL;
    }
#if G4MH_EXT_MPU
    if (EMU_UNLIKELY(c->mpu_active)) {
        const bool um = (c->psw & G4MH_PSW_UM) != 0u;
        const bool rd_bad =
            !g4mh_mpu_permits(c->mpu, addr, size, G4MH_MPU_READ, um, c->spid);
        const bool wr_bad = write && !g4mh_mpu_permits(c->mpu, addr, size,
                                                       G4MH_MPU_WRITE, um,
                                                       c->spid);

        if (rd_bad || wr_bad) {
            /* Only SET1/NOT1/CLR1 and CAXI raise what this reports:
             * STC's caller takes the ordinary store on a refusal. */
            *exc = g4mh_mdp(c, addr, size, true, write, G4MH_EXC_D_RMW);
            return NULL;
        }
    }
#else
    (void)write;
#endif
    const emu_region_t *const r = emu_bus_find(c->bus, addr);

    if (r == NULL || r->kind != EMU_MEM_RAM || r->host == NULL ||
        (r->perm & EMU_PERM_W) == 0u || addr - r->base > r->size - size) {
        return NULL; /* not plain RAM: the ordinary, locked path */
    }
    return (uint8_t *)r->host + (addr - r->base);
}

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

/*
 * Beside the interpreter's loop (EMU_INTERP_HELPER) only where there is
 * no JIT, as ARMv7-M's rd_u and wr_u are: every interpreted load and
 * store calls one, and in ITCM interpreted CoreMark on the F746 was
 * 3.67% faster at two layouts -- where in a JIT build the same move cost
 * the JIT 3.16% and 3.06%.
 */
#if EMU_HAVE_JIT
#define G4MH_ACCESS_PLACE
#else
#define G4MH_ACCESS_PLACE EMU_INTERP_HELPER
#endif

G4MH_ACCESS_PLACE g4mh_exc_t g4mh_load(g4mh_cpu_t *c, uint32_t addr,
                                       uint32_t size, bool sign_extend,
                                       uint32_t *out)
{
    if (EMU_UNLIKELY((addr & (size - 1u)) != 0u)) {
        c->fault_addr = addr;
        return G4MH_EXC_MAE;
    }
#if G4MH_EXT_MPU
    /*
     * One predicted branch for a guest that never enables the MPU. The
     * check is *after* the alignment test on purpose: MAE and MDP are
     * both FE-level and a misaligned access to a protected area has to
     * report one of them, and the architecture detects the misalignment
     * as part of forming the access.
     */
    if (EMU_UNLIKELY(c->mpu_active) &&
        !g4mh_mpu_permits(c->mpu, addr, size, G4MH_MPU_READ,
                          (c->psw & G4MH_PSW_UM) != 0u, c->spid)) {
        return g4mh_mdp(c, addr, size, true, false, 0u);
    }
#endif

    uint32_t v;
    if (EMU_UNLIKELY(emu_bus_read(c->bus, addr, size, &v) != EMU_FAULT_NONE)) {
        g4mh_access_error(c, addr);
        v = 0u;
    }

    if (sign_extend && size < 4u) {
        v = (uint32_t)emu_sext(v, size * 8u);
    }
    *out = v;
    return G4MH_EXC_NONE;
}

G4MH_ACCESS_PLACE g4mh_exc_t g4mh_store(g4mh_cpu_t *c, uint32_t addr,
                                        uint32_t size, uint32_t val)
{
    if (EMU_UNLIKELY((addr & (size - 1u)) != 0u)) {
        c->fault_addr = addr;
        return G4MH_EXC_MAE;
    }
#if G4MH_EXT_MPU
    /*
     * Refused before the bus sees it: "the result of the access which is
     * judged as prohibited is not reflected in memory or I/O devices".
     * Checking after the write and rolling back would be visible to a
     * peripheral, which is the whole reason the order matters.
     */
    if (EMU_UNLIKELY(c->mpu_active) &&
        !g4mh_mpu_permits(c->mpu, addr, size, G4MH_MPU_WRITE,
                          (c->psw & G4MH_PSW_UM) != 0u, c->spid)) {
        return g4mh_mdp(c, addr, size, false, true, 0u);
    }
#endif

    if (EMU_UNLIKELY(emu_bus_write(c->bus, addr, size, val) != EMU_FAULT_NONE)) {
        g4mh_access_error(c, addr);
        return G4MH_EXC_NONE;
    }

    /*
     * Any store, from any core, breaks a reservation covering the word.
     * Gated on the global count so this is one predictable branch when no
     * core is in an LL/SC sequence, which is the overwhelmingly common
     * case and the reason the count exists at all.
     */
    if (EMU_UNLIKELY(g4mh_any_reservation())) {
        g4mh_ll_break(addr);
    }
    return G4MH_EXC_NONE;
}

/*
 * A table read made as supervisor: the MPU is asked about mode SV and
 * PSW is left as it was, so an exception from it saves the PSW the
 * program had. Only the mode moves; the SPID is the core's.
 */
g4mh_exc_t g4mh_load_sv(g4mh_cpu_t *c, uint32_t addr, uint32_t *out)
{
    const uint32_t psw = c->psw;
    g4mh_exc_t e;

    c->psw = psw & ~G4MH_PSW_UM;
    e = g4mh_load(c, addr, 4u, false, out);
    c->psw = psw;
    return e;
}

static g4mh_exc_t store_sv(g4mh_cpu_t *c, uint32_t addr, uint32_t val)
{
    const uint32_t psw = c->psw;
    g4mh_exc_t e;

    c->psw = psw & ~G4MH_PSW_UM;
    e = g4mh_store(c, addr, 4u, val);
    c->psw = psw;
    return e;
}

/* ------------------------------------------------------------------ */
/* Register banks (3.2.4.5)                                            */
/* ------------------------------------------------------------------ */

/*
 * A bank's words, highest address first: PC, PSW, EIIC, FPSR, r1-r19,
 * then r30 (save mode 0, 60H a bank) or r20-r29, r30, r31 (save mode
 * 1, 90H) -- table 3.109. Bank n's first word is at RBIP - n x size - 4.
 */
#define BANK_WORDS_MD0 24u
#define BANK_WORDS_MD1 35u

static unsigned bank_layout(const g4mh_cpu_t *c, uint32_t *size)
{
    const bool md1 = (c->sr[G4MH_SELID_INT][G4MH_SR_RBCR0] & G4MH_RBCR0_MD) != 0u;

    *size = md1 ? 0x90u : 0x60u;
    return md1 ? BANK_WORDS_MD1 : BANK_WORDS_MD0;
}

/*
 * The general register in word k (k >= 4) of a bank: r1..r19 in words
 * 4..22, and then r30 in save mode 0, or r20..r31 in order in mode 1.
 */
static unsigned bank_reg(unsigned k, unsigned words)
{
    return (words == BANK_WORDS_MD0 && k == 23u) ? 30u : k - 3u;
}

/*
 * Does an interrupt on `ch` of priority `pri` use a register bank: the
 * table reference method (the controller asks for it and DV does not
 * override it), and RBCR0.BE for its priority -- bit 15 for 15 and up.
 * Not the host's: "in host mode, the register bank function cannot be used
 * when an interrupt (EIINTn) is acknowledged" (R01UH0865EJ0140 4.5.1).
 */
static bool irq_uses_bank(const g4mh_cpu_t *c, uint32_t ch, unsigned pri)
{
    const uint32_t base = (c->psw & G4MH_PSW_EBV) ? c->sr[1][G4MH_SR_EBASE]
                                                  : c->sr[1][G4MH_SR_RBASE];
    const unsigned bit = pri < 15u ? pri : 15u;

    return c->vm != G4MH_VM_HOST && (base & G4MH_BASE_DV) == 0u &&
           g4mh_intc_chan_is_table(c->intc, ch) &&
           ((c->sr[G4MH_SELID_INT][G4MH_SR_RBCR0] >> bit) & 1u) != 0u;
}

/*
 * Save the context onto bank RBNR.BN and count it, or return the MDP a
 * write took. The PSW saved is the interrupted one: this runs before
 * the entry. Written as supervisor, whatever PSW.UM was.
 */
static g4mh_exc_t bank_save(g4mh_cpu_t *c, uint32_t pc, uint32_t cause)
{
    uint32_t size;
    const unsigned words = bank_layout(c, &size);
    const uint32_t bn = c->sr[G4MH_SELID_INT][G4MH_SR_RBNR] & 0x3Fu;
    const uint32_t top =
        (c->sr[G4MH_SELID_INT][G4MH_SR_RBIP] & ~0xFu) - bn * size;

    for (unsigned k = 0u; k < words; k++) {
        const uint32_t v = (k == 0u)   ? pc
                           : (k == 1u) ? c->psw
                           : (k == 2u) ? cause
                           : (k == 3u) ? c->sr[0][G4MH_SR_FPSR]
                                       : c->r[bank_reg(k, words)];
        const g4mh_exc_t e = store_sv(c, top - 4u * (k + 1u), v);

        if (e != G4MH_EXC_NONE) {
            /* Terminating, 95H, as the table read's: "the exception
             * cause code of this MDP exception differs from that of
             * resumable-type MDP exceptions" (table 3.110 note 2). */
            return G4MH_EXC_IS_MDP(G4MH_EXC_CODE(e))
                       ? e + (G4MH_EXC_MDP_TABLE - G4MH_EXC_MDP)
                       : e;
        }
    }
    c->sr[G4MH_SELID_INT][G4MH_SR_RBNR] = bn + 1u;
    return G4MH_EXC_NONE;
}

/*
 * Accept EI interrupt `ch`, of priority `pri`, at `pc` -- one function
 * for both backends. The interpreter and the JIT each had their own
 * copy of this, and three things had been added to one and found
 * missing from the other (FE delivery, the ISPR ceiling, the order of
 * the table read and the acknowledgement); the register bank would have
 * been a fourth.
 *
 * In the order of figure 3.24: a bank that would overflow is a
 * terminating SYSERR 1CH with the interrupt held; the table read and
 * then the save can each take an MDP 95H, with the interrupt held too
 * -- so the controller is acknowledged only once all of it succeeded.
 * An interrupt that saved onto a bank runs with PSW.ID as RBCR1.NC says.
 *
 * In a guest it may be the host's, which goes there first: the table is
 * the host's then, and read as the host.
 */
EMU_NOINLINE void g4mh_cpu_take_eiint(g4mh_cpu_t *c, uint32_t ch, unsigned pri,
                                      uint32_t pc)
{
    uint32_t vec;
    g4mh_exc_t e;
    bool bank;

    if (EMU_UNLIKELY(c->vm == G4MH_VM_GUEST) &&
        (g4mh_intc_bind(c->intc, ch) & G4MH_EIBD_GM) == 0u) {
        to_host(c);
    }
    bank = irq_uses_bank(c, ch, pri);
    if (bank) {
        const uint32_t bn = c->sr[G4MH_SELID_INT][G4MH_SR_RBNR] & 0x3Fu;
        const uint32_t ulnr =
            G4MH_INTCFG_ULNR(c->sr[G4MH_SELID_INT][G4MH_SR_INTCFG]);

        if (bn > ulnr || bn == 63u) {
            /* Its condition is the NP of the mode that handles it (table
             * 4.1): a guest's is clear, or there were no interrupt, and
             * the host's may not be. It waits, and the interrupt too. */
            if (c->vm == G4MH_VM_GUEST &&
                g4mh_hv_takes(c, G4MH_EXC_SYSERR_BANK) &&
                (c->sr[G4MH_SELID_GUEST][G4MH_SR_GMPSW] & G4MH_PSW_NP) != 0u) {
                return;
            }
            g4mh_cpu_exception(c, G4MH_EXC_SYSERR_BANK, pc);
            return;
        }
    }
    e = g4mh_cpu_irq_vector(c, ch, &vec);
    if (e == G4MH_EXC_NONE && bank) {
        e = bank_save(c, pc, G4MH_EXC_EIINT_BASE + ch);
        if (e != G4MH_EXC_NONE) {
            c->mei_bank = 1u;
            g4mh_cpu_exception(c, e, pc);
            c->mei_bank = 0u;
            return;
        }
    }
    if (e != G4MH_EXC_NONE) {
        g4mh_cpu_exception(c, e, pc);
        return;
    }
    g4mh_intc_ack(c->intc, ch);
    exception_to(c, G4MH_EXC_EIINT_BASE + ch, pc, vec);
    if (bank &&
        ((c->sr[G4MH_SELID_INT][G4MH_SR_RBCR1] >> (pri < 15u ? pri : 15u)) &
         1u) == 0u) {
        c->psw &= ~G4MH_PSW_ID;
        c->sr[0][G4MH_SR_PSW] = c->psw;
    }
    /*
     * After the entry, because it reads the PSW the entry has updated and
     * writes the ceiling the handler runs under: done first, EIPSW would
     * save the raised ceiling and EIRET restore it.
     */
    g4mh_cpu_ack_priority(c, pri);
}

/*
 * RESBANK: put back what the last interrupt saved onto bank BN - 1, into
 * EIPC, EIPSW, EIIC, FPSR and the registers, and count it off. With no
 * bank in use, SYSERR 1DH, resumable. Every word is read before any
 * register is written, so an MDP -- resumable, at the RESBANK -- leaves
 * nothing half restored: the manual allows a partial restore there
 * (3.2.4.5(3)(a) note 2) and requires only that the instruction can be
 * run again, which it can either way.
 */
EMU_NOINLINE g4mh_exc_t g4mh_resbank(g4mh_cpu_t *c)
{
    uint32_t size;
    const unsigned words = bank_layout(c, &size);
    const uint32_t bn = c->sr[G4MH_SELID_INT][G4MH_SR_RBNR] & 0x3Fu;
    uint32_t w[BANK_WORDS_MD1];

    if (bn == 0u) {
        return G4MH_EXC_SYSERR_RESBANK;
    }
    {
        /* Bank BN - 1 ends where bank BN begins: RBIP - (BN - 1) x size. */
        const uint32_t top =
            (c->sr[G4MH_SELID_INT][G4MH_SR_RBIP] & ~0xFu) - (bn - 1u) * size;

        /* In the restore order, from the lowest word up (table 3.109). */
        for (unsigned k = words; k-- > 0u;) {
            const g4mh_exc_t e =
                g4mh_load(c, top - 4u * (k + 1u), 4u, false, &w[k]);

            if (e != G4MH_EXC_NONE) {
                return e;
            }
        }
    }
    c->sr[0][G4MH_SR_EIPC] = w[0];
    g4mh_sr_write(c, 0u, G4MH_SR_EIPSW, w[1]);
    c->sr[0][G4MH_SR_EIIC] = w[2];
    g4mh_sr_write(c, 0u, G4MH_SR_FPSR, w[3]);
    for (unsigned k = 4u; k < words; k++) {
        c->r[bank_reg(k, words)] = w[k];
    }
    c->sr[G4MH_SELID_INT][G4MH_SR_RBNR] = bn - 1u;
    return G4MH_EXC_NONE;
}

/*
 * LD.DW and ST.DW: one eight-byte access, as the MPU sees it.
 *
 * "It is necessary that the associated memory access is encompassed
 * entirely in a single access enabled area. No accesses that span over
 * two or more areas are allowed even when the access enabled areas are
 * allocated in contiguous spaces" -- with LD.DW and ST.DW named as where
 * that happens (3.2.5.1(3)(d), table 3.112), and one spanning
 * 0xFFFFFFFF to 0 raises MDP even under an area covering everything
 * (table 3.114). Two word accesses each checked alone allowed both, and
 * a refused second word left ST.DW's first written.
 *
 * Word alignment, not doubleword: no MAE on a word boundary (the
 * caution under LD.DW). The bus sees two words, low first.
 */
static bool span_refused(g4mh_cpu_t *c, uint32_t addr, uint32_t size,
                         g4mh_mpu_acc_t acc)
{
#if G4MH_EXT_MPU
    if (EMU_UNLIKELY(c->mpu_active) &&
        !g4mh_mpu_permits(c->mpu, addr, size, acc,
                          (c->psw & G4MH_PSW_UM) != 0u, c->spid)) {
        return true;
    }
#else
    (void)c;
    (void)addr;
    (void)size;
    (void)acc;
#endif
    return false;
}

static bool dw_refused(g4mh_cpu_t *c, uint32_t addr, g4mh_mpu_acc_t acc)
{
    return span_refused(c, addr, 8u, acc);
}

g4mh_exc_t g4mh_load_dw(g4mh_cpu_t *c, uint32_t addr, uint32_t *lo,
                        uint32_t *hi)
{
    if (EMU_UNLIKELY((addr & 3u) != 0u)) {
        c->fault_addr = addr;
        return G4MH_EXC_MAE;
    }
    if (dw_refused(c, addr, G4MH_MPU_READ)) {
        return g4mh_mdp(c, addr, 8u, true, false,
                        (addr & 4u) ? G4MH_EXC_D_MS : 0u);
    }
    if (EMU_UNLIKELY(emu_bus_read(c->bus, addr, 4u, lo) != EMU_FAULT_NONE)) {
        g4mh_access_error(c, addr);
        *lo = 0u;
    }
    if (EMU_UNLIKELY(emu_bus_read(c->bus, addr + 4u, 4u, hi) != EMU_FAULT_NONE)) {
        g4mh_access_error(c, addr + 4u);
        *hi = 0u;
    }
    return G4MH_EXC_NONE;
}

g4mh_exc_t g4mh_store_dw(g4mh_cpu_t *c, uint32_t addr, uint32_t lo,
                         uint32_t hi)
{
    if (EMU_UNLIKELY((addr & 3u) != 0u)) {
        c->fault_addr = addr;
        return G4MH_EXC_MAE;
    }
    if (dw_refused(c, addr, G4MH_MPU_WRITE)) {
        return g4mh_mdp(c, addr, 8u, false, true,
                        (addr & 4u) ? G4MH_EXC_D_MS : 0u);
    }
    /* The MPU has passed both words; the bus decides each. */
    g4mh_exc_t e = g4mh_store(c, addr, 4u, lo);
    if (e == G4MH_EXC_NONE) {
        e = g4mh_store(c, addr + 4u, 4u, hi);
    }
    return e;
}

/*
 * LDV.QW and STV.QW: "the access to an address that is not at the
 * quad-word boundary" is MAE (3.2.2.1(3)) -- only the double-word is let
 * off with word alignment -- and the MPU sees the sixteen bytes as one
 * access in one area (table 3.111). The bus sees four words, low first.
 */
g4mh_exc_t g4mh_load_qw(g4mh_cpu_t *c, uint32_t addr, uint32_t w[4])
{
    if (EMU_UNLIKELY((addr & 15u) != 0u)) {
        c->fault_addr = addr;
        return G4MH_EXC_MAE;
    }
    if (span_refused(c, addr, 16u, G4MH_MPU_READ)) {
        return g4mh_mdp(c, addr, 16u, true, false, 0u);
    }
    for (unsigned n = 0u; n < 4u; n++) {
        if (EMU_UNLIKELY(emu_bus_read(c->bus, addr + 4u * n, 4u, &w[n]) !=
                         EMU_FAULT_NONE)) {
            g4mh_access_error(c, addr + 4u * n);
            w[n] = 0u;
        }
    }
    return G4MH_EXC_NONE;
}

g4mh_exc_t g4mh_store_qw(g4mh_cpu_t *c, uint32_t addr, const uint32_t w[4])
{
    if (EMU_UNLIKELY((addr & 15u) != 0u)) {
        c->fault_addr = addr;
        return G4MH_EXC_MAE;
    }
    if (span_refused(c, addr, 16u, G4MH_MPU_WRITE)) {
        return g4mh_mdp(c, addr, 16u, false, true, 0u);
    }
    for (unsigned n = 0u; n < 4u; n++) {
        const g4mh_exc_t e = g4mh_store(c, addr + 4u * n, 4u, w[n]);

        if (e != G4MH_EXC_NONE) {
            return e;
        }
    }
    return G4MH_EXC_NONE;
}

/* ------------------------------------------------------------------ */
/* System registers                                                    */
/* ------------------------------------------------------------------ */

/*
 * Figure 3.3, before the register is reached: is it a coprocessor's
 * whose CUn is clear (UCPOP), then is it SV in user mode (PIE). The
 * permissions are tables 3.9, 3.43, 3.50, 3.57, 3.64, 3.78, 3.86, 3.94
 * and 3.102 of R01UH0923EJ0130; every register not named as UM there is
 * SV, and one not listed at all "is handled as having the SV
 * permission" (3.2.2.5(4)). So this lists what user mode may reach, and
 * g4mh_hv_access what the host's supervisor alone may.
 */
g4mh_exc_t g4mh_sr_access(const g4mh_cpu_t *c, unsigned bank, unsigned reg,
                          bool write)
{
    unsigned cu = 3u; /* none */
    bool user_ok = false;

    switch (bank) {
    case 0u:
        if (reg == G4MH_SR_FPSR || reg == G4MH_SR_FPEPC) {
            cu = 0u; /* CU0 and SV */
        } else if (reg >= G4MH_SR_FPST && reg <= G4MH_SR_FPCFG) {
            cu = 0u;
            user_ok = true;
        } else {
            user_ok = reg == G4MH_SR_PSW || reg == G4MH_SR_CTPC ||
                      reg == G4MH_SR_CTPSW || reg == G4MH_SR_CTBP;
        }
        break;
    case 2u: /* PEID and BMID */
        user_ok = reg <= 1u;
        break;
    case G4MH_SELID_FXU:
        if (reg == 6u) { /* FXSR: CU1 and SV */
            cu = 1u;
        } else if (reg == 8u || reg == 9u || reg == 10u || reg == 12u ||
                   reg == 13u) {
            cu = 1u;
            user_ok = true;
        }
        break;
    case G4MH_SELID_PMU: /* TSCOUNTL/H: read UM, write SV */
        user_ok = !write && (reg == G4MH_SR_TSCOUNTL || reg == G4MH_SR_TSCOUNTH);
        break;
    case G4MH_SELID_PM: /* PMCTRLn, PMCOUNTn: as PMUMCTRL.PMUEn says */
    case G4MH_SELID_PMSUB: /* PMSUBCNDn */
        if ((reg & 7u) == reg ||
            (bank == G4MH_SELID_PM && reg >= G4MH_SR_PMCOUNT0 &&
             reg < G4MH_SR_PMCOUNT0 + G4MH_PM_CHANNELS)) {
            user_ok = ((c->sr[G4MH_SELID_PMU][G4MH_SR_PMUMCTRL] >> (reg & 7u)) &
                       1u) != 0u;
        }
        break;
    default:
        break;
    }

    if (cu < 3u && (c->psw & (G4MH_PSW_CU0 << cu)) == 0u) {
        return G4MH_EXC_UCPOP + cu;
    }
    if (EMU_UNLIKELY(c->vm != G4MH_VM_OFF)) {
        return g4mh_hv_access(c, bank, reg, write, user_ok);
    }
    if ((c->psw & G4MH_PSW_UM) != 0u && !user_ok) {
        return G4MH_EXC_PIE;
    }
    return G4MH_EXC_NONE;
}

/*
 * **Out of line, all three.** Inlined -- LDSR's checks in the
 * interpreter's switch, and GCC splitting g4mh_sr_write to put its head
 * at every call -- they grew the run loop by 1.5 KB and cost interpreted
 * CoreMark 2.2% on the F746 (91.20 to 93.20 host cycles an instruction,
 * at three layouts), for instructions CoreMark never runs.
 */
static bool counters(unsigned bank)
{
    return bank == G4MH_SELID_PM || bank == G4MH_SELID_PMSUB;
}

EMU_NOINLINE g4mh_exc_t g4mh_ldsr(g4mh_cpu_t *c, unsigned bank, unsigned reg,
                                  uint32_t val)
{
    const g4mh_exc_t e = g4mh_sr_access(c, bank, reg, true);

    if (e != G4MH_EXC_NONE) {
        return e;
    }
    /*
     * PSW's permission is per bit: in user mode an LDSR writes the five
     * flags and ignores the rest, with no PIE (table 3.14).
     */
    if (bank == 0u && reg == G4MH_SR_PSW && (c->psw & G4MH_PSW_UM) != 0u) {
        val = (c->psw & ~0x1Fu) | (val & 0x1Fu);
    }
    if (counters(bank)) {
        /* "The LDSR which starts counting is not included, but the LDSR
         * which stops counting is": it is counted as things were. */
        g4mh_pm_settle_at(c, c->retired + 1u);
    }
    g4mh_sr_write(c, bank, reg, val);
    return G4MH_EXC_NONE;
}

EMU_NOINLINE g4mh_exc_t g4mh_stsr(g4mh_cpu_t *c, unsigned bank, unsigned reg,
                                  uint32_t *out)
{
    const g4mh_exc_t e = g4mh_sr_access(c, bank, reg, false);

    if (e == G4MH_EXC_NONE) {
        if (counters(bank)) {
            g4mh_pm_settle(c); /* the instructions before this one */
        }
        *out = g4mh_sr_read(c, bank, reg);
    }
    return e;
}

/*
 * FPST, FPCC and FPCFG are windows onto FPSR, and FXST and FXCFG onto
 * FXSR (tables 3.53-3.55, 3.59 and 3.61): each shows some of its bits in
 * other places, and "values written to these bits are reflected in" it.
 * They were stored on their own, so FPCC never showed a comparison and a
 * write to FPCFG changed no rounding -- under a comment in g4mh_types.h
 * saying that g4mh_sr_read and g4mh_sr_write routed them. The window
 * numbers are the same in both banks: ST at 8, CC at 9, CFG at 10.
 */
static bool fp_window(unsigned bank, unsigned reg, unsigned *backing)
{
    if (bank == 0u && reg >= G4MH_SR_FPST && reg <= G4MH_SR_FPCFG) {
        *backing = G4MH_SR_FPSR;
        return true;
    }
    if (bank == G4MH_SELID_FXU &&
        (reg == G4MH_SR_FXST || reg == G4MH_SR_FXCFG)) {
        *backing = G4MH_SR_FXSR;
        return true;
    }
    return false;
}

static uint32_t window_read(uint32_t sr, unsigned reg)
{
    switch (reg) {
    case G4MH_SR_FPST: /* XC at 13:8, IF at 5, XP at 4:0 */
        return ((sr >> 2) & 0x3F00u) | ((sr >> 17) & 0x20u) | (sr & 0x1Fu);
    case G4MH_SR_FPCC: /* CC7-CC0 at 7:0 */
        return sr >> 24;
    default: /* CFG: RM at 9:8, XE at 4:0 */
        return ((sr >> 10) & 0x300u) | ((sr >> 5) & 0x1Fu);
    }
}

static uint32_t window_write(uint32_t sr, unsigned reg, uint32_t v)
{
    switch (reg) {
    case G4MH_SR_FPST:
        return (sr & ~(G4MH_FPSR_XC_MASK | G4MH_FPSR_IF | G4MH_FPSR_XP_MASK)) |
               ((v & 0x3F00u) << 2) | ((v & 0x20u) << 17) | (v & 0x1Fu);
    case G4MH_SR_FPCC:
        return (sr & ~G4MH_FPSR_CC_MASK) | ((v & 0xFFu) << 24);
    default:
        return (sr & ~(G4MH_FPSR_RM_MASK | G4MH_FPSR_XE_MASK)) |
               ((v & 0x300u) << 10) | ((v & 0x1Fu) << 5);
    }
}

uint32_t g4mh_sr_read(const g4mh_cpu_t *c, unsigned bank, unsigned reg)
{
    if (bank >= G4MH_SR_BANKS || reg >= G4MH_SR_PER_BANK) {
        return 0u; /* reserved: reads as zero, no exception */
    }
    if (bank == 0u && reg == G4MH_SR_PSW) {
        return c->psw;
    }
#if G4MH_EXT_MPU
    if (bank == 1u && reg == G4MH_SR_SPID) {
        return c->spid;
    }
#endif
    {
        uint32_t v;

        if (g4mh_hv_read(c, bank, reg, &v)) {
            return v;
        }
    }
#if G4MH_EXT_MPU
    {
        uint32_t v;
        if (bank == G4MH_SR_SEL_MPU && c->mpu != NULL &&
            g4mh_mpu_sr_read(c->mpu, reg, &v)) {
            return v;
        }
    }
#endif
    {
        unsigned backing;

        if (fp_window(bank, reg, &backing)) {
            return window_read(c->sr[bank][backing], reg);
        }
    }
    if (bank == G4MH_SELID_FXU && reg == G4MH_SR_FXINFO) {
        return G4MH_FXINFO_VALUE;
    }
    return c->sr[bank][reg];
}

/*
 * PSW's writable bits, which EIPSW and FEPSW share (tables 3.11, 3.13,
 * 3.14): UM, EIMASK while INTCFG.EPL is set, CU1 where there is an FXU,
 * CU0, EBV, NP, EP, ID and the five flags. CU2 is fixed to 0, as is a
 * CU bit whose coprocessor the PE does not have. In a guest PSW.EBV stays
 * 1, and GMCFG says which CU bits it may have; EIPSW and FEPSW hold what is
 * written, and a return leaves out of PSW what PSW does not take
 * (R01UH0865EJ0140 tables 3.53, 3.55 and 3.56, whose "CU2 to CU0 ... fixed
 * to 0" is read here as CU2's alone, the other two being R/W beside it).
 */
static uint32_t psw_writable(const g4mh_cpu_t *c)
{
    uint32_t m = G4MH_PSW_UM | G4MH_PSW_EBV | 0xFFu;

    if (G4MH_EXT_FPU) {
        m |= G4MH_PSW_CU0;
    }
    if (G4MH_EXT_FXU && (c->sr[1][G4MH_SR_PID] & G4MH_PID_HAS_FXU) != 0u) {
        m |= G4MH_PSW_CU1;
    }
    if ((c->sr[G4MH_SELID_INT][G4MH_SR_INTCFG] & G4MH_INTCFG_EPL) != 0u) {
        m |= 0x3Fu << 20; /* EIMASK */
    }
    return m;
}

/*
 * The bits an LDSR may change in the registers that have read-only or
 * reserved ones (section 3.2.3), or ~0. They were stored as written, so a
 * guest could set PSW.CU2, a reserved bit of EIPSW, or move RBASE.
 */
static uint32_t sr_writable(const g4mh_cpu_t *c, unsigned bank, unsigned reg)
{
    switch (bank) {
    case 0u:
        switch (reg) {
        case G4MH_SR_PSW:
            if (c->vm == G4MH_VM_GUEST) {
                return psw_writable(c) &
                       ~(G4MH_PSW_EBV |
                         ((G4MH_PSW_CU0 | G4MH_PSW_CU1) & ~g4mh_hv_guest_cu(c)));
            }
            return psw_writable(c);
        case G4MH_SR_EIPSW:
        case G4MH_SR_FEPSW:
            return psw_writable(c);
        case G4MH_SR_CTPSW:
            return 0x1Fu; /* PSW's five flags (table 3.19) */
        case G4MH_SR_CTBP:
            return ~1u;
        case G4MH_SR_FPSR:
            return G4MH_FPSR_WRITABLE;
        case G4MH_SR_FPEPC:
            return ~1u;
        default:
            return ~0u;
        }
    case G4MH_SELID_FXU:
        switch (reg) {
        case G4MH_SR_FXSR:
            return G4MH_FXSR_WRITABLE;
        case G4MH_SR_FXXC:
            return G4MH_FXXC_WRITABLE;
        case G4MH_SR_FXXP:
            return G4MH_FXXP_WRITABLE;
        case G4MH_SR_FXINFO: /* read as a constant: g4mh_sr_read */
            return 0u;
        default:
            return ~0u;
        }
    case 1u:
        switch (reg) {
        case G4MH_SR_RBASE: /* set at reset, read-only (table 3.26) */
        case G4MH_SR_PID:
            return 0u;
        case G4MH_SR_EBASE:
            return 0xFFFFFE03u;
        case G4MH_SR_INTBP:
            return 0xFFFFFE00u;
        case G4MH_SR_MCTL:
            return G4MH_MCTL_UIC;
        case G4MH_SR_SCCFG:
            return 0xFFu;
        case G4MH_SR_SCBP:
            return ~3u;
        default:
            return ~0u;
        }
    case G4MH_SELID_INT:
        switch (reg) {
        case G4MH_SR_HTCFG0: /* PEID */
            return 0u;
        case G4MH_SR_INTCFG: /* ULNR; EPL and ISPC, a guest's being fixed */
            return c->vm == G4MH_VM_GUEST ? 0x003F0000u : 0x003F0003u;
        case G4MH_SR_PLMR:
            return G4MH_PLMR_PLM_MASK;
        case G4MH_SR_RBCR0:
            return G4MH_RBCR0_MD | 0xFFFFu;
        case G4MH_SR_RBCR1:
            return 0xFFFFu;
        case G4MH_SR_RBNR:
            return 0x3Fu;
        case G4MH_SR_RBIP:
            return ~0xFu;
        default:
            return ~0u;
        }
    default:
        return ~0u;
    }
}

EMU_NOINLINE void g4mh_sr_write(g4mh_cpu_t *c, unsigned bank, unsigned reg,
                                uint32_t val)
{
    if (bank >= G4MH_SR_BANKS || reg >= G4MH_SR_PER_BANK) {
        return; /* reserved: writes dropped */
    }
    if (g4mh_hv_write(c, bank, reg, val)) {
        return;
    }

    {
        const uint32_t m = sr_writable(c, bank, reg);

        val = (g4mh_sr_read(c, bank, reg) & ~m) | (val & m);
    }

    if (bank == 0u && reg == G4MH_SR_PSW) {
        /*
         * PSW is the one system register with a hot shadow, because the
         * interpreter reads its flags on every conditional and reading
         * them out of the array would cost an extra indexing step per
         * branch. Writing it can unmask interrupts, so it dirties.
         */
        c->psw = val;
        c->sr[0][G4MH_SR_PSW] = val;
        c->irq_dirty = true;
        return;
    }

    /*
     * SVLOCK.SVL: "SPID, MPM, MPLA, MPUA, MPAT, MPIDn, and MPBK" are not
     * updated even in supervisor mode, and the attempt raises nothing
     * (3.2.2.5(5)). The setting check's registers and MPIDX stay
     * writable: they change nothing an access is judged by.
     */
    if ((c->sr[1][G4MH_SR_SVLOCK] & G4MH_SVLOCK_SVL) != 0u &&
        ((bank == 1u && reg == G4MH_SR_SPID) ||
          (bank == G4MH_SR_SEL_MPU &&
          (reg == G4MH_SR_MPM || reg == G4MH_SR_MPBK ||
           (reg >= G4MH_SR_MPLA && reg <= G4MH_SR_MPAT) ||
           reg >= G4MH_SR_MPID0)))) {
        return;
    }

    if (bank == 1u) {
        switch (reg) {
        case G4MH_SR_SPID: {
            /*
             * Five bits, and only an identifier SPIDLIST lists; "if an
             * attempt is made to set an illegal system protection
             * identifier, the SPID register is not updated" (table
             * 3.24). It is what the MPU's SPID group compares, and so in
             * what a block is for: g4mh_jit_ctx_refresh, which follows
             * every LDSR.
             */
            const uint32_t v = val & 0x1Fu;

            if (((c->sr[1][G4MH_SR_SPIDLIST] >> v) & 1u) == 0u) {
                return;
            }
            c->sr[1][G4MH_SR_SPID] = v;
#if G4MH_EXT_MPU
            c->spid = v;
#endif
            return;
        }
        case G4MH_SR_SPIDLIST:
            return; /* read-only: set outside the CPU, a guest's by the host */
        case G4MH_SR_SVLOCK:
            c->sr[1][G4MH_SR_SVLOCK] = val & G4MH_SVLOCK_SVL;
            return;
        default:
            break;
        }
    }

#if G4MH_EXT_MPU
    /*
     * The MPU's registers are a window onto an entry array, so they
     * cannot live in sr[][]: MPLA, MPUA and MPAT each name one slot but
     * refer to whichever of 32 entries MPIDX selects. The unit answers
     * for its own selID and reports whether it did, which keeps the list
     * of what it owns in one file.
     *
     * The generic store below still runs for a register it declines, so
     * an unimplemented selID-5 number behaves exactly as before.
     */
    if (bank == G4MH_SR_SEL_MPU && c->mpu != NULL &&
        g4mh_mpu_sr_write(c->mpu, reg, val)) {
        /*
         * MPM is the only writer of the flag the fetch and access paths
         * test, and this is the only path to MPM.
         */
        c->mpu_active = g4mh_mpu_is_active(c->mpu);
        /* What a block was allowed to fetch, and is in no block's key as
         * MPM and SPID are (jit_ctx). */
        if (g4mh_mpu_fetch_moved(c->mpu)) {
            g4mh_jit_gen_bump();
        }
        return;
    }
#endif

    {
        unsigned backing;

        if (fp_window(bank, reg, &backing)) {
            c->sr[bank][backing] = window_write(c->sr[bank][backing], reg, val);
            return;
        }
    }
    if (bank == G4MH_SELID_INT) {
        if (reg == G4MH_SR_RBNR && val > 16u) {
            val = 16u; /* "the value of BN becomes 16" (table 3.41) */
        }
        /*
         * EIMASK holds a value only while EPL is set: clearing EPL clears
         * it in PSW, EIPSW and FEPSW (table 3.11 note 1).
         */
        if (reg == G4MH_SR_INTCFG && (val & G4MH_INTCFG_EPL) == 0u) {
            const uint32_t eimask = 0x3Fu << 20;

            c->psw &= ~eimask;
            c->sr[0][G4MH_SR_PSW] = c->psw;
            c->sr[0][G4MH_SR_EIPSW] &= ~eimask;
            c->sr[0][G4MH_SR_FEPSW] &= ~eimask;
        }
    }

    c->sr[bank][reg] = val;

    /*
     * PLMR, ISPR and INTCFG set the interrupt ceiling, and "the new PLMR
     * value is reflected in the instructions following that LDSR" (G4MH
     * manual, PLMR). Without this, an interrupt the write admitted stayed
     * pending until something unrelated dirtied the flag -- on both
     * backends, so no comparison of the two could see it; a fuzz seed did.
     */
    if (bank == G4MH_SELID_INT) {
        c->irq_dirty = true;
    }

    /* What an exception's entry and a slice's end ask is one flag. */
    if (bank == G4MH_SELID_PM && reg < G4MH_PM_CHANNELS) {
        c->sr[bank][reg] = val & G4MH_PMCTRL_MASK;
        g4mh_pm_refresh(c);
    }
}

/*
 * SET1 / NOT1 / CLR1 / TST1, which differ only in what they write back.
 *
 * Shared between the two encodings -- Format VIII takes the bit number
 * from the opcode and the address from a disp16, Format IX takes both
 * from registers -- and between the interpreter and the JIT's helper,
 * because the semantics below are the whole instruction and having them
 * in one place is what keeps the four from drifting.
 *
 * Three things here are easy to get wrong and none of them shows up as a
 * wrong register value:
 *
 *   - Z is the *old* value of the bit, complemented, and is set before
 *     the modification. Computing it from the result makes SET1 always
 *     clear Z and CLR1 always set it.
 *   - only Z moves. CY, OV and S keep whatever the previous instruction
 *     left, which is unlike almost everything else in this file.
 *   - the access is a byte, and it is a read-modify-write even for NOT1.
 *     TST1 alone does not store, which also means it alone cannot raise
 *     a store-side fault.
 */
g4mh_exc_t g4mh_bitop(g4mh_cpu_t *c, uint32_t op, uint32_t adr, uint32_t bit)
{
    const uint32_t mask = 1u << (bit & 7u);
    uint32_t token;

#if EMU_SMP
    /*
     * With cores really running at once the read and the write-back are
     * two accesses another core's plain store can land between, losing
     * it -- so on RAM the whole thing is one host atomic, after the same
     * checks the two accesses would make. TST1 is a read and stays one.
     */
    if (op != G4MH_BITOP_TST) {
        g4mh_exc_t ex;
        uint8_t *const hp = g4mh_rmw_ptr(c, adr, 1u, true, &ex);

        if (EMU_UNLIKELY(ex != G4MH_EXC_NONE)) {
            return ex;
        }
        if (hp != NULL) {
            const uint8_t m = (uint8_t)mask;
            const uint8_t old =
                (op == G4MH_BITOP_SET)
                    ? __atomic_fetch_or(hp, m, __ATOMIC_SEQ_CST)
                : (op == G4MH_BITOP_CLR)
                    ? __atomic_fetch_and(hp, (uint8_t)~m, __ATOMIC_SEQ_CST)
                    : __atomic_fetch_xor(hp, m, __ATOMIC_SEQ_CST);

            if ((old & m) != 0u) {
                c->psw &= ~G4MH_PSW_Z;
            } else {
                c->psw |= G4MH_PSW_Z;
            }
            if (EMU_UNLIKELY(g4mh_any_reservation())) {
                g4mh_ll_break(adr); /* it is a store, as below */
            }
            return G4MH_EXC_NONE;
        }
    }
#endif
#if G4MH_EXT_MPU
    /*
     * Both permissions before anything moves. The load below sets Z and
     * then the store can be refused -- MDP is resumable, so the
     * instruction must not have happened, and FEPSW had the new Z. And
     * the refusal is a read-modify-write's (table 3.115's RMW bit).
     */
    if (op != G4MH_BITOP_TST && EMU_UNLIKELY(c->mpu_active)) {
        g4mh_exc_t ex;

        (void)g4mh_rmw_ptr(c, adr, 1u, true, &ex);
        if (ex != G4MH_EXC_NONE) {
            return ex;
        }
    }
#endif
    g4mh_exc_t e = g4mh_load(c, adr, 1u, false, &token);
    if (EMU_UNLIKELY(e != G4MH_EXC_NONE)) {
        return e;
    }

    if ((token & mask) != 0u) {
        c->psw &= ~G4MH_PSW_Z;
    } else {
        c->psw |= G4MH_PSW_Z;
    }

    if (op == G4MH_BITOP_TST) {
        return G4MH_EXC_NONE;
    }

    uint32_t out = token;
    if (op == G4MH_BITOP_SET) {
        out |= mask;
    } else if (op == G4MH_BITOP_CLR) {
        out &= ~mask;
    } else {
        out ^= mask;
    }
    return g4mh_store(c, adr, 1u, out);
}

/*
 * ADF: reg3 = reg1 + reg2 + (condition ? 1 : 0), defining all four flags.
 *
 * Here rather than in the interpreter because the JIT reaches it too,
 * through a helper -- the same arrangement as rv_hart_amo, and for the
 * same reason: a three-input add whose carry comes from a 33-bit sum and
 * whose overflow is taken from the two *original* operands is not
 * something to derive twice.
 *
 * **The IR cannot express this and it is worth saying why.** EMU_IR_SETF
 * has two operands, so FS_ADD would have to be given `a + b` and `k`,
 * which loses a carry out of the first add and computes overflow from
 * the wrong pair. Every operand where a + b does not carry agrees with
 * the correct answer, which is most of them.
 */
void g4mh_adf(g4mh_cpu_t *c, uint32_t r1, uint32_t r2, uint32_t rd,
              uint32_t cond)
{
    const uint32_t a = c->r[r1];
    const uint32_t b = c->r[r2];
    const uint32_t k = g4mh_cond(cond, c->psw) ? 1u : 0u;
    const uint64_t wide = (uint64_t)a + (uint64_t)b + (uint64_t)k;
    const uint32_t res = (uint32_t)wide;
    uint32_t psw = c->psw & ~G4MH_PSW_FLAGS;

    if ((wide >> 32) != 0u) {
        psw |= G4MH_PSW_CY;
    }
    if (res == 0u) {
        psw |= G4MH_PSW_Z;
    }
    if ((res & 0x80000000u) != 0u) {
        psw |= G4MH_PSW_S;
    }
    if ((~(a ^ b) & (a ^ res) & 0x80000000u) != 0u) {
        psw |= G4MH_PSW_OV;
    }
    c->psw = psw;
    c->r[rd] = res;
    c->r[0] = 0u;
}

static const uint8_t k_list12_bit[12] = {
    27u, 26u, 25u, 24u, /* r20 r21 r22 r23 */
    31u, 30u, 29u, 28u, /* r24 r25 r26 r27 */
    23u, 22u, 0u,  21u /* r28 r29 r30 r31 */
};

bool g4mh_list12_has(uint32_t list, unsigned reg)
{
    return (list & (1u << k_list12_bit[reg - 20u])) != 0u;
}

/*
 * PREPARE's register save. Ascending register order, each one four bytes
 * below the last, so r20 lands highest and r31 lowest -- and DISPOSE
 * therefore walks *descending* to undo it. The manual states the two
 * orders in separate places and they are not the same; reading one and
 * assuming the other restores every register into its neighbour, which
 * is a wrong answer rather than a fault.
 */
static g4mh_exc_t prepare_save(g4mh_cpu_t *c, uint32_t list,
                               uint32_t *sp_out)
{
    uint32_t tmp = c->r[3];

    for (unsigned reg = 20u; reg <= 31u; reg++) {
        if (!g4mh_list12_has(list, reg)) {
            continue;
        }
        tmp -= 4u;
        const g4mh_exc_t e = g4mh_store(c, tmp & ~3u, 4u, c->r[reg]);
        if (EMU_UNLIKELY(e != G4MH_EXC_NONE)) {
            return g4mh_exc_block(c, e, reg);
        }
    }
    *sp_out = tmp;
    return G4MH_EXC_NONE;
}

/*
 * PREPARE's common half: save the listed registers and drop sp.
 *
 * Shared because the JIT reaches it through a helper -- the arrangement
 * this codebase uses for any semantics both backends need, so a rule
 * this fiddly exists once. The ep-loading forms add to this rather than
 * repeating it; only the wider encodings have an ep to load.
 *
 * It can fault: every register save is a store, and the caller must
 * report the exception rather than carry on.
 */
g4mh_exc_t g4mh_prepare(g4mh_cpu_t *c, uint32_t list, uint32_t imm5,
                        uint32_t *sp_out)
{
    uint32_t sp;
    const g4mh_exc_t e = prepare_save(c, list, &sp);

    if (e != G4MH_EXC_NONE) {
        return e;
    }
    sp -= imm5 << 2;
    c->r[3] = sp;
    if (sp_out != NULL) {
        *sp_out = sp;
    }
    return G4MH_EXC_NONE;
}

static g4mh_exc_t dispose_load(g4mh_cpu_t *c, uint32_t list, uint32_t imm5,
                                  uint32_t *sp_out)
{
    uint32_t tmp = c->r[3] + (imm5 << 2);

    for (unsigned reg = 32u; reg-- > 20u;) {
        if (!g4mh_list12_has(list, reg)) {
            continue;
        }
        uint32_t v;
        const g4mh_exc_t e = g4mh_load(c, tmp & ~3u, 4u, false, &v);
        if (EMU_UNLIKELY(e != G4MH_EXC_NONE)) {
            return g4mh_exc_block(c, e, reg);
        }
        c->r[reg] = v;
        tmp += 4u;
    }
    *sp_out = tmp;
    return G4MH_EXC_NONE;
}

/*
 * DISPOSE: restore the listed registers, drop sp, and read the return
 * target.
 *
 * **Descending, where PREPARE ascends.** The manual states the two
 * orders in separate places and they are not the same; reading one and
 * assuming the other restores every register into its neighbour, which
 * is a wrong answer rather than a fault.
 *
 * **The target is read after the loads**, because one of them may
 * restore the very register it comes from -- a leaf epilogue that pops
 * lp and returns through it is exactly that. sp is written after the
 * target for the same reason, in case the target register is sp.
 *
 * Shared with the JIT's helper so the ordering exists once.
 */
g4mh_exc_t g4mh_dispose(g4mh_cpu_t *c, uint32_t list, uint32_t imm5,
                        uint32_t rt, uint32_t *target_out)
{
    uint32_t sp;
    const g4mh_exc_t e = dispose_load(c, list, imm5, &sp);

    if (e != G4MH_EXC_NONE) {
        return e;
    }
    *target_out = c->r[rt] & ~1u;
    c->r[3] = sp;
    return G4MH_EXC_NONE;
}
