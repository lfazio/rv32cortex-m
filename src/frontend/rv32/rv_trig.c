/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rv_trig.c - Sdtrig debug triggers (mcontrol, type 2).
 *
 * Enough of the trigger module for software to set an address watchpoint on
 * an instruction fetch, a load or a store and take a breakpoint exception
 * when it matches. That is what a debugger uses it for and what
 * rv32mi/breakpoint exercises.
 *
 * Or, by the trigger's action, a trace action instead (debug
 * specification 1.0, table 5.4; the Trace Control Interface 1.0, 6.2.1):
 * 2 trace-on, 3 trace-off, 4 trace-notify. The hart gives them to the
 * encoder with the instruction that fired them as it retires -- the
 * trigger[2:0] signals of the hart-to-encoder interface (RHTI 1.0,
 * 2.2.4) -- so they are kept in trig_fire until the next fetch shows it
 * retired, and dropped if it traps instead: "the trigger signals are only
 * considered when an instruction retires". rv_trace.c acts on them.
 *
 * As with PMP, the cost is gated: rv_hart_t::trig_active is false until
 * software arms a trigger, and while it is false neither the access path
 * nor the fetch path calls into here at all. While it is true the JIT
 * stands aside (jit_blocked), so only the interpreter reaches here.
 */

#include "rv32/rv_hart.h"
#include "rv32/rv_csr.h"
#include "rv32/rv_trace.h"

#if RV_EXT_SDTRIG

/* mcontrol fields, RV32. */
#define MC_TYPE_SHIFT 28
#define MC_TYPE_MCONTROL 2u
#define MC_DMODE (1u << 27)
#define MC_ACTION_SHIFT 12
#define MC_ACTION_MASK (0xFu << MC_ACTION_SHIFT)
#define MC_MATCH_MASK (0xFu << 7)

/* mcontrol's action (debug specification 1.0, table 5.4) */
#define ACT_BREAKPOINT 0u
#define ACT_TRACE_ON 2u
#define ACT_TRACE_NOTIFY 4u
#define MC_M (1u << 6)
#define MC_S (1u << 4)
#define MC_U (1u << 3)
#define MC_EXECUTE (1u << 2)
#define MC_STORE (1u << 1)
#define MC_LOAD (1u << 0)

/*
 * The bits software may set. Everything else is read-only:
 *
 *   type      always 2, this being the only trigger kind implemented
 *   dmode     0, there being no external debugger to reserve triggers
 *   maskmax   0, only exact address matches are supported
 *   match     0, equality
 *
 * and action, WARL (legal_action): 0, a breakpoint exception, or one of
 * the three trace actions. Not 1, entering debug mode, which needs dmode
 * and a debug module; any value not kept reads back 0, as Spike has it
 * (tests/arch-test/probes/sdtrig-action.S).
 */
#define MC_WMASK (MC_M | MC_S | MC_U | MC_EXECUTE | MC_STORE | MC_LOAD)

static uint32_t legal_action(uint32_t val)
{
    const uint32_t a = (val & MC_ACTION_MASK) >> MC_ACTION_SHIFT;

    return (a >= ACT_TRACE_ON && a <= ACT_TRACE_NOTIFY) ? a : ACT_BREAKPOINT;
}

/*
 * The instruction the trigger signals in trig_fire are for: where it was
 * fetched, and the privilege it ran at. Set at the fetch and read before the
 * instruction is over, so of the hart that runs, whichever that is: each
 * thread's own where harts are threads.
 */
static EMU_PER_CORE uint32_t g_at_pc;
static EMU_PER_CORE uint8_t g_at_priv;

void rv_trig_write_tdata1(rv_hart_t *h, uint32_t val)
{
    const uint32_t i = h->tselect;
    if (i >= RV_TRIG_COUNT) {
        return;
    }
    /*
     * A write selecting any type other than mcontrol disables the trigger,
     * which is how the spec says an implementation reports that it does not
     * support the requested kind: the type field reads back as what was
     * actually installed.
     */
    const uint32_t type = val >> MC_TYPE_SHIFT;
    if (type != MC_TYPE_MCONTROL) {
        h->tdata1[i] = 0u;
    } else {
        h->tdata1[i] = ((uint32_t)MC_TYPE_MCONTROL << MC_TYPE_SHIFT) |
                       (val & MC_WMASK) | (legal_action(val) << MC_ACTION_SHIFT);
    }
    rv_trig_refresh(h);
}

void rv_trig_refresh(rv_hart_t *h)
{
    /* Signals not yet given to the encoder, or a stop it holds, keep the
     * fetch path calling here, even with every trigger disarmed. */
    h->trig_active = h->trig_fire != 0u;
    for (uint32_t i = 0; i < RV_TRIG_COUNT; i++) {
        /* Armed means mcontrol, enabled in some mode, and watching
         * something. */
        if ((h->tdata1[i] >> MC_TYPE_SHIFT) == MC_TYPE_MCONTROL &&
            (h->tdata1[i] & (MC_M | MC_S | MC_U)) != 0u &&
            (h->tdata1[i] & (MC_EXECUTE | MC_STORE | MC_LOAD)) != 0u) {
            h->trig_active = true;
            break;
        }
    }
    rv_hart_refresh_fetch_guard(h);
}

/*
 * m, s and u say which modes a trigger matches in -- the mode the hart is
 * running in, not the one MPRV lends a load. Only m was read, from when
 * M was the only mode: a trigger set for S or U never fired, and one set
 * for M alone fired in all three. tests/arch-test/probes/sstvala.S's
 * case 23 is an S-only load trigger, held to Spike.
 */
static uint32_t mode_bit(uint32_t priv)
{
    switch (priv) {
    case RV_PRIV_M:
        return MC_M;
#if RV_EXT_S
    case RV_PRIV_S:
        return MC_S;
#endif
    default:
        return MC_U;
    }
}

/*
 * Reentrancy (debug specification 1.0, 5.4; docs/riscv). A trigger
 * whose action is a breakpoint -- every trigger here -- can fire inside
 * the handler of its own breakpoint and overwrite the cause and epc it
 * was entered with. The specification offers two cures and a hart
 * "should implement one". The second, tcontrol.mte and mpte, needs
 * medeleg[3] hard-wired to 0, which a core delegating breakpoints to S
 * cannot have. This is the first: no match in M-mode while mstatus.MIE
 * is 0, nor in S-mode while breakpoints are delegated and sstatus.SIE is
 * 0 -- which is what a handler has on entry. U-mode is unaffected.
 * Spike does the same; tests/arch-test/probes/sdtrig.S holds the two.
 * The rule is the breakpoint's: a trace action takes no exception, so
 * cannot overwrite one, and fires whatever MIE is (Spike's allow_action
 * asks it of action 0 alone; tests/guest/etrace.c traces with MIE 0).
 */
static bool may_break(const rv_hart_t *h)
{
    switch (h->priv) {
    case RV_PRIV_M:
        return (h->mstatus & MSTATUS_MIE) != 0u;
#if RV_EXT_S
    case RV_PRIV_S:
        return ((h->medeleg >> RV_EXC_BREAKPOINT) & 1u) == 0u ||
               (h->mstatus & MSTATUS_SIE) != 0u;
#endif
    default:
        return true;
    }
}

bool rv_trig_check(rv_hart_t *h, uint32_t addr, emu_access_t acc)
{
    uint32_t want;
    bool brk = false;

    switch (acc) {
    case EMU_ACC_FETCH:
        want = MC_EXECUTE;
        break;
    case EMU_ACC_LOAD:
        want = MC_LOAD;
        break;
    default:
        want = MC_STORE;
        break;
    }

    for (uint32_t i = 0; i < RV_TRIG_COUNT; i++) {
        const uint32_t d = h->tdata1[i];

        if ((d >> MC_TYPE_SHIFT) != MC_TYPE_MCONTROL) {
            continue;
        }
        if ((d & mode_bit(h->priv)) == 0u || (d & want) == 0u) {
            continue;
        }
        /* match == 0: the address must equal tdata2 exactly. */
        if (h->tdata2[i] != addr) {
            continue;
        }
        const uint32_t a = (d & MC_ACTION_MASK) >> MC_ACTION_SHIFT;

        if (a == ACT_BREAKPOINT) {
            brk = brk || may_break(h);
        } else {
            h->trig_fire = (uint8_t)(h->trig_fire | (1u << (a - ACT_TRACE_ON)));
        }
    }
    return brk;
}

/*
 * Out of line: the interpreter's fetch guard is its only caller, and LTO
 * inlined it there, rv_trig_check with it -- 478 bytes more of
 * interp_run in ITCM, and the default F746 firmware, with the network,
 * 440 bytes past it from 01d9402 on. The guard called rv_trig_check
 * before, which its other callers kept out of line.
 */
EMU_NOINLINE bool rv_trig_fetch(rv_hart_t *h, uint32_t pc)
{
    const uint8_t was = h->trig_fire;

    if (was != 0u) {
        /*
         * Fetching again with no trap between: the instruction before
         * retired, and pc is its successor. rv_trace_trigger says
         * whether it holds a stop for this one.
         */
        const bool held =
            rv_trace_trigger(h, was & RV_TRIG_SIGNALS, g_at_pc, g_at_priv, pc,
                             (was & RV_TRIG_HELD) != 0u);

        h->trig_fire = held ? (uint8_t)RV_TRIG_HELD : 0u;
    }
    g_at_pc = pc;
    g_at_priv = h->priv;

    const bool brk = rv_trig_check(h, pc, EMU_ACC_FETCH);

    if ((h->trig_fire != 0u) != (was != 0u)) {
        rv_trig_refresh(h);
    }
    return brk;
}

/*
 * An interrupt is taken between instructions, so the one before it
 * retired, and its signals count -- the interrupt's epc its successor.
 * An exception is the instruction's own (the next fetch, which would be
 * another's, has not begun: rv_trig_fetch runs first), so it did not
 * retire, and they are dropped; an ecall's too, though the encoder
 * counts it retired with its exception. A stop held for this
 * instruction is made before the trap, which is not traced.
 */
void rv_trig_trap(rv_hart_t *h, uint32_t cause)
{
    const uint8_t f = h->trig_fire;
    bool held = (f & RV_TRIG_HELD) != 0u;

    if ((cause & RV_CAUSE_INTERRUPT) != 0u && (f & RV_TRIG_SIGNALS) != 0u) {
        held = rv_trace_trigger(h, f & RV_TRIG_SIGNALS, g_at_pc, g_at_priv, h->pc, held);
    }
    if (held) {
        (void)rv_trace_trigger(h, 0u, h->pc, h->priv, h->pc, true);
    }
    h->trig_fire = 0u;
    rv_trig_refresh(h);
}

#endif /* RV_EXT_SDTRIG */
