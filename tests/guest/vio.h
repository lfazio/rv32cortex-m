/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vio.h - virtio-mmio's driver side, for the bare guests: vnet.c and vusb.c.
 *
 * One image runs on the host's runner and on a board: the devices are in the
 * same place, each where the one before it ends, with the same interrupts.
 */
#ifndef VIO_H
#define VIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ---- what there is no library for ----------------------------------- */

/* And not themselves: GCC knows a loop that copies when it sees one. */
#define VIO_PLAIN __attribute__((optimize("no-tree-loop-distribute-patterns")))

VIO_PLAIN void *memcpy(void *to, const void *from, size_t n)
{
    uint8_t *t = to;
    const uint8_t *f = from;

    while (n-- != 0u) {
        *t++ = *f++;
    }
    return to;
}

VIO_PLAIN void *memset(void *to, int c, size_t n)
{
    uint8_t *t = to;

    while (n-- != 0u) {
        *t++ = (uint8_t)c;
    }
    return to;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *p = a;
    const uint8_t *q = b;

    for (; n != 0u; n--, p++, q++) {
        if (*p != *q) {
            return *p - *q;
        }
    }
    return 0;
}

/* ---- the console --------------------------------------------------- */

#define UART_THR (*(volatile uint8_t *)0x10000000u)

static void put(const char *s)
{
    while (*s != '\0') {
        UART_THR = (uint8_t)*s++;
    }
}

static void put_hex(uint32_t v, int digits)
{
    while (digits-- > 0) {
        UART_THR = (uint8_t)"0123456789abcdef"[(v >> (digits * 4)) & 0xFu];
    }
}

static void put_dec(uint32_t v)
{
    if (v >= 10u) {
        put_dec(v / 10u);
    }
    UART_THR = (uint8_t)('0' + v % 10u);
}

static uint64_t now(void)
{
    uint32_t hi, lo, again;

    do {
        __asm__ volatile("rdtimeh %0" : "=r"(hi));
        __asm__ volatile("rdtime %0" : "=r"(lo));
        __asm__ volatile("rdtimeh %0" : "=r"(again));
    } while (hi != again);
    return ((uint64_t)hi << 32) | lo;
}

/* ---- the registers, and a queue ------------------------------------ */

#define VIO_FIRST 0x10001000u
#define VIO_MAGIC 0x000u
#define VIO_DEVICE_ID 0x008u
#define VIO_DRIVER_FEATURES 0x020u
#define VIO_DRIVER_FEATURES_SEL 0x024u
#define VIO_QUEUE_SEL 0x030u
#define VIO_QUEUE_NUM 0x038u
#define VIO_QUEUE_READY 0x044u
#define VIO_QUEUE_NOTIFY 0x050u
#define VIO_INT_STATUS 0x060u
#define VIO_INT_ACK 0x064u
#define VIO_STATUS 0x070u
#define VIO_QUEUE_DESC 0x080u
#define VIO_QUEUE_AVAIL 0x090u
#define VIO_QUEUE_USED 0x0A0u
#define VIO_CONFIG 0x100u

#define VIO_F_NEXT 1u
#define VIO_F_WRITE 2u

#ifndef VIO_RING /* a power of two, and no more than the device's 16 */
#define VIO_RING 8u
#endif

typedef struct {
    uint32_t addr, addr_high, len;
    uint16_t flags, next;
} vio_desc_t;

typedef struct {
    vio_desc_t desc[VIO_RING] __attribute__((aligned(16)));
    struct {
        uint16_t flags, idx, ring[VIO_RING];
    } avail;
    struct {
        uint16_t flags, idx;
        struct {
            uint32_t id, len;
        } ring[VIO_RING];
    } used __attribute__((aligned(4)));
    uint16_t seen; /* how much of `used` has been looked at */
    uint16_t which;
} vio_queue_t;

typedef struct {
    uint32_t base, irq;
} vio_t;

/*
 * What is written to memory is there before what is written to the device:
 * volatile orders no other access, and the compiler had moved a ring's index
 * past the notify (virtiotest.c). One hart, and a device on its thread.
 */
#define vio_order() __asm__ volatile("fence" ::: "memory")

static volatile uint32_t *vio_reg(const vio_t *v, uint32_t at)
{
    return (volatile uint32_t *)(uintptr_t)(v->base + at);
}

/* ---- traps, and the device's interrupt ------------------------------ */

#define APLIC(at) (*(volatile uint32_t *)(0x0C000000u + (at)))

static vio_t g_vio;
static volatile uint32_t g_interrupts;
static volatile bool g_looking; /* a refused access is "no such device" */
static volatile bool g_refused;

void __attribute__((interrupt("machine"), aligned(4))) trap_entry(void)
{
    uint32_t cause, pc, at;

    __asm__ volatile("csrr %0, mcause" : "=r"(cause));
    if (cause == 0x8000000Bu) {
        /* The device first: its line is a level. */
        *vio_reg(&g_vio, VIO_INT_ACK) = *vio_reg(&g_vio, VIO_INT_STATUS);
        (void)APLIC(0x401Cu);
        g_interrupts++;
        return;
    }
    __asm__ volatile("csrr %0, mepc" : "=r"(pc));
    if (g_looking && cause == 5u) {
        g_refused = true;
        pc += ((*(volatile uint16_t *)(uintptr_t)pc & 3u) == 3u) ? 4u : 2u;
        __asm__ volatile("csrw mepc, %0" : : "r"(pc));
        return;
    }
    __asm__ volatile("csrr %0, mtval" : "=r"(at));
    put("\nFAIL trap, cause ");
    put_hex(cause, 8);
    put(" at ");
    put_hex(pc, 8);
    put(" for ");
    put_hex(at, 8);
    put("\n");
    *(volatile uint32_t *)0x00100000u = 0x00013333u; /* the finisher: a failure */
    for (;;) {
    }
}

/* Where the device of this kind is, and its interrupt on. */
static bool vio_find(uint32_t id)
{
    __asm__ volatile("csrw mtvec, %0" : : "r"(&trap_entry));
    for (g_vio = (vio_t){VIO_FIRST, 1u};; g_vio.base += 0x1000u, g_vio.irq++) {
        g_looking = true;
        g_refused = false;

        const uint32_t magic = *vio_reg(&g_vio, VIO_MAGIC);

        g_looking = false;
        if (g_refused || magic != 0x74726976u) {
            return false;
        }
        if (*vio_reg(&g_vio, VIO_DEVICE_ID) == id) {
            break;
        }
    }
    APLIC(0x0004u + 4u * (g_vio.irq - 1u)) = 6u; /* a level, high */
    APLIC(0x3004u + 4u * (g_vio.irq - 1u)) = 1u; /* of a priority */
    APLIC(0x1EDCu) = g_vio.irq;
    APLIC(0x0000u) = 1u << 8;
    APLIC(0x4000u) = 1u;
    __asm__ volatile("csrs mie, %0" : : "r"(1u << 11));

    *vio_reg(&g_vio, VIO_STATUS) = 0u;
    *vio_reg(&g_vio, VIO_STATUS) = 1u | 2u;
    *vio_reg(&g_vio, VIO_DRIVER_FEATURES_SEL) = 1u;
    *vio_reg(&g_vio, VIO_DRIVER_FEATURES) = 1u; /* version 1, and no more */
    *vio_reg(&g_vio, VIO_STATUS) = 1u | 2u | 8u;
    return true;
}

static void vio_queue(vio_queue_t *q, uint32_t which)
{
    q->which = (uint16_t)which;
    *vio_reg(&g_vio, VIO_QUEUE_SEL) = which;
    *vio_reg(&g_vio, VIO_QUEUE_NUM) = VIO_RING;
    *vio_reg(&g_vio, VIO_QUEUE_DESC) = (uint32_t)(uintptr_t)q->desc;
    *vio_reg(&g_vio, VIO_QUEUE_DESC + 4u) = 0u;
    *vio_reg(&g_vio, VIO_QUEUE_AVAIL) = (uint32_t)(uintptr_t)&q->avail;
    *vio_reg(&g_vio, VIO_QUEUE_AVAIL + 4u) = 0u;
    *vio_reg(&g_vio, VIO_QUEUE_USED) = (uint32_t)(uintptr_t)&q->used;
    *vio_reg(&g_vio, VIO_QUEUE_USED + 4u) = 0u;
    vio_order();
    *vio_reg(&g_vio, VIO_QUEUE_READY) = 1u;
}

static void vio_go(void)
{
    *vio_reg(&g_vio, VIO_STATUS) = 1u | 2u | 8u | 4u;
}

/* The chain that begins at `first` is the device's. */
static void vio_give(vio_queue_t *q, uint32_t first)
{
    q->avail.ring[q->avail.idx % VIO_RING] = (uint16_t)first;
    vio_order();
    q->avail.idx++;
    vio_order();
    *vio_reg(&g_vio, VIO_QUEUE_NOTIFY) = q->which;
}

/* One that the device has done with, and how much it wrote there. */
static bool vio_take(vio_queue_t *q, uint32_t *first, uint32_t *len)
{
    const volatile uint16_t *const idx = &q->used.idx;

    if (*idx == q->seen) {
        return false;
    }
    vio_order();
    *first = q->used.ring[q->seen % VIO_RING].id;
    *len = q->used.ring[q->seen % VIO_RING].len;
    q->seen++;
    return true;
}

/* Sleep until the device says something, and a fiftieth of a second at most; the
 * interrupt is taken on the way out, and not between the look at the queue and
 * this. */
static void vio_wait(void)
{
    volatile uint32_t *const at = (volatile uint32_t *)0x02004000u;
    const uint64_t then = now() + 20000u;

    at[1] = 0xFFFFFFFFu;
    at[0] = (uint32_t)then;
    at[1] = (uint32_t)(then >> 32);
    __asm__ volatile("csrs mie, %0" : : "r"(1u << 7));
    __asm__ volatile("wfi");
    at[1] = 0xFFFFFFFFu; /* it has woken this up, and is no trap */
    __asm__ volatile("csrsi mstatus, 8; nop; csrci mstatus, 8");
}

#endif /* VIO_H */
