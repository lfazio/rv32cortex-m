/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eth.c - the F746's own Ethernet controller, as the stack's link
 * (-DEMU_NET_LINK=eth): RM0385 chapter 38, and the LAN8742A of the
 * Nucleo-144 on RMII (UM1974, table 11).
 *
 * Two rings of descriptors, with a buffer behind each. They are in ordinary
 * RAM, behind the D-cache, and the DMA is not: so a descriptor is a cache line
 * of its own (the enhanced format's eight words), a buffer a whole number of
 * them, and each belongs at any time to one of the two. What is given to the
 * DMA is cleaned out first, and what it gives back is discarded before it is
 * read.
 */
#include "stm32f7xx_hal.h"

#include "board.h"
#include "emu_ether.h"
#include "phy.h"

#include <string.h>

/* Four frames: what arrives while a guest has its slice and the stack has not
 * been asked. ether_dropped() says when they were too few. */
#define RX_FRAMES 4u
#define TX_FRAMES 2u
#define LINE 32u
#define BUFFER 1536u /* the longest frame and its FCS, in whole lines */

typedef struct {
    volatile uint32_t d0; /* whose it is, and how it went */
    volatile uint32_t d1; /* the buffer's size */
    volatile uint32_t buf;
    volatile uint32_t next;
    volatile uint32_t more[4]; /* checksums and time stamps: not asked for */
} __attribute__((aligned(LINE))) desc_t;

_Static_assert(sizeof(desc_t) == LINE, "a descriptor is a cache line");

#define D0_OWN (1u << 31) /* the DMA's */

#define TX0_LAST (1u << 29)
#define TX0_FIRST (1u << 28)
#define TX0_CHAINED (1u << 20)

#define RX0_LENGTH(d) (((d) >> 16) & 0x3FFFu)
#define RX0_ERROR (1u << 15)
#define RX0_FIRST (1u << 9)
#define RX0_LAST (1u << 8)
#define RX1_CHAINED (1u << 14)

static desc_t g_rxd[RX_FRAMES];
static desc_t g_txd[TX_FRAMES];
static uint8_t g_rxb[RX_FRAMES][BUFFER] __attribute__((aligned(LINE)));
static uint8_t g_txb[TX_FRAMES][BUFFER] __attribute__((aligned(LINE)));
static unsigned g_rx, g_tx;

static phy_t g_phy;
static emu_ether_link_t g_link; /* what the MAC is set to */
static uint32_t g_dropped;

/* A frame has arrived since rx() last found none: the interrupt's to say, so
 * that the run loop reads a word and not a descriptor, and so that a board
 * asleep between two guests wakes. */
static volatile bool g_arrived;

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

/*
 * A write to one of the MAC's registers takes some periods of the wire's clock
 * to arrive there, and another to the same register before that is lost (the
 * part's errata): 4 periods, at 2.5 MHz the slowest.
 */
static void mac_write(volatile uint32_t *reg, uint32_t value)
{
    *reg = value;
    (void)*reg;
    wait_us(2u);
}

/* ------------------------------------------------------------------ */
/* The two wires to the PHY                                            */
/* ------------------------------------------------------------------ */

static bool mdio(uint8_t phy, uint8_t reg, uint32_t what)
{
    /* The clock there is HCLK / 102, 2.1 MHz at 216, of the 2.5 allowed. */
    ETH->MACMIIAR = ((uint32_t)phy << ETH_MACMIIAR_PA_Pos) |
                    ((uint32_t)reg << ETH_MACMIIAR_MR_Pos) |
                    ETH_MACMIIAR_CR_Div102 | what | ETH_MACMIIAR_MB;

    /* 64 periods: 30 us. */
    for (unsigned k = 0u; k < 100u; k++) {
        if ((ETH->MACMIIAR & ETH_MACMIIAR_MB) == 0u) {
            return true;
        }
        wait_us(1u);
    }
    return false;
}

static bool mdio_read(uint8_t phy, uint8_t reg, uint16_t *value)
{
    if (!mdio(phy, reg, 0u)) {
        return false;
    }
    *value = (uint16_t)ETH->MACMIIDR;
    return true;
}

static bool mdio_write(uint8_t phy, uint8_t reg, uint16_t value)
{
    ETH->MACMIIDR = value;
    return mdio(phy, reg, ETH_MACMIIAR_MW);
}

/* ------------------------------------------------------------------ */
/* Bring-up                                                            */
/* ------------------------------------------------------------------ */

static void pins_init(void)
{
    GPIO_InitTypeDef g = {0};

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOG_CLK_ENABLE();

    g.Mode = GPIO_MODE_AF_PP;
    g.Pull = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF11_ETH;

    g.Pin = GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_7; /* REF_CLK, MDIO, CRS_DV */
    HAL_GPIO_Init(GPIOA, &g);
    g.Pin = GPIO_PIN_13; /* TXD1 */
    HAL_GPIO_Init(GPIOB, &g);
    g.Pin = GPIO_PIN_1 | GPIO_PIN_4 | GPIO_PIN_5; /* MDC, RXD0, RXD1 */
    HAL_GPIO_Init(GPIOC, &g);
    g.Pin = GPIO_PIN_11 | GPIO_PIN_13; /* TX_EN, TXD0 */
    HAL_GPIO_Init(GPIOG, &g);
}

static void rings_init(void)
{
    for (unsigned k = 0u; k < RX_FRAMES; k++) {
        g_rxd[k].d1 = RX1_CHAINED | BUFFER;
        g_rxd[k].buf = (uint32_t)(uintptr_t)g_rxb[k];
        g_rxd[k].next = (uint32_t)(uintptr_t)&g_rxd[(k + 1u) % RX_FRAMES];
        g_rxd[k].d0 = D0_OWN;
    }
    for (unsigned k = 0u; k < TX_FRAMES; k++) {
        g_txd[k].buf = (uint32_t)(uintptr_t)g_txb[k];
        g_txd[k].next = (uint32_t)(uintptr_t)&g_txd[(k + 1u) % TX_FRAMES];
        g_txd[k].d0 = TX0_CHAINED;
    }
    g_rx = 0u;
    g_tx = 0u;
    clean(g_rxd, sizeof(g_rxd));
    clean(g_txd, sizeof(g_txd));
    /* Whatever of the buffers is in the cache and dirty would be written over
     * a frame. */
    SCB_CleanInvalidateDCache_by_Addr((uint32_t *)(uintptr_t)g_rxb,
                                      (int32_t)sizeof(g_rxb));
}

static bool ether_init(const uint8_t mac[6], const char **why)
{
    __HAL_RCC_SYSCFG_CLK_ENABLE();

    /* RMII is chosen with the controller in reset and its clocks off
     * (RM0385, 38.4.4). */
    __HAL_RCC_ETHMAC_CLK_DISABLE();
    __HAL_RCC_ETHMACTX_CLK_DISABLE();
    __HAL_RCC_ETHMACRX_CLK_DISABLE();
    __HAL_RCC_ETHMAC_FORCE_RESET();
    SYSCFG->PMC |= SYSCFG_PMC_MII_RMII_SEL;
    (void)SYSCFG->PMC;
    pins_init();
    __HAL_RCC_ETHMAC_RELEASE_RESET();
    __HAL_RCC_ETHMAC_CLK_ENABLE();
    __HAL_RCC_ETHMACTX_CLK_ENABLE();
    __HAL_RCC_ETHMACRX_CLK_ENABLE();

    g_phy.read = mdio_read;
    g_phy.write = mdio_write;
    *why = phy_init(&g_phy);
    if (*why != NULL) {
        return false;
    }

    /* It comes out of its reset with the PHY's 50 MHz and not without. */
    ETH->DMABMR |= ETH_DMABMR_SR;
    for (unsigned k = 0u; (ETH->DMABMR & ETH_DMABMR_SR) != 0u; k++) {
        if (k == 1000u) {
            *why = "no reference clock from the PHY";
            return false;
        }
        wait_us(10u);
    }

    rings_init();

    ETH->MACA0HR = ((uint32_t)mac[5] << 8) | mac[4];
    ETH->MACA0LR = ((uint32_t)mac[3] << 24) | ((uint32_t)mac[2] << 16) |
                   ((uint32_t)mac[1] << 8) | mac[0];
    /* Out of its reset it takes what is for it and what is for all, and not
     * what is for some; flow control is off. */
    mac_write(&ETH->MACFFR, 0u);

    ETH->DMABMR = ETH_DMABMR_AAB | ETH_DMABMR_FB | ETH_DMABMR_USP |
                  ETH_DMABMR_RDP_32Beat | ETH_DMABMR_PBL_32Beat |
                  ETH_DMABMR_EDE;
    ETH->DMARDLAR = (uint32_t)(uintptr_t)g_rxd;
    ETH->DMATDLAR = (uint32_t)(uintptr_t)g_txd;

    /* Whole frames both ways: the RAM is shared with a guest's DMA. */
    mac_write(&ETH->DMAOMR, ETH_DMAOMR_RSF | ETH_DMAOMR_TSF | ETH_DMAOMR_FTF);
    while ((ETH->DMAOMR & ETH_DMAOMR_FTF) != 0u) {
    }

    /* The FCS is taken off; 100 and full until the PHY says another. */
    g_link = (emu_ether_link_t){false, true, 100u};
    mac_write(&ETH->MACCR, ETH_MACCR_CSTF | ETH_MACCR_APCS | ETH_MACCR_FES |
                               ETH_MACCR_DM);
    mac_write(&ETH->MACCR, ETH->MACCR | ETH_MACCR_TE | ETH_MACCR_RE);

    ETH->DMASR = ETH_DMASR_NIS | ETH_DMASR_RS;
    ETH->DMAIER = ETH_DMAIER_NISE | ETH_DMAIER_RIE;
    NVIC_ClearPendingIRQ(ETH_IRQn);
    NVIC_EnableIRQ(ETH_IRQn);
    mac_write(&ETH->DMAOMR, ETH->DMAOMR | ETH_DMAOMR_ST | ETH_DMAOMR_SR);
    return true;
}

void ETH_IRQHandler(void)
{
    ETH->DMASR = ETH_DMASR_NIS | ETH_DMASR_RS;
    (void)ETH->DMASR; /* the line is down before the handler returns */
    g_arrived = true;
}

/* ------------------------------------------------------------------ */
/* Frames                                                              */
/* ------------------------------------------------------------------ */

static bool ether_rx_ready(void)
{
    return g_arrived;
}

/* A descriptor back to the DMA, which stops at one that is not its own. */
static void rx_give(void)
{
    desc_t *const d = &g_rxd[g_rx];

    discard(g_rxb[g_rx], BUFFER);
    d->d0 = D0_OWN;
    clean(d, sizeof(*d));
    __DSB();
    g_rx = (g_rx + 1u) % RX_FRAMES;
    if ((ETH->DMASR & ETH_DMASR_RBUS) != 0u) {
        ETH->DMASR = ETH_DMASR_RBUS;
        ETH->DMARPDR = 0u;
    }
}

static const uint8_t *ether_rx(uint32_t *len)
{
    /* Before the ring is looked at: what comes after is told again. */
    g_arrived = false;
    __DMB();
    for (;;) {
        desc_t *const d = &g_rxd[g_rx];

        discard(d, sizeof(*d));

        const uint32_t d0 = d->d0;

        if ((d0 & D0_OWN) != 0u) {
            return NULL;
        }
        if ((d0 & (RX0_ERROR | RX0_FIRST | RX0_LAST)) ==
            (RX0_FIRST | RX0_LAST)) {
            *len = RX0_LENGTH(d0);
            discard(g_rxb[g_rx], *len);
            return g_rxb[g_rx];
        }
        rx_give(); /* damaged, or longer than a frame is */
    }
}

static uint8_t *ether_tx(void)
{
    desc_t *const d = &g_txd[g_tx];

    discard(d, sizeof(*d));
    return ((d->d0 & D0_OWN) != 0u) ? NULL : g_txb[g_tx];
}

static void ether_tx_send(uint32_t len)
{
    desc_t *const d = &g_txd[g_tx];

    clean(g_txb[g_tx], len);
    d->d1 = len;
    d->d0 = D0_OWN | TX0_FIRST | TX0_LAST | TX0_CHAINED;
    clean(d, sizeof(*d));
    __DSB();
    g_tx = (g_tx + 1u) % TX_FRAMES;
    ETH->DMASR = ETH_DMASR_TBUS | ETH_DMASR_TUS;
    ETH->DMATPDR = 0u;
}

static emu_ether_link_t ether_link(void)
{
    const emu_ether_link_t l = phy_link(&g_phy);

    if (l.up && (l.mbps != g_link.mbps || l.full != g_link.full)) {
        uint32_t cr = ETH->MACCR & ~(ETH_MACCR_FES | ETH_MACCR_DM);

        cr |= (l.mbps == 100u) ? ETH_MACCR_FES : 0u;
        cr |= l.full ? ETH_MACCR_DM : 0u;
        mac_write(&ETH->MACCR, cr);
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
    const uint32_t r = ETH->DMAMFBOCR;

    g_dropped += (r & ETH_DMAMFBOCR_MFC) +
                 ((r & ETH_DMAMFBOCR_MFA) >> ETH_DMAMFBOCR_MFA_Pos);
    return g_dropped;
}

/* The second of its four, and what is for some. */
static void ether_also(const uint8_t mac[6])
{
    ETH->MACA1HR = ETH_MACA1HR_AE | ((uint32_t)mac[5] << 8) | mac[4];
    ETH->MACA1LR = ((uint32_t)mac[3] << 24) | ((uint32_t)mac[2] << 16) |
                   ((uint32_t)mac[1] << 8) | mac[0];
    mac_write(&ETH->MACFFR, ETH_MACFFR_PAM);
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
