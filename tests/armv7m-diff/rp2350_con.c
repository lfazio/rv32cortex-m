/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rp2350_con.c - the harness's console on the RP2350: a ring in SRAM,
 * laid out as SEGGER's RTT has it, which OpenOCD reads through the probe
 * while the core runs. The board brings no UART out to it.
 *
 * A full ring waits: nothing the harness prints may be lost, and nothing
 * here is about time.
 */

#include "diff.h"

#define REG(a) (*(volatile uint32_t *)(a))

typedef struct {
    const char *name;
    char *buf;
    uint32_t size;
    volatile uint32_t wr;
    volatile uint32_t rd;
    uint32_t flags;
} rtt_ring_t;

#define UP_BYTES 16384u

static char g_up[UP_BYTES];

/* Named as SEGGER's own is: run.py finds it in the ELF. */
extern struct rtt {
    char id[16];
    int32_t nup;
    int32_t ndown;
    rtt_ring_t up;
    rtt_ring_t down;
} _SEGGER_RTT;
struct rtt _SEGGER_RTT;

void board_init(void)
{
    static const char id[16] = "SEGGER RTT";

    /* The other core's words to this one, as in rp2350_start.S, for the suite that has a
     * start of its own (tz.S): the Secure state's FIFO, and in the other its own. */
    while ((REG(0xD0000050u) & 1u) != 0u) {
        (void)REG(0xD0000058u);
    }
    REG(0xD0000050u) = 0xFFu;
    __asm__ volatile("dsb" ::: "memory");
    REG(0xE000E280u) = 1u << 25;

    /* Outside .bss (rp2350.ld): nothing has cleared it. */
    _SEGGER_RTT.up.wr = 0u;
    _SEGGER_RTT.up.rd = 0u;
    _SEGGER_RTT.nup = 1;
    _SEGGER_RTT.ndown = 0;
    _SEGGER_RTT.up.name = "diff";
    _SEGGER_RTT.up.buf = g_up;
    _SEGGER_RTT.up.size = UP_BYTES;
    __asm__ volatile("dmb" ::: "memory");
    for (uint32_t i = sizeof(id); i-- > 0u;) {
        ((volatile char *)_SEGGER_RTT.id)[i] = id[i];
    }
}

void diff_putc(char c)
{
    const uint32_t wr = _SEGGER_RTT.up.wr;
    const uint32_t next = (wr + 1u) % UP_BYTES;

    while (next == _SEGGER_RTT.up.rd) {
    }
    g_up[wr] = c;
    __asm__ volatile("dmb" ::: "memory");
    _SEGGER_RTT.up.wr = next;
}

static void putx(uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        diff_putc("0123456789abcdef"[(v >> i) & 0xFu]);
    }
}

static void puts_(const char *s)
{
    while (*s != '\0') {
        diff_putc(*s++);
    }
}

/* A fault no test expected, said as board_con.c says it. */
void board_fault(const uint32_t *frame, uint32_t ipsr)
{
    puts_("\nDIFF-FAULT exc ");
    putx(ipsr);
    puts_(" pc ");
    putx(frame[6]);
    puts_(" cfsr ");
    putx(REG(0xE000ED28u));
    puts_(" hfsr ");
    putx(REG(0xE000ED2Cu));
    puts_(" mmfar ");
    putx(REG(0xE000ED34u));
    puts_(" bfar ");
    putx(REG(0xE000ED38u));
    puts_("\nDIFF-END\n");
    for (;;) {
    }
}

void diff_stop(void)
{
    for (;;) {
    }
}
