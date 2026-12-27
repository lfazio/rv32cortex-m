/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fbscan.c - a framebuffer under a driver that has never heard of FLUSH.
 *
 * Which is what Linux's simple-framebuffer is: it is told where the pixels
 * are, writes them, and that is all it does. Run with --fb 640x480x32@50 the
 * device shows them by itself, and this never asks it to.
 *
 * It waits for a key, which --keys types at a frame: a frame that nothing
 * else counts. Then it takes the refresh away, and sees the pictures stop.
 */

#include <stdint.h>

#define UART_THR (*(volatile uint8_t *)0x10000000u)
#define FB_REG(off) (*(volatile uint32_t *)(0x30000000u + (off)))
#define KBD_REG(off) (*(volatile uint32_t *)(0x30001000u + (off)))
#define MOUSE_REG(off) (*(volatile uint32_t *)(0x30002000u + (off)))
#define MTIME (*(volatile uint32_t *)0x0200BFF8u)

static void puts_(const char *s)
{
    while (*s != '\0') {
        UART_THR = (uint8_t)*s++;
    }
}

static uint32_t g_fail;

static void check(const char *name, uint32_t got, uint32_t want)
{
    puts_((got == want) ? "  ok   " : "  FAIL ");
    puts_(name);
    puts_(" 0x");
    for (int i = 28; i >= 0; i -= 4) {
        const uint32_t d = (got >> i) & 0xFu;

        UART_THR = (uint8_t)((d < 10u) ? ('0' + d) : ('a' + d - 10u));
    }
    puts_("\n");
    g_fail += (got == want) ? 0u : 1u;
}

/* The next event of a device, or 0 once two seconds have gone. */
static uint32_t event(volatile uint32_t *reg)
{
    const uint32_t t0 = MTIME;

    while (MTIME - t0 < 2000000u) {
        const uint32_t e = *reg;

        if (e != 0u) {
            return e;
        }
    }
    return 0u;
}

int main(void)
{
    volatile uint32_t *fb;
    uint32_t t0, t1, n;

    puts_("\nFBSCAN-START\n");
    check("width", FB_REG(0x08u), 640u);
    check("height", FB_REG(0x0Cu), 480u);
    check("format-xrgb", FB_REG(0x10u), 1u);
    check("stride", FB_REG(0x14u), 2560u);
    check("refresh", FB_REG(0x48u), 50u);

    /* Red, green and blue from left to right, on grey: what the picture that
     * --fb-dump writes is looked at for. */
    fb = (volatile uint32_t *)FB_REG(0x18u);
    for (uint32_t y = 0u; y < 480u; y++) {
        for (uint32_t x = 0u; x < 640u; x++) {
            fb[y * 640u + x] = (y < 240u) ? 0x00404040u
                               : (x < 200u) ? 0x00FF0000u
                               : (x < 400u) ? 0x0000FF00u
                                            : 0x000000FFu;
        }
    }

    /* 'a' down and up, then the left button: --keys 20:a,40:click */
    check("key-down", event(&KBD_REG(0x0Cu)), 0x8001001Eu);
    check("key-up", event(&KBD_REG(0x0Cu)), 0x8000001Eu);
    check("click", event(&MOUSE_REG(0x0Cu)), 0x80010110u);

    /* Fifty in the second. A host with something else to do shows fewer. */
    n = FB_REG(0x24u);
    t0 = MTIME;
    do {
        t1 = MTIME - t0;
    } while (t1 < 1000000u);
    n = FB_REG(0x24u) - n;
    check("shown-in-a-second", (n >= 25u && n <= 52u) ? 1u : n, 1u);

    FB_REG(0x48u) = 0u;
    n = FB_REG(0x24u);
    t0 = MTIME;
    while (MTIME - t0 < 100000u) {
    }
    check("shown-by-itself-no-more", FB_REG(0x24u) - n, 0u);

    fb[0] = 0x00123456u; /* after the last of them */
    FB_REG(0x20u) = 1u;
    check("asked-for", FB_REG(0x24u) - n, 1u);

    puts_((g_fail == 0u) ? "FBSCAN-PASS\n" : "FBSCAN-FAILED\n");
    return (int)g_fail;
}
