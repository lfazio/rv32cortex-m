/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fpmix.c - rows of floating-point instructions, over registers made up here.
 *
 * fpmix.py writes the routines. Each is called with the unit's registers, its
 * modes, eight general registers and a buffer of memory drawn from values where
 * something happens, and a sum of all of them afterwards is printed: one line a
 * routine, so that the one that two runs differ on is named. An access in some of
 * them is refused on purpose. HardFault's handler takes the registers that the
 * exception stacked into the sum -- what the unit held in the middle of a row --
 * and goes on behind the instruction.
 *
 * All of it twice: as it starts, when a translator may have an access to RAM
 * inline, and with CCR.UNALIGN_TRP set, when each has to be asked about.
 */
#include <stdint.h>

#define CCR (*(volatile uint32_t *)0xE000ED14u)
#define CFSR (*(volatile uint32_t *)0xE000ED28u)
#define HFSR (*(volatile uint32_t *)0xE000ED2Cu)
#define UART_THR (*(volatile uint8_t *)0x10000000u)

#ifndef FPMIX_ROUNDS
#define FPMIX_ROUNDS 24u
#endif

#define BUF_WORDS 48u

typedef struct {
    uint32_t s[32];   /* 0 */
    uint32_t r[8];    /* 128 */
    uint32_t fpscr;   /* 160 */
    uint32_t apsr;    /* 164 */
    uint32_t sum;     /* 168: what faults stacked */
    uint32_t pad;
    uint32_t buf[BUF_WORDS]; /* 176 */
} state_t;

static state_t st __attribute__((aligned(16)));

/* fpmix.py's: the routines, and how many. */
extern void (*const fpmix_table[])(state_t *);
extern const uint32_t fpmix_count;

static uint32_t seed = 0x2A6D365Au;

static uint32_t rnd(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

/* Every bit of each counts, whatever it is added to. */
static uint32_t mix(uint32_t h, uint32_t v)
{
    h = (h ^ v) * 0x9E3779B1u;
    return h ^ (h >> 15);
}

/* A word: a single, two halves, or a double's upper half. */
static uint32_t value(void)
{
    static const uint32_t k[] = {
        0x00000000u, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x00000001u, 0x807FFFFFu,
        0x00800000u, 0x80800001u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x7F800000u, 0xFF800000u,
        0x7FC00000u, 0xFFC12345u, 0x7F800001u, 0xFF912345u, 0x4B000000u, 0x4EFFFFFFu,
        0x4F000000u, 0xCF000000u, 0x4F7FFFFFu, 0x4F800000u, 0x3EFFFFFFu, 0x3F000000u,
        0x3F000001u, 0xBF000000u, 0x3FC00000u, 0x40200000u, 0xC0600000u, 0x33800000u,
        0x3C00BC00u, 0x7C00FC00u, 0x7E017D01u, 0x000103FFu, 0x04007BFFu, 0x38003801u,
        0x3FF00000u, 0xBFE00000u, 0x7FEFFFFFu, 0x7FF00000u, 0x7FF80000u, 0xFFF01234u,
        0x00100000u, 0x000FFFFFu, 0x41DFFFFFu, 0x41E00000u, 0x38100000u, 0x369FFFFFu,
    };
    const uint32_t v = rnd();

    switch (v & 7u) {
    case 0u:
    case 1u:
    case 2u:
        return k[(v >> 8) % (sizeof(k) / sizeof(k[0]))];
    case 3u:
        return rnd();
    case 4u: /* a double near one */
        return 0x3FE00000u + (rnd() & 0x803FFFFFu);
    default: /* a single near one: what sums and products stay finite of */
        return 0x3E000000u + (rnd() & 0x83FFFFFFu);
    }
}

static uint32_t mode(uint32_t round)
{
    /* FPSCR: the four roundings, FZ, DN, AHP, and flags that are there */
    static const uint32_t k[] = {
        0x00000000u, 0x00400000u, 0x00800000u, 0x00C00000u, 0x01000000u, 0x02000000u,
        0x03400000u, 0x04000000u, 0xF0000000u, 0x0000001Fu, 0x05C00080u, 0x90000000u,
    };
    uint32_t v = k[round % (sizeof(k) / sizeof(k[0]))];

#if __ARM_FEATURE_MVE
    v |= 4u << 16; /* no tail predicated, and FZ16 */
    v |= (round & 4u) != 0u ? 1u << 19 : 0u;
#endif
    return v;
}

/*
 * The frame is at the process's or the main stack, which are one here: eight
 * words, s0 to s15 and FPSCR, put there by the first instruction of the unit's in
 * here. Then the access is behind us: four bytes of code, and one of an IT
 * block's if it was in one (which only an address that is not aligned is).
 */
__attribute__((used)) static void refused(uint32_t *frame)
{
    uint32_t h = st.sum;
    uint32_t it = ((frame[7] >> 25) & 3u) | ((frame[7] >> 8) & 0xFCu);

    __asm__ volatile("vmov r3, s0" ::: "r3");
    for (uint32_t i = 0u; i < 25u; i++) {
        h = mix(h, i == 6u ? frame[i] & 0xFFu : frame[i]);
    }
    h = mix(h, CFSR);
    st.sum = h;
    CFSR = CFSR;
    HFSR = HFSR;
    frame[6] += 4u;
    it = (it & 7u) == 0u ? 0u : (it & 0xE0u) | ((it << 1) & 0x1Fu);
    frame[7] = (frame[7] & 0xF9FF03FFu) | (it & 3u) << 25 | (it & 0xFCu) << 8;
}

__attribute__((naked)) void HardFault_Handler(void)
{
    __asm__ volatile("mov r0, sp\n"
                     "push {r4, lr}\n"
                     "bl refused\n"
                     "pop {r4, pc}\n");
}

static void put(const char *s)
{
    while (*s != '\0') {
        UART_THR = (uint8_t)*s++;
    }
}

static void hex(uint32_t v)
{
    for (int32_t i = 28; i >= 0; i -= 4) {
        UART_THR = (uint8_t)"0123456789abcdef"[(v >> i) & 15u];
    }
}

static uint32_t run(uint32_t k)
{
    uint32_t h = k;

    seed = 0x2A6D365Au + k;
    for (uint32_t i = 0u; i < FPMIX_ROUNDS; i++) {
        uint32_t *const w = (uint32_t *)&st;

        for (uint32_t j = 0u; j < 40u; j++) {
            w[j] = value();
        }
        st.fpscr = mode(i);
        st.sum = 0u;
        for (uint32_t j = 0u; j < BUF_WORDS; j++) {
            st.buf[j] = value();
        }
        fpmix_table[k](&st);
        for (uint32_t j = 0u; j < sizeof(st) / 4u; j++) {
            h = mix(h, w[j]);
        }
    }
    return h;
}

int main(void)
{
    uint32_t all = 0u;

    for (uint32_t pass = 0u; pass < 2u; pass++) {
        if (pass != 0u) {
            CCR |= 1u << 3; /* UNALIGN_TRP */
            __asm__ volatile("dsb\nisb");
        }
        for (uint32_t k = 0u; k < fpmix_count; k++) {
            const uint32_t h = run(k);

            all = mix(all, h);
            put(pass == 0u ? "row " : "slow ");
            hex(k);
            put(" ");
            hex(h);
            put("\n");
        }
    }
    put("FPMIX-END ");
    hex(all);
    put("\n");
    return 0;
}
