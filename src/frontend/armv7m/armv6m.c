/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv6m.c - what a Cortex-M0+ has of its own: the System Control Space.
 *
 * ARMv6-M is a subset. Its instructions are ARMv7-M's sixteen-bit ones
 * without IT and CBZ, and six of the others (armv6m_has16, armv6m_has32);
 * its exceptions are ARMv7-M's with one fault, HardFault, for all of them;
 * its MPU is ARMv7-M's with regions no smaller than 256 bytes. So the
 * frontend is the other cores' sources, asking armv7m_is_v6 where this one
 * differs, and what is here is the one part that is a table: which
 * registers there are.
 *
 * **Word accesses, and nothing else**: "the PPB address space only
 * supports aligned word accesses. Byte and halfword access is
 * UNPREDICTABLE" (ARM DDI 0419E B3.1.1). Here one is a fault, which says
 * where it was made; CMSIS's NVIC_SetPriority has a version of its own for
 * this core for that reason, reading a word and writing it back.
 *
 * Everything read or written is in the shared state and goes through the
 * shared device (armv7m_nvic.c), so that a priority, a pending bit or an
 * MPU region means one thing in all these cores. A register that ARMv7-M
 * has and this does not -- CFSR, SHCSR, CPACR, the active bits, STIR --
 * reads as zero and ignores what is written.
 *
 * **There is no board behind this one.** The others are held against the
 * parts' own answers; what is this core's is from the manual alone, and
 * where the manual leaves a choice, the one made is written beside it.
 */

#include "armv7m/armv7m_cpu.h"

#if ARMV6M_ANY

#include "armv6m.h"

#include "emu/emu_bus.h"

#define ACTLR 0x008u
#define SYST_CSR 0x010u
#define SYST_CALIB 0x01Cu
#define NVIC_ISER 0x100u
#define NVIC_ICER 0x180u
#define NVIC_ISPR 0x200u
#define NVIC_ICPR 0x280u
#define NVIC_IPR0 0x400u
#define NVIC_IPR7 0x41Cu
#define CPUID 0xD00u
#define ICSR 0xD04u
#define VTOR 0xD08u
#define AIRCR 0xD0Cu
#define SCR 0xD10u
#define CCR 0xD14u
#define SHPR2 0xD1Cu
#define SHPR3 0xD20u
#define MPU_TYPE 0xD90u
#define MPU_RBAR 0xD9Cu
#define MPU_RASR 0xDA0u

/* A Cortex-M0+ r0p1, as the parts of its last ten years have it. */
#define CPUID_M0PLUS_R0P1 0x410CC601u

/* Is there a register here? Tables B3-4, B3-12, B3-18 and B3-24. */
static bool scs_has(uint32_t off)
{
    switch (off) {
    case ACTLR:
    case NVIC_ISER: /* one word of each: 32 interrupts at most */
    case NVIC_ICER:
    case NVIC_ISPR:
    case NVIC_ICPR:
    case CPUID:
    case ICSR:
    case VTOR:
    case AIRCR:
    case SCR:
    case CCR:
    case SHPR2:
    case SHPR3:
        return true;
    default:
        return (off >= SYST_CSR && off <= SYST_CALIB) ||
               (off >= NVIC_IPR0 && off <= NVIC_IPR7) ||
               (off >= MPU_TYPE && off <= MPU_RASR);
    }
}

static emu_fault_t v6_scs_read(void *ctx, uint32_t off, uint32_t size,
                               uint32_t *out)
{
    const armv7m_cpu_t *const c = (const armv7m_cpu_t *)ctx;
    emu_fault_t f;

    if (!c->access_priv || size != 4u) {
        return EMU_FAULT_LOAD;
    }
    if (!scs_has(off)) {
        *out = 0u;
        return EMU_FAULT_NONE;
    }
    if (off == CPUID) {
        *out = CPUID_M0PLUS_R0P1;
        return EMU_FAULT_NONE;
    }
    f = armv7m_scs_ops.read(ctx, off, size, out);
    if (off == ICSR) {
        *out &= ~(1u << 11); /* RETTOBASE is ARMv7-M's */
    }
    return f;
}

static emu_fault_t v6_scs_write(void *ctx, uint32_t off, uint32_t size,
                                uint32_t v)
{
    const armv7m_cpu_t *const c = (const armv7m_cpu_t *)ctx;

    if (!c->access_priv || size != 4u) {
        return EMU_FAULT_STORE;
    }
    if (!scs_has(off)) {
        return EMU_FAULT_NONE;
    }
    switch (off) {
    case CPUID:
    case CCR: /* UNALIGN_TRP and STKALIGN, read as one and not written */
    case MPU_TYPE:
        return EMU_FAULT_NONE;
    case AIRCR:
        v &= ~(7u << 8); /* no PRIGROUP */
        break;
    /* Two bits of each priority, the top ones, and three system handlers
     * that have one: SVCall, PendSV and SysTick. */
    case SHPR2:
        v &= 0xC0000000u;
        break;
    case SHPR3:
        v &= 0xC0C00000u;
        break;
    /* No region is smaller than 256 bytes, which is how the manual has
     * software find that out: the address bits below read back as zero.
     * And the memory types are four, told by C and B, with TEX zero. */
    case MPU_RBAR:
        v &= ~0xE0u;
        break;
    case MPU_RASR:
        v &= 0x1707FF3Fu;
        break;
    default:
        if (off >= NVIC_IPR0 && off <= NVIC_IPR7) {
            v &= 0xC0C0C0C0u;
        }
        break;
    }
    return armv7m_scs_ops.write(ctx, off, size, v);
}

const struct emu_dev_ops armv6m_scs_ops = {
    .read = v6_scs_read,
    .write = v6_scs_write,
};

#endif /* ARMV6M_ANY */
