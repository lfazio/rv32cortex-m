/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tzone_s.c - the Secure half of a program in two (ARMv8-M's Security
 * Extension), as a product's would be: it divides the memory and the
 * interrupts, starts the other half, and serves it through gates.
 *
 * Compiled by GCC with -mcmse, so the gates, the clearing of registers on
 * the way out, the FP context saved around a call to the other state and
 * the pointer checks are the compiler's and its library's -- SG, BXNS,
 * BLXNS, VLSTM, VLLDM and TT as a program has them and not as a test of
 * them does (tests/armv7m-diff/tz.c is that).
 *
 * What it says is held to something that is not this emulator: the hash is
 * SipHash-2-4 and its first answer one of its authors' own test vectors;
 * every other number is counted by both halves, or known beforehand.
 */
#include <arm_cmse.h>

#include "tzone.h"

#define SFSR 0xE000EDE4u
#define SFAR 0xE000EDE8u
#define SAU_CTRL 0xE000EDD0u
#define SAU_RNR 0xE000EDD8u
#define SAU_RBAR 0xE000EDDCu
#define SAU_RLAR 0xE000EDE0u
#define AIRCR 0xE000ED0Cu
#define SHCSR 0xE000ED24u
#define NSACR 0xE000ED8Cu
#define NVIC_ITNS0 0xE000E380u

#define NS_ROM (TZONE_ROM + 0x8000u)
#define NS_RAM 0x20004000u
#define NS_RAM_END 0x20008000u

#define GATE __attribute__((cmse_nonsecure_entry))
typedef uint32_t __attribute__((cmse_nonsecure_call)) (*ns_call_t)(uint32_t);

int main(void);
void secure_fault_entry(void);
void irq_s(void);
uint32_t *secure_fault(uint32_t *frame);

static uint32_t g_vtab[32] __attribute__((aligned(128)));
static uint32_t g_faults, g_fault_status, g_irqs;
static float g_factor;
/* 0x00 to 0x0F, as the authors' test vectors have it. */
static const uint32_t k_key[4] = {0x03020100u, 0x07060504u, 0x0B0A0908u,
                                  0x0F0E0D0Cu};

static void put(const char *s)
{
    while (*s != '\0') {
        UART = (uint8_t)*s++;
    }
}

static void put_hex(uint32_t v)
{
    put(" 0x");
    for (int i = 28; i >= 0; i -= 4) {
        UART = (uint8_t)"0123456789abcdef"[(v >> i) & 15u];
    }
}

/* ------------------------------------------------------------------ */
/* The services                                                        */
/* ------------------------------------------------------------------ */

static uint64_t rotl(uint64_t v, unsigned n)
{
    return (v << n) | (v >> (64u - n));
}

static void sip_round(uint64_t v[4])
{
    v[0] += v[1];
    v[1] = rotl(v[1], 13u) ^ v[0];
    v[0] = rotl(v[0], 32u);
    v[2] += v[3];
    v[3] = rotl(v[3], 16u) ^ v[2];
    v[0] += v[3];
    v[3] = rotl(v[3], 21u) ^ v[0];
    v[2] += v[1];
    v[1] = rotl(v[1], 17u) ^ v[2];
    v[2] = rotl(v[2], 32u);
}

static uint64_t siphash(const uint8_t *p, uint32_t n)
{
    const uint64_t k0 = k_key[0] | ((uint64_t)k_key[1] << 32);
    const uint64_t k1 = k_key[2] | ((uint64_t)k_key[3] << 32);
    uint64_t v[4] = {k0 ^ 0x736f6d6570736575u, k1 ^ 0x646f72616e646f6du,
                     k0 ^ 0x6c7967656e657261u, k1 ^ 0x7465646279746573u};
    uint64_t m = 0u;

    for (uint32_t i = 0u; i < n; i++) {
        m |= (uint64_t)p[i] << (8u * (i & 7u));
        if ((i & 7u) == 7u) {
            v[3] ^= m;
            sip_round(v);
            sip_round(v);
            v[0] ^= m;
            m = 0u;
        }
    }
    m |= (uint64_t)n << 56;
    v[3] ^= m;
    sip_round(v);
    sip_round(v);
    v[0] ^= m;
    v[2] ^= 0xFFu;
    for (unsigned i = 0u; i < 4u; i++) {
        sip_round(v);
    }
    return v[0] ^ v[1] ^ v[2] ^ v[3];
}

GATE uint32_t svc_mac(const uint8_t *p, uint32_t n, uint32_t *out)
{
    uint64_t h;

    if (cmse_check_address_range((void *)p, n,
                                 CMSE_NONSECURE | CMSE_MPU_READ) == 0 ||
        cmse_check_address_range(out, 8u,
                                 CMSE_NONSECURE | CMSE_MPU_READWRITE) == 0) {
        return REFUSED;
    }
    h = siphash(p, n);
    out[0] = (uint32_t)h;
    out[1] = (uint32_t)(h >> 32);
    return 0u;
}

GATE uint32_t svc_scale(uint32_t v)
{
    return (uint32_t)((float)v * g_factor);
}

GATE uint32_t svc_each(callback_t f, uint32_t n)
{
    ns_call_t const call = (ns_call_t)cmse_nsfptr_create(f);
    float sum = 0.0f; /* in a register the other state must not see */

    for (uint32_t i = 0u; i < n; i++) {
        sum += (float)call(i);
    }
    return (uint32_t)sum;
}

GATE void svc_pend(uint32_t irq)
{
    if (irq == IRQ_S || irq == IRQ_NS) {
        REG(NVIC_ISPR0) = 1u << irq;
        __asm__ volatile("dsb\n\tisb");
    }
}

GATE uint32_t svc_key_address(void)
{
    return (uint32_t)k_key;
}

GATE uint32_t svc_faults(uint32_t *status)
{
    uint32_t *const out = cmse_check_pointed_object(
        status, CMSE_NONSECURE | CMSE_MPU_READWRITE);

    if (out != 0) {
        *out = g_fault_status;
    }
    return g_faults;
}

GATE void svc_done(const uint32_t *found, uint32_t n)
{
    static const char *const names[] = {
        "wrong",         "scaled",         "called back", "interrupts",
        "held back",     "registers seen", "refused",     "faults"};
    /* The hash, and what a fault or an interrupt should have left alone;
     * the scaled numbers' and the callbacks' sums; an interrupt a round,
     * and one of ours held back; nothing seen in a register; two pointers a
     * round refused, and three faults. */
    static const uint32_t want[] = {
        0u, 3u * (ROUNDS * (ROUNDS - 1u) / 2u),
        ROUNDS * (0u + 1u + 4u + 9u), ROUNDS, ROUNDS, 0u, 2u * ROUNDS,
        3u * ROUNDS};
    uint32_t bad = 0u;

    if (n != sizeof(want) / sizeof(want[0]) ||
        cmse_check_address_range((void *)found, 4u * n,
                                 CMSE_NONSECURE | CMSE_MPU_READ) == 0) {
        n = 0u;
        bad = 1u;
    }
    for (uint32_t i = 0u; i < n; i++) {
        put(names[i]);
        put_hex(found[i]);
        if (found[i] != want[i]) {
            put(" but");
            put_hex(want[i]);
            bad++;
        }
        put("\n");
    }
    /* Each round: a load (AUVIOL and the address), a branch to Secure code
     * that is no gate (INVEP), and one past a gate's SG (INVEP). */
    put("status");
    put_hex(g_fault_status);
    put(" secure interrupts");
    put_hex(g_irqs);
    put("\n");
    bad += g_fault_status != ROUNDS * (0x48u + 1u + 1u) || g_irqs != ROUNDS;
    put(bad == 0u ? "TZONE-OK\n" : "TZONE-FAIL\n");
    for (;;) {
        __asm__ volatile("bkpt #0");
    }
}

/* ------------------------------------------------------------------ */
/* Exceptions                                                          */
/* ------------------------------------------------------------------ */

/*
 * A SecureFault, from the Non-secure thread: its frame is on its stack.
 * A load refused is stepped over, 32 bits long; a branch refused goes back
 * where it was called from, which was the frame's lr.
 */
uint32_t *secure_fault(uint32_t *frame)
{
    const uint32_t why = REG(SFSR);

    g_faults++;
    g_fault_status += why;
    REG(SFSR) = why;
    if ((why & 1u) != 0u) {
        frame[6] = frame[5] & ~1u;
    } else {
        frame[6] += 4u;
    }
    return frame;
}

__asm__(".syntax unified\n"
        ".text\n"
        ".thumb_func\n.global secure_fault_entry\n"
        "secure_fault_entry:\n"
        "    mrs     r0, msp_ns\n"
        "    push    {r3, lr}\n"
        "    bl      secure_fault\n"
        "    pop     {r3, pc}\n");

/* The Secure interrupt, which has work in floating point. */
void irq_s(void)
{
    volatile float f = g_factor;

    f = f * 2.0f;
    g_irqs += (f == 6.0f) ? 1u : 0u;
}

static void region(uint32_t r, uint32_t base, uint32_t end, uint32_t nsc)
{
    REG(SAU_RNR) = r;
    REG(SAU_RBAR) = base;
    REG(SAU_RLAR) = ((end - 1u) & ~31u) | (nsc << 1) | 1u;
}

int main(void)
{
    const uint32_t *const ns = (const uint32_t *)NS_ROM;

    for (uint32_t i = 0u; i < 32u; i++) {
        g_vtab[i] = REG(REG(VTOR) + 4u * i);
    }
    g_vtab[7] = (uint32_t)secure_fault_entry | 1u;
    g_vtab[16u + IRQ_S] = (uint32_t)irq_s | 1u;
    REG(VTOR) = (uint32_t)g_vtab;

    region(0u, NS_ROM, NS_ROM + 0x8000u, 0u);
    region(1u, NS_ROM - 0x1000u, NS_ROM, 1u); /* the gates: s.ld's NSC */
    region(2u, NS_RAM, NS_RAM_END, 0u);
    REG(SAU_CTRL) = 1u;

    /* PRIS: the Non-secure state's priorities are 0x80 and lower, so its
     * PRIMASK holds back a Secure interrupt that is lower than that and
     * no other. NSACR: the FPU is the Non-secure state's to turn on. */
    REG(AIRCR) = 0x05FA0000u | (1u << 14);
    REG(NSACR) = 3u << 10;
    REG(SHCSR) |= 1u << 19;
    REG(NVIC_ITNS0) = 1u << IRQ_NS;
    REG(NVIC_IPR0) = 0xC0u << (8u * IRQ_S);
    REG(NVIC_ISER0) = 1u << IRQ_S;
    __asm__ volatile("dsb\n\tisb");
    g_factor = 3.0f;

    REG(VTOR + NS_ALIAS) = NS_ROM;
    __asm__ volatile("msr msp_ns, %0" : : "r"(NS_RAM_END));
    put("the Non-secure half starts\n");
    ((ns_call_t)cmse_nsfptr_create((callback_t)ns[1]))(0u);
    put("and came back\n");
    return 1;
}
