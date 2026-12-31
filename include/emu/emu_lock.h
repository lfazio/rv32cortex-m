/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_lock.h - mutual exclusion for state more than one core can reach.
 *
 * Only an SMP host, and an RP2350 asked to use both of its cores, run
 * emulated cores at the same time (EMU_SMP, set by cmake/freertos.cmake).
 * Everywhere else a core's quantum is never interrupted by another core's,
 * and these compile to nothing: a board pays not even the atomic, and
 * ARMv6-M -- which has no exclusive loads -- never sees one.
 *
 * A spinlock rather than anything that sleeps, because what it guards is
 * a register access or an interrupt decision: a few hundred host
 * instructions at most, and a holder cannot block. Take it at every
 * public way in -- a device's bus handler, an exported function a core
 * calls -- and nesting takes care of itself.
 */
#ifndef EMU_LOCK_H
#define EMU_LOCK_H

#ifndef EMU_SMP
#define EMU_SMP 0
#endif

#if EMU_SMP

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Recursive, by owner: a device's handler can raise an interrupt in
 * another device that takes the same lock, and that is the shape of the
 * calls rather than a mistake in them. The owner is the address of a
 * thread-local defined once, in emu_lock.c -- a static inside this
 * header would be a different object in every file that includes it.
 */
extern _Thread_local char emu_lock_token;

/*
 * On a microcontroller the cores are not threads of a system that keeps its
 * interrupts to itself: a line's handler raises an interrupt in the guest,
 * which takes these locks, on the core that may be holding one -- between
 * taking it and counting it, or between counting it down and giving it up.
 * So there a lock is held with interrupts masked, and one that waits for it
 * lets them in between two tries.
 */
#if defined(__ARM_ARCH_PROFILE) && __ARM_ARCH_PROFILE == 'M'
static inline uint32_t emu_lock_mask(void)
{
    uint32_t was;

    __asm__ volatile("mrs %0, primask\n\tcpsid i" : "=r"(was) : : "memory");
    return was;
}

static inline void emu_lock_unmask(uint32_t was)
{
    __asm__ volatile("msr primask, %0" : : "r"(was) : "memory");
}
#else
static inline uint32_t emu_lock_mask(void)
{
    return 0u;
}

static inline void emu_lock_unmask(uint32_t was)
{
    (void)was;
}
#endif

typedef struct {
    _Atomic(const void *) owner;
    unsigned depth; /* these two touched only by the owner */
    uint32_t mask;
} emu_lock_t;

#define EMU_LOCK_INIT {NULL, 0u, 0u}

static inline void emu_lock(emu_lock_t *l)
{
    const void *const me = &emu_lock_token;
    uint32_t was;

    if (atomic_load_explicit(&l->owner, memory_order_relaxed) == me) {
        l->depth++;
        return;
    }
    for (;;) {
        const void *expected = NULL;

        was = emu_lock_mask();

        if (atomic_compare_exchange_weak_explicit(&l->owner, &expected, me,
                                                  memory_order_acquire,
                                                  memory_order_relaxed)) {
            break;
        }
        emu_lock_unmask(was);
#if defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#elif defined(__aarch64__)
        __asm__ volatile("yield");
#endif
    }
    l->depth = 1u;
    l->mask = was;
}

static inline void emu_unlock(emu_lock_t *l)
{
    if (--l->depth == 0u) {
        const uint32_t was = l->mask;

        atomic_store_explicit(&l->owner, NULL, memory_order_release);
        emu_lock_unmask(was);
    }
}

#else

typedef struct {
    char unused;
} emu_lock_t;

#define EMU_LOCK_INIT {0}

static inline void emu_lock(emu_lock_t *l)
{
    (void)l;
}

static inline void emu_unlock(emu_lock_t *l)
{
    (void)l;
}

#endif /* EMU_SMP */

#endif /* EMU_LOCK_H */
