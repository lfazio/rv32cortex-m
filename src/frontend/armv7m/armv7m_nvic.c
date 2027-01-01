/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_nvic.c - the System Control Space: NVIC, SCB, SysTick, MPU and
 * the FP control registers, at 0xE000E000.
 *
 * **Only privileged code may touch it**, and the architecture says how
 * an unprivileged access fails: a BusFault, precise, not a quiet zero.
 * The one exception is STIR with CCR.USERSETMPEND. `c->access_priv` is
 * set by the memory path for the duration of the access, which is the
 * only way a device callback can know who is asking.
 *
 * Byte and halfword accesses are permitted exactly where the ARM ARM
 * permits them -- the priority registers and the fault status register
 * -- because that is where CMSIS uses them: `NVIC_SetPriority` writes
 * one byte of NVIC_IPR, and a frontend that took words only would turn
 * the most ordinary interrupt set-up into a fault.
 */

#include "armv7m/armv7m_cpu.h"

#include "emu/emu_bus.h"
#include "armv7m_mp.h"
#include "armv81m_pmu.h"
#include "armv8m_tz.h"

#define SCS_ICTR 0x004u
#define SCS_ACTLR 0x008u
#define SYST_CSR 0x010u
#define SYST_RVR 0x014u
#define SYST_CVR 0x018u
#define SYST_CALIB 0x01Cu
#define NVIC_ISER 0x100u
#define NVIC_ICER 0x180u
#define NVIC_ISPR 0x200u
#define NVIC_ICPR 0x280u
#define NVIC_IABR 0x300u
#define NVIC_IPR 0x400u
#define SCB_CPUID 0xD00u
#define SCB_ICSR 0xD04u
#define SCB_VTOR 0xD08u
#define SCB_AIRCR 0xD0Cu
#define SCB_SCR 0xD10u
#define SCB_CCR 0xD14u
#define SCB_SHPR1 0xD18u
#define SCB_SHCSR 0xD24u
#define SCB_CFSR 0xD28u
#define SCB_HFSR 0xD2Cu
#define SCB_DFSR 0xD30u
#define SCB_MMFAR 0xD34u
#define SCB_BFAR 0xD38u
#define SCB_AFSR 0xD3Cu
#define SCB_CPACR 0xD88u
#define SCB_DEMCR 0xDFCu
#define DEMCR_TRCENA (1u << 24)
#define MPU_TYPE 0xD90u
#define MPU_CTRL 0xD94u
#define MPU_RNR 0xD98u
#define MPU_RBAR 0xD9Cu
#define MPU_RASR 0xDA0u
#define NVIC_STIR 0xF00u
#define MPU_MAIR0 0xDC0u /* ARMv8-M */
#define MPU_MAIR1 0xDC4u
#define FP_FPCCR 0xF34u
#define FP_FPCAR 0xF38u
#define SAU_SFSR 0xDE4u
#define FP_FPDSCR 0xF3Cu
#define FP_MVFR0 0xF40u
#define FP_MVFR1 0xF44u
#define FP_MVFR2 0xF48u

#define SYST_CSR_ENABLE 1u
#define SYST_CSR_TICKINT 2u
#define SYST_CSR_COUNTFLAG (1u << 16)

/*
 * The identification registers, as a Cortex-M7 r0p1 with FPv5-SP reports
 * them -- the values tests/armv7m-diff reads back from the F746.
 */
#define CPUID_M7_R0P1 0x410FC271u
#define MVFR0_FPV5_SP 0x10110021u
#define MVFR1_FPV5_SP 0x11000011u
#define MVFR2_FPV5_SP 0x00000040u

/* And as a Cortex-M33 r1p0 does, with the same FPU: the RP2350's, read
 * from the Non-secure state (sys8.h). */
#define CPUID_M33_R1P0 0x411FD210u

/* And a Cortex-M55 r1p1, with half and double precision and all of MVE:
 * the STM32N6's. */
#define CPUID_M55_R1P1 0x411FD221u
#define MVFR0_M55 0x10110221u
#define MVFR1_M55 0x12100211u

/* CFSR, HFSR and the rest are write-one-to-clear. */
#define CCR_WRITABLE 0x0003031Bu
/* USERSETMPEND, the two traps, BFHFNMIGN and STKOFHFNMIGN; no caches. */
#define CCR_WRITABLE_V8 0x0000051Au
/* ...and LOB, ARMv8.1-M's leave to keep a loop's end: no behaviour here. */
#define CCR_WRITABLE_V81 0x0008051Au

/* The interrupts there are, and the system priorities that read as zero
 * and ignore writes: DebugMon's is one on the M33 asked, where it is the
 * Secure state's. Macros, as armv7m_is_v8 is and for the same reason. */
#define NIRQ(c)                                \
    (armv7m_is_v81(c)  ? ARMV81M_NIRQ_IMPL     \
     : armv7m_is_v8(c) ? ARMV8M_NIRQ_IMPL      \
     : armv7m_is_v6(c) ? ARMV6M_NIRQ_IMPL      \
                       : ARMV7M_NIRQ_IMPL)
#define PRIO_RESERVED(c, exc)                                       \
    (((exc) >= 7u && (exc) <= 10u) || (exc) == 13u ||               \
     (armv7m_is_v8(c) && (exc) == ARMV7M_EXC_DEBUGMON))

/* The lines that exist, per 32-bit bank; the rest are RAZ/WI. */
static uint32_t impl_mask(const armv7m_cpu_t *c, uint32_t bank)
{
    const uint32_t first = 32u * bank;

    (void)c;
    if (first >= NIRQ(c)) {
        return 0u;
    }
    if (NIRQ(c) - first >= 32u) {
        return 0xFFFFFFFFu;
    }
    return (1u << (NIRQ(c) - first)) - 1u;
}

#if ARMV8M_ANY
/*
 * What the M33 says it is, 0xE000ED40 to 0xE000ED84: the CPUID scheme
 * ARMv8-M defines for every core, where the M7 answers zeroes here. Two
 * fields are what this frontend is rather than what the RP2350 is: no
 * Security Extension (ID_PFR1 bits 7:4) and no coprocessor but the FPU
 * (ID_ISAR0 bits 19:16).
 */
static uint32_t id_reg_v8(const armv7m_cpu_t *c, uint32_t off)
{
    static const uint32_t id[18] = {
        0x00000030u, 0x00000200u, 0x00200000u, 0x00000000u, /* PFR DFR AFR */
        0x00101F40u, 0x00000000u, 0x01000000u, 0x00000000u, /* MMFR0-3     */
        0x01101110u, 0x02212000u, 0x20232232u, 0x01111131u, /* ISAR0-3     */
        0x01310132u, 0x00000000u, 0x00000000u,              /* ISAR4-5 CLIDR */
        0x8000C000u, 0x00000000u, 0x00000000u,              /* CTR CCSIDR CSSELR */
    };
    static const uint32_t cs[17] = {
        0x47702A04u,                                        /* DDEVARCH    */
        0u,          0u,          0u,          0u,          /* DEVTYPE     */
        0x00000004u, 0u,          0u,          0u,          /* PIDR4-7     */
        0x00000021u, 0x000000BDu, 0x0000000Bu, 0u,          /* PIDR0-3     */
        0x0000000Du, 0x00000090u, 0x00000005u, 0x000000B1u, /* CIDR0-3     */
    };

#if ARMV81M_ANY
    /* The M55's: the N6's but for what this core is without -- the
     * Security Extension, RAS, the performance counters and the caches. */
    static const uint32_t id81[18] = {
        0x00000030u, 0x00000200u, 0x10200000u, 0x00000000u, /* PFR DFR AFR */
        0x00111040u, 0x00000000u, 0x01000000u, 0x00000011u, /* MMFR0-3     */
        0x01103110u, 0x02212000u, 0x20232232u, 0x01111131u, /* ISAR0-3     */
        0x01310132u, 0x00000000u, 0x00000000u,              /* ISAR4-5 CLIDR */
        0x8303C003u, 0x00000000u, 0x00000000u,              /* CTR CCSIDR CSSELR */
    };

    if (armv7m_is_v81(c)) {
        if (off >= 0xD40u && off < 0xD88u) {
            return id81[(off - 0xD40u) >> 2];
        }
        if (off == 0xFE0u) {
            return 0x22u; /* PIDR0 */
        }
    }
#endif
    (void)c;
    if (off >= 0xD40u && off < 0xD88u) {
        return id[(off - 0xD40u) >> 2];
    }
    return (off >= 0xFBCu) ? cs[(off - 0xFBCu) >> 2] : 0u;
}

/*
 * RBAR and RLAR, and their three aliases: the first pair is RNR's region
 * and each alias one of the group of four RNR is in, whatever its low two
 * bits are. False for anything else.
 */
static bool mpu_reg_v8(armv7m_cpu_t *c, uint32_t r, uint32_t **reg)
{
    if (r < MPU_RBAR || r >= MPU_RBAR + 32u) {
        return false;
    }
    {
        const uint32_t k = (r - MPU_RBAR) >> 3;
        const uint32_t n = (k == 0u) ? c->mpu_rnr : (c->mpu_rnr & ~3u) + k;

        *reg = ((r & 4u) == (MPU_RBAR & 4u)) ? &c->mpu_rbar[n]
                                             : &c->mpu_rasr[n];
    }
    return true;
}
#endif

/* ------------------------------------------------------------------ */
/* Pending and active, as the SHCSR and ICSR show them                 */
/* ------------------------------------------------------------------ */

static uint32_t shcsr_read(const armv7m_cpu_t *c)
{
    uint32_t v = c->shcsr & 0x00070000u;

    v |= armv7m_is_active(c, ARMV7M_EXC_MEMMANAGE) ? (1u << 0) : 0u;
    v |= armv7m_is_active(c, ARMV7M_EXC_BUSFAULT) ? (1u << 1) : 0u;
    v |= armv7m_is_active(c, ARMV7M_EXC_USAGEFAULT) ? (1u << 3) : 0u;
    v |= armv7m_is_active(c, ARMV7M_EXC_SVCALL) ? (1u << 7) : 0u;
    v |= armv7m_is_active(c, ARMV7M_EXC_DEBUGMON) ? (1u << 8) : 0u;
    v |= armv7m_is_active(c, ARMV7M_EXC_PENDSV) ? (1u << 10) : 0u;
    v |= armv7m_is_active(c, ARMV7M_EXC_SYSTICK) ? (1u << 11) : 0u;
    v |= armv7m_is_pending(c, ARMV7M_EXC_USAGEFAULT) ? (1u << 12) : 0u;
    v |= armv7m_is_pending(c, ARMV7M_EXC_MEMMANAGE) ? (1u << 13) : 0u;
    v |= armv7m_is_pending(c, ARMV7M_EXC_BUSFAULT) ? (1u << 14) : 0u;
    v |= armv7m_is_pending(c, ARMV7M_EXC_SVCALL) ? (1u << 15) : 0u;
    if (armv7m_is_v8(c)) {
        v |= armv7m_is_active(c, ARMV7M_EXC_HARDFAULT) ? (1u << 2) : 0u;
        v |= armv7m_is_active(c, ARMV7M_EXC_NMI) ? (1u << 5) : 0u;
        v |= armv7m_is_pending(c, ARMV7M_EXC_HARDFAULT) ? (1u << 21) : 0u;
    }
    return v;
}

static void set_active(armv7m_cpu_t *c, uint32_t exc, bool on)
{
    if (on) {
        c->active[exc >> 5] |= 1u << (exc & 31u);
    } else {
        c->active[exc >> 5] &= ~(1u << (exc & 31u));
    }
}

static void shcsr_write(armv7m_cpu_t *c, uint32_t v)
{
    c->shcsr = v & 0x00070000u;
    set_active(c, ARMV7M_EXC_MEMMANAGE, (v >> 0) & 1u);
    set_active(c, ARMV7M_EXC_BUSFAULT, (v >> 1) & 1u);
    set_active(c, ARMV7M_EXC_USAGEFAULT, (v >> 3) & 1u);
    set_active(c, ARMV7M_EXC_SVCALL, (v >> 7) & 1u);
    set_active(c, ARMV7M_EXC_DEBUGMON, (v >> 8) & 1u);
    set_active(c, ARMV7M_EXC_PENDSV, (v >> 10) & 1u);
    set_active(c, ARMV7M_EXC_SYSTICK, (v >> 11) & 1u);
    armv7m_set_pending(c, ARMV7M_EXC_USAGEFAULT, (v >> 12) & 1u);
    armv7m_set_pending(c, ARMV7M_EXC_MEMMANAGE, (v >> 13) & 1u);
    armv7m_set_pending(c, ARMV7M_EXC_BUSFAULT, (v >> 14) & 1u);
    armv7m_set_pending(c, ARMV7M_EXC_SVCALL, (v >> 15) & 1u);
}

/* The highest-priority pending exception, masks or not: VECTPENDING. */
static uint32_t vectpending(const armv7m_cpu_t *c)
{
    bool preempts;

    return armv7m_pending_exc(c, &preempts);
}

static uint32_t icsr_read(const armv7m_cpu_t *c)
{
    uint32_t v = c->xpsr & ARMV7M_IPSR_MASK;
    bool isr = false;

    v |= armv7m_rettobase(c) << 11;
    v |= (vectpending(c) & 0x1FFu) << 12;
    for (uint32_t i = 0u; i < ARMV7M_NIRQ / 32u; i++) {
        /* The first word has the system's sixteen, which are not the NVIC's. */
        isr = isr || (c->pending[i] & (i == 0u ? 0xFFFF0000u : ~0u)) != 0u;
    }
    v |= isr ? (1u << 22) : 0u;
    v |= armv7m_is_pending(c, ARMV7M_EXC_SYSTICK) ? (1u << 26) : 0u;
    v |= armv7m_is_pending(c, ARMV7M_EXC_PENDSV) ? (1u << 28) : 0u;
    v |= armv7m_is_pending(c, ARMV7M_EXC_NMI) ? (1u << 31) : 0u;
    return v;
}

static void icsr_write(armv7m_cpu_t *c, uint32_t v)
{
    if ((v & (1u << 31)) != 0u) {
        armv7m_set_pending(c, ARMV7M_EXC_NMI, true);
    } else if ((v & (1u << 30)) != 0u && armv7m_is_v8(c)) {
        armv7m_set_pending(c, ARMV7M_EXC_NMI, false); /* PENDNMICLR */
    }
    if ((v & (1u << 28)) != 0u) {
        armv7m_set_pending(c, ARMV7M_EXC_PENDSV, true);
    }
    if ((v & (1u << 27)) != 0u) {
        armv7m_set_pending(c, ARMV7M_EXC_PENDSV, false);
    }
    if ((v & (1u << 26)) != 0u) {
        armv7m_set_pending(c, ARMV7M_EXC_SYSTICK, true);
    }
    if ((v & (1u << 25)) != 0u) {
        armv7m_set_pending(c, ARMV7M_EXC_SYSTICK, false);
    }
}

/* ------------------------------------------------------------------ */
/* Bytes: the priorities and the fault status register                 */
/* ------------------------------------------------------------------ */

/* Is this offset one of the byte-addressable ones, and which prio byte. */
static bool prio_byte(const armv7m_cpu_t *c, uint32_t off, uint32_t *exc)
{
    (void)c;
    if (off >= NVIC_IPR && off < NVIC_IPR + NIRQ(c)) {
        *exc = ARMV7M_EXC_EXTERNAL + (off - NVIC_IPR);
        return true;
    }
    if (off >= SCB_SHPR1 && off < SCB_SHPR1 + 12u) {
        *exc = 4u + (off - SCB_SHPR1);
        return true;
    }
    return false;
}

static bool byte_read(armv7m_cpu_t *c, uint32_t off, uint8_t *out)
{
    uint32_t exc;

    if (prio_byte(c, off, &exc)) {
        /* Reserved system slots read as zero. */
        const bool reserved = PRIO_RESERVED(c, exc);

        *out = reserved ? 0u : c->prio[exc];
        return true;
    }
    if (off >= SCB_CFSR && off < SCB_CFSR + 4u) {
        *out = (uint8_t)(c->cfsr >> (8u * (off - SCB_CFSR)));
        return true;
    }
    return false;
}

static bool byte_write(armv7m_cpu_t *c, uint32_t off, uint8_t v)
{
    uint32_t exc;

    if (prio_byte(c, off, &exc)) {
        const bool reserved = PRIO_RESERVED(c, exc);

        if (!reserved) {
            c->prio[exc] = v & ARMV7M_PRIO_MASK;
        }
        return true;
    }
    if (off >= SCB_CFSR && off < SCB_CFSR + 4u) {
        c->cfsr &= ~((uint32_t)v << (8u * (off - SCB_CFSR)));
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Words                                                               */
/* ------------------------------------------------------------------ */

/* armv8m_tz_scs.c calls these two for what each state has of its own. */
#if ARMV8M_TZ_ANY
#define SCS_WORD
#else
#define SCS_WORD static
#endif

static uint32_t nvic_bank(const armv7m_cpu_t *c, const uint32_t *bits,
                          uint32_t bank)
{
    (void)c;
    if (bank >= ARMV7M_NIRQ / 32u) {
        return 0u;
    }
    return bits[bank];
}

/* The pending and active arrays are indexed by exception number; the
 * NVIC banks by interrupt number, 16 below. */
static uint32_t irq_bank(const uint32_t *exc_bits, uint32_t bank)
{
    if (bank >= ARMV7M_NIRQ / 32u) {
        return 0u;
    }
    {
        const uint32_t first = ARMV7M_EXC_EXTERNAL + 32u * bank;
        const uint32_t lo = exc_bits[first >> 5] >> (first & 31u);
        const uint32_t hi = ((first & 31u) != 0u)
                                ? exc_bits[(first >> 5) + 1u] << (32u - (first & 31u))
                                : 0u;

        return lo | hi;
    }
}

static void irq_bank_write(armv7m_cpu_t *c, uint32_t bank, uint32_t v, bool set)
{
    if (bank >= ARMV7M_NIRQ / 32u) {
        return;
    }
    v &= impl_mask(c, bank);
    if (!set) {
        v &= ~c->line[bank]; /* a line that is up stays pending: asked of the
                              * F746 and the RP2350 (mp.c `irq-fifo`) */
    }
    for (uint32_t i = 0u; i < 32u; i++) {
        if ((v >> i) & 1u) {
            armv7m_set_pending(c, ARMV7M_EXC_EXTERNAL + 32u * bank + i, set);
        }
    }
}

SCS_WORD bool scs_word_read(armv7m_cpu_t *c, uint32_t off, uint32_t *out)
{
    const uint32_t r = off & ~3u;

#if ARMV8M_ANY
    if (armv7m_is_v8(c)) {
        uint32_t *reg;

        if (mpu_reg_v8(c, r, &reg)) {
            *out = *reg;
            return true;
        }
        if (r == MPU_MAIR0 || r == MPU_MAIR1) {
            *out = c->mpu_mair[(r - MPU_MAIR0) >> 2];
            return true;
        }
        if ((r >= 0xD40u && r < 0xD88u) || r >= 0xFBCu) {
            *out = id_reg_v8(c, r);
            return true;
        }
#if ARMV81M_PMU
        if (armv7m_is_v81(c) && armv81m_scs_read(c, r, out)) {
            return true;
        }
#endif
    }
#endif
    switch (r) {
    case SCS_ICTR:
        *out = armv7m_is_v81(c) ? 6u : armv7m_is_v8(c) ? 1u : 3u;
        return true;
    case SCS_ACTLR:
        *out = 0u;
#if ARMV8M_ANY
        if (armv7m_is_v8(c)) {
            *out = c->actlr;
        }
#endif
        return true;
    case SYST_CSR: {
        uint32_t v = c->systick_ctrl & 7u;

        /* COUNTFLAG clears when read -- the bit a polling loop needs. */
        if (c->systick_countflag) {
            v |= SYST_CSR_COUNTFLAG;
            c->systick_countflag = false;
        }
        *out = v;
        return true;
    }
    case SYST_RVR:
        *out = c->systick_reload;
        return true;
    case SYST_CVR:
        *out = c->systick_value & ARMV7M_SYSTICK_COUNT;
        return true;
    case SYST_CALIB: /* the RP2350's, 10 ms of a 1 MHz reference; the N6's
                      * says only that 10 ms would not be exact */
        *out = armv7m_is_v81(c) ? 1u << 30 : armv7m_is_v8(c) ? 10000u : 0u;
        return true;
    case SCB_CPUID:
        *out = armv7m_is_v81(c) ? CPUID_M55_R1P1
               : armv7m_is_v8(c) ? CPUID_M33_R1P0
                                 : CPUID_M7_R0P1;
        return true;
    case SCB_ICSR:
        *out = icsr_read(c);
        return true;
    case SCB_VTOR:
        *out = c->vtor;
        return true;
    case SCB_AIRCR:
        /* BFHFNMINS reads as one on the M33, whose faults are its own. */
        *out = 0xFA050000u | (c->prigroup << 8) |
               (armv7m_is_v8(c) ? 1u << 13 : 0u);
        return true;
    case SCB_SCR:
        *out = c->scr;
        return true;
    case SCB_CCR:
        *out = c->ccr;
        return true;
    case SCB_SHCSR:
        *out = shcsr_read(c);
        return true;
    case SCB_HFSR:
        *out = c->hfsr;
        return true;
    case SCB_DFSR:
    case SCB_AFSR:
        *out = 0u;
        return true;
    case SCB_MMFAR:
    case SCB_BFAR:
        *out = armv7m_fault_addr(c, off);
        return true;
    case SCB_CPACR:
        *out = c->cpacr;
        return true;
#if ARMV7M_TU
    case SCB_DEMCR: /* of which the trace units' enable is all there is */
        *out = armv7m_has_tu(c) && armv7m_tu_enabled() ? DEMCR_TRCENA : 0u;
        return true;
#endif
    case MPU_TYPE:
        *out = ARMV7M_MPU_REGIONS_OF(c) << 8;
        return true;
    case MPU_CTRL:
        *out = c->mpu_ctrl;
        return true;
    case MPU_RNR:
        *out = c->mpu_rnr;
        return true;
    case MPU_RBAR:
    case MPU_RBAR + 8u:
    case MPU_RBAR + 16u:
    case MPU_RBAR + 24u:
        *out = (c->mpu_rbar[c->mpu_rnr] & ~0x1Fu) | c->mpu_rnr;
        return true;
    case MPU_RASR:
    case MPU_RASR + 8u:
    case MPU_RASR + 16u:
    case MPU_RASR + 24u:
        *out = c->mpu_rasr[c->mpu_rnr];
        return true;
    case NVIC_STIR:
        *out = 0u;
        return true;
    case FP_FPCCR:
        *out = c->fpccr;
        return true;
    case FP_FPCAR:
        *out = c->fpcar;
        return true;
    case FP_FPDSCR:
        *out = c->fpdscr;
        return true;
    case FP_MVFR0:
        *out = armv7m_is_v81(c) ? MVFR0_M55 : MVFR0_FPV5_SP;
        return true;
    case FP_MVFR1:
        *out = armv7m_is_v81(c) ? MVFR1_M55 : MVFR1_FPV5_SP;
        return true;
    case FP_MVFR2:
        *out = MVFR2_FPV5_SP;
        return true;
    default:
        break;
    }
    if (r >= NVIC_ISER && r < NVIC_ISER + 0x40u) {
        *out = nvic_bank(c, c->enabled, (r - NVIC_ISER) >> 2);
        return true;
    }
    if (r >= NVIC_ICER && r < NVIC_ICER + 0x40u) {
        *out = nvic_bank(c, c->enabled, (r - NVIC_ICER) >> 2);
        return true;
    }
    if (r >= NVIC_ISPR && r < NVIC_ISPR + 0x40u) {
        *out = irq_bank(c->pending, (r - NVIC_ISPR) >> 2);
        return true;
    }
    if (r >= NVIC_ICPR && r < NVIC_ICPR + 0x40u) {
        *out = irq_bank(c->pending, (r - NVIC_ICPR) >> 2);
        return true;
    }
    if (r >= NVIC_IABR && r < NVIC_IABR + 0x40u) {
        *out = irq_bank(c->active, (r - NVIC_IABR) >> 2);
        return true;
    }
    {
        uint8_t b[4];

        for (uint32_t i = 0u; i < 4u; i++) {
            if (!byte_read(c, r + i, &b[i])) {
                *out = 0u; /* reserved and unimplemented: RAZ */
                return true;
            }
        }
        *out = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) |
               ((uint32_t)b[3] << 24);
        return true;
    }
}

static void mpu_region_write(armv7m_cpu_t *c, uint32_t rbar)
{
    if ((rbar & 0x10u) != 0u) { /* VALID: the region field selects */
        c->mpu_rnr = rbar & (ARMV7M_MPU_REGIONS_OF(c) - 1u);
    }
    c->mpu_rbar[c->mpu_rnr] = rbar & ~0x1Fu;
    ARMV7M_CODE_MOVED(c);
}

SCS_WORD bool scs_word_write(armv7m_cpu_t *c, uint32_t off, uint32_t v)
{
    const uint32_t r = off & ~3u;

#if ARMV8M_ANY
    if (armv7m_is_v8(c)) {
        uint32_t *reg;

        if (mpu_reg_v8(c, r, &reg)) {
            /* RLAR bit 4 is PXN from ARMv8.1-M on; before it, zero. */
            *reg = (reg >= c->mpu_rasr &&
                    reg < c->mpu_rasr + ARMV7M_MPU_REGIONS && !armv7m_is_v81(c))
                       ? v & ~0x10u
                       : v;
            ARMV7M_CODE_MOVED(c); /* as every other write of the MPU, below */
            return true;
        }
        if (r == MPU_MAIR0 || r == MPU_MAIR1) {
            c->mpu_mair[(r - MPU_MAIR0) >> 2] = v;
            return true;
        }
        if (r == SCS_ACTLR) {
            c->actlr = v & (armv7m_is_v81(c) ? ARMV81M_ACTLR_WRITABLE(c)
                                             : ARMV8M_ACTLR_WRITABLE);
            return true;
        }
#if ARMV81M_PMU
        if (armv7m_is_v81(c) && armv81m_scs_write(c, r, v)) {
            return true;
        }
#endif
    }
#endif
    switch (r) {
    /*
     * Each of the three moves SysTick's next deadline, which a chain in
     * translated code was given at its dispatch (a7_count_horizon). The
     * interrupt flag scs_write raises for every write ends the chain at
     * its next check past the loop cap, and the next dispatch reads the
     * deadline again (nvic.c's systick-*-late).
     */
    case SYST_CSR:
        c->systick_ctrl = v & 7u;
        c->systick_value = (c->systick_value & ARMV7M_SYSTICK_COUNT) |
                           (((v & SYST_CSR_ENABLE) != 0u) ? ARMV7M_SYSTICK_ON
                                                         : 0u);
        return true;
    case SYST_RVR:
        c->systick_reload = v & 0x00FFFFFFu;
        return true;
    case SYST_CVR:
        /* Any write clears the counter and COUNTFLAG. */
        c->systick_value &= ARMV7M_SYSTICK_ON;
        c->systick_countflag = false;
        return true;
    case SCB_ICSR:
        icsr_write(c, v);
        return true;
    case SCB_VTOR:
        c->vtor = v & 0xFFFFFF80u;
        return true;
#if ARMV7M_TU
    case SCB_DEMCR:
        if (!armv7m_has_tu(c)) {
            return true;
        }
        if (armv7m_tu_waits(c)) {
            return false;
        }
        armv7m_tu_enable(c, (v & DEMCR_TRCENA) != 0u);
        return true;
#endif
    case SCB_AIRCR:
        if ((v >> 16) == 0x05FAu) {
            c->prigroup = (v >> 8) & 7u;
            if ((v & (1u << 2)) != 0u) {
                c->state = EMU_STATE_HALTED;
                c->reset_by = "SYSRESETREQ";
            }
        }
        return true;
    case SCB_SCR:
        c->scr = v & 0x16u;
        return true;
    case SCB_CCR: {
        const uint32_t was = c->ccr;

        c->ccr = armv7m_is_v8(c)
                     ? (v & (armv7m_is_v81(c) ? CCR_WRITABLE_V81
                                              : CCR_WRITABLE_V8)) |
                           0x201u
                     : ((c->ccr & ~CCR_WRITABLE) | (v & CCR_WRITABLE) |
                        (1u << 9) | (1u << 18));
        /*
         * UNALIGN_TRP decides whether a translated load may be inlined,
         * and DIV_0_TRP whether a translated divide may be a divide.
         */
        if (((was ^ c->ccr) & ((1u << 3) | (1u << 4))) != 0u) {
            ARMV7M_CODE_MOVED(c);
        }
        return true;
    }
    case SCB_SHCSR:
        shcsr_write(c, v);
        return true;
    case SCB_HFSR:
        c->hfsr &= ~v;
        return true;
    case SCB_MMFAR:
    case SCB_BFAR:
        c->far = v;
        return true;
    case SCB_CPACR:
        /* CP10 and CP11 only; the rest of the field is RAZ/WI. ARMv8-M's
         * cores have one field, and CP11 reads as it. */
        c->cpacr = armv7m_is_v8(c) ? ((v >> 20) & 3u) * 0x00500000u
                                   : v & 0x00F00000u;
        c->smc_stop = armv7m_is_v81(c); /* ARMV81M_CTX_FP */
        return true;
    /*
     * A translated block records that its instructions could be fetched,
     * under the MPU as it stood. Writing any of these may change that,
     * so each moves the generation and every block goes. On the write,
     * not on a flag: a region can be redrawn while the MPU stays
     * enabled, and watching the enable bit would miss it.
     */
    case MPU_CTRL:
        c->mpu_ctrl = v & 7u;
        ARMV7M_CODE_MOVED(c);
        return true;
    case MPU_RNR:
        c->mpu_rnr = v & (ARMV7M_MPU_REGIONS_OF(c) - 1u);
        return true;
    case MPU_RBAR:
    case MPU_RBAR + 8u:
    case MPU_RBAR + 16u:
    case MPU_RBAR + 24u:
        mpu_region_write(c, v);
        return true;
    case MPU_RASR:
    case MPU_RASR + 8u:
    case MPU_RASR + 16u:
    case MPU_RASR + 24u:
        c->mpu_rasr[c->mpu_rnr] = v & 0x173FFF3Fu;
        ARMV7M_CODE_MOVED(c);
        return true;
    case NVIC_STIR:
        /* INTID is nine bits, and to the M7 all of them (sysret.h
         * `stir-*`). */
        v &= armv7m_is_v8(c) ? 0x1FFu : ~0u;
        if (v < NIRQ(c)) {
            armv7m_set_pending(c, ARMV7M_EXC_EXTERNAL + v, true);
        }
        return true;
    case FP_FPCCR:
        /* Every bit the register defines: a handler clears LSPACT to
         * drop a deferred save (sys.c `fpccr-writable`). */
        c->fpccr = v & (armv7m_is_v8(c) ? 0xD000067Bu : 0xC000017Bu);
        c->smc_stop = armv7m_is_v81(c); /* ARMV81M_CTX_FP */
        return true;
    case FP_FPCAR:
        c->fpcar = v & ~7u;
        return true;
    case FP_FPDSCR:
        /* LTPSIZE reads as the 4 every context starts with. */
        c->fpdscr = armv7m_is_v81(c) ? (v & 0x07C80000u) | 0x00040000u
                                     : v & 0x07C00000u;
        return true;
    default:
        break;
    }
    if (r >= NVIC_ISER && r < NVIC_ISER + 0x40u) {
        const uint32_t bank = (r - NVIC_ISER) >> 2;

        if (bank < ARMV7M_NIRQ / 32u) {
            c->enabled[bank] |= v & impl_mask(c, bank);
        }
        return true;
    }
    if (r >= NVIC_ICER && r < NVIC_ICER + 0x40u) {
        const uint32_t bank = (r - NVIC_ICER) >> 2;

        if (bank < ARMV7M_NIRQ / 32u) {
            c->enabled[bank] &= ~v;
        }
        return true;
    }
    if (r >= NVIC_ISPR && r < NVIC_ISPR + 0x40u) {
        irq_bank_write(c, (r - NVIC_ISPR) >> 2, v, true);
        return true;
    }
    if (r >= NVIC_ICPR && r < NVIC_ICPR + 0x40u) {
        irq_bank_write(c, (r - NVIC_ICPR) >> 2, v, false);
        return true;
    }
    {
        bool any = false;

        for (uint32_t i = 0u; i < 4u; i++) {
            any = byte_write(c, r + i, (uint8_t)(v >> (8u * i))) || any;
        }
        (void)any;
        return true; /* reserved: WI */
    }
}

/* ------------------------------------------------------------------ */
/* Parts of words                                                      */
/* ------------------------------------------------------------------ */

/*
 * The word a register that is not one of bytes gets when a byte or a
 * halfword of it is stored, which the architecture leaves open and each
 * core answers its own way, none of them with a fault (sysret.h
 * `scs-narrow`, `stir-*`; a load is the part of the word it says):
 *
 *   - the M7 writes the whole register with what was on the bus: the
 *     register stored, all 32 bits of it, turned to the lane;
 *   - the M33 writes the lanes and leaves the others as they are, but in
 *     the MPU, the SAU and FPCAR, where they become zero;
 *   - the M55 writes the lanes, and zero in the others.
 *
 * The NVIC's sets and clears are of the lanes alone on every core, and
 * AIRCR, whose key is not in the half its fields are in, no core but the
 * M7 changes in parts. `was` is the register now.
 */
SCS_WORD uint32_t scs_part(const armv7m_cpu_t *c, uint32_t off, uint32_t size,
                           uint32_t v, uint32_t was)
{
    const uint32_t r = off & ~3u;
    const uint32_t sh = 8u * (off & 3u);
    const uint32_t lanes = (size == 1u ? 0xFFu : 0xFFFFu) << sh;

    (void)c;
    if (!armv7m_is_v8(c) && (r < NVIC_ISER || r >= NVIC_IPR)) {
        return (v << sh) | (sh != 0u ? v >> (32u - sh) : 0u);
    }
    v = (v << sh) & lanes;
    if (r == SCB_AIRCR) {
        return v | (was & ~lanes);
    }
    if (armv7m_is_v81(c) || (r >= NVIC_ISER && r < NVIC_IPR) ||
        (r >= MPU_CTRL && r <= SAU_SFSR)) {
        return v;
    }
    switch (r) {
    case SCB_ICSR: /* written with ones, all of these */
    case SCB_HFSR:
    case SCB_DFSR:
    case FP_FPCAR:
    case NVIC_STIR:
        return v;
    default:
        return v | (was & ~lanes);
    }
}

/* ------------------------------------------------------------------ */
/* The device                                                          */
/* ------------------------------------------------------------------ */

static emu_fault_t scs_read(void *ctx, uint32_t off, uint32_t size,
                            uint32_t *out)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)ctx;

    ARMV7M_READ_MAIL(c);
    if (!c->access_priv) {
        return EMU_FAULT_LOAD;
    }
    if (size == 4u) {
        return scs_word_read(c, off, out) ? EMU_FAULT_NONE : EMU_FAULT_LOAD;
    }
    {
        uint32_t v = 0u;

        for (uint32_t i = 0u; i < size; i++) {
            uint8_t b = 0u;

            if (!byte_read(c, off + i, &b)) {
                if (!scs_word_read(c, off & ~3u, &v)) {
                    return EMU_FAULT_LOAD;
                }
                v >>= 8u * (off & 3u);
                *out = v & (size == 1u ? 0xFFu : 0xFFFFu);
                return EMU_FAULT_NONE;
            }
            v |= (uint32_t)b << (8u * i);
        }
        *out = v;
        return EMU_FAULT_NONE;
    }
}

static emu_fault_t scs_write(void *ctx, uint32_t off, uint32_t size,
                             uint32_t val)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)ctx;

    /* Enables, priorities, pending bits, the masks' neighbours: any of
     * these can make an exception takeable -- and SysTick's registers
     * move its deadline, which a chain was armed with. See irq_maybe. */
    c->irq_maybe = true;
    c->pending_any = true; /* and it may enable one: none_enabled() */
    ARMV7M_READ_MAIL(c);
    if (!c->access_priv) {
        /* STIR is the one register an unprivileged guest may be given; the
         * M55 wants its address, the others take a part of it. */
        if (!((armv7m_is_v81(c) ? off : off & ~3u) == NVIC_STIR &&
              (c->ccr & 2u) != 0u)) {
            return EMU_FAULT_STORE;
        }
    }
    if (size == 4u) {
        const bool ok = scs_word_write(c, off, val);

        armv7m_scs_wrote(c);
        return ok ? EMU_FAULT_NONE : EMU_FAULT_STORE;
    }
    for (uint32_t i = 0u; i < size; i++) {
        if (!byte_write(c, off + i, (uint8_t)(val >> (8u * i)))) {
            const uint32_t r = off & ~3u;
            uint32_t was = c->systick_ctrl; /* not read: that clears a flag */
            const bool ok =
                (r == SYST_CSR || scs_word_read(c, r, &was)) &&
                scs_word_write(c, r, scs_part(c, off, size, val, was));

            armv7m_scs_wrote(c);
            return ok ? EMU_FAULT_NONE : EMU_FAULT_STORE;
        }
    }
    return EMU_FAULT_NONE;
}

const struct emu_dev_ops armv7m_scs_ops = {
    .read = scs_read,
    .write = scs_write,
};

/* ------------------------------------------------------------------ */
/* SysTick and the interrupt lines                                     */
/* ------------------------------------------------------------------ */

/*
 * The 24-bit counter, decremented once per retired instruction. It
 * reloads from RVR on the cycle after it reaches zero and pends SysTick
 * if TICKINT is set.
 */
void armv7m_systick_tick(armv7m_cpu_t *c, uint32_t insns)
{
    if ((c->systick_ctrl & SYST_CSR_ENABLE) == 0u) {
        return;
    }
    uint32_t v = c->systick_value & ARMV7M_SYSTICK_COUNT;

    while (insns-- != 0u) {
        if (v == 0u) {
            v = c->systick_reload;
            continue;
        }
        v--;
        if (v == 0u) {
            c->systick_countflag = true;
            if ((c->systick_ctrl & SYST_CSR_TICKINT) != 0u) {
                armv7m_set_pending(c, ARMV7M_EXC_SYSTICK, true);
            }
        }
    }
    c->systick_value = v | ARMV7M_SYSTICK_ON;
}

/*
 * A device's interrupt line. Level-sensitive, as the NVIC treats every
 * external input: asserting it pends the interrupt, and if it is still
 * asserted when the handler returns it pends again.
 */
void armv7m_set_irq(armv7m_cpu_t *c, uint32_t source, bool level)
{
    if (source >= NIRQ(c)) {
        return;
    }
    if (level) {
        c->line[source >> 5] |= 1u << (source & 31u);
        armv7m_set_pending(c, ARMV7M_EXC_EXTERNAL + source, true);
    } else {
        c->line[source >> 5] &= ~(1u << (source & 31u));
    }
}
