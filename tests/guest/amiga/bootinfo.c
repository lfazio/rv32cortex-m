/* SPDX-License-Identifier: Apache-2.0 */
/*
 * bootinfo.c - what boot/amiga's ROM starts in place of a Linux, to say what
 * it was given: where it was put, that all of it is there and that what it had
 * no bytes for is nought, and each record of the list behind it. Then it
 * starts the machine again, as a Linux would. linux-rom.py reads this.
 */
#include <stdint.h>

#define CUSTOM(r) (*(volatile uint16_t *)(0xDFF000u + (r)))

void again(void) __attribute__((noreturn));
int main(uint32_t base);
extern uint8_t _end[];

/* A megabyte and more of noughts, so that it is over a place where the ROM
 * left something when it measured the memory. It was not copied: it is
 * `base` further on. */
static uint8_t g_empty[0x130001];
/* and an odd number of bytes before them */
static volatile char g_some[7] = "loaded";
static const char k_more[] = "and read";

static void putch(char c)
{
    while ((CUSTOM(0x018) & 0x2000u) == 0u) {
    }
    CUSTOM(0x030) = (uint16_t)(0x100u | (uint8_t)c);
}

static void say(const char *s)
{
    while (*s != '\0') {
        putch(*s++);
    }
}

static void hex(uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        putch("0123456789abcdef"[(v >> i) & 15u]);
    }
}

int main(uint32_t base)
{
    const uint16_t *bi = (const uint16_t *)(base + (((uint32_t)_end + 1u) & ~1u));
    const volatile uint8_t *const empty = g_empty + base;
    uint32_t wrong = 0u;

    for (uint32_t i = 0u; i < sizeof(g_empty); i++) {
        wrong += empty[i] != 0u;
    }
    say("BOOTINFO\nbase ");
    hex(base);
    say("\nempty ");
    hex(wrong);
    say("\ndata ");
    for (uint32_t i = 0u; i < 6u; i++) {
        putch(g_some[i]);
    }
    putch(' ');
    say(k_more);
    putch('\n');
    for (uint32_t n = 0u; n < 32u && bi[0] != 0u; n++) {
        const uint32_t bytes = bi[1];

        say("tag ");
        hex(bi[0]);
        if (bi[0] == 7u) {
            putch(' ');
            say((const char *)&bi[2]);
        } else {
            for (uint32_t i = 4u; i < bytes; i += 4u) {
                putch(' ');
                hex((uint32_t)bi[i / 2u] << 16 | bi[i / 2u + 1u]);
            }
        }
        putch('\n');
        bi += bytes / 2u;
    }
    say((bi[0] == 0u) ? "END\n" : "NO END\n");
    while ((CUSTOM(0x018) & 0x1000u) == 0u) {
    }
    again();
}
