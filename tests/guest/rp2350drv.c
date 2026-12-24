/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rp2350drv.c - the RP2350's peripherals, driven by guest code.
 *
 * What stm32drv and irqtest are for the STM32s: drivers that use the
 * addresses the RP2350 datasheet prints, through the passthrough window,
 * and take the interrupts it numbers. Each block is asked something only
 * it can answer:
 *
 *   SYSINFO   its part number
 *   SIO       a pin driven, and read back through its pad
 *   TIMER0    microseconds, against the guest's own mtime
 *   SHA-256   the digest of "abc" (FIPS 180-4's example)
 *   PIO       a program of two instructions, run by the state machine
 *   UART1     a string through its own loopback, at a rate from clk_peri
 *   RESETS    a block put in reset and taken out of it
 *   CLOCKS    a write that is refused, and a read that is not
 *
 * and last the path the window cannot carry, irqtest.c's: TIMER0's alarm
 * raises an interrupt in the ARM NVIC, the firmware masks the line and
 * hands it to the APLIC, and the claim here unmasks it. A hundred of
 * them: a bridge that masked and never unmasked would deliver one.
 *
 * On the host the window is plain memory: SYSINFO reads 0 and the guest
 * says so and stops, rather than wait for a timer that never counts.
 */

#include <stdint.h>

#define UART_THR (*(volatile uint8_t *)0x10000000u)
#define R(addr) (*(volatile uint32_t *)(addr))

/* Every APB and AHB register has three aliases that change some of its
 * bits in one write (datasheet 2.1.3). SIO has none. */
#define R_XOR(addr) R((addr) + 0x1000u)
#define R_SET(addr) R((addr) + 0x2000u)
#define R_CLR(addr) R((addr) + 0x3000u)

#define csr_read(name)                                                         \
    ({                                                                         \
        uint32_t v_;                                                           \
        __asm__ volatile("csrr %0, " name : "=r"(v_));                         \
        v_;                                                                    \
    })
#define csr_write(name, val)                                                   \
    __asm__ volatile("csrw " name ", %0" ::"r"((uint32_t)(val)))
#define csr_set(name, val)                                                     \
    __asm__ volatile("csrs " name ", %0" ::"r"((uint32_t)(val)))

/* ---- the guest's own interrupt controller (AIA's APLIC) ------------ */

#define APLIC 0x0C000000u
#define APLIC_DOMAINCFG R(APLIC + 0x0000u)
#define APLIC_SOURCECFG(i) R(APLIC + 0x0004u + 4u * ((i) - 1u))
#define APLIC_SETIENUM R(APLIC + 0x1EDCu)
#define APLIC_TARGET(i) R(APLIC + 0x3004u + 4u * ((i) - 1u))
#define APLIC_IDELIVERY R(APLIC + 0x4000u)
#define APLIC_TOPI R(APLIC + 0x4018u)
#define APLIC_CLAIMI R(APLIC + 0x401Cu)
#define APLIC_SM_EDGE_RISE 4u

/*
 * TIMER0_IRQ_1 is line 1 of the NVIC (3.2) and so source 1 here. Line 0
 * is TIMER0_IRQ_0, which no APLIC can deliver -- source 0 does not exist
 * -- so a guest uses the timer's other three alarms.
 */
#define SRC_TIMER0_1 1u

/* ---- the RP2350 ---------------------------------------------------- */

#define SYSINFO_CHIP_ID R(0x40000000u)
#define CLK_SYS_CTRL 0x4001003Cu
#define RESETS_RESET 0x40020000u
#define RESETS_DONE R(0x40020008u)
#define RESET_I2C0 (1u << 4)
#define RESET_PIO0 (1u << 11)
#define RESET_UART1 (1u << 27)

#define LED_PIN 16u /* the RP2350-Zero's WS2812, an input and nothing else */
#define IO_CTRL(pin) R(0x40028004u + 8u * (pin))
#define PAD(pin) 0x40038004u + 4u * (pin)
#define FUNC_SIO 5u
#define PAD_ISO (1u << 8)
#define PAD_OD (1u << 7)
#define PAD_IE (1u << 6)
#define SIO_GPIO_IN R(0xD0000004u)
#define SIO_OUT_SET R(0xD0000018u)
#define SIO_OUT_CLR R(0xD0000020u)
#define SIO_OUT_XOR R(0xD0000028u)
#define SIO_OE_SET R(0xD0000038u)
#define SIO_OE_CLR R(0xD0000040u)

#define TIMER0 0x400B0000u
#define TIMER_ALARM1 R(TIMER0 + 0x14u)
#define TIMER_ARMED R(TIMER0 + 0x20u)
#define TIMER_RAWL R(TIMER0 + 0x28u)
#define TIMER_INTR R(TIMER0 + 0x3Cu)
#define TIMER_INTE R(TIMER0 + 0x40u)
#define TIMER_INTS R(TIMER0 + 0x48u)

#define SHA_CSR R(0x400F8000u)
#define SHA_WDATA R(0x400F8004u)
#define SHA_SUM(i) R(0x400F8008u + 4u * (i))
#define SHA_START (1u << 0)
#define SHA_READY (1u << 1)
#define SHA_VALID (1u << 2)
#define SHA_BSWAP (1u << 12)

#define PIO0 0x50200000u
#define PIO_CTRL R(PIO0 + 0x00u)
#define PIO_FSTAT R(PIO0 + 0x04u)
#define PIO_TXF0 R(PIO0 + 0x10u)
#define PIO_RXF0 R(PIO0 + 0x20u)
#define PIO_MEM(i) R(PIO0 + 0x48u + 4u * (i))
#define PIO_SM0_EXECCTRL R(PIO0 + 0xCCu)
#define PIO_RXEMPTY0 (1u << 8)

#define UART1 0x40078000u
#define UART1_DR R(UART1 + 0x00u)
#define UART1_FR R(UART1 + 0x18u)
#define UART1_IBRD R(UART1 + 0x24u)
#define UART1_FBRD R(UART1 + 0x28u)
#define UART1_LCR R(UART1 + 0x2Cu)
#define UART1_CR R(UART1 + 0x30u)
#define UART_RXFE (1u << 4)

/* ---- console ------------------------------------------------------- */

static void puts_(const char *s)
{
    while (*s != '\0') {
        UART_THR = (uint8_t)*s++;
    }
}

static void putx(uint32_t v)
{
    for (int shift = 28; shift >= 0; shift -= 4) {
        UART_THR = (uint8_t)"0123456789abcdef"[(v >> shift) & 0xFu];
    }
}

static void putu(uint32_t v)
{
    char tmp[10];
    unsigned n = 0;

    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u);
    while (n != 0u) {
        UART_THR = (uint8_t)tmp[--n];
    }
}

static unsigned g_checks, g_failures;

static void check(const char *name, uint32_t got, uint32_t want)
{
    g_checks++;
    if (got != want) {
        g_failures++;
        puts_("FAIL ");
        puts_(name);
        puts_(" got ");
        putx(got);
        puts_(" want ");
        putx(want);
        puts_("\n");
    }
}

/* ---- traps --------------------------------------------------------- */

static volatile uint32_t g_irqs, g_bad_source;
static volatile uint32_t g_traps, g_cause, g_tval;
static volatile uint32_t g_period;
static volatile uint32_t g_due, g_late_max;

/*
 * The alarm fires when the timer *equals* it (12.8.3), so one set a
 * microsecond late fires in 71 minutes: set, then look whether the time
 * has gone by, as the SDK does. Not a nicety here -- the code around it
 * may be translated for the first time between the two lines.
 */
static void arm(void)
{
    do {
        g_due = TIMER_RAWL + g_period;
        TIMER_ALARM1 = g_due;
    } while ((int32_t)(TIMER_RAWL - g_due) >= 0);
}

/*
 * topi, then the device, then claimi: irqtest.c says why that order. An
 * exception is recorded and its instruction stepped over -- 4 bytes, or
 * 2 where the encoding says it is a compressed one.
 */
__attribute__((interrupt("machine"), aligned(4), used)) static void
trap_handler(void)
{
    const uint32_t cause = csr_read("mcause");

    if (cause != 0x8000000Bu) {
        const uint32_t pc = csr_read("mepc");

        g_traps++;
        g_cause = cause;
        g_tval = csr_read("mtval");
        csr_write("mepc",
                  pc + ((*(const uint16_t *)pc & 3u) == 3u ? 4u : 2u));
        return;
    }

    const uint32_t source = APLIC_TOPI >> 16;

    if (source == SRC_TIMER0_1) {
        const uint32_t now = TIMER_RAWL;

        if (now - g_due > g_late_max) {
            g_late_max = now - g_due;
        }
        TIMER_INTR = 1u << 1; /* write one to clear, at the timer */
        g_irqs++;
        arm();
    } else {
        g_bad_source = source | 0x100u;
    }
    (void)APLIC_CLAIMI; /* clears pending, and so unmasks the line */
}

/* ---- the checks ---------------------------------------------------- */

static void wait_us(uint32_t us)
{
    const uint32_t from = TIMER_RAWL;

    while (TIMER_RAWL - from < us) {
    }
}

static void t_pin(void)
{
    const uint32_t bit = 1u << LED_PIN;

    /* Out of isolation, input on, output allowed: by the aliases. */
    R_CLR(PAD(LED_PIN)) = PAD_ISO | PAD_OD;
    R_SET(PAD(LED_PIN)) = PAD_IE;
    check("pad-aliases", R(PAD(LED_PIN)) & (PAD_ISO | PAD_OD | PAD_IE),
          PAD_IE);
    R_XOR(PAD(LED_PIN)) = PAD_IE;
    check("pad-xor", R(PAD(LED_PIN)) & PAD_IE, 0u);
    R_XOR(PAD(LED_PIN)) = PAD_IE;

    IO_CTRL(LED_PIN) = FUNC_SIO;
    SIO_OUT_CLR = bit;
    SIO_OE_SET = bit;
    wait_us(2u);
    check("pin-low", SIO_GPIO_IN & bit, 0u);
    SIO_OUT_SET = bit;
    wait_us(2u);
    check("pin-high", SIO_GPIO_IN & bit, bit);
    SIO_OUT_XOR = bit;
    wait_us(2u);
    check("pin-toggled", SIO_GPIO_IN & bit, 0u);
    SIO_OE_CLR = bit;
}

static void t_sha(void)
{
    /* FIPS 180-4's one-block example: "abc", padded, big-endian words. */
    static const uint32_t digest[8] = {0xba7816bfu, 0x8f01cfeau, 0x414140deu,
                                       0x5dae2223u, 0xb00361a3u, 0x96177a9cu,
                                       0xb410ff61u, 0xf20015adu};
    uint32_t guard = 0u;

    R_CLR(0x400F8000u) = SHA_BSWAP; /* the words below are as it wants */
    R_SET(0x400F8000u) = SHA_START;
    for (unsigned i = 0; i < 16u; i++) {
        while ((SHA_CSR & SHA_READY) == 0u && guard < 100000u) {
            guard++;
        }
        SHA_WDATA = i == 0u ? 0x61626380u : i == 15u ? 24u : 0u;
    }
    while ((SHA_CSR & SHA_VALID) == 0u && guard < 100000u) {
        guard++;
    }
    for (unsigned i = 0; i < 8u; i++) {
        check("sha256-abc", SHA_SUM(i), digest[i]);
    }
}

static void t_pio(void)
{
    static const uint32_t words[4] = {0x00000000u, 0xFFFFFFFFu, 0x12345678u,
                                      0x80000001u};

    R_SET(RESETS_RESET) = RESET_PIO0;
    R_CLR(RESETS_RESET) = RESET_PIO0;
    while ((RESETS_DONE & RESET_PIO0) == 0u) {
    }
    PIO_MEM(0) = 0x80A0u; /* pull block */
    PIO_MEM(1) = 0xA04Fu; /* mov y, ~osr */
    PIO_MEM(2) = 0xA0C2u; /* mov isr, y */
    PIO_MEM(3) = 0x8020u; /* push block */
    PIO_SM0_EXECCTRL = 3u << 12; /* wrap after 3, to 0 */
    PIO_CTRL = 1u;
    for (unsigned i = 0; i < 4u; i++) {
        uint32_t guard = 0u;

        PIO_TXF0 = words[i];
        while ((PIO_FSTAT & PIO_RXEMPTY0) != 0u && guard < 100000u) {
            guard++;
        }
        check("pio-inverts", PIO_RXF0, ~words[i]);
    }
    PIO_CTRL = 0u;
}

static uint32_t uart_line(void)
{
    static const char text[] = "RP2350 UART1, looped back";
    const uint32_t from = TIMER_RAWL;
    uint32_t guard = 0u;

    for (unsigned i = 0; i < sizeof(text) - 1u; i++) {
        UART1_DR = (uint8_t)text[i];
        while ((UART1_FR & UART_RXFE) != 0u && guard < 1000000u) {
            guard++;
        }
        check("uart-loopback", UART1_DR, (uint8_t)text[i]);
    }
    return TIMER_RAWL - from;
}

static void t_uart(void)
{
    R_SET(RESETS_RESET) = RESET_UART1;
    R_CLR(RESETS_RESET) = RESET_UART1;
    while ((RESETS_DONE & RESET_UART1) == 0u) {
    }
    /* 150 MHz / (16 x 115200) = 81 + 24/64. */
    UART1_IBRD = 81u;
    UART1_FBRD = 24u;
    UART1_LCR = 3u << 5; /* eight bits, no FIFO; it also takes the rate */
    UART1_CR = (1u << 9) | (1u << 8) | (1u << 7) | 1u; /* RX TX LBE EN */

    /* Once for the bytes, and once more for the time: 25 characters of
     * ten bits at 115200 are 2,170 us if clk_peri is 150 MHz. Under a
     * JIT the first time is mostly the translating of this. */
    const uint32_t first = uart_line();
    const uint32_t us = uart_line();

    puts_("uart1     25 characters in ");
    putu(us);
    puts_(" us, the first time ");
    putu(first);
    puts_("\n");
    check("uart-rate", us >= 2100u && us < 2800u, 1u);
    UART1_CR = 0u;
}

static void t_timer(void)
{
    const uint32_t t0 = csr_read("time");
    const uint32_t from = TIMER_RAWL;

    wait_us(20000u);

    const uint32_t us = TIMER_RAWL - from;
    const uint32_t ticks = csr_read("time") - t0;

    puts_("timer0    ");
    putu(us);
    puts_(" us, mtime ");
    putu(ticks);
    puts_(" ticks\n");
    check("timer-counts", us >= 20000u && us < 30000u, 1u);
}

static void t_reset(void)
{
    /*
     * A block in reset. RESET_DONE says when it is out; what a register
     * of it answers meanwhile is the bus's business, so it is not read.
     */
    R_SET(RESETS_RESET) = RESET_I2C0;
    check("i2c0-in-reset", RESETS_DONE & RESET_I2C0, 0u);
    R_CLR(RESETS_RESET) = RESET_I2C0;

    uint32_t guard = 0u;

    while ((RESETS_DONE & RESET_I2C0) == 0u && guard < 100000u) {
        guard++;
    }
    check("i2c0-out", RESETS_DONE & RESET_I2C0, RESET_I2C0);
    check("i2c0-comp-type", R(0x400900FCu), 0x44570140u); /* "DW", 0x140 */
}

static void t_refused(void)
{
    const uint32_t before = R(CLK_SYS_CTRL);

    g_traps = 0u;
    check("clocks-readable", before != 0u, 1u);
    R(CLK_SYS_CTRL) = 0u; /* the emulator's own clock */
    check("clocks-write-traps", g_traps, 1u);
    check("clocks-write-cause", g_cause, 7u); /* store access fault */
    check("clocks-write-address", g_tval, CLK_SYS_CTRL);
    check("clocks-unchanged", R(CLK_SYS_CTRL), before);
}

static void t_irq(void)
{
    uint32_t guard = 0u, cold;

    APLIC_SOURCECFG(SRC_TIMER0_1) = APLIC_SM_EDGE_RISE;
    APLIC_TARGET(SRC_TIMER0_1) = 1u;
    APLIC_SETIENUM = SRC_TIMER0_1;
    APLIC_IDELIVERY = 1u;
    APLIC_DOMAINCFG = 0x100u; /* IE */
    csr_set("mie", 1u << 11); /* MEIE */
    csr_set("mstatus", 1u << 3); /* MIE */

    g_traps = 0u;
    g_period = 500u;
    TIMER_INTR = 1u << 1;
    TIMER_INTE = 1u << 1;
    arm();
    while (g_irqs < 20u && guard < 20000000u) {
        guard++;
    }
    /* Those had the handler to translate; the hundred after have not. */
    cold = g_late_max;
    g_late_max = 0u;
    while (g_irqs < 120u && guard < 20000000u) {
        guard++;
    }
    TIMER_INTE = 0u;
    TIMER_ARMED = 1u << 1; /* write one to disarm */

    puts_("interrupts ");
    putu(g_irqs);
    puts_(", latest ");
    putu(g_late_max);
    puts_(" us after its alarm, of the first twenty ");
    putu(cold);
    puts_("\n");
    check("irqs-delivered", g_irqs >= 120u, 1u);
    check("source-correct", g_bad_source, 0u);
    check("no-other-traps", g_traps, 0u);
    check("ints-clear", TIMER_INTS & (1u << 1), 0u);
}

int main(void)
{
    puts_("RP2350DRV-START\n");
    csr_write("mtvec", (uint32_t)&trap_handler);

    const uint32_t id = SYSINFO_CHIP_ID;

    if (id == 0u) {
        puts_("no RP2350 behind the window: not the target, skipping\n");
        puts_("RP2350DRV-END\n");
        return 0;
    }
    puts_("chip id   ");
    putx(id);
    puts_("\n");
    /* The revision is the top four bits; the rest is the part. */
    check("chip-id", id & 0x0FFFFFFFu, 0x00004927u);

    t_timer();
    t_pin();
    t_sha();
    t_pio();
    t_uart();
    t_reset();
    t_refused();
    t_irq();

    puts_("checks ");
    putu(g_checks);
    puts_(" failures ");
    putu(g_failures);
    puts_("\nRP2350DRV-END\n");
    return g_failures == 0u ? 0 : 1;
}
