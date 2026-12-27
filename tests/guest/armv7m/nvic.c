/* SPDX-License-Identifier: Apache-2.0 */
/*
 * nvic.c - SysTick and the exception model, from the guest's side.
 *
 * **The only thing that can prove an interrupt works is waiting for
 * one.** Every register in the NVIC can be written and read back by a
 * device that never signals, and this project has already been caught
 * by exactly that: the first virtio guest accepted every write, read
 * every feature word back correctly, and the device did nothing at all
 * because the driver and the device disagreed about where the rings
 * were. Reading registers proves wiring; a completion proves delivery.
 *
 * So the checks here are about *observable consequences* -- a handler
 * that ran, a counter that moved, a frame that came back intact -- and
 * never about a register holding what was put in it.
 */

#include <stdbool.h>

#define UART (*(volatile unsigned char *)0x10000000u)

#define SYST_CSR (*(volatile unsigned *)0xE000E010u)
#define SYST_RVR (*(volatile unsigned *)0xE000E014u)
#define SYST_CVR (*(volatile unsigned *)0xE000E018u)

#define NVIC_ISER (*(volatile unsigned *)0xE000E100u)
#define NVIC_ICER (*(volatile unsigned *)0xE000E180u)
#define NVIC_ISPR (*(volatile unsigned *)0xE000E200u)

static void pc_(char c)
{
    UART = (unsigned char)c;
}
static void ps_(const char *s)
{
    while (*s != '\0') {
        pc_(*s++);
    }
}
static void phex(unsigned v)
{
    for (int i = 28; i >= 0; i -= 4) {
        pc_("0123456789abcdef"[(v >> i) & 0xFu]);
    }
}

static void pdec(int v)
{
    char b[12];
    unsigned n = 0u;
    unsigned u = (v < 0) ? 0u - (unsigned)v : (unsigned)v;

    do {
        b[n++] = (char)('0' + u % 10u);
        u /= 10u;
    } while (u != 0u);
    if (v < 0) {
        pc_('-');
    }
    while (n != 0u) {
        pc_(b[--n]);
    }
}

static unsigned g_fail;

static void want(const char *tag, unsigned got, unsigned expect)
{
    if (got != expect) {
        g_fail++;
        ps_("FAIL ");
        ps_(tag);
        ps_(" got ");
        phex(got);
        ps_(" want ");
        phex(expect);
        pc_('\n');
    }
}

/*
 * What the handler touches. Volatile because the only writer is an
 * asynchronous handler and the only reader is the loop waiting for it --
 * without it a compiler is entitled to hoist the load out of the wait
 * and spin for ever on a stale value.
 */
volatile unsigned g_ticks;
volatile unsigned g_witness;
volatile unsigned g_irq0;
/* The latency phase's: the wait loop's count, stored every iteration,
 * and what it was when the handler ran, which then stops SysTick. */
volatile unsigned g_iter;
volatile unsigned g_lat_iter;
volatile unsigned g_lat_on;

/*
 * The SysTick handler, placed in the vector table by start.S.
 *
 * It deliberately clobbers r0-r3 and r12, which are the registers
 * exception entry stacks. If the frame were stacked or restored
 * wrongly, the *interrupted* code would resume with a corrupted
 * register and the failure would appear to be in the arithmetic that
 * followed -- so the test below checks a value held across the
 * interrupt.
 */
void SysTick_Handler(void);
void SysTick_Handler(void)
{
    if (g_lat_on != 0u) {
        g_lat_iter = g_iter;
        g_lat_on = 0u;
        SYST_CSR = 0u;
    }
    g_ticks++;
    __asm__ volatile("movs r0, #0xAA\n\t"
                     "movs r1, #0xBB\n\t"
                     "movs r2, #0xCC\n\t"
                     "movs r3, #0xDD\n\t"
                     "mov  r12, r0\n\t" ::
                         : "r0", "r1", "r2", "r3", "r12");
    g_witness = 0x5A5Au;
}

/*
 * In frame.S, because gcc's register allocation cannot be kept out of
 * the registers under test. Returns a bitmask of what did not survive.
 */
unsigned armv7m_frame_check(unsigned sp_bias);

/* External source 0, which is exception 16. */
void IRQ0_Handler(void);
void IRQ0_Handler(void)
{
    g_irq0 = 1u;
}

/*
 * **How late a deadline moved sooner is taken, in instructions.**
 *
 * Under the JIT a chain is armed at its dispatch with a limit -- 512
 * instructions, or SysTick's next tick if that is nearer
 * (a7_count_horizon) -- and checks every 128 past the cap whether the
 * interrupt flag is up or the limit reached. A write that moves the
 * deadline sooner inside the chain sets the flag (armv7m_nvic.c), so
 * the chain ends at its next check, at most 128 instructions on, and
 * the next dispatch reads the deadline again. Without the flag the
 * chain runs on to the limit it was armed with, and the tick is taken
 * up to 512 instructions late: permitted, and invisible to a test that
 * only waits for the tick (systick-sooner-taken). This one counts.
 *
 * The deadline is moved by one write in the middle of a chain: `warm`
 * iterations of a two-instruction loop, then the store, then a
 * six-instruction wait (seven on ARMv6-M, which has no CBNZ) storing its
 * count to g_iter; the handler keeps that count. The tick is due R + 1
 * instructions after the store (the first reloads from zero), so it was
 * taken about 6 * g_lat_iter - (R + 1) late, give or take an iteration. `warm` steps 46 instructions
 * a trial, which puts the store at every phase of a 512-instruction
 * window over 24 trials.
 *
 * Two writes, each alone in moving the deadline: CVR, with SysTick
 * running 16M instructions from its tick and RVR already R; and CSR,
 * turning on a counter left at zero. RVR moves a deadline only from a
 * counter at zero, which a guest cannot hold at a dispatch under the
 * JIT -- the count is applied when a chain returns -- so for RVR the
 * flag is held by test_armv7m.c instead. The flag is scs_write's, for
 * every write: without it the worst was 380 instructions on the host,
 * against 80.
 */
#define LAT_R 63u
#define LAT_TRIALS 24u
#define LAT_BOUND 256 /* two of the cap's checks */
#define LAT_ITERS 100000u
#if __ARM_ARCH >= 7
#define LAT_WAIT 6u
#define CBNZ(r, to) "    cbnz  " r ", " to "\n\t"
#else
#define LAT_WAIT 7u
#define CBNZ(r, to) "    cmp   " r ", #0\n\t    bne   " to "\n\t"
#endif

static unsigned lat_run(unsigned warm, volatile unsigned *reg, unsigned val)
{
    unsigned n = 0u;
    unsigned t;

    __asm__ volatile("1:  subs  %[w], %[w], #1\n\t"
                     "    bne   1b\n\t"
                     "    str   %[v], [%[reg]]\n\t"
                     "2:  adds  %[n], %[n], #1\n\t"
                     "    str   %[n], [%[it]]\n\t"
                     "    ldr   %[t], [%[tk]]\n\t"
                     CBNZ("%[t]", "3f")
                     "    cmp   %[n], %[lim]\n\t"
                     "    blo   2b\n\t"
                     "3:\n\t"
                     : [w] "+l"(warm), [n] "+l"(n), [t] "=&l"(t)
                     : [v] "l"(val), [reg] "l"(reg), [it] "l"(&g_iter),
                       [tk] "l"(&g_ticks), [lim] "r"(LAT_ITERS)
                     : "cc", "memory");
    return n;
}

static int lat_trial(unsigned warm, bool by_csr)
{
    g_ticks = 0u;
    g_iter = 0u;
    g_lat_iter = 0u;
    SYST_CSR = 0u;
    if (by_csr) {
        SYST_RVR = LAT_R;
        SYST_CVR = 0u; /* off, at zero: on, it reloads R first */
        g_lat_on = 1u;
        (void)lat_run(warm, &SYST_CSR, 3u);
    } else {
        SYST_RVR = 0x00FFFFFFu;
        SYST_CVR = 0u;
        SYST_CSR = 3u;
        /*
         * Reloaded with 16M before RVR changes. Under the JIT the count
         * is applied when a chain returns to the dispatcher, and the
         * reload it crosses takes RVR as it is then -- so wait until
         * CVR says the reload happened (it reads the counted value).
         */
        for (unsigned k = 0u; SYST_CVR == 0u && k < LAT_ITERS; k++) {
        }
        SYST_RVR = LAT_R;
        g_lat_on = 1u;
        (void)lat_run(warm, &SYST_CVR, 0u);
    }
    SYST_CSR = 0u;
    g_lat_on = 0u;
    if (g_lat_iter == 0u) {
        return 0x7FFFFFFF; /* never taken */
    }
    return (int)(LAT_WAIT * g_lat_iter) - (int)(LAT_R + 1u);
}

static void lat_check(void)
{
    static const char *const k_tag[2] = {"systick-cvr-late", "systick-csr-late"};

    for (unsigned m = 0u; m < 2u; m++) {
        int worst = -0x7FFFFFFF;

        for (unsigned i = 0u; i < LAT_TRIALS; i++) {
            const int late = lat_trial(40u + 23u * i, m != 0u);

            if (late > worst) {
                worst = late;
            }
        }
        ps_("nvic: ");
        ps_(k_tag[m]);
        ps_(" worst ");
        pdec(worst);
        ps_(" instructions\n");
        want(k_tag[m], worst < LAT_BOUND, 1u);
    }
}

int main(void)
{
    /*
     * COUNTFLAG with the interrupt *off*, which is how a bare-metal
     * delay loop is written and the case that needs no handler at all.
     * It must latch on the wrap and clear when read.
     */
    SYST_RVR = 400u;
    SYST_CVR = 0u;
    SYST_CSR = 1u; /* ENABLE, TICKINT clear */

    unsigned spins = 0u;

    while ((SYST_CSR & (1u << 16)) == 0u && spins < 100000u) {
        spins++;
    }
    want("countflag-latched", spins < 100000u, 1u);
    /* And it cleared on that read, so a second look must be false. */
    want("countflag-clears", (SYST_CSR & (1u << 16)) != 0u, 0u);

    /*
     * Now the interrupt. TICKINT set, and the handler increments a
     * counter -- so what is asserted is that *code ran*, not that a
     * register changed.
     */
    g_ticks = 0u;
    g_witness = 0u;
    SYST_RVR = 400u;
    SYST_CVR = 0u;
    SYST_CSR = 3u; /* ENABLE | TICKINT */

    /* A value the handler must not be able to disturb. */
    unsigned held = 0x1234u;

    spins = 0u;
    while (g_ticks == 0u && spins < 100000u) {
        spins++;
    }
    SYST_CSR = 0u;

    want("handler-ran", g_ticks != 0u, 1u);
    want("handler-witness", g_witness, 0x5A5Au);
    want("frame-held-local", held, 0x1234u);

    /*
     * **The frame, register by register, and in a real assembly
     * function.** See frame.S for why: the inline-asm version passed
     * with the restore of r0 and of r12 broken, because gcc needed
     * those registers for the operands and the test was measuring its
     * allocation rather than the frame.
     *
     * Twice, the second time from a stack biased by four, which is the
     * only way to exercise the 8-byte-alignment padding that entry
     * inserts and the return has to undo.
     */
    {
        SYST_CVR = 0u;
        SYST_CSR = 3u;
        want("frame-aligned", armv7m_frame_check(0u), 0u);
        want("frame-biased", armv7m_frame_check(4u), 0u);
        SYST_CSR = 0u;
    }

    /*
     * PRIMASK: with interrupts masked the handler must not run, and the
     * pending interrupt must arrive the moment it is unmasked. The
     * second half is what distinguishes masking from *losing*.
     */
    g_ticks = 0u;
    __asm__ volatile("cpsid i" ::: "memory");
    SYST_RVR = 400u;
    SYST_CVR = 0u;
    SYST_CSR = 3u;
    for (spins = 0u; spins < 2000u; spins++) {
        __asm__ volatile("" ::: "memory");
    }
    want("primask-blocks", g_ticks, 0u);

    __asm__ volatile("cpsie i" ::: "memory");
    spins = 0u;
    while (g_ticks == 0u && spins < 100000u) {
        spins++;
    }
    SYST_CSR = 0u;
    want("primask-releases", g_ticks != 0u, 1u);

#if __ARM_ARCH >= 7
    /*
     * An exception taken inside an IT block must resume with the block
     * intact -- which is why ITSTATE lives in xPSR, where the frame
     * carries it. There is no way to force the interrupt to land on a
     * chosen instruction, so this is a weaker check than it looks: it
     * proves the common case still works with interrupts arriving, not
     * that the awkward one does.
     */
    /*
     * **The reload has to exceed the handler**, and 7 did not.
     *
     * SysTick counts once per retired instruction here, so a reload
     * shorter than the handler re-enters it before it can return and
     * the guest makes no forward progress at all. That is what a real
     * core does with the same configuration -- it is the test that was
     * wrong, not the frontend -- but it presents as the emulator hanging
     * and reaching the instruction cap, so it is worth naming.
     *
     * 400 leaves room for the ~25-instruction handler and still fires
     * repeatedly across the loop below.
     */
    g_ticks = 0u;
    SYST_RVR = 400u;
    SYST_CVR = 0u;
    SYST_CSR = 3u;

    unsigned acc = 0u;

    for (spins = 0u; spins < 3000u; spins++) {
        unsigned t = 0u;

        __asm__ volatile("movs  %0, #0\n\t"
                         "cmp   %0, #0\n\t"
                         "itt   eq\n\t"
                         "addeq %0, %0, #5\n\t"
                         "addeq %0, %0, #7\n\t"
                         : "=&r"(t));
        acc += t;
    }
    SYST_CSR = 0u;
    want("it-under-interrupts", acc, 3000u * 12u);
    want("it-interrupts-arrived", g_ticks != 0u, 1u);

    /*
     * **The same thing with a condition that is FALSE**, which is what
     * makes ITSTATE observable across an exception.
     *
     * The block above uses EQ with Z set, and that cannot distinguish a
     * frontend which clears ITSTATE on entry from one which does not: a
     * handler inheriting a *true* condition runs exactly as it would
     * have anyway. Breaking both the clear-on-entry and the
     * restore-with-xPSR left every check above passing.
     *
     * With NE and Z set, the four adds must all be skipped, so `acc`
     * stays zero. Two things then become visible:
     *
     *   - a handler that inherits ITSTATE is conditioned on NE, which is
     *     false, so its first four instructions are skipped -- and
     *     `g_ticks++` is among them, so the tick never lands and the
     *     wait below times out;
     *   - a return that restores the flags but not ITSTATE leaves the
     *     rest of the block unconditional, so the remaining adds run
     *     and `acc` comes back non-zero.
     *
     * The reload is deliberately short and *not* a divisor of the loop
     * body, so interrupts land at every offset including inside the
     * block. It has to stay above the handler's length or the guest
     * makes no progress at all -- see the note above.
     */
    g_ticks = 0u;
    SYST_RVR = 41u;
    SYST_CVR = 0u;
    SYST_CSR = 3u;

    unsigned acc_false = 0u;

    for (spins = 0u; spins < 4000u; spins++) {
        unsigned t = 0u;

        __asm__ volatile("movs  %0, #0\n\t"
                         "cmp   %0, #0\n\t" /* Z set, so NE is false */
                         "itttt ne\n\t"
                         "addne %0, %0, #1\n\t"
                         "addne %0, %0, #2\n\t"
                         "addne %0, %0, #4\n\t"
                         "addne %0, %0, #8\n\t"
                         : "=&r"(t));
        acc_false += t;
    }
    SYST_CSR = 0u;
    want("it-false-skipped", acc_false, 0u);
    want("it-false-ticked", g_ticks != 0u, 1u);
#endif

    /*
     * A deadline moved **sooner from inside translated code**. Under the
     * JIT a chain runs on past the loop cap to SysTick's next tick, the
     * deadline read at its dispatch (a7_count_horizon); a write to RVR or
     * CVR moves it and has to end the chain, so the next dispatch reads
     * it again (armv7m_nvic.c sets the interrupt flag). So: a tick 16M
     * instructions away, a loop hot enough to be translated and chained,
     * then the next tick ~300 instructions away -- and a wait bounded
     * far below 16M. A chain that kept the old deadline ends the wait
     * first. Late by an instruction or two is not a failure here; the
     * architecture permits it.
     */
    g_ticks = 0u;
    SYST_RVR = 0x00FFFFFFu;
    SYST_CVR = 0u;
    SYST_CSR = 3u;
    for (spins = 0u; spins < 3000u; spins++) {
        __asm__ volatile("" ::: "memory");
    }
    SYST_RVR = 300u;
    SYST_CVR = 0u;
    for (spins = 0u; g_ticks == 0u && spins < 200000u; spins++) {
    }
    SYST_CSR = 0u;
    want("systick-sooner-taken", g_ticks != 0u, 1u);
    lat_check();

    /*
     * An **external** source, through ISER and ISPR.
     *
     * Nothing else here touches them: SysTick is exception 15 and has
     * no NVIC enable bit at all, so breaking ISER from a
     * read-modify-write into a plain assignment left every check above
     * passing. Pending source 0 by hand is the only way a guest can
     * reach that path without a device to raise the line.
     *
     * Two sources, enabled one at a time, is what distinguishes `|=`
     * from `=`: enabling source 1 second must not disable source 0.
     */
    g_irq0 = 0u;
    NVIC_ISER = 1u << 0; /* enable source 0 */
    NVIC_ISER = 1u << 1; /* and source 1 -- must not clear source 0 */
    NVIC_ISPR = 1u << 0; /* pend source 0 */

    spins = 0u;
    while (g_irq0 == 0u && spins < 100000u) {
        spins++;
    }
    want("external-irq-ran", g_irq0, 1u);

    /* Disabled sources latch but must not deliver. */
    NVIC_ICER = 1u << 0;
    g_irq0 = 0u;
    NVIC_ISPR = 1u << 0;
    for (spins = 0u; spins < 2000u; spins++) {
        __asm__ volatile("" ::: "memory");
    }
    want("disabled-irq-blocked", g_irq0, 0u);

    /* ...and arrive when enabled again, rather than having been lost. */
    NVIC_ISER = 1u << 0;
    spins = 0u;
    while (g_irq0 == 0u && spins < 100000u) {
        spins++;
    }
    want("latched-irq-delivered", g_irq0, 1u);

    if (g_fail == 0u) {
        ps_("ARMV7M-NVIC-OK\n");
    }
    return (int)g_fail;
}
