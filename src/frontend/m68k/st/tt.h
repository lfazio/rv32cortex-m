/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tt.h - the Atari TT030, round the frontend's 68030 and the ST's chips.
 *
 *   tt_machine.c  the memory map, the interrupts' two masks (SCU), the
 *                 second MFP, and the frontend's operations
 *   tt_video.c    the picture
 *   tt_rtc.c      the clock and its 50 bytes
 *   tt_scc.c      two more serial ports, the Z85C30's
 *   tt_scsi.c     the NCR 5380 and the disk behind it
 *   tt_dma.c      the DMA channel each of those two has
 *
 * The rest is an STE's (st.h, whose st_board_t this fills in): the first
 * MFP, the sound, the floppy disks, the keyboard.
 *
 * Written from Atari's "TT030 Hardware Reference Manual" (June 1990), the
 * chips' data sheets and the Atari Compendium's register list.
 * docs/frontend/ataritt.md has what they leave open.
 */
#ifndef TT_H
#define TT_H

#include "st.h"

#include "m68k/ncr5380.h"
#include "m68k/z85c30.h"

#define TT_FAST_BASE 0x01000000u

/* What can happen by itself, behind ST_EV_BOARD. */
enum {
    TT_EV_MFP,
    TT_EV_RTC,
    TT_EV_SCC,
    TT_EV_SCSI,
    TT_EV_COUNT
};

/* The second MFP's inputs. */
enum {
    TT_LINE_SCC_DMA = 2, /* low                            */
    TT_LINE_RING = 3, /* of the SCC's second channel    */
    TT_LINE_SCSI_DMA = 5, /* low                            */
    TT_LINE_RTC = 6, /* low                            */
    TT_LINE_SCSI = 7, /* high                           */
};

#define TT_MONO_WIDE 1280u
#define TT_MONO_HIGH 960u

typedef struct {
    /* registers */
    uint32_t base;
    uint8_t sync;
    uint8_t mode; /* 8262's low three bits, and 8260's two     */
    uint8_t how; /* its hyper-mono and sample-and-hold        */
    uint8_t bank; /* which sixteen colours the ST's are        */
    uint16_t palette[256];
    uint32_t rgb[256];
    uint32_t grey[256];

    /* where the beam is */
    uint64_t line_at;
    uint32_t line;
    uint8_t now; /* the mode this line has                    */
    uint8_t what; /* the next event is                         */
    uint32_t counter; /* where this row, or the next one, is       */

    /* what is shown: rows of the picture */
    bool shown;
    uint8_t as; /* the mode the frame started in             */
    uint32_t inked; /* rows drawn, of those that have gone by    */
    uint32_t ink_at; /* the first that is not; where it is        */

    uint64_t spread[256];
} tt_video_t;

typedef struct {
    uint8_t reg[64]; /* fourteen of the clock's, and fifty bytes */
    uint8_t index;
    uint64_t divider_at; /* it has run since then          */
    uint64_t second_at; /* the next one's end             */
    uint64_t periods; /* of the periodic interrupt seen */
} tt_rtc_t;

/* A DMA channel. */
typedef struct {
    uint32_t at;
    uint32_t left;
    uint32_t residue; /* the long word being gathered... */
    uint8_t lanes; /* ...and which of its bytes are in it, the first bit 0 */
    bool out;
    bool on;
    bool zero; /* the count got there; a bus error did: until read */
    bool error;
} tt_dma_t;

typedef struct {
    st_t *s;
    uint64_t at[TT_EV_COUNT];

    uint8_t *fast; /* TT-RAM */
    uint32_t fast_size;

    mc68901_t mfp;
    tt_video_t video;
    tt_rtc_t rtc;

    scsi_bus_t scsi;
    ncr5380_t ncr;
    tt_dma_t scsi_dma;
    uint8_t scsi_for; /* what its event is for */
    bool scsi_busy;

    z85c30_t scc;
    tt_dma_t scc_dma; /* its first channel's */
    bool scc_busy;
    bool modem2; /* option: the console is on its second */

    /* the system control unit */
    uint8_t sys_mask;
    uint8_t vme_mask;
    uint8_t asked; /* the system's requests, a bit a level */
    uint8_t general[2];
    bool mfp_wants[2]; /* the TT's, the ST's */
    bool scc_wants;
} tt_t;

/* One of the board's events: when it is, or ST_NEVER. */
void tt_at(tt_t *t, uint32_t event, uint64_t when);
/* The system's request for a level, by the SCU's bits: 1 to 7. */
void tt_ask(tt_t *t, uint32_t level, bool on);
/* The SCC's, which is among the VME bus's. */
void tt_scc_asks(tt_t *t, bool on);
/* The board's; `s`' board is this. */
tt_t *tt_of(st_t *s);

void tt_video_init(tt_t *t);
void tt_video_reset(tt_t *t);
void tt_video_run(st_t *s, uint64_t until);
uint64_t tt_video_due(const st_t *s);
/* The platform's pixels in one of the picture's: across, down. */
void tt_video_dots(const st_t *s, int32_t out[2]);
bool tt_video_read(tt_t *t, uint32_t off, uint32_t size, uint32_t *out);
bool tt_video_write(tt_t *t, uint32_t off, uint32_t size, uint32_t v);

void tt_rtc_init(tt_t *t);
void tt_rtc_reset(tt_t *t);
void tt_rtc_event(tt_t *t);
uint8_t tt_rtc_read(tt_t *t, bool data);
void tt_rtc_write(tt_t *t, bool data, uint8_t v);

/* A byte of the memory a DMA channel reaches, up to the end of its long
 * word; NULL is a bus error. */
uint8_t *tt_memory(tt_t *t, uint32_t a);
void tt_dma_reset(tt_dma_t *d);
/* A byte from the port, or to it, while it is on; no byte to send is a bus
 * error. */
void tt_dma_in(tt_t *t, tt_dma_t *d, uint8_t v);
bool tt_dma_out(tt_t *t, tt_dma_t *d, uint8_t *v);
bool tt_dma_read(tt_dma_t *d, uint32_t off, uint32_t size, uint32_t *out);
bool tt_dma_write(tt_dma_t *d, uint32_t off, uint32_t size, uint32_t v);

void tt_scsi_init(tt_t *t);
void tt_scsi_reset(tt_t *t);
void tt_scsi_event(tt_t *t);
bool tt_scsi_read(tt_t *t, uint32_t off, uint32_t size, uint32_t *out);
bool tt_scsi_write(tt_t *t, uint32_t off, uint32_t size, uint32_t v);

void tt_scc_init(tt_t *t);
void tt_scc_reset(tt_t *t);
void tt_scc_event(tt_t *t);
/* The TT's MFP has moved, whose timer C is one of its clocks. */
void tt_scc_clock(tt_t *t);
bool tt_scc_read(tt_t *t, uint32_t off, uint32_t size, uint32_t *out);
bool tt_scc_write(tt_t *t, uint32_t off, uint32_t size, uint32_t v);

#endif /* TT_H */
