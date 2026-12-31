/* SPDX-License-Identifier: Apache-2.0 */
/*
 * smpwork.c - work that several cores share out: what `--cores N` buys.
 *
 * SMPWORK_JOBS jobs that need nothing of each other, each a buffer of its own
 * filled from its number, sorted, multiplied as matrices and summed with a
 * CRC. A core takes the next job by an atomic addition on one counter, which
 * is all they share, so it is the emulator that is measured and not a lock.
 * The sum does not depend on who did what, nor on how many there were, and is
 * what the test compares; the time is the guest's clock, an RV32's, and a
 * Cortex-M's is timed from outside.
 *
 * smp.c is the other guest, and armv7m/smp.c, for whether they are right
 * about each other.
 */
#include <stdint.h>

#ifndef SMPWORK_JOBS
#define SMPWORK_JOBS 240u
#endif

#define UART (*(volatile uint8_t *)0x10000000u)
#ifdef __arm__
#ifndef SMPWORK_ALONE
#include "core1.h"
#endif
#define HARTS 2u
#else
#define HARTS 4u
#define MSIP(k) (((volatile uint32_t *)0x02000000u)[k])
#endif

static volatile uint32_t g_next;
static volatile uint32_t g_sum;
static volatile uint32_t g_over;
static volatile uint32_t g_began;
static uint32_t g_did[HARTS];
static volatile uint32_t g_go;

static uint32_t next(volatile uint32_t *w, uint32_t n)
{
#if __ARM_ARCH_6M__ && defined(SMPWORK_ALONE)
    const uint32_t was = *w;

    *w = was + n;
    return was;
#elif __ARM_ARCH_6M__ /* it has no LDREX */
    uint32_t was;

    while (SPIN(0u) == 0u) {
    }
    __asm__ volatile("dmb" ::: "memory");
    was = *w;
    *w = was + n;
    __asm__ volatile("dmb" ::: "memory");
    SPIN(0u) = 0u;
    return was;
#else
    return __atomic_fetch_add(w, n, __ATOMIC_ACQ_REL);
#endif
}

static uint32_t job(uint32_t n)
{
    uint32_t v[128];
    uint32_t x = n * 2654435761u + 1u;
    uint32_t crc = 0xFFFFFFFFu;

    for (uint32_t i = 0u; i < 128u; i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        v[i] = x;
    }
    for (uint32_t gap = 64u; gap != 0u; gap /= 2u) {
        for (uint32_t i = gap; i < 128u; i++) {
            const uint32_t t = v[i];
            uint32_t j = i;

            for (; j >= gap && v[j - gap] > t; j -= gap) {
                v[j] = v[j - gap];
            }
            v[j] = t;
        }
    }
    for (uint32_t i = 0u; i < 8u; i++) { /* c = a * b, the two halves */
        for (uint32_t j = 0u; j < 8u; j++) {
            uint32_t s = 0u;

            for (uint32_t k = 0u; k < 8u; k++) {
                s += v[8u * i + k] * v[64u + 8u * k + j];
            }
            crc ^= s;
            for (uint32_t b = 0u; b < 8u; b++) {
                crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
            }
        }
    }
    return crc;
}

static void work(uint32_t hart)
{
    uint32_t sum = 0u;
    uint32_t did = 0u;

    for (uint32_t n; (n = next(&g_next, 1u)) < SMPWORK_JOBS; did++) {
        for (uint32_t again = 0u; again < 16u; again++) {
            sum += job(16u * n + again);
        }
    }
    g_did[hart] = did;
    (void)next(&g_sum, sum);
    (void)next(&g_over, 1u);
}

/* start.S: the others come here once their msip is written. */
void hart_main(uint32_t hart)
{
    (void)next(&g_began, 1u);
    while (__atomic_load_n(&g_go, __ATOMIC_ACQUIRE) == 0u) {
    }
    work(hart);
}

static void put(const char *s)
{
    while (*s != '\0') {
        UART = (uint8_t)*s++;
    }
}

static void put_hex(uint32_t v)
{
    for (int shift = 28; shift >= 0; shift -= 4) {
        UART = (uint8_t)"0123456789abcdef"[(v >> shift) & 0xFu];
    }
}

static void put_dec(uint32_t v)
{
    if (v >= 10u) {
        put_dec(v / 10u);
    }
    UART = (uint8_t)('0' + v % 10u);
}

#ifdef __arm__
#ifndef SMPWORK_ALONE
static uint32_t g_stack[1024] __attribute__((aligned(8)));

__attribute__((noreturn)) static void core1(void)
{
#if __ARM_ARCH_8M_MAIN__
    *(volatile uint32_t *)0xE000E008u = 1u << 29; /* ACTLR.EXTEXCLALL */
    __asm__ volatile("dsb\n\tisb" ::: "memory");
#endif
    hart_main(1u);
    for (;;) {
        __asm__ volatile("wfe");
    }
}
#endif

static uint32_t now_us(void)
{
    return 0u;
}

static uint32_t start(void)
{
#if __ARM_ARCH_8M_MAIN__
    *(volatile uint32_t *)0xE000E008u = 1u << 29;
    __asm__ volatile("dsb\n\tisb" ::: "memory");
#endif
#ifdef SMPWORK_ALONE
    return 1u;
#else
    if (launch(*(volatile uint32_t *)0xE000ED08u, (uint32_t)&g_stack[1024],
               core1) != 0u) {
        return 1u;
    }
    while (g_began == 0u) {
    }
    return 2u;
#endif
}
#else
static uint32_t now_us(void)
{
    uint32_t v;

    __asm__ volatile("csrr %0, time" : "=r"(v));
    return v;
}

static uint32_t start(void)
{
    uint32_t harts = 1u;

    /* An msip that is no hart's takes nothing, and one's own is cleared by
     * the hart it wakes, which is here a moment later. */
    for (; harts < HARTS; harts++) {
        MSIP(harts) = 1u;
        for (uint32_t i = 0u; g_began < harts && (MSIP(harts) != 0u || i < 100000u); i++) {
        }
        if (g_began < harts) {
            break;
        }
    }
    return harts;
}
#endif

int main(void)
{
    const uint32_t harts = start();
    uint32_t began;

    began = now_us();
    __atomic_store_n(&g_go, 1u, __ATOMIC_RELEASE);
    work(0u);
    while (__atomic_load_n(&g_over, __ATOMIC_ACQUIRE) < harts) {
    }
    began = now_us() - began;

    put("SMPWORK harts=");
    put_dec(harts);
    put(" jobs=");
    put_dec(SMPWORK_JOBS);
    put(" sum=");
    put_hex(g_sum);
    put(" shares");
    for (uint32_t k = 0u; k < harts; k++) {
        put(" ");
        put_dec(g_did[k]);
    }
    put(" us=");
    put_dec(began);
    put("\nSMPWORK-END\n");
    return 0;
}
