/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_mp.h - two Cortex-M that share their memory.
 *
 * The architecture says what a core is and not how two of them find each
 * other, so the rest is a part's: the RP2350's, which has two Cortex-M33 and a
 * block between them (SIO, chapter 3 of its datasheet). With `--cores 2`
 * the machine has:
 *
 *   - a core 1 that waits in the boot ROM until core 0 has said six words to
 *     it through the FIFO: its vector table, its stack and where to start;
 *   - at 0xD0000000 the block: which core asks, a FIFO each way, 32
 *     spinlocks, eight doorbells each way, and all but the first of them
 *     twice, for the Secure state and for the Non-secure one;
 *   - a global exclusive monitor behind the cores' own (docs/frontend/
 *     armv7m.md, "Two cores").
 *
 * Everything else a Cortex-M has is each core's own: its SysTick, its NVIC,
 * its MPU. A device's interrupt goes to both, as on the part, and which of
 * them has it enabled is the program's affair.
 *
 * **Compiled out where ARMV7M_CORE_COUNT is one**, which is every board by
 * default, and behind armv7m_cpu_t::mp in a build that has it: a core that
 * was started alone asks nothing here.
 */
#ifndef ARMV7M_MP_H
#define ARMV7M_MP_H

#include "armv7m/armv7m_cpu.h"

#include "emu/emu_bus.h"
#include "emu/emu_lock.h"

#if ARMV7M_CORE_COUNT > 1

#define ARMV7M_SIO_BASE 0xD0000000u
#define ARMV7M_SIO_SIZE 0x1000u
/* Where the Secure state finds the Non-secure one's. */
#define ARMV7M_SIO_NS_BASE 0xD0020000u

/* Are the two threads of the host's, or one after the other? */
#define ARMV7M_CORES_PARALLEL EMU_SMP

/* This core is one of the machine's: at its start, and at each reset. */
void armv7m_mp_join(armv7m_cpu_t *c);
void armv7m_mp_reset(armv7m_cpu_t *c);
/* The block between them, on a core's own bus: nothing where it is alone. */
bool armv7m_mp_devices(armv7m_cpu_t *c, emu_bus_t *bus);

/* Before a slice, and after it with what was left of it. */
void armv7m_mp_begin(armv7m_cpu_t *c);
void armv7m_mp_end(armv7m_cpu_t *c, uint32_t left);
void armv7m_mp_sleep(armv7m_cpu_t *c, bool wfe);
bool armv7m_mp_wakeable(const armv7m_cpu_t *c);
/* Has a core of the machine said that the program is over? */
bool armv7m_mp_over(const armv7m_cpu_t *c);

/* What others left for this core, read by its own thread. */
void armv7m_mp_mail(armv7m_cpu_t *c);
/* A device's line, which is wired to every core. */
void armv7m_mp_line(uint32_t source, bool level);

/* LDREX, before it reads; whether an exclusive is the global monitor's;
 * a STREX at the bus; and a reservation that nobody will ask about. */
void armv7m_mp_ldrex(armv7m_cpu_t *c, uint32_t addr, uint32_t size);
bool armv7m_mp_monitored(const armv7m_cpu_t *c, uint32_t addr);
emu_fault_t armv7m_mp_strex_bus(armv7m_cpu_t *c, uint32_t addr, uint32_t size,
                                uint32_t v);
void armv7m_mp_clrex(armv7m_cpu_t *c);

/* Code was translated from [lo, hi), and a store reached what is watched. */
void armv7m_mp_mark(armv7m_cpu_t *c, uint32_t lo, uint32_t hi);
void armv7m_mp_hit(armv7m_cpu_t *c, uint32_t addr);
/* An ISB, and an exception's entry and return. */
void armv7m_mp_synchronise(armv7m_cpu_t *c);

#define ARMV7M_LDREX(c, addr, size)           \
    do {                                      \
        if ((c)->mp) {                        \
            armv7m_mp_ldrex(c, addr, size);   \
        }                                     \
    } while (0)
#define ARMV7M_CLREX(c)                       \
    do {                                      \
        if ((c)->mp) {                        \
            armv7m_mp_clrex(c);               \
        }                                     \
    } while (0)
#define ARMV7M_SYNCHRONISE(c)                 \
    do {                                      \
        if (ARMV7M_CORES_PARALLEL && (c)->mp) { \
            armv7m_mp_synchronise(c);         \
        }                                     \
    } while (0)
#define ARMV7M_READ_MAIL(c)                                        \
    do {                                                           \
        if (EMU_UNLIKELY(__atomic_load_n(&(c)->mail, __ATOMIC_ACQUIRE))) { \
            armv7m_mp_mail(c);                                     \
        }                                                          \
    } while (0)

/* The word of a store, which may be a STREX's: see armv7m_cpu_t::strex. */
static inline emu_fault_t armv7m_bus_write(armv7m_cpu_t *c, uint32_t addr,
                                           uint32_t size, uint32_t v)
{
    if (EMU_UNLIKELY(c->strex != ARMV7M_STREX_NONE)) {
        return armv7m_mp_strex_bus(c, addr, size, v);
    }
    return emu_bus_write(c->bus, addr, size, v);
}

#else

#define ARMV7M_CORES_PARALLEL 0
#define ARMV7M_LDREX(c, addr, size) ((void)0)
#define ARMV7M_CLREX(c) ((void)0)
#define ARMV7M_SYNCHRONISE(c) ((void)0)
#define ARMV7M_READ_MAIL(c) ((void)0)
#define armv7m_bus_write(c, addr, size, v) emu_bus_write((c)->bus, addr, size, v)

#endif

/* Does the host keep loads in order with what follows them, and stores with
 * what is before? */
#if defined(__x86_64__)
#define ARMV7M_HOST_ORDERED 1
#else
#define ARMV7M_HOST_ORDERED 0
#endif

/*
 * The order of memory, which one host thread keeps by itself: a DMB, a DSB
 * and what follows a store-release; and, where the host's own loads and
 * stores do not come in order, what goes behind an acquire and in front of a
 * release.
 */
static inline void armv7m_fence_all(const armv7m_cpu_t *c)
{
#if ARMV7M_CORES_PARALLEL
    if (c->mp) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }
#else
    (void)c;
#endif
}

static inline void armv7m_fence_ordered(const armv7m_cpu_t *c)
{
    if (!ARMV7M_HOST_ORDERED) {
        armv7m_fence_all(c);
    }
}

#endif
