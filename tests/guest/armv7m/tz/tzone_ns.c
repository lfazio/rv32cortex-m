/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tzone_ns.c - the Non-secure half (tzone.h): what an application is, and
 * two hundred rounds of everything it can ask of the other half, and of
 * what it cannot have.
 */
#include "tzone.h"

int main(void);
void irq_ns(void);
void irq_ns_entry(void);
uint32_t try_load(uint32_t addr);
void try_branch(uint32_t addr);

static uint32_t g_vtab[32] __attribute__((aligned(128)));
static volatile uint32_t g_irqs;
uint32_t g_seen; /* what the other state left in a register */

/* What ICSR says to us is pending while the Secure interrupt is: the M33
 * its number, which is no secret, and the M55 that it is one of theirs
 * (tests/armv7m-diff/tz.c on both). */
#ifdef __ARM_FEATURE_MVE /* GCC has no macro for ARMv8.1-M itself */
#define THEIRS 1u
#else
#define THEIRS (16u + IRQ_S)
#endif

static uint32_t square(uint32_t n)
{
    return n * n;
}

/*
 * The Non-secure interrupt, taken out of a Secure service: every register
 * it finds is zero, r4 to r11 with them, or the other state's work can be
 * read by raising an interrupt.
 */
__asm__(".syntax unified\n"
        ".text\n"
        ".thumb_func\n.global irq_ns_entry\n"
        "irq_ns_entry:\n"
        "    push    {r4-r11, lr}\n"
        "    orrs    r0, r1\n"
        "    orrs    r0, r2\n"
        "    orrs    r0, r3\n"
        "    orrs    r0, r4\n"
        "    orrs    r0, r5\n"
        "    orrs    r0, r6\n"
        "    orrs    r0, r7\n"
        "    orr     r0, r0, r8\n"
        "    orr     r0, r0, r9\n"
        "    orr     r0, r0, r10\n"
        "    orr     r0, r0, r11\n"
        "    orr     r0, r0, r12\n"
        "    vmov    r1, r2, d0\n" /* and the FP registers */
        "    orrs    r0, r1\n"
        "    orrs    r0, r2\n"
        "    ldr     r1, =g_seen\n"
        "    ldr     r2, [r1]\n"
        "    orrs    r2, r0\n"
        "    str     r2, [r1]\n"
        "    bl      irq_ns\n"
        "    pop     {r4-r11, pc}\n"
        /* A load of four bytes, which the fault handler steps over. */
        ".thumb_func\n.global try_load\n"
        "try_load:\n"
        "    mov     r1, r0\n"
        "    movs    r0, #0\n"
        "    ldr.w   r0, [r1]\n"
        "    bx      lr\n"
        ".thumb_func\n.global try_branch\n"
        "try_branch:\n"
        "    bx      r0\n"
        ".ltorg\n");

void irq_ns(void)
{
    g_irqs++;
}

int main(void)
{
    static uint8_t message[15];
    uint32_t mac[2], status = 0u;
    uint32_t wrong = 0u, scaled = 0u, called = 0u, refused = 0u;
    uint32_t own = 0u, theirs = 0u, faults;
    const uint32_t key = svc_key_address();

    for (uint32_t i = 0u; i < 32u; i++) {
        g_vtab[i] = REG(REG(VTOR) + 4u * i);
    }
    g_vtab[16u + IRQ_NS] = (uint32_t)irq_ns_entry | 1u;
    REG(VTOR) = (uint32_t)g_vtab;
    REG(NVIC_ISER0) = 1u << IRQ_NS;
    __asm__ volatile("dsb\n\tisb");
    for (uint32_t i = 0u; i < sizeof(message); i++) {
        message[i] = (uint8_t)i;
    }

    for (uint32_t i = 0u; i < ROUNDS; i++) {
        float held = (float)i + 0.5f;

        /* The authors' vector: 0xa129ca6149be45e5. */
        mac[0] = mac[1] = 0u;
        wrong += svc_mac(message, sizeof(message), mac) != 0u ||
                 mac[0] != 0x49BE45E5u || mac[1] != 0xA129CA61u;
        scaled += svc_scale(i);
        called += svc_each(square, 4u);

        /* A pointer of the other state's to read from, and to write to. */
        refused += svc_mac((const uint8_t *)key, 16u, mac) == REFUSED;
        refused += svc_mac(message, 1u, (uint32_t *)key) == REFUSED;

        /* Our interrupt, out of the service that raises it. */
        svc_pend(IRQ_NS);
        own += g_irqs == i + 1u;

        /* Theirs, held back until it can only be taken here. */
        __asm__ volatile("cpsid i");
        svc_pend(IRQ_S);
        theirs += (REG(ICSR) >> 12 & 0x1FFu) == THEIRS;
        __asm__ volatile("vmov s16, %0" : : "r"(i) : "s16");
        __asm__ volatile("cpsie i\n\tisb");
        {
            uint32_t s16;

            __asm__ volatile("vmov %0, s16" : "=r"(s16));
            wrong += s16 != i || held != (float)i + 0.5f;
        }

        /* And what is refused: a load, a branch to no gate, and one past
         * the SG of one. */
        wrong += try_load(key) != 0u;
        try_branch(key | 1u);
        try_branch(((uint32_t)svc_key_address | 1u) + 4u);
    }

    faults = svc_faults(&status);
    {
        const uint32_t found[8] = {wrong,  scaled,  called, own,
                                   theirs, g_seen, refused, faults};

        svc_done(found, 8u);
    }
}
