/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eth.c - the N6's own Ethernet controller, as the stack's link
 * (-DEMU_NET_LINK=eth): RM0486 chapter 76, and the Nucleo-N657X0-Q's PHY on
 * RMII (UM3417, table 10).
 *
 * The F746's file (../stm32f746/eth.c) with another generation of controller in
 * it: the same two rings behind the D-cache, each descriptor a cache line of its
 * own, with what this one does differently:
 *
 *   - a ring goes to the descriptor *before* the one that the tail register
 *     names, so that one of each is never the DMA's (76.10.2), and each has four
 *     at least (76.9.1);
 *   - a descriptor is four words, and what it skips to the next is set (DSL);
 *   - a descriptor that the DMA gives back has lost its buffer's address;
 *   - it is a master on a bus that asks who one is. Out of reset the
 *     memories answer the secure, privileged domain of the processor alone, and
 *     the controller is made one of that (RIFSC).
 */
#include "stm32n6xx_hal.h"

#include "board.h"
#include "emu_ether.h"
#include "phy.h"

#include <string.h>

#define RX_FRAMES 8u /* seven at a time the DMA's */
#define TX_FRAMES 4u /* and three */
#define LINE 32u
#define BUFFER 1536u /* the longest frame and its FCS, in whole lines */

typedef struct {
    volatile uint32_t d0; /* the buffer, while it is the DMA's */
    volatile uint32_t d1;
    volatile uint32_t d2;
    volatile uint32_t d3; /* whose it is, and how it went */
    uint32_t skipped[4];
} __attribute__((aligned(LINE))) desc_t;

_Static_assert(sizeof(desc_t) == LINE, "a descriptor is a cache line");

#define D3_OWN (1u << 31) /* the DMA's */
#define D3_FIRST (1u << 29)
#define D3_LAST (1u << 28)

#define RX3_TELL (1u << 30) /* an interrupt when it is done */
#define RX3_BUFFER (1u << 24) /* d0 is one */
#define RX3_CONTEXT (1u << 30)
#define RX3_ERROR (1u << 15)
#define RX3_LENGTH(d) ((d) & 0x7FFFu)

/* In double words, from the end of one to the start of the next. */
#define SKIP ((LINE - 16u) / 8u)

/* The linker script has them beside the guest's memory and nothing clears
 * them: rings_init writes every descriptor. */
#define NETRAM __attribute__((section(".netram"), aligned(LINE)))

static NETRAM desc_t g_rxd[RX_FRAMES];
static NETRAM desc_t g_txd[TX_FRAMES];
static NETRAM uint8_t g_rxb[RX_FRAMES][BUFFER];
static NETRAM uint8_t g_txb[TX_FRAMES][BUFFER];
static unsigned g_rx_at, g_tx_at;

static phy_t g_phy;
static emu_ether_link_t g_link; /* what the MAC is set to */
static uint32_t g_dropped;
static volatile bool g_arrived; /* since rx() last found none */

#define CH (&ETH1->DMA_CH[0])
#define QUEUE (&ETH1->MTL_QUEUE[0])

static void clean(volatile void *p, uint32_t len)
{
    SCB_CleanDCache_by_Addr((uint32_t *)(uintptr_t)p, (int32_t)len);
}

static void discard(volatile void *p, uint32_t len)
{
    SCB_InvalidateDCache_by_Addr((uint32_t *)(uintptr_t)p, (int32_t)len);
}

static void wait_us(uint32_t us)
{
    const uint32_t since = board_cycles();
    const uint32_t most = us * (board_clock_hz() / 1000000u);

    while ((board_cycles() - since) < most) {
    }
}

/* ------------------------------------------------------------------ */
/* The two wires to the PHY                                            */
/* ------------------------------------------------------------------ */

#define MDIO_DIV102 (4u << ETH_MACMDIOAR_CR_Pos) /* HCLK, 200 MHz: 2.0 MHz */
#define MDIO_WRITE (1u << ETH_MACMDIOAR_GOC_Pos)
#define MDIO_READ (3u << ETH_MACMDIOAR_GOC_Pos)

static bool mdio(uint8_t phy, uint8_t reg, uint32_t what)
{
    ETH1->MACMDIOAR = ((uint32_t)phy << ETH_MACMDIOAR_PA_Pos) |
                      ((uint32_t)reg << ETH_MACMDIOAR_RDA_Pos) | MDIO_DIV102 |
                      what | ETH_MACMDIOAR_GB;

    /* 64 periods: 33 us. */
    for (unsigned k = 0u; k < 100u; k++) {
        if ((ETH1->MACMDIOAR & ETH_MACMDIOAR_GB) == 0u) {
            return true;
        }
        wait_us(1u);
    }
    return false;
}

static bool mdio_read(uint8_t phy, uint8_t reg, uint16_t *value)
{
    if (!mdio(phy, reg, MDIO_READ)) {
        return false;
    }
    *value = (uint16_t)ETH1->MACMDIODR;
    return true;
}

static bool mdio_write(uint8_t phy, uint8_t reg, uint16_t value)
{
    ETH1->MACMDIODR = value;
    return mdio(phy, reg, MDIO_WRITE);
}

/* ------------------------------------------------------------------ */
/* Bring-up                                                            */
/* ------------------------------------------------------------------ */

static void pins_init(void)
{
    GPIO_InitTypeDef g = {0};

    __HAL_RCC_GPIOF_CLK_ENABLE();
    __HAL_RCC_GPIOG_CLK_ENABLE();

    g.Mode = GPIO_MODE_AF_PP;
    g.Pull = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF11_ETH1;

    /* MDIO, REF_CLK, CRS_DV, TX_EN, TXD0, TXD1, RXD0, RXD1 */
    g.Pin = GPIO_PIN_4 | GPIO_PIN_7 | GPIO_PIN_10 | GPIO_PIN_11 | GPIO_PIN_12 |
            GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15;
    HAL_GPIO_Init(GPIOF, &g);
    g.Pin = GPIO_PIN_11; /* MDC */
    HAL_GPIO_Init(GPIOG, &g);
}

static void rx_fill(unsigned k)
{
    g_rxd[k].d0 = (uint32_t)(uintptr_t)g_rxb[k];
    g_rxd[k].d1 = 0u;
    g_rxd[k].d2 = 0u;
    g_rxd[k].d3 = D3_OWN | RX3_TELL | RX3_BUFFER;
}

static void rings_init(void)
{
    memset(g_rxd, 0, sizeof(g_rxd));
    memset(g_txd, 0, sizeof(g_txd));
    for (unsigned k = 0u; k < RX_FRAMES; k++) {
        rx_fill(k);
    }
    g_rx_at = 0u;
    g_tx_at = 0u;
    clean(g_rxd, sizeof(g_rxd));
    clean(g_txd, sizeof(g_txd));
    /* Whatever of the buffers is in the cache and dirty would be written over
     * a frame. */
    SCB_CleanInvalidateDCache_by_Addr((uint32_t *)(uintptr_t)g_rxb,
                                      (int32_t)sizeof(g_rxb));

    CH->DMACTXRLR = TX_FRAMES - 1u;
    CH->DMACRXRLR = RX_FRAMES - 1u;
    CH->DMACTXDLAR = (uint32_t)(uintptr_t)g_txd;
    CH->DMACRXDLAR = (uint32_t)(uintptr_t)g_rxd;
    CH->DMACTXDTPR = (uint32_t)(uintptr_t)g_txd;
    CH->DMACRXDTPR = (uint32_t)(uintptr_t)&g_rxd[RX_FRAMES - 1u];
}

static bool ether_init(const uint8_t mac[6], const char **why)
{
    const RIMC_MasterConfig_t ours = {
        .MasterCID = RIF_CID_1,
        .SecPriv = RIF_ATTRIBUTE_SEC | RIF_ATTRIBUTE_PRIV,
    };

    __HAL_RCC_RIFSC_CLK_ENABLE();
    HAL_RIF_RIMC_ConfigMasterAttributes(RIF_MASTER_INDEX_ETH1, &ours);
    HAL_RIF_RISC_SetSlaveSecureAttributes(
        RIF_RISC_PERIPH_INDEX_ETH1, RIF_ATTRIBUTE_SEC | RIF_ATTRIBUTE_PRIV);

    /* RMII, on the PHY's own 50 MHz, is chosen with the controller in reset
     * and its clocks off (RCC_CCIPR2's note). */
    __HAL_RCC_ETH1_CLK_DISABLE();
    __HAL_RCC_ETH1MAC_CLK_DISABLE();
    __HAL_RCC_ETH1TX_CLK_DISABLE();
    __HAL_RCC_ETH1RX_CLK_DISABLE();
    __HAL_RCC_ETH1_FORCE_RESET();
    MODIFY_REG(RCC->CCIPR2,
               RCC_CCIPR2_ETH1SEL | RCC_CCIPR2_ETH1REFCLKSEL,
               4u << RCC_CCIPR2_ETH1SEL_Pos);
    (void)RCC->CCIPR2;
    pins_init();
    __HAL_RCC_ETH1_RELEASE_RESET();
    __HAL_RCC_ETH1_CLK_ENABLE();
    __HAL_RCC_ETH1MAC_CLK_ENABLE();
    __HAL_RCC_ETH1TX_CLK_ENABLE();
    __HAL_RCC_ETH1RX_CLK_ENABLE();

    /* A board with no guest to run sleeps until a frame comes: what brings it
     * stays awake, and out of reset nothing does. */
    __HAL_RCC_ETH1_CLK_SLEEP_ENABLE();
    __HAL_RCC_ETH1MAC_CLK_SLEEP_ENABLE();
    __HAL_RCC_ETH1TX_CLK_SLEEP_ENABLE();
    __HAL_RCC_ETH1RX_CLK_SLEEP_ENABLE();
    __HAL_RCC_AXISRAM1_MEM_CLK_SLEEP_ENABLE();
    __HAL_RCC_AXISRAM2_MEM_CLK_SLEEP_ENABLE();

    g_phy.read = mdio_read;
    g_phy.write = mdio_write;
    *why = phy_init(&g_phy);
    if (*why != NULL) {
        return false;
    }

    /* It comes out of its reset with the PHY's 50 MHz and not without. */
    ETH1->DMAMR |= ETH_DMAMR_SWR;
    for (unsigned k = 0u; (ETH1->DMAMR & ETH_DMAMR_SWR) != 0u; k++) {
        if (k == 1000u) {
            *why = "no reference clock from the PHY";
            return false;
        }
        wait_us(10u);
    }

    /* The bus: bursts of 4, 8 or 16 of its words, aligned. */
    ETH1->DMASBMR = ETH_DMASBMR_AAL | ETH_DMASBMR_BLEN16 | ETH_DMASBMR_BLEN8 |
                    ETH_DMASBMR_BLEN4 |
                    (3u << ETH_DMASBMR_RD_OSR_LMT_Pos) |
                    (3u << ETH_DMASBMR_WR_OSR_LMT_Pos);
    rings_init();
    CH->DMACCR = SKIP << ETH_DMACxCR_DSL_Pos;
    CH->DMACTXCR = 32u << ETH_DMACxTXCR_TXPBL_Pos;
    CH->DMACRXCR =
        (32u << ETH_DMACxRXCR_RXPBL_Pos) | (BUFFER << ETH_DMACxRXCR_RBSZ_Pos);

    /* One queue each way, and whole frames in it: the RAM is shared with a
     * guest's DMA. In units of 256 bytes, less one. */
    QUEUE->MTLTXQOMR = (7u << ETH_MTLTXQxOMR_TQS_Pos) |
                       (2u << ETH_MTLTXQxOMR_TXQEN_Pos) | ETH_MTLTXQxOMR_TSF;
    QUEUE->MTLRXQOMR = (15u << ETH_MTLRXQxOMR_RQS_Pos) | ETH_MTLRXQxOMR_RSF;
    ETH1->MTLRXQDMAMR = 0u;
    ETH1->MACRXQC0R = 2u << ETH_MACRXQC0R_RXQ0EN_Pos;

    ETH1->MACA0HR = ((uint32_t)mac[5] << 8) | mac[4];
    ETH1->MACA0LR = ((uint32_t)mac[3] << 24) | ((uint32_t)mac[2] << 16) |
                    ((uint32_t)mac[1] << 8) | mac[0];
    /* What is for it and what is for all, and not what is for some; flow
     * control is off, and so is every counter's interrupt. */
    ETH1->MACPFR = 0u;
    ETH1->MMCRIMR = 0xFFFFFFFFu;
    ETH1->MMCTIMR = 0xFFFFFFFFu;

    /* The FCS is taken off; 100 and full until the PHY says another. */
    g_link = (emu_ether_link_t){false, true, 100u};
    ETH1->MACCR = ETH_MACCR_CST | ETH_MACCR_ACS | ETH_MACCR_PS | ETH_MACCR_FES |
                  ETH_MACCR_DM;

    CH->DMACSR = 0xFFFFFFFFu;
    CH->DMACIER = ETH_DMACxIER_NIE | ETH_DMACxIER_RIE;
    NVIC_ClearPendingIRQ(ETH1_IRQn);
    NVIC_EnableIRQ(ETH1_IRQn);
    CH->DMACTXCR |= ETH_DMACxTXCR_ST;
    CH->DMACRXCR |= ETH_DMACxRXCR_SR;
    ETH1->MACCR |= ETH_MACCR_TE | ETH_MACCR_RE;
    return true;
}

void ETH1_IRQHandler(void)
{
    CH->DMACSR = ETH_DMACxSR_NIS | ETH_DMACxSR_RI;
    (void)CH->DMACSR; /* the line is down before the handler returns */
    g_arrived = true;
}

/* ------------------------------------------------------------------ */
/* Frames                                                              */
/* ------------------------------------------------------------------ */

static bool ether_rx_ready(void)
{
    return g_arrived;
}

/* A descriptor back to the DMA, which may use those before it. */
static void rx_give(void)
{
    const unsigned k = g_rx_at;

    discard(g_rxb[k], BUFFER);
    rx_fill(k);
    clean(&g_rxd[k], sizeof(g_rxd[k]));
    __DSB();
    CH->DMACRXDTPR = (uint32_t)(uintptr_t)&g_rxd[k];
    g_rx_at = (k + 1u) % RX_FRAMES;
}

static const uint8_t *ether_rx(uint32_t *len)
{
    /* Before the ring is looked at: what comes after is told again. */
    g_arrived = false;
    __DMB();
    for (;;) {
        desc_t *const d = &g_rxd[g_rx_at];

        discard(d, sizeof(*d));

        const uint32_t d3 = d->d3;

        if ((d3 & D3_OWN) != 0u) {
            return NULL;
        }
        if ((d3 & (RX3_CONTEXT | RX3_ERROR | D3_FIRST | D3_LAST)) ==
            (D3_FIRST | D3_LAST)) {
            *len = RX3_LENGTH(d3);
            discard(g_rxb[g_rx_at], *len);
            return g_rxb[g_rx_at];
        }
        rx_give(); /* damaged, or longer than a frame is */
    }
}

static bool tx_busy(unsigned k)
{
    discard(&g_txd[k], sizeof(g_txd[k]));
    return (g_txd[k].d3 & D3_OWN) != 0u;
}

static uint8_t *ether_tx(void)
{
    /* The one behind it as well: with every one of them its own, the tail is
     * where the DMA is, which is how it is told that it has none. */
    return (tx_busy(g_tx_at) || tx_busy((g_tx_at + 1u) % TX_FRAMES))
               ? NULL
               : g_txb[g_tx_at];
}

static void ether_tx_send(uint32_t len)
{
    desc_t *const d = &g_txd[g_tx_at];

    clean(g_txb[g_tx_at], len);
    d->d0 = (uint32_t)(uintptr_t)g_txb[g_tx_at];
    d->d1 = 0u;
    d->d2 = len;
    d->d3 = D3_OWN | D3_FIRST | D3_LAST | len;
    clean(d, sizeof(*d));
    __DSB();
    g_tx_at = (g_tx_at + 1u) % TX_FRAMES;
    CH->DMACTXDTPR = (uint32_t)(uintptr_t)&g_txd[g_tx_at];
}

static emu_ether_link_t ether_link(void)
{
    const emu_ether_link_t l = phy_link(&g_phy);

    if (l.up && (l.mbps != g_link.mbps || l.full != g_link.full)) {
        uint32_t cr = ETH1->MACCR & ~(ETH_MACCR_FES | ETH_MACCR_DM);

        cr |= (l.mbps == 100u) ? ETH_MACCR_FES : 0u;
        cr |= l.full ? ETH_MACCR_DM : 0u;
        ETH1->MACCR = cr;
    }
    if (l.up) {
        g_link = l;
    }
    return l;
}

static uint32_t ether_dropped(void)
{
    /* Cleared by being read: frames with no descriptor, and with no room in
     * the controller's own memory. */
    g_dropped += (CH->DMACMFCR & ETH_DMACxMFCR_MFC) +
                 (QUEUE->MTLRXQMPOCR & ETH_MTLRXQxMPOCR_OVFPKTCNT);
    return g_dropped;
}

/* The second of its four, and what is for some. */
static void ether_also(const uint8_t mac[6])
{
    ETH1->MACA1HR = ETH_MACAxHR_AE | ((uint32_t)mac[5] << 8) | mac[4];
    ETH1->MACA1LR = ((uint32_t)mac[3] << 24) | ((uint32_t)mac[2] << 16) |
                    ((uint32_t)mac[1] << 8) | mac[0];
    ETH1->MACPFR = ETH_MACPFR_PM;
}

const emu_ether_ops_t board_ether = {
    .name = "Ethernet",
    .init = ether_init,
    .rx_ready = ether_rx_ready,
    .also = ether_also,
    .rx = ether_rx,
    .rx_done = rx_give,
    .tx = ether_tx,
    .tx_send = ether_tx_send,
    .link = ether_link,
    .dropped = ether_dropped,
};
