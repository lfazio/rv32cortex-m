/* SPDX-License-Identifier: Apache-2.0 */
/*
 * board.c - bring-up of the RP2350, on a Waveshare RP2350-Zero.
 *
 * RP2350A: two Cortex-M33 at 150 MHz (one is used, and core 1 stays in the
 * boot ROM, unless the build asks for both: smp.c), 520 KB of SRAM, and no flash on the die: 4 MB of QSPI flash
 * beside it, executed in place through a 16 KB cache. References are the
 * RP2350 datasheet, by chapter.
 *
 * Everything here is board fact rather than emulator policy. What is
 * different from the STM32 boards:
 *
 *   - no vendor HAL: the registers come from CMSIS (cmake/pico-sdk.cmake)
 *     and the clock tree is a page of C;
 *   - the console is not a UART. The board brings none out to its debug
 *     probe, so it is a buffer in SRAM the probe reads while the core
 *     runs: SEGGER's RTT layout, which OpenOCD and gdbtrace both know.
 */

#include "board.h"
#include "board_cmsis.h"

/* The field names. platform_defs.h first: it defines _u(). */
#include "hardware/platform_defs.h"
#include "hardware/regs/addressmap.h"
#include "hardware/regs/clocks.h"
#include "hardware/regs/pads_qspi.h"
#include "hardware/regs/pll.h"
#include "hardware/regs/qmi.h"
#include "hardware/regs/resets.h"
#include "hardware/regs/ticks.h"
#include "hardware/regs/trng.h"
#include "hardware/regs/xosc.h"

#include "emu/emu_lock.h"

#include <stdbool.h>
#include <stdint.h>

/* CMSIS's name for the core clock, which FreeRTOS programs its tick by. */
uint32_t SystemCoreClock = 150000000u;

/*
 * Every register has three more addresses that write to it: XOR at
 * +0x1000, set at +0x2000, clear at +0x3000 (2.1.3), each one bus write
 * and so atomic.
 */
static inline void reg_set(volatile uint32_t *reg, uint32_t bits)
{
    *(volatile uint32_t *)((uintptr_t)reg + 0x2000u) = bits;
}

static inline void reg_clear(volatile uint32_t *reg, uint32_t bits)
{
    *(volatile uint32_t *)((uintptr_t)reg + 0x3000u) = bits;
}

/* ------------------------------------------------------------------ */
/* Clock tree                                                          */
/* ------------------------------------------------------------------ */

static void reset_blocks(uint32_t blocks)
{
    reg_set(&RESETS->RESET, blocks);
}

static void unreset_blocks(uint32_t blocks)
{
    reg_clear(&RESETS->RESET, blocks);
    while ((RESETS->RESET_DONE & blocks) != blocks) {
    }
}

/*
 * 12 MHz x fbdiv, between 750 and 1600 MHz, over two dividers (8.6).
 */
static void pll_start(PLL_SYS_Type *pll, uint32_t block, uint32_t fbdiv,
                      uint32_t postdiv1, uint32_t postdiv2)
{
    reset_blocks(block);
    unreset_blocks(block);
    pll->CS = 1u; /* REFDIV: the crystal undivided */
    pll->FBDIV_INT = fbdiv;
    reg_clear(&pll->PWR, PLL_PWR_PD_BITS | PLL_PWR_VCOPD_BITS);
    while ((pll->CS & PLL_CS_LOCK_BITS) == 0u) {
    }
    pll->PRIM = (postdiv1 << PLL_PRIM_POSTDIV1_LSB) |
                (postdiv2 << PLL_PRIM_POSTDIV2_LSB);
    reg_clear(&pll->PWR, PLL_PWR_POSTDIVPD_BITS);
}

/*
 * The SDK's tree, by the SDK's order: 150 MHz for the system and the
 * peripherals, 48 for USB and the ADC, the crystal for the reference.
 *
 *   XOSC 12 MHz x 125 = 1500 MHz / 5 / 2 = 150 MHz   PLL_SYS
 *   XOSC 12 MHz x 100 = 1200 MHz / 5 / 5 =  48 MHz   PLL_USB
 *
 * 150 MHz is what the part is specified for at the regulator's reset
 * voltage. The flash goes on being read as the boot ROM left it, at
 * clk_sys / 3, until flash_init.
 */
static void clock_init(void)
{
    /*
     * From a known state, whatever ran before: a debugger's restart can
     * arrive here with the PLLs driving everything. The two PLLs are
     * reset by pll_start; the flash's pads and controller are being
     * executed through, and stay out of this.
     */
    CLOCKS->CLK_SYS_RESUS_CTRL = 0u;

    XOSC->CTRL = XOSC_CTRL_FREQ_RANGE_VALUE_1_15MHZ;
    XOSC->STARTUP = 47u; /* x256 periods of 12 MHz: 1 ms */
    reg_set(&XOSC->CTRL, XOSC_CTRL_ENABLE_VALUE_ENABLE << XOSC_CTRL_ENABLE_LSB);
    while ((XOSC->STATUS & XOSC_STATUS_STABLE_BITS) == 0u) {
    }

    /* Off the PLLs before they are reset: SELECTED is one-hot. */
    reg_clear(&CLOCKS->CLK_SYS_CTRL, CLOCKS_CLK_SYS_CTRL_SRC_BITS);
    while (CLOCKS->CLK_SYS_SELECTED != 1u) {
    }
    reg_clear(&CLOCKS->CLK_REF_CTRL, CLOCKS_CLK_REF_CTRL_SRC_BITS);
    while (CLOCKS->CLK_REF_SELECTED != 1u) {
    }

    pll_start(PLL_SYS, RESETS_RESET_PLL_SYS_BITS, 125u, 5u, 2u);
    pll_start(PLL_USB, RESETS_RESET_PLL_USB_BITS, 100u, 5u, 5u);

    CLOCKS->CLK_REF_DIV = 1u << CLOCKS_CLK_REF_DIV_INT_LSB;
    CLOCKS->CLK_REF_CTRL = CLOCKS_CLK_REF_CTRL_SRC_VALUE_XOSC_CLKSRC;
    while (CLOCKS->CLK_REF_SELECTED !=
           (1u << CLOCKS_CLK_REF_CTRL_SRC_VALUE_XOSC_CLKSRC)) {
    }

    /* The auxiliary source first, and only then the switch to it: that
     * multiplexer is not glitch-free (8.1.3). */
    CLOCKS->CLK_SYS_DIV = 1u << CLOCKS_CLK_SYS_DIV_INT_LSB;
    CLOCKS->CLK_SYS_CTRL = CLOCKS_CLK_SYS_CTRL_AUXSRC_VALUE_CLKSRC_PLL_SYS
                           << CLOCKS_CLK_SYS_CTRL_AUXSRC_LSB;
    reg_set(&CLOCKS->CLK_SYS_CTRL,
            CLOCKS_CLK_SYS_CTRL_SRC_VALUE_CLKSRC_CLK_SYS_AUX);
    while (CLOCKS->CLK_SYS_SELECTED !=
           (1u << CLOCKS_CLK_SYS_CTRL_SRC_VALUE_CLKSRC_CLK_SYS_AUX)) {
    }

    /*
     * And what no code here uses: a guest's drivers find these running,
     * as main() does in a program built with the SDK, because CLOCKS and
     * TICKS are not theirs to write (platform.c).
     */
    CLOCKS->CLK_PERI_DIV = 1u << CLOCKS_CLK_PERI_DIV_INT_LSB;
    CLOCKS->CLK_PERI_CTRL = CLOCKS_CLK_PERI_CTRL_ENABLE_BITS; /* clk_sys */
    CLOCKS->CLK_HSTX_DIV = 1u << CLOCKS_CLK_HSTX_DIV_INT_LSB;
    CLOCKS->CLK_HSTX_CTRL = CLOCKS_CLK_HSTX_CTRL_ENABLE_BITS; /* clk_sys */
    CLOCKS->CLK_USB_DIV = 1u << CLOCKS_CLK_USB_DIV_INT_LSB;
    CLOCKS->CLK_USB_CTRL = CLOCKS_CLK_USB_CTRL_ENABLE_BITS; /* PLL_USB */
    CLOCKS->CLK_ADC_DIV = 1u << CLOCKS_CLK_ADC_DIV_INT_LSB;
    CLOCKS->CLK_ADC_CTRL = CLOCKS_CLK_ADC_CTRL_ENABLE_BITS; /* PLL_USB */

    unreset_blocks(RESETS_RESET_BITS);

    /* clk_ref is 12 MHz, so twelve of it are the microsecond. */
    TICKS->TIMER0_CYCLES = 12u;
    TICKS->TIMER0_CTRL = TICKS_TIMER0_CTRL_ENABLE_BITS;
    TICKS->TIMER1_CYCLES = 12u;
    TICKS->TIMER1_CTRL = TICKS_TIMER0_CTRL_ENABLE_BITS;
    TICKS->WATCHDOG_CYCLES = 12u;
    TICKS->WATCHDOG_CTRL = TICKS_TIMER0_CTRL_ENABLE_BITS;
    TICKS->RISCV_CYCLES = 12u; /* SIO's MTIME, whichever core reads it */
    TICKS->RISCV_CTRL = TICKS_TIMER0_CTRL_ENABLE_BITS;
}

/* ------------------------------------------------------------------ */
/* Flash                                                               */
/* ------------------------------------------------------------------ */

/*
 * How the flash is read decides what the translator costs, and nothing
 * else here comes near it: an interpreter's loop and translated code fit
 * the 16 KB cache or live in SRAM, but translating one block runs through
 * more code than the cache holds, and each miss is a transaction on the
 * flash's wires. The boot ROM leaves the slowest that works everywhere --
 * two data lines at 50 MHz and a command byte in front of every read.
 * This asks for four at 75, and no command byte.
 * docs/rp2350/README.md has the figures of both.
 *
 * Quad reads need the flash's QE bit, which this board's chip ships
 * clear (the boot ROM tries quad first, and fell back). It is set by the
 * *volatile* form of the status write, 50h then 31h: gone at power-off,
 * and no wear on a register rated for as many writes as a sector.
 *
 * Nothing in it may be fetched from the flash, so it runs from SRAM and
 * calls nothing. Interrupts are off: every vector leads to the flash.
 */
#define FLASH_READ_SR1 0x05u
#define FLASH_READ_SR2 0x35u
#define FLASH_WRITE_SR2 0x31u
#define FLASH_VOLATILE_WREN 0x50u
#define FLASH_QUAD_READ 0xEBu
#define FLASH_CONTINUOUS 0xA0u /* the mode byte: the next read has no command */
#define FLASH_SR2_QE 0x02u

/*
 * 75 MHz, which this board's Puya P25Q32 (JEDEC 85 60 16) and the usual
 * Winbond take for this command. The boot ROM's other times are kept --
 * the chip deselected for 7 cycles and a bit between two reads above all.
 */
#define FLASH_CLKDIV 2u
#define FLASH_RXDELAY 2u

/*
 * Direct mode, at 5 MHz, once the controller has let go of the chip: it
 * keeps it selected for 64 cycles after a read in case the next follows
 * on, and its registers may only change while it is idle (12.14.6).
 * BUSY covers that wait, and only this mode shows it.
 */
static inline __attribute__((always_inline)) void flash_direct(void)
{
    QMI->DIRECT_CSR = (30u << QMI_DIRECT_CSR_CLKDIV_LSB) |
                      QMI_DIRECT_CSR_EN_BITS | QMI_DIRECT_CSR_AUTO_CS0N_BITS;
    while ((QMI->DIRECT_CSR & QMI_DIRECT_CSR_BUSY_BITS) != 0u) {
    }
}

static inline __attribute__((always_inline)) void flash_mapped(void)
{
    QMI->DIRECT_CSR = 30u << QMI_DIRECT_CSR_CLKDIV_LSB;
}

/* Send `n` bytes over one wire with the chip selected, and return what
 * came back with the last. */
static inline __attribute__((always_inline)) uint32_t
flash_command(const uint8_t *tx, unsigned n)
{
    uint32_t rx = 0u;

    for (unsigned i = 0; i < n; i++) {
        QMI->DIRECT_TX = tx[i];
    }
    while ((QMI->DIRECT_CSR & QMI_DIRECT_CSR_BUSY_BITS) != 0u) {
    }
    for (unsigned i = 0; i < n; i++) {
        rx = QMI->DIRECT_RX;
    }
    return rx & 0xFFu;
}

static inline __attribute__((always_inline)) uint32_t flash_status(uint8_t cmd)
{
    const uint8_t tx[2] = {cmd, 0u};

    return flash_command(tx, 2u);
}

/*
 * The read format, changed between two reads. These registers are on one
 * bus of the core and the flash is on the other, so a read may overtake
 * the write before it without the barrier.
 */
static inline __attribute__((always_inline)) void
flash_format(uint32_t timing, uint32_t rfmt, uint32_t rcmd)
{
    flash_direct();
    flash_mapped();
    QMI->M0_TIMING = timing;
    QMI->M0_RFMT = rfmt;
    QMI->M0_RCMD = rcmd;
    __DSB();
}

/*
 * The words compared before and after, the vector table's -- and never
 * one after the word before it. Reads that follow on are one transaction
 * on the wires, so 32 words in order said nothing about the time the
 * chip wants between two: with none set, that check passed and the first
 * jump fetched noise.
 */
#define FLASH_CHECK_WORDS 32u

__attribute__((section(".ramfunc"), noinline, long_call)) static void
flash_init(void)
{
    /* Past the cache: what the wires say, not what it kept. */
    volatile const uint32_t *const wires =
        (volatile const uint32_t *)XIP_NOCACHE_NOALLOC_BASE;
    volatile uint32_t *const sd = &PADS_QSPI->GPIO_QSPI_SD0;
    uint32_t before[FLASH_CHECK_WORDS];
    uint32_t wrong = 0u;

    for (unsigned i = 0; i < FLASH_CHECK_WORDS; i++) {
        before[i] = wires[i];
    }

    __disable_irq();

    flash_direct();

    uint32_t sr2 = flash_status(FLASH_READ_SR2);

    if ((sr2 & FLASH_SR2_QE) == 0u) {
        const uint8_t enable = FLASH_VOLATILE_WREN;
        const uint8_t write[2] = {FLASH_WRITE_SR2,
                                  (uint8_t)(sr2 | FLASH_SR2_QE)};

        (void)flash_command(&enable, 1u);
        (void)flash_command(write, 2u);
        while ((flash_status(FLASH_READ_SR1) & 1u) != 0u) {
        }
        sr2 = flash_status(FLASH_READ_SR2);
    }
    flash_mapped();

    if ((sr2 & FLASH_SR2_QE) != 0u) {
        const uint32_t timing = QMI->M0_TIMING;
        const uint32_t rfmt = QMI->M0_RFMT;
        const uint32_t rcmd = QMI->M0_RCMD;
        const uint32_t quad =
            (QMI_M0_RFMT_ADDR_WIDTH_VALUE_Q << QMI_M0_RFMT_ADDR_WIDTH_LSB) |
            (QMI_M0_RFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M0_RFMT_SUFFIX_WIDTH_LSB) |
            (QMI_M0_RFMT_DUMMY_WIDTH_VALUE_Q << QMI_M0_RFMT_DUMMY_WIDTH_LSB) |
            (QMI_M0_RFMT_DATA_WIDTH_VALUE_Q << QMI_M0_RFMT_DATA_WIDTH_LSB) |
            (QMI_M0_RFMT_SUFFIX_LEN_VALUE_8 << QMI_M0_RFMT_SUFFIX_LEN_LSB) |
            (QMI_M0_RFMT_DUMMY_LEN_VALUE_16 << QMI_M0_RFMT_DUMMY_LEN_LSB);

        /* A faster clock wants the pads as the SDK sets them for it:
         * 8 mA and a fast edge out, no Schmitt trigger in. */
        PADS_QSPI->GPIO_QSPI_SCLK = (2u << PADS_QSPI_GPIO_QSPI_SCLK_DRIVE_LSB) |
                                    PADS_QSPI_GPIO_QSPI_SCLK_SLEWFAST_BITS;
        for (unsigned i = 0; i < 4u; i++) {
            reg_clear(&sd[i], PADS_QSPI_GPIO_QSPI_SD0_SCHMITT_BITS);
        }

        /* With its command byte still, and the mode byte that says the
         * next read has none: this one read arms it. */
        flash_format((timing & ~(QMI_M0_TIMING_RXDELAY_BITS |
                                 QMI_M0_TIMING_CLKDIV_BITS)) |
                         (FLASH_RXDELAY << QMI_M0_TIMING_RXDELAY_LSB) |
                         (FLASH_CLKDIV << QMI_M0_TIMING_CLKDIV_LSB),
                     quad | QMI_M0_RFMT_PREFIX_LEN_BITS,
                     (FLASH_CONTINUOUS << QMI_M0_RCMD_SUFFIX_LSB) |
                         (FLASH_QUAD_READ << QMI_M0_RCMD_PREFIX_LSB));
        (void)wires[0];
        flash_format(QMI->M0_TIMING, quad, QMI->M0_RCMD);
        for (unsigned i = 0; i < FLASH_CHECK_WORDS; i++) {
            const unsigned at = (i * 13u) % FLASH_CHECK_WORDS;

            wrong |= wires[at] ^ before[at];
        }

        if (wrong != 0u) {
            /* Not this chip, or not at this rate. Eight clocks with the
             * first wire high are a read whose mode byte asks for
             * nothing, so commands work again; and then as it was. */
            const uint8_t leave = 0xFFu;

            flash_direct();
            (void)flash_command(&leave, 1u);
            flash_mapped();
            flash_format(timing, rfmt, rcmd);
        }
    }
    __enable_irq();
}

/* ------------------------------------------------------------------ */
/* Console                                                             */
/* ------------------------------------------------------------------ */

/*
 * SEGGER's Real Time Transfer: a block of memory the debugger finds by
 * its name or its first sixteen bytes and then reads while the core
 * runs. The layout is the format, so it is not ours to choose; the code
 * is, and is these forty lines rather than SEGGER's.
 *
 * One ring up, one down. A ring is empty when the two offsets are equal,
 * so it holds one byte less than its size.
 */
typedef struct {
    const char *name;
    uint8_t *buf;
    uint32_t size;
    volatile uint32_t wr;
    volatile uint32_t rd;
    uint32_t flags;
} rtt_ring_t;

typedef struct {
    char id[16];
    int32_t up_count;
    int32_t down_count;
    rtt_ring_t up[1];
    rtt_ring_t down[1];
} rtt_block_t;

#define RTT_UP_SIZE 4096u
#define RTT_DOWN_SIZE 256u

/* The name is what a debugger that has the ELF looks for. */
__attribute__((used)) rtt_block_t _SEGGER_RTT;
static uint8_t g_rtt_up[RTT_UP_SIZE];
static uint8_t g_rtt_down[RTT_DOWN_SIZE];

static bool g_rtt_unread; /* the ring filled and nobody came */

static void console_init(void)
{
    static const char id[16] = "SEGGER RTT";
    rtt_block_t *const b = &_SEGGER_RTT;

    b->up_count = 1;
    b->down_count = 1;
    b->up[0] = (rtt_ring_t){.name = "Terminal",
                            .buf = g_rtt_up,
                            .size = RTT_UP_SIZE,
                            .flags = 2u /* the writer waits for room */};
    b->down[0] = (rtt_ring_t){
        .name = "Terminal", .buf = g_rtt_down, .size = RTT_DOWN_SIZE};

    /* The identifier last: a debugger that finds it finds the rest. */
    __DMB();
    for (unsigned i = 0; i < sizeof(id); i++) {
        ((volatile char *)b->id)[i] = id[i];
    }
}

/*
 * A full ring waits for its reader a tenth of a second, once. Then
 * nobody is reading, and the bytes are dropped until somebody moves the
 * read offset: a board with no debugger attached runs its guest at full
 * speed, and one whose debugger comes late loses only what it missed.
 *
 * A count of turns, not of cycles: this must end before the cycle
 * counter runs and after a debugger has stopped it. Each is a load from
 * SRAM, a compare and a branch, about eight cycles.
 */
#define RTT_WAIT_TURNS (150000000u / 10u / 8u)

static void ring_put(uint8_t c)
{
    rtt_ring_t *const up = &_SEGGER_RTT.up[0];
    const uint32_t wr = up->wr;
    const uint32_t next = (wr + 1u) % RTT_UP_SIZE;

    if (up->rd == next) {
        if (g_rtt_unread) {
            return;
        }
        for (uint32_t turns = RTT_WAIT_TURNS; up->rd == next; turns--) {
            if (turns == 0u) {
                g_rtt_unread = true;
                return;
            }
        }
    }
    g_rtt_unread = false;
    g_rtt_up[wr] = c;
    __DMB(); /* the byte before the offset that offers it */
    up->wr = next;
}

/*
 * From either core, where both are at work -- but one that has faulted or
 * given up asks nobody: the other may have the lock, and for ever if the
 * same thing stopped it.
 */
#if EMU_SMP
static volatile bool g_giving_up;
#endif

void board_console_putc(uint8_t c)
{
#if EMU_SMP
    static emu_lock_t lock = EMU_LOCK_INIT;

    if (__get_IPSR() == 0u && !g_giving_up) {
        emu_lock(&lock);
        ring_put(c);
        emu_unlock(&lock);
        return;
    }
#endif
    ring_put(c);
}

bool board_console_rx_ready(void)
{
    return _SEGGER_RTT.down[0].rd != _SEGGER_RTT.down[0].wr;
}

int board_console_getc(void)
{
    rtt_ring_t *const down = &_SEGGER_RTT.down[0];
    const uint32_t rd = down->rd;

    if (rd == down->wr) {
        return -1;
    }
    const uint8_t c = g_rtt_down[rd];
    __DMB(); /* the byte out before its place is given back */
    down->rd = (rd + 1u) % RTT_DOWN_SIZE;
    return (int)c;
}

/* The debugger writes whole bytes into a ring it knows the room of:
 * nothing to arm, and nothing to overrun. */
void board_console_rx_irq_enable(void)
{
}

uint32_t board_console_rx_overruns(void)
{
    return 0u;
}

/* ------------------------------------------------------------------ */
/* The entropy source                                                  */
/* ------------------------------------------------------------------ */

/*
 * The TRNG (12.12): Arm's CryptoCell block, which samples a ring
 * oscillator, takes the bias out (von Neumann) and checks what is left
 * three ways before it gives out 192 bits. Used as Arm documents it, its
 * checks on, and not as the boot ROM does -- raw samples into SHA-256 --
 * since `seed` promises entropy and not a hash of unknown input.
 *
 * **Never blocks.** A block of 192 bits takes the generator about a
 * millisecond, so a poll that finds none ready says WAIT, which the
 * guest's loop expects. Each block is twelve answers, and no half-word is
 * handed out twice.
 *
 * The guest's window reaches the TRNG too (platform.c), on the terms the
 * STM32s' has: a guest that reads its registers takes bits this source
 * then never sees, and nothing worse.
 */
/*
 * Between two samples of the oscillator, and which oscillator. The
 * datasheet's "20-25" for a chain of 0 or 1 is refused by the checks
 * here 29 times of 40 and 40 of 40; 100 still 106 times of 300 and 2;
 * 200 never in 1,200 blocks, at a millisecond a block.
 */
#define TRNG_SAMPLE_CLOCKS 200u
#define TRNG_CHAIN 1u
#define TRNG_HALVES 12u

static uint32_t g_trng_pool[TRNG_HALVES / 2u];
static unsigned g_trng_left;

static void trng_start(void)
{
    TRNG->TRNG_SW_RESET = 1u;
    /* A fixed delay is wanted here, and two reads are the boot ROM's. */
    (void)TRNG->TRNG_SW_RESET;
    (void)TRNG->TRNG_SW_RESET;
    TRNG->RNG_ICR = 0xFFFFFFFFu;
    TRNG->TRNG_CONFIG = TRNG_CHAIN;
    TRNG->TRNG_DEBUG_CONTROL = 0u; /* every check on */
    TRNG->SAMPLE_CNT1 = TRNG_SAMPLE_CLOCKS;
    TRNG->RND_SOURCE_ENABLE = 1u;
}

static emu_entropy_t rp2350_entropy(uint16_t *out)
{
    if (g_trng_left == 0u) {
        const uint32_t isr = TRNG->RNG_ISR;

        if ((isr & (TRNG_RNG_ISR_AUTOCORR_ERR_BITS | TRNG_RNG_ISR_CRNGT_ERR_BITS |
                    TRNG_RNG_ISR_VN_ERR_BITS)) != 0u) {
            /* It refused what it had. Zkr's name for that is BIST; the
             * autocorrelation error only a reset clears. */
            trng_start();
            return EMU_ENTROPY_TESTING;
        }
        if ((isr & TRNG_RNG_ISR_EHR_VALID_BITS) == 0u) {
            return EMU_ENTROPY_WAIT;
        }
        volatile const uint32_t *const ehr = &TRNG->EHR_DATA0;
        for (unsigned i = 0; i < TRNG_HALVES / 2u; i++) {
            g_trng_pool[i] = ehr[i]; /* the last read starts the next */
        }
        TRNG->RNG_ICR = TRNG_RNG_ISR_EHR_VALID_BITS;
        g_trng_left = TRNG_HALVES;
    }

    g_trng_left--;
    const uint32_t w = g_trng_pool[g_trng_left / 2u];
    *out = (uint16_t)((g_trng_left & 1u) != 0u ? w >> 16 : w);
    return EMU_ENTROPY_OK;
}

emu_entropy_fn board_entropy_source(void)
{
    trng_start();
    return rp2350_entropy;
}

/* ------------------------------------------------------------------ */
/* Cycle counter, identity                                             */
/* ------------------------------------------------------------------ */

static void dwt_init(void)
{
    DCB->DEMCR |= DCB_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0u;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

uint32_t board_cycles(void)
{
    return DWT->CYCCNT;
}

const char *board_name(void)
{
    return "Cortex-M33";
}

uint32_t board_clock_hz(void)
{
    return SystemCoreClock;
}

void board_hw_init(void)
{
    clock_init();
    flash_init();
    console_init();
    dwt_init();
}

/* The one LED is a WS2812, a serial protocol of its own on GPIO 16: the
 * guest's to drive, and nothing here has a link to show on it. */
void board_led_toggle(board_led_t led)
{
    (void)led;
}

/* And so there is no pin to be one of an RH850's. */
void board_pins_start(struct emu_pins *pins)
{
    (void)pins;
}

void board_wfi(void)
{
    __WFI();
}

void board_fatal(int *status)
{
    (void)status;

    /* What was said is in the ring, and a debugger reads that from a
     * core that has stopped as well as from one that runs. */
    __disable_irq();
    for (;;) {
    }
}

/* ------------------------------------------------------------------ */
/* The guest-image arena: this board has none                          */
/* ------------------------------------------------------------------ */

/*
 * There are megabytes of flash free, and nothing to fill them with: an
 * upload arrives over the network, and this port has no link for one. A
 * size of zero is the whole of how a board declines.
 */
uintptr_t board_flash_arena_base(void)
{
    return 0u;
}
uint32_t board_flash_arena_size(void)
{
    return 0u;
}
uintptr_t board_flash_arena_begin(void)
{
    return 0u;
}
void board_flash_arena_commit(uint32_t len)
{
    (void)len;
}
bool board_flash_arena_reset(void)
{
    return false;
}
uint32_t board_flash_last_error(void)
{
    return 0u;
}

bool board_flash_write(uintptr_t addr, const void *data, uint32_t len)
{
    (void)addr;
    (void)data;
    (void)len;
    return false;
}
