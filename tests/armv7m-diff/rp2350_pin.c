/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rp2350_pin.c - the RP2350's trace, for the program that is traced to print.
 *
 * The part brings no SWO out, and its TPIU's 32 bits are seen by a FIFO of the chip's
 * as well as by the pins (RP2350 datasheet, 3.5.6): a DMA channel empties it into
 * memory, all that the units say from pin_begin() to pin_end(). The funnel in front of
 * the TPIU takes the first core's ITM and ETM. Frames are as an M7's TPIU makes them.
 */
#include "pin.h"

#define RESETS_DONE REG(0x40020008u)
#define RESETS_CLR REG(0x40023000u)
#define RESET_DMA (1u << 2)
#define ACCESS_TRACE REG(0x40060058u) /* ACCESSCTRL: who may read the FIFO */
#define ACCESS_KEY 0xACCE0000u
#define ACCESS_DMA (1u << 6)

#define FIFO_CTRL REG(0x50700000u)
#define FIFO_DATA 0x50700004u
#define FLUSH 1u
#define OVERFLOW 2u

#define CH 15u
#define DMA(off) REG(0x50000000u + 0x40u * CH + (off))
#define DMA_ABORT REG(0x50000464u)
#define READ_ADDR DMA(0x0u)
#define WRITE_ADDR DMA(0x4u)
#define TRANS_COUNT DMA(0x8u)
#define CTRL_TRIG DMA(0xCu)
#define CTRL (1u | 1u << 1 | 2u << 2 | 1u << 6 | CH << 13 | 53u << 17 | 1u << 23)

#define FUNNEL(off) REG(0x40147000u + (off))
#define TPIU(off) REG(0x40148000u + (off))
#define CSPSR 0x004u
#define SPPR 0x0F0u
#define FFSR 0x300u
#define FFCR 0x304u
#define LAR 0xFB0u

static uint32_t took[PIN_WORDS];

void pin_flush(void)
{
    TPIU(FFCR) |= 1u << 6;
    for (uint32_t i = 0u; i < 10000u && (TPIU(FFSR) & 1u) != 0u; i++) {
    }
}

void pin_begin(void)
{
    RESETS_CLR = RESET_DMA;
    while ((RESETS_DONE & RESET_DMA) == 0u) {
    }
    ACCESS_TRACE = ACCESS_KEY | (ACCESS_TRACE & 0xFFu) | ACCESS_DMA;
    TPIU(LAR) = UNLOCK;
    FUNNEL(LAR) = UNLOCK;
    TPIU(CSPSR) = 1u << 31;
    TPIU(SPPR) = 0u;
    /* It goes from one mode to the other stopped alone, and no reset puts it back. */
    TPIU(FFCR) = 1u | 1u << 4 | 1u << 12;
    TPIU(FFCR) = 1u | 1u << 4 | 1u << 12 | 1u << 6;
    for (uint32_t i = 0u; i < 10000u && (TPIU(FFSR) & 2u) == 0u; i++) {
    }
    TPIU(FFCR) = 1u | 1u << 4;
    FUNNEL(0u) = 3u << 8 | 3u;
    FIFO_CTRL = FLUSH | OVERFLOW;
    DMA_ABORT = 1u << CH;
    while ((DMA_ABORT & 1u << CH) != 0u) {
    }
    CTRL_TRIG = 0u;
    READ_ADDR = FIFO_DATA;
    WRITE_ADDR = (uint32_t)took;
    TRANS_COUNT = PIN_WORDS;
    CTRL_TRIG = CTRL;
    pin_flush(); /* half a frame of the program before, thrown away */
    FIFO_CTRL = 0u;
}

void pin_end(void)
{
    uint32_t left;

    pin_flush();
    for (uint32_t i = 0u; i < 10000u; i++) {
        (void)FIFO_CTRL;
    }
    do {
        left = TRANS_COUNT & 0x0FFFFFFFu;
    } while (left != (TRANS_COUNT & 0x0FFFFFFFu));
    pin_say("PIN-FFCR ", TPIU(FFCR));
    pin_say("PIN-FIFO ", FIFO_CTRL);
    pin_say("PIN-DMA ", CTRL_TRIG);
    pin_print(took, PIN_WORDS - left);
    DMA_ABORT = 1u << CH;
}
