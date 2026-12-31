/* SPDX-License-Identifier: Apache-2.0 */
/*
 * remap.c - another page of code at an address that was running a moment ago.
 *
 * Two pages of a loop, in S-mode under Sv32. The second goes to the first by a jump
 * and the first goes back by a branch, so that translated code has each linked to
 * the other; then the first is made another physical page, whose loop adds another
 * number, and SFENCE.VMA names its address alone. The next turn has to add the new
 * number, from the first time.
 *
 * What it is for: such an SFENCE.VMA retires that page's blocks and no other, and
 * the way in to a retired one becomes a jump to the dispatcher, written over code
 * that has just run. On a Cortex-M7 with its buffer behind the caches it has to be
 * cleaned and the instruction side told of it, or the old loop runs
 * (scripts/check-icache-sync.sh). No other guest has a link into a page it retires.
 */

#include <stdint.h>

#ifndef RV32_EXT_PMP
#define RV32_EXT_PMP 1
#endif

#define UART_THR (*(volatile uint8_t *)0x10000000u)

#define csr_read(name)                                                         \
    ({                                                                         \
        uint32_t v_;                                                           \
        __asm__ volatile("csrr %0, " name : "=r"(v_));                         \
        v_;                                                                    \
    })
#define csr_write(name, v) __asm__ volatile("csrw " name ", %0" ::"r"(v))

static void puts_(const char *s)
{
    while (*s != '\0') {
        UART_THR = (uint8_t)*s++;
    }
}

static void putx(uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        UART_THR = (uint8_t)"0123456789abcdef"[(v >> i) & 15u];
    }
}

#define PTE_V 0x001u
#define PTE_RWX 0x00Eu
#define PTE_AD 0x0C0u
#define LEAF (PTE_V | PTE_RWX | PTE_AD)

#define VA 0xC0000000u
#define ROUNDS 2000u
#define TURNS 12u /* enough for each to be linked to the other, and to run so */

/* The loop's two halves, a page apart: a0 the sum, a1 the turns left. */
extern const uint32_t k_add3[3], k_add5[3], k_back[2];
__asm__(".option push\n.option norvc\n.option norelax\n.balign 4\n"
        "k_add3: addi a0, a0, 3\n"
        "        bnez a1, . + 4092\n"
        "        ret\n"
        "k_add5: addi a0, a0, 5\n"
        "        bnez a1, . + 4092\n"
        "        ret\n"
        "k_back: addi a1, a1, -1\n"
        "        j    . - 4100\n"
        ".option pop\n");

static uint32_t g_root[1024] __attribute__((aligned(4096)));
static uint32_t g_leaf[1024] __attribute__((aligned(4096)));
static uint32_t g_code[3][1024] __attribute__((aligned(4096)));

static volatile uint32_t g_regs[3];
volatile uint32_t g_cause, g_epc;
static volatile uint32_t g_wrong, g_first, g_got;

static uint32_t page_of(const void *p)
{
    return ((uint32_t)(uintptr_t)p >> 12 << 10) | LEAF;
}

static void smode_body(void)
{
    uint32_t (*const loop)(uint32_t, uint32_t) =
        (uint32_t (*)(uint32_t, uint32_t))(uintptr_t)(VA + 4096u);
    volatile uint32_t *const leaf = g_leaf;

    for (uint32_t r = 0; r < ROUNDS; r++) {
        const uint32_t odd = r & 1u;
        uint32_t got;

        leaf[0] = page_of(g_code[odd]);
        __asm__ volatile("sfence.vma %0, zero" ::"r"(VA) : "memory");
        got = loop(0u, TURNS);
        if (got != TURNS * (odd != 0u ? 5u : 3u)) {
            if (g_wrong++ == 0u) {
                g_first = r;
                g_got = got;
            }
        }
    }
    __asm__ volatile("ecall");
}

int main(void)
{
    puts_("REMAP-START\n");
    for (uint32_t i = 0u; i < 1024u; i++) {
        g_root[i] = (i << 20) | LEAF; /* 4 MiB each, where they are */
    }
    g_root[VA >> 22] = ((uint32_t)(uintptr_t)g_leaf >> 12 << 10) | PTE_V;
    g_leaf[1] = page_of(g_code[2]);
    for (uint32_t i = 0u; i < 3u; i++) {
        g_code[0][i] = k_add3[i];
        g_code[1][i] = k_add5[i];
    }
    g_code[2][0] = k_back[0];
    g_code[2][1] = k_back[1];
    __asm__ volatile("fence.i");

#if RV32_EXT_PMP
    csr_write("pmpaddr0", 0xFFFFFFFFu); /* below M, no entry is no access */
    csr_write("pmpcfg0", 0x0Fu);
#endif
    csr_write("satp", 0x80000000u | ((uint32_t)(uintptr_t)g_root >> 12));
    csr_write("mstatus", (csr_read("mstatus") & ~0x1800u) | 0x0800u);
    csr_write("mepc", (uint32_t)(uintptr_t)smode_body);
    /* Out by mret and back by any trap, at the label: as sv32bench.c. */
    __asm__ volatile(
        "la    t0, g_regs\n"
        "sw    sp, 0(t0)\n"
        "sw    s0, 4(t0)\n"
        "sw    s1, 8(t0)\n"
        "la    t0, 1f\n"
        "csrw  mtvec, t0\n"
        "mret\n"
        ".align 2\n"
        "1:\n"
        "csrr  t1, mcause\n"
        "la    t0, g_cause\n"
        "sw    t1, 0(t0)\n"
        "csrr  t1, mepc\n"
        "la    t0, g_epc\n"
        "sw    t1, 0(t0)\n"
        "la    t0, g_regs\n"
        "lw    sp, 0(t0)\n"
        "lw    s0, 4(t0)\n"
        "lw    s1, 8(t0)\n" ::
            : "ra", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "a0", "a1", "a2",
              "a3", "a4", "a5", "a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7",
              "s8", "s9", "s10", "s11", "memory"); /* S-mode's, all of them */
    csr_write("satp", 0u);

    if (g_cause != 9u) {
        puts_("REMAP-TRAP cause ");
        putx(g_cause);
        puts_(" epc ");
        putx(g_epc);
        puts_("\n");
        return 1;
    }
    if (g_wrong != 0u) {
        puts_("REMAP-FAIL times ");
        putx(g_wrong);
        puts_(" first at ");
        putx(g_first);
        puts_(" sum ");
        putx(g_got);
        puts_("\n");
        return 1;
    }
    puts_("REMAP-OK\n");
    return 0;
}
