/* SPDX-License-Identifier: Apache-2.0 */
/*
 * etrace-data.c - E-Trace's data trace from the guest's side
 * (docs/trace.md, stage 3).
 *
 * Every kind of access the encoder reports -- loads and stores of each
 * size, aligned and not, of integers and floats; LR, SC that stores and SC
 * that does not; each AMO, and compare-and-swap both ways, of a word and of
 * a doubleword; CSRs read, written, set and cleared, and read-only ones;
 * vector loads and stores of every shape, one that faults at its third
 * element; cbo.zero; accesses through a page table whose addresses are not
 * the memory's; a trap's and an interrupt's handler -- under each of the
 * options trTeDataControl has, then started and stopped by itself, by the
 * register and by Sdtrig's trace actions. Each session's trace is printed
 * between DTRACE and DTRACE-END.
 *
 * tests/trace/etrace_data_check.py decodes it and holds each access to
 * Spike running this same image, instruction by instruction. So nothing
 * traced may depend on the encoder being there: where nothing answers at
 * its address, the registers are words of this guest's memory, and the
 * triggers are written 0.
 */

#include <stdint.h>

#define UART (*(volatile uint8_t *)0x10000000u)
#define TE_BASE 0x0D000000u
#define RAM_BASE 0x0D010000u
#define MSIP_ADDR 0x02000000u
#define NOWHERE 0x8F0C0000u /* nothing answers: an access fault */

#define TE_ACTIVE 1u
#define TE_ENABLE 2u
#define TE_INST_TRACING 4u
#define TE_TRIG_ENABLE (1u << 11)
#define TE_ON (TE_ACTIVE | TE_ENABLE)
#define TD_TRACING 2u
#define TD_TRIG_ENABLE 4u
#define TD_OVERFLOW 8u
#define TD_NO_VALUE (1u << 16)
#define TD_NO_ADDR (1u << 17)
#define TD_DIFF (2u << 18)
#define RAM_ACTIVE 1u
#define RAM_ENABLE 2u
#define RAM_STOP_ON_WRAP (1u << 8)

#ifndef DTRACE_WORDS
#define DTRACE_WORDS 4096
#endif

static uint32_t g_buf[DTRACE_WORDS];
volatile uint32_t g_traps;
volatile uint32_t g_irqs;

/* What stands for the registers where there are none. */
static volatile uint32_t g_no_te[16] __attribute__((aligned(64)));
static volatile uint32_t g_no_ram[16] __attribute__((aligned(64)));
static volatile uint32_t *g_te;
static volatile uint32_t *g_ram;
static uint32_t g_trig_mask;

static void pc_(char c)
{
    UART = (uint8_t)c;
}

static void ps_(const char *s)
{
    while (*s != '\0') {
        pc_(*s++);
    }
}

static void phex(uint32_t v, int digits)
{
    for (int i = 4 * (digits - 1); i >= 0; i -= 4) {
        pc_("0123456789abcdef"[(v >> i) & 0xFu]);
    }
}

/* Every exception here is of a 4-byte instruction, and returned past; the
 * software interrupt is acknowledged and its enable cleared. */
__attribute__((naked, aligned(4))) void dtrace_trap(void)
{
    __asm__ volatile("addi sp, sp, -16\n\t"
                     "sw   t0, 0(sp)\n\t"
                     "sw   t1, 4(sp)\n\t"
                     "csrr t0, mcause\n\t"
                     "bltz t0, 1f\n\t"
                     "csrr t0, mepc\n\t"
                     "addi t0, t0, 4\n\t"
                     "csrw mepc, t0\n\t"
                     "la   t0, g_traps\n\t"
                     "j    2f\n"
                     "1:\n\t"
                     "li   t0, 0x02000000\n\t"
                     "sw   zero, 0(t0)\n\t"
                     "li   t0, 0x8\n\t"
                     "csrc mie, t0\n\t"
                     "la   t0, g_irqs\n"
                     "2:\n\t"
                     "lw   t1, 0(t0)\n\t"
                     "addi t1, t1, 1\n\t"
                     "sw   t1, 0(t0)\n\t"
                     "lw   t1, 4(sp)\n\t"
                     "lw   t0, 0(sp)\n\t"
                     "addi sp, sp, 16\n\t"
                     "mret\n\t");
}

/* ------------------------------------------------------------------ */
/* The accesses                                                        */
/* ------------------------------------------------------------------ */

static uint32_t g_words[64] __attribute__((aligned(64)));
static uint32_t g_out[64] __attribute__((aligned(64)));
#if RV32_EXT_ZVE32X
static uint32_t g_index[16] __attribute__((aligned(64)));
#endif
static uint8_t g_block[128] __attribute__((aligned(64)));

static void fill(void)
{
    uint32_t v = 0x12345678u;

    for (int i = 0; i < 64; i++) {
        v = v * 1664525u + 1013904223u;
        /* values of every length: a byte, a halfword, a negative, a word */
        g_words[i] = ((i & 3) == 0)   ? v >> 25
                     : ((i & 3) == 1) ? (uint32_t)((int32_t)v >> 20)
                     : ((i & 3) == 2) ? 0u - (v >> 28)
                                      : v;
        g_out[i] = 0u;
    }
}

/* Each size, by hand: signed and not, compressed, and off its alignment
 * where this core allows it. */
static void scalar_ops(void)
{
    __asm__ volatile("lb   t0, 5(%0)\n\t"
                     "sb   t0, 1(%1)\n\t"
                     "lbu  t0, 6(%0)\n\t"
                     "sb   t0, 2(%1)\n\t"
                     "lh   t0, 10(%0)\n\t"
                     "sh   t0, 6(%1)\n\t"
                     "lhu  t0, 14(%0)\n\t"
                     "sh   t0, 8(%1)\n\t"
                     "lw   t0, 28(%0)\n\t"
                     "sw   t0, 12(%1)\n\t"
                     "lw   zero, 32(%0)\n\t"
                     "sw   zero, 16(%1)\n\t"
#if RV32_MISALIGNED
                     "lh   t0, 7(%0)\n\t"
                     "lw   t0, 13(%0)\n\t"
                     "sw   t0, 21(%1)\n\t"
                     "lw   t0, 17(%0)\n\t"
                     "sh   t0, 27(%1)\n\t"
                     "lw   t0, 20(%0)\n\t"
                     "sw   t0, 30(%1)\n\t"
#endif
                     :
                     : "r"(g_words), "r"(g_out)
                     : "t0", "memory");
}

/* A compiler's: arrays of each size, a list, a table of functions. */
struct node {
    struct node *next;
    int16_t key;
    uint8_t tag;
    int32_t sum;
};

static struct node g_nodes[8];

__attribute__((noinline)) static int32_t list_sum(struct node *n)
{
    int32_t s = 0;

    for (; n != 0; n = n->next) {
        s += n->key;
        n->sum = s;
        n->tag = (uint8_t)(n->tag + 1u);
    }
    return s;
}

__attribute__((noinline)) static uint32_t compiled_ops(void)
{
    const int16_t *const h = (const int16_t *)g_words;
    const uint8_t *const b = (const uint8_t *)g_words;
    uint32_t acc = 0u;

    for (int i = 0; i < 8; i++) {
        g_nodes[i].next = (i < 7) ? &g_nodes[i + 1] : 0;
        g_nodes[i].key = h[3 * i];
        g_nodes[i].tag = b[5 * i];
    }
    acc += (uint32_t)list_sum(g_nodes);
    for (int i = 0; i < 12; i++) {
        ((uint8_t *)g_out)[i + 40] = (uint8_t)(b[i] ^ b[63 - i]);
        ((uint16_t *)g_out)[i + 40] = (uint16_t)(h[i] - h[31 - i]);
        g_out[i + 40] = g_words[i] + g_words[2 * i + 1];
    }
    return acc;
}

#if RV32_EXT_F
static volatile float g_f[4] = {1.5f, -2.25f, 1.0e10f, 0.0f};
static volatile double g_d[4] = {1.5, -3.0e100, 2.0, 0.0};

__attribute__((noinline)) static void float_ops(void)
{
    for (int i = 0; i < 3; i++) {
        g_f[i + 1] = g_f[i] * 1.25f;
#if RV32_EXT_D
        g_d[i + 1] = g_d[i] + g_d[3 - i];
#else
        (void)g_d;
#endif
    }
}
#endif

static void amo_ops(void)
{
    static uint32_t w[4] __attribute__((aligned(16)));

    w[0] = 0x80000010u;
    w[1] = 5u;
    w[2] = 0xFFFFFFF0u;
    w[3] = 0x7Fu;
    __asm__ volatile("li   t0, 3\n\t"
                     "li   t1, -7\n\t"
                     "amoadd.w  t2, t0, (%0)\n\t"
                     "amoswap.w t2, t1, (%0)\n\t"
                     "amoxor.w  t2, t0, (%0)\n\t"
                     "amoand.w  t2, t0, (%0)\n\t"
                     "amoor.w   t2, t1, (%0)\n\t"
                     "amomin.w  t2, t1, (%1)\n\t"
                     "amomax.w  t2, t0, (%1)\n\t"
                     "amominu.w t2, t0, (%1)\n\t"
                     "amomaxu.w t2, t1, (%1)\n\t"
                     "amoadd.w  zero, t0, (%1)\n\t"
                     "lr.w      t2, (%0)\n\t"
                     "addi      t2, t2, 1\n\t"
                     "sc.w      t2, t2, (%0)\n\t"
                     "sc.w      t2, t2, (%0)\n\t" /* no reservation */
                     "lw        t2, 0(%0)\n\t"
                     "amocas.w  t2, t1, (%0)\n\t" /* the same: stored */
                     "li        t2, 12\n\t"
                     "amocas.w  t2, t0, (%0)\n\t" /* not */
                     "lw        a2, 8(%0)\n\t"
                     "lw        a3, 12(%0)\n\t"
                     "li        a4, -2\n\t"
                     "li        a5, 1\n\t"
                     "addi      t2, %0, 8\n\t"
                     "amocas.d  a2, a4, (t2)\n\t"
                     "amocas.d  a2, a4, (t2)\n\t"
                     :
                     : "r"(&w[0]), "r"(&w[1])
                     : "t0", "t1", "t2", "a2", "a3", "a4", "a5", "memory");
}

static void csr_ops(void)
{
    __asm__ volatile("li     t0, 0x1234\n\t"
                     "csrw   mscratch, t0\n\t"     /* not read */
                     "csrrw  t1, mscratch, t0\n\t"
                     "li     t0, 0x81\n\t"
                     "csrrs  t1, mscratch, t0\n\t"
                     "csrrc  t1, mscratch, t0\n\t"
                     "csrs   mscratch, t0\n\t"
                     "csrr   t1, mscratch\n\t"
                     "csrrwi t1, mscratch, 21\n\t"
                     "csrrsi t1, mscratch, 10\n\t"
                     "csrrci t1, mscratch, 3\n\t"
                     "csrr   t1, mhartid\n\t"      /* read-only: no operand */
                     "csrr   t1, mhartid\n\t"
                     "csrr   t1, mtvec\n\t"
                     :
                     :
                     : "t0", "t1", "memory");
#if RV32_EXT_F
    __asm__ volatile("csrrwi t1, frm, 2\n\t"
                     "csrrw  t1, fcsr, zero\n\t" : : : "t1");
#endif
}

static void cbo_ops(void)
{
    __asm__ volatile("sw t0, 60(%0)\n\t"
                     "cbo.zero (%0)\n\t"
                     "lw t0, 60(%0)" : : "r"(g_block) : "t0", "memory");
}

/* A load and a store that fault, an ecall, and an interrupt raised by a
 * store: taken at the CSR read behind it, by Spike too. */
static void trap_ops(void)
{
    register uint32_t a7 __asm__("a7") = 0x7777u; /* no semihosting call */

    /* and about the ecall, whose packet is a synchronisation, a value of
     * each size that an XOR would make nothing of. */
    static const uint32_t value[2] = {0x5A5A5A5Au, 0x3C3C3C3Cu};

    __asm__ volatile(".option push\n\t.option norvc\n\t"
                     "lw   t0, 0(%0)\n\t"
                     "sw   t0, 4(%0)\n\t"
                     "lbu  t0, 0(%2)\n\t"
                     "lhu  t0, 0(%2)\n\t"
                     "lw   t0, 0(%2)\n\t"
                     "ecall\n\t"
                     "lbu  t0, 0(%2)\n\t"
                     "lhu  t0, 0(%2)\n\t"
                     "lw   t0, 0(%2)\n\t"
                     ".option pop"
                     :
                     : "r"(NOWHERE), "r"(a7), "r"(value)
                     : "t0", "memory");
    __asm__ volatile("li   t0, 8\n\t"
                     "csrs mie, t0\n\t"
                     "csrs mstatus, t0\n\t"
                     "li   t0, 1\n\t"
                     "sw   t0, 0(%0)\n\t"
                     "csrr zero, mscratch\n\t"
                     "csrci mstatus, 8\n\t"
                     :
                     : "r"(MSIP_ADDR)
                     : "t0", "memory");
}

/*
 * Through a page table, M-mode borrowing S's view (MPRV): the buffers at
 * 0xC0000000 and up, where a physical address reported for the virtual one
 * shows. Twice, so the second finds the translation cached.
 */
#if RV32_EXT_PMP
static uint32_t g_root[1024] __attribute__((aligned(4096)));

static void paged_ops(void)
{
    const uint32_t ram = (uint32_t)g_words & 0xFFC00000u;
    const uint32_t off = (uint32_t)g_words - ram;

    g_root[0xC0000000u >> 22] = ((ram >> 12) << 10) | 0xCFu; /* D A X W R V */
    g_root[ram >> 22] = ((ram >> 12) << 10) | 0xCFu;
    __asm__ volatile("li    t0, -1\n\t"
                     "csrw  pmpaddr0, t0\n\t"
                     "li    t0, 0x0F\n\t"
                     "csrw  pmpcfg0, t0\n\t"
                     "csrw  satp, %0\n\t"
                     "sfence.vma\n\t"
                     "li    t1, 0x21800\n\t"
                     "csrc  mstatus, t1\n\t"
                     "li    t1, 0x20800\n\t"   /* MPRV, MPP = S */
                     "csrs  mstatus, t1\n\t"
                     "li    t2, 2\n"
                     "1:\n\t"
                     "lw    t0, 12(%1)\n\t"
                     "sw    t0, 20(%1)\n\t"
                     "lbu   t0, 9(%1)\n\t"
                     "sh    t0, 30(%1)\n\t"
                     "amoadd.w t0, t2, (%1)\n\t"
                     "addi  t2, t2, -1\n\t"
                     "bnez  t2, 1b\n\t"
                     "csrc  mstatus, t1\n\t"
                     "csrw  satp, zero\n\t"
                     "csrw  pmpcfg0, zero\n\t"
                     "sfence.vma\n\t"
                     :
                     : "r"(0x80000000u | ((uint32_t)g_root >> 12)), "r"(0xC0000000u + off)
                     : "t0", "t1", "t2", "memory");
}
#endif

#if RV32_EXT_ZVE32X
static void vector_ops(void)
{
    uint32_t vl;

    for (uint32_t i = 0; i < 16; i++) {
        g_index[i] = (i * 28u) & 63u;
    }
    __asm__ volatile("vsetivli %0, 7, e8, m1, ta, ma\n\t"
                     "vle8.v   v8, (%1)\n\t"
                     "vse8.v   v8, (%2)\n\t"
                     "vsetivli %0, 9, e16, m2, ta, ma\n\t"
                     "vle16.v  v8, (%1)\n\t"
                     "li       t0, 6\n\t"
                     "vsse16.v v8, (%2), t0\n\t"
                     "vsetivli %0, 8, e32, m2, ta, ma\n\t"
                     "li       t0, -4\n\t"
                     "addi     t1, %1, 64\n\t"
                     "vlse32.v v8, (t1), t0\n\t"
                     "vle32.v  v12, (%3)\n\t"
                     "vsuxei32.v v8, (%2), v12\n\t"
                     "vmsgtu.vx v0, v12, t0\n\t"
                     "vle32.v  v16, (%1)\n\t"
                     "li       t0, 30\n\t"
                     "vmsltu.vx v0, v12, t0\n\t"
                     "vse32.v  v16, (%2), v0.t\n\t" /* some of them */
                     "vlseg2e32.v v20, (%1)\n\t"
                     "vsetivli %0, 4, e16, m1, ta, ma\n\t"
                     "vsseg3e16.v v20, (%2)\n\t"
                     "vsetvli  zero, zero, e16, m1, ta, ma\n\t"
                     "vle8ff.v v9, (%1)\n\t"
                     "vsetivli %0, 0, e32, m1, ta, ma\n\t"
                     "vle32.v  v9, (%1)\n\t" /* none */
                     "vsetivli %0, 1, e32, m1, ta, ma\n\t"
                     "vle32.v  v9, (%1)\n\t" /* one, and still an MMA */
                     "vl1re32.v v10, (%1)\n\t"
                     "vs1r.v   v10, (%2)\n\t"
                     : "=&r"(vl)
                     : "r"(g_words), "r"(g_out), "r"(g_index)
                     : "t0", "t1", "memory");
    /* Two loads that are made, then one that faults: element 2 at NOWHERE. */
    g_index[0] = 4u;
    g_index[1] = 8u;
    g_index[2] = NOWHERE - (uint32_t)g_words;
    __asm__ volatile("vsetivli %0, 4, e32, m1, ta, ma\n\t"
                     "vle32.v  v12, (%2)\n\t"
                     "vluxei32.v v8, (%1), v12\n\t"
                     "csrw     vstart, zero\n\t"
                     : "=&r"(vl)
                     : "r"(g_words), "r"(g_index)
                     : "memory");
}
#endif

__attribute__((noinline)) static void all_ops(void)
{
    fill();
    scalar_ops();
    (void)compiled_ops();
#if RV32_EXT_F
    float_ops();
#endif
    amo_ops();
    csr_ops();
    cbo_ops();
    trap_ops();
#if RV32_EXT_PMP
    paged_ops();
#endif
#if RV32_EXT_ZVE32X
    vector_ops();
#endif
}

/* ------------------------------------------------------------------ */
/* The sessions                                                        */
/* ------------------------------------------------------------------ */

static void sink_on(void)
{
    g_ram[0x000 / 4] = RAM_ACTIVE;
    g_ram[0x010 / 4] = (uint32_t)&g_buf[0];
    g_ram[0x018 / 4] = (uint32_t)&g_buf[DTRACE_WORDS - 1];
    g_ram[0x020 / 4] = (uint32_t)&g_buf[0];
    g_ram[0x000 / 4] = RAM_ACTIVE | RAM_ENABLE;
}

/* `first` and `last` of the instructions traced, where a trigger says: 0
 * where it is the register that does, NEVER for none. */
#define NEVER ((const char *)1)

static void sink_print(const char *name, const char *first, const char *last)
{
    g_ram[0x000 / 4] = RAM_ACTIVE; /* flushed */

    const uint32_t wp = g_ram[0x020 / 4];
    const uint32_t n = (wp & ~3u) - (uint32_t)&g_buf[0];
    const uint8_t *const p = (const uint8_t *)&g_buf[0];

    ps_("DTRACE ");
    ps_(name);
    ps_(" wrap=");
    pc_((char)('0' + (wp & 1u)));
    ps_(" first=");
    phex((uint32_t)first, 8);
    ps_(" last=");
    phex((uint32_t)last, 8);
    pc_('\n');
    for (uint32_t i = 0; i < n; i++) {
        phex(p[i], 2);
        if ((i % 32u) == 31u || i + 1u == n) {
            pc_('\n');
        }
    }
    ps_("DTRACE-END\n");
}

/* Both traces, from one write to one write. */
static void both(const char *name, uint32_t options)
{
    sink_on();
    g_te[0] = TE_ACTIVE;
    g_te[4] = options | TD_TRACING;
    g_te[0] = TE_ON | TE_INST_TRACING;
    all_ops();
    g_te[0] = TE_ACTIVE;
    sink_print(name, 0, 0);
}

/* Data trace alone. */
static void alone(void)
{
    sink_on();
    g_te[4] = TD_DIFF;
    g_te[0] = TE_ON;
    g_te[4] = TD_DIFF | TD_TRACING;
    scalar_ops();
    amo_ops();
    trap_ops();
    g_te[4] = TD_DIFF;
    g_te[0] = TE_ACTIVE;
    sink_print("alone", 0, 0);
}

/* In the middle of an instruction trace, and its options changed: from a
 * loop, which under the JIT is where translated code makes the write. */
__attribute__((noinline)) static uint32_t te_data_in_loop(uint32_t last, uint32_t others)
{
    uint32_t acc = 0u;

    for (int i = 0; i < 64; i++) {
        g_te[4] = (i == 63) ? last : others;
        acc += g_words[i];
    }
    return acc;
}

/* The write itself where a jump through a register arrives: the
 * instruction trace owes the target before the data trace's packet. */
__attribute__((noinline)) static void te_data_set(uint32_t v)
{
    g_te[4] = v;
}

static void (*volatile g_set)(uint32_t) = te_data_set;

__attribute__((noinline)) static void te_data_by_call(uint32_t last, uint32_t others)
{
    for (int i = 0; i < 64; i++) {
        g_set((i == 63) ? last : others);
    }
}

static void middle(void)
{
    sink_on();
    g_te[4] = TD_DIFF;
    g_te[0] = TE_ON | TE_INST_TRACING;
    te_data_in_loop(TD_DIFF | TD_TRACING, TD_DIFF);
    scalar_ops();
    g_te[4] = TD_DIFF | TD_TRACING | TD_NO_VALUE;
    scalar_ops();
    te_data_in_loop(TD_DIFF, TD_DIFF | TD_TRACING);
    scalar_ops();
    te_data_by_call(TD_DIFF | TD_TRACING, TD_DIFF);
    scalar_ops();
    te_data_by_call(TD_DIFF, TD_DIFF | TD_TRACING);

    /* A store that failed, first of its size after a synchronisation: it
     * has no value, so the load behind it has none to be against, though
     * the last one, before the synchronisation, was its own. */
    static uint32_t value = 0x5A5A5A5Au;

    __asm__ volatile("sw   %1, 0(%0)\n\t"
                     "lw   t0, 0(%3)\n\t"
                     "sw   %2, 0(%0)\n\t"
                     "sw   %1, 0(%0)\n\t"
                     "sc.w t0, t0, (%3)\n\t"
                     "lw   t0, 0(%3)"
                     :
                     : "r"(&g_te[4]), "r"(TD_DIFF | TD_TRACING), "r"(TD_DIFF), "r"(&value)
                     : "t0", "memory");
    g_te[0] = TE_ACTIVE;
    sink_print("middle", 0, 0);
}

#if RV32_EXT_SDTRIG
/* ------------------------------------------------------------------ */
/* Sdtrig's trace actions                                              */
/* ------------------------------------------------------------------ */

#define MC_EXEC 0x20000044u
#define MC_STORE 0x20000042u
#define MC_LOAD 0x20000041u
#define ACT_ON (2u << 12)
#define ACT_OFF (3u << 12)

static void trig_set(uint32_t slot, uint32_t tdata1, uint32_t addr)
{
    __asm__ volatile("csrw tselect, %0\n\t"
                     "csrw tdata1, zero\n\t"
                     "csrw tdata2, %2\n\t"
                     "csrw tdata1, %1"
                     :
                     : "r"(slot), "r"(tdata1 & g_trig_mask), "r"(addr & g_trig_mask)
                     : "memory");
}

extern char dt_load[], dt_store[], dt_next[], dt_last[], dt_fault[];
void dt_scalar(uint32_t *p, uint32_t nowhere);
extern char dv_load[], dv_store[], dv_next[], dv_load2[], dv_last[];
void dt_vector(uint32_t *p, uint32_t *q);

__asm__(".text\n\t.option push\n\t.option norvc\n\t"
        ".globl dt_scalar\n\t.align 2\n"
        "dt_scalar:\n\t"
        "lw   t0, 4(a0)\n\t"
        ".globl dt_load\n"
        "dt_load:\n\t"
        "lw   t0, 8(a0)\n\t"
        "addi t0, t0, 1\n\t"
        ".globl dt_store\n"
        "dt_store:\n\t"
        "sw   t0, 16(a0)\n\t"
        ".globl dt_next\n"
        "dt_next:\n\t"
        "sw   t0, 20(a0)\n\t"
        "lbu  t0, 20(a0)\n\t"
        ".globl dt_last\n"
        "dt_last:\n\t"
        "sh   t0, 24(a0)\n\t"
        ".globl dt_fault\n"
        "dt_fault:\n\t"
        "lw   t0, 0(a1)\n\t" /* faults */
        "sw   t0, 28(a0)\n\t"
        "ret\n\t"
        ".option pop\n");

#if RV32_EXT_ZVE32X
__asm__(".text\n\t.option push\n\t.option norvc\n\t"
        ".globl dt_vector\n\t.align 2\n"
        "dt_vector:\n\t"
        "vsetivli t0, 4, e32, m1, ta, ma\n\t"
        ".globl dv_load\n"
        "dv_load:\n\t"
        "vle32.v v8, (a0)\n\t"
        ".globl dv_store\n"
        "dv_store:\n\t"
        "sw   t0, 0(a1)\n\t"
        ".globl dv_next\n"
        "dv_next:\n\t"
        "vse32.v v8, (a1)\n\t"
        "lw   t0, 4(a1)\n\t"
        ".globl dv_load2\n"
        "dv_load2:\n\t"
        "vle32.v v9, (a1)\n\t"
        ".globl dv_last\n"
        "dv_last:\n\t"
        "lw   t0, 8(a1)\n\t"
        "sw   t0, 12(a1)\n\t"
        "ret\n\t"
        ".option pop\n");
#endif

/*
 * `on` and `off`: each a trigger's tdata1 without its action, and where.
 * `te` and `td`: what the two control registers hold while the code runs.
 */
static void triggered(const char *name, uint32_t te, uint32_t td, uint32_t on,
                      const void *on_at, uint32_t off, const void *off_at,
                      int vector, const char *first, const char *last)
{
    sink_on();
    g_te[0] = TE_ACTIVE;
    g_te[4] = td | TD_DIFF;
    g_te[0] = te;
    trig_set(0u, on | ACT_ON, (uint32_t)on_at);
    trig_set(1u, off | ACT_OFF, (uint32_t)off_at);
#if RV32_EXT_ZVE32X
    if (vector) {
        dt_vector(g_words, g_out);
    } else
#endif
    {
        (void)vector;
        dt_scalar(g_words, NOWHERE);
    }
    trig_set(1u, 0u, 0u);
    trig_set(0u, 0u, 0u);
    g_te[0] = TE_ACTIVE;
    sink_print(name, first, last);
}

static void trigger_sessions(void)
{
    const uint32_t te = TE_ON | TE_TRIG_ENABLE;
    const uint32_t both_on = te | TE_INST_TRACING;
    const uint32_t td = TD_TRIG_ENABLE;

    /* Data trace alone, from a load by its address up to a store by its:
     * each of the two in the trace. */
    triggered("t-load-store", TE_ON, td, MC_LOAD, &g_words[2], MC_STORE, &g_words[4], 0,
              dt_load, dt_store);
    /* Both traces, by an instruction's address. */
    triggered("t-exec", te, td, MC_EXEC, dt_store, MC_EXEC, dt_last, 0, dt_store, dt_last);
    /* The two actions on one instruction: that one alone. */
    triggered("t-one", te, td, MC_EXEC, dt_next, MC_EXEC, dt_next, 0, dt_next, dt_next);
    /* On by the register, off by a trigger, for the data trace alone. */
    triggered("t-off", TE_ON | TE_INST_TRACING, td | TD_TRACING, 0u, 0, MC_EXEC, dt_next, 0, 0,
              dt_next);
    /* The instruction trace's enable alone: the data trace stays. */
    triggered("t-inst", te, TD_TRACING, MC_EXEC, dt_store, MC_EXEC, dt_next, 0, 0, 0);
    /* A stop held, then an on at the next: neither ends. */
    triggered("t-again", both_on, td | TD_TRACING, MC_EXEC, dt_next, MC_EXEC, dt_store, 0, 0,
              0);
    /* The stop is of a load that faults: it did not retire. */
    triggered("t-fault", TE_ON, td | TD_TRACING, 0u, 0, MC_EXEC, dt_fault, 0, 0, 0);
#if RV32_EXT_ZVE32X
    /* From one that makes several accesses: from the next (RHTI 2.4.1). */
    triggered("v-mma-on", te, td, MC_EXEC, dv_load, MC_EXEC, dv_load2, 1, dv_store, dv_load2);
    triggered("v-mma-one", te, td, MC_EXEC, dv_next, MC_EXEC, dv_next, 1, NEVER, NEVER);
    triggered("v-data", TE_ON, td, MC_EXEC, dv_store, MC_EXEC, dv_next, 1, dv_store, dv_next);
#endif
}
#endif /* RV32_EXT_SDTRIG */

/*
 * The registers' own rules, and a sink that fills: what trTeDataControl
 * reads after each write, and a trace whose first support packet says that
 * data trace was lost before it. Not run where there is no encoder.
 */
#define N_REGS 17u

/* Room for 64 bytes, and then lost. */
static void sink_small(void)
{
    sink_on();
    g_ram[0x000 / 4] = RAM_ACTIVE;
    g_ram[0x018 / 4] = (uint32_t)&g_buf[15];
    g_ram[0x000 / 4] = RAM_ACTIVE | RAM_ENABLE | RAM_STOP_ON_WRAP;
}

static void registers(void)
{
    static const uint32_t value = 0x1234u;
    uint32_t r[N_REGS];
    uint32_t n = 0u;
    uint32_t left = 0u;

    /* A trace's last bytes are in memory once the encoder is off, whatever
     * is over a word of them: of four that differ by nine bytes, what the
     * sink's own end still adds. */
    for (uint32_t k = 0u; k < 4u; k++) {
        sink_on();
        g_te[4] = TD_TRACING;
        g_te[0] = TE_ON;
        for (uint32_t i = 0u; i < k; i++) {
            __asm__ volatile("lw t0, 0(%0)" : : "r"(&value) : "t0", "memory");
        }
        g_te[0] = TE_ACTIVE;

        const uint32_t wp = g_ram[0x020 / 4];

        g_ram[0x000 / 4] = RAM_ACTIVE;
        left |= wp ^ g_ram[0x020 / 4];
    }
    r[n++] = left;

    g_te[4] = 0xFFFFFFFFu;
    r[n++] = g_te[4];
    g_te[4] = TD_NO_ADDR | (1u << 18);
    r[n++] = g_te[4];
    g_te[4] = 0u;
    r[n++] = g_te[4];
    g_te[7] = 0xFFFFFFFFu; /* trTeDataFilters */
    r[n++] = g_te[7];

    /* The two flags of a trace lost: a reset of the encoder clears both,
     * though its stop loses a packet too. */
    sink_small();
    g_te[4] = TD_TRACING;
    g_te[0] = TE_ON | TE_INST_TRACING;
    te_data_by_call(TD_TRACING, TD_TRACING);
    r[n++] = g_te[0];
    r[n++] = g_te[4];
    g_te[0] = 0u;
    r[n++] = g_te[0];
    r[n++] = g_te[4];

    /* Lost by the data trace alone, the instruction trace's stays clear;
     * and it is kept by a write of 0 to it and by trTeEnable set where it
     * is set, and cleared by a write of 1. */
    sink_small();
    g_te[0] = TE_ON;
    scalar_ops();
    r[n++] = g_te[4];
    r[n++] = g_te[0];
    g_te[4] = 0u;
    g_te[0] = TE_ON;
    r[n++] = g_te[4];
    g_te[4] = TD_OVERFLOW;
    r[n++] = g_te[4];

    /* The instruction trace's: kept by its being started again and by the
     * encoder disabled, cleared as that is enabled. */
    g_te[0] = TE_ON | TE_INST_TRACING;
    scalar_ops();
    g_te[0] = TE_ON;
    sink_on();
    g_te[0] = TE_ON | TE_INST_TRACING;
    r[n++] = g_te[0];
    g_te[0] = TE_ACTIVE;
    r[n++] = g_te[0];
    g_te[0] = TE_ON;
    r[n++] = g_te[0];

    /* Data lost, and a trace after it whose first packet says so. */
    sink_small();
    g_te[4] = TD_TRACING;
    scalar_ops();
    g_te[0] = TE_ACTIVE;
    sink_on();
    g_te[0] = TE_ON;
    __asm__ volatile("lw t0, 0(%0)" : : "r"(g_words) : "t0", "memory");
    r[n++] = g_te[4];
    g_te[0] = TE_ACTIVE;

    ps_("DTRACE-REGS");
    for (uint32_t i = 0u; i < n; i++) {
        pc_(' ');
        phex(r[i], 8);
    }
    pc_('\n');
    sink_print("loss", 0, 0);
}

int main(void)
{
    __asm__ volatile("csrw mtvec, %0" : : "r"((uint32_t)&dtrace_trap));
    /* FS and VS on, each where it has a unit: read back in the CSRs' values,
     * and with none it is the hart's choice whether it can be set. */
    __asm__ volatile("csrs mstatus, %0"
                     : : "r"((RV32_EXT_F ? 0x2000u : 0u) | (RV32_EXT_ZVE32X ? 0x200u : 0u)));

    /* Is there an encoder? The load that says so faults where there is
     * none, and the count of the faults is put back for what follows. */
    volatile uint32_t impl = 0u;

    __asm__ volatile(".option push\n\t.option norvc\n\t"
                     "mv t0, zero\n\t"
                     "lw t0, 4(%1)\n\t"
                     "sw t0, %0\n\t"
                     ".option pop" : "=m"(impl) : "r"(TE_BASE) : "t0", "memory");

    const int here = g_traps == 0u;

    g_traps = 0u;
    g_te = here ? (volatile uint32_t *)TE_BASE : g_no_te;
    g_ram = here ? (volatile uint32_t *)RAM_BASE : g_no_ram;
    g_trig_mask = here ? 0xFFFFFFFFu : 0u;

    g_te[0] = TE_ACTIVE;
    ps_("DTRACE-BEGIN here=");
    pc_((char)('0' + here));
    ps_(" impl=");
    phex(impl, 8);
    ps_(" data=");
    phex(g_te[4], 8);
    pc_('\n');

    both("full", 0u);
    both("diff", TD_DIFF);
    both("novalue", TD_DIFF | TD_NO_VALUE);
    both("novalue-full", TD_NO_VALUE);
    both("noaddr", TD_DIFF | TD_NO_ADDR);
    both("noaddr-full", TD_NO_ADDR);
    alone();
    middle();
#if RV32_EXT_SDTRIG
    trigger_sessions();
#endif

    ps_("DTRACE-ALL traps=");
    phex(g_traps, 8);
    ps_(" irqs=");
    phex(g_irqs, 8);
    pc_('\n');
    if (here) {
        registers();
    }
    return (g_irqs == 7u) ? 0 : 1;
}
