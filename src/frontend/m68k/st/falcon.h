/* SPDX-License-Identifier: Apache-2.0 */
/*
 * falcon.h - the Atari Falcon030, round the frontend's 68030 and the ST's
 * chips.
 *
 *   falcon_machine.c  the memory map, the processor's switches, the DSP's
 *                     host port, the disks, and the frontend's operations
 *   falcon_video.c    the VIDEL's picture
 *   falcon_sound.c    the matrix between the sound DMA, the DSP, and the
 *                     converters
 *   falcon_disk.c     the IDE cable, and the SCSI one
 *
 * Its clock is an MC146818A, its serial ports a Z85C30, its DSP a DSP56001,
 * its disk is on an IDE cable or behind an NCR 5380, each a file of its own.
 * The rest is an ST's (st.h, whose st_board_t this fills in): the MFP, the
 * YM2149, the floppy disks, the keyboard, the blitter.
 *
 * Written from Atari's "Falcon030 Hardware Reference" drafts (December 1991
 * and August 1992), the Atari Compendium's register list, and TOS 4.04, read
 * as a document of the machine it was written for: its tables have the clocks
 * of each video mode, which no other has.
 * docs/frontend/atarifalcon.md says what is known by which.
 */
#ifndef FALCON_H
#define FALCON_H

#include "st.h"

#include "m68k/ata.h"
#include "m68k/dsp56001.h"
#include "m68k/mc146818.h"
#include "m68k/ncr5380.h"
#include "m68k/z85c30.h"

/* What can happen by itself, behind ST_EV_BOARD. */
enum {
    FALCON_EV_SCC,
    FALCON_EV_IDE,
    FALCON_EV_SCSI,
    FALCON_EV_SOUND, /* a frame of it may be over      */
    FALCON_EV_DSP, /* somebody may be waiting for it */
    FALCON_EV_COUNT
};

/* FF8006's two highest bits: what the monitor's plug says. */
typedef enum { MONITOR_MONO, MONITOR_RGB, MONITOR_VGA, MONITOR_TV } falcon_monitor_t;

/* A clock of the DSP's crystal: a fourth of one of the ST's bus. */
#define FALCON_HZ (4u * ST_HZ)

/* ------------------------------------------------------------------ */
/* The picture                                                         */
/* ------------------------------------------------------------------ */

/* What the registers say of a line, and of a field. */
typedef struct {
    bool vga; /* its clocks are the 25.175 MHz crystal's, not 32's */
    uint32_t clocks; /* in a line                              */
    uint32_t half_lines; /* in a field                         */
    uint32_t first; /* line with picture in it, and how many  */
    uint32_t lines;
    uint32_t on; /* clocks, in such a line                     */
    uint32_t off;

    bool st; /* in the ST's sixteen colours                    */
    uint8_t planes; /* 16: a word is a colour                  */
    uint8_t bank; /* sixteens of colours, before the first     */
    uint8_t skip; /* pixels before the first                   */
    uint8_t again; /* lines to a row                           */
    bool interlace;
    uint32_t wide; /* pixels                                   */
    uint32_t step; /* bytes from a row to the next             */

    uint8_t across; /* the platform's pixels, to one of them   */
    uint8_t down; /* ... and to a line                         */
} falcon_shape_t;

typedef struct {
    /* registers */
    uint32_t base;
    uint8_t sync;
    uint8_t scroll;
    uint8_t st_mode; /* 8260                                   */
    bool st; /* it was written after 8266                      */
    uint16_t reg[0x80]; /* 8200 to 82FF, those that are kept   */
    uint16_t st_palette[16];
    uint32_t st_rgb[16];
    uint32_t palette[256];
    uint32_t rgb[256];

    /* where the beam is */
    uint64_t line_at;
    uint32_t rest; /* ... and so many parts of a period more   */
    uint32_t line; /* of the field                             */
    bool odd; /* the field is an interlaced picture's second   */
    falcon_shape_t now; /* this line's                         */
    falcon_shape_t next; /* the others'                        */
    uint8_t what; /* the next event is                         */
    uint32_t counter; /* where this row, or the next one, is   */

    /* what is shown: lines of the picture */
    bool shown;
    falcon_shape_t as; /* the one the field started with       */
    uint32_t inked; /* lines drawn, of those that have gone by */
    uint32_t ink_at; /* the first that is not; where it is     */

    uint64_t spread[256];
} falcon_video_t;

/* ------------------------------------------------------------------ */
/* The sound                                                           */
/* ------------------------------------------------------------------ */

#define FALCON_FIFO 16u /* words */

/* A DMA channel's frame. */
typedef struct {
    uint32_t base; /* the next frame's */
    uint32_t end;
    uint32_t at; /* the one under way */
    uint32_t until;
    bool going;
    uint16_t fifo[FALCON_FIFO];
    uint32_t first;
    uint32_t have;
} falcon_channel_t;

/* A clock of the matrix's, and the words that are on their way by it: one of
 * each source's at most. */
typedef struct {
    uint64_t next; /* slot, in periods of 32 MHz, or ST_NEVER */
    uint32_t rest;
    uint8_t slot; /* which it is, of the eight in a frame */
    uint8_t full; /* the sources that have a word, a bit each */
    uint16_t word[4];
} falcon_lane_t;

typedef struct {
    /* registers */
    uint16_t control; /* 8900 */
    uint16_t mode; /* 8920 */
    uint16_t wire[2];
    uint16_t from; /* 8930: the sources' clocks */
    uint16_t to; /* 8932: whose word each receiver takes */
    uint16_t prescale; /* 8934 */
    uint16_t adder; /* 8936 */
    uint16_t input; /* 8938 */
    uint16_t volume; /* 893A */
    uint16_t pins; /* 8940 */
    uint16_t pins_out; /* 8942 */

    falcon_channel_t play;
    falcon_channel_t record;
    falcon_lane_t lane[4];

    uint16_t frame[8]; /* the playing channel's, for this turn */
    bool record_on; /* the recording one has seen a frame begin */
    uint16_t pair; /* the playing one's last word, of two samples in mono */
    bool second; /* ... of which one has gone */
    int16_t half[2]; /* a stereo pair on its way to the DAC */
    int16_t out[2]; /* what the DAC puts out */
    int64_t sum[2]; /* over the platform's sample */
} falcon_sound_t;

/* ------------------------------------------------------------------ */
/* The machine                                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    st_t *s;
    uint64_t at[FALCON_EV_COUNT];

    falcon_monitor_t monitor;
    uint16_t mode; /* option: what it comes on with, VsetMode's word; 0 is the ROM's own */
    bool scsi_disk; /* option: the hard disk is on that cable */
    bool coprocessor; /* option */

    uint8_t switches; /* FF8007 */
    uint8_t density; /* FF860E */
    uint8_t port; /* the YM2149's A, as it was written */
    bool mfp_wants; /* the two that share level 6 */
    bool dsp_wants;

    falcon_video_t video;
    falcon_sound_t sound;
    mc146818_t rtc;
    z85c30_t scc;

    ata_disk_t ide;
    scsi_bus_t scsi;
    ncr5380_t ncr;
    uint8_t scsi_for; /* what its event is for */
    bool scsi_busy;

    dsp56001_t dsp;
    uint32_t dsp_ram[0x8000]; /* 32K words of 24 bits */
} falcon_t;

/* The board's; `s`' board is this. */
falcon_t *falcon_of(const st_t *s);
/* The time, in periods of 32 MHz; and the DSP, run up to then. */
static inline uint64_t falcon_now(const falcon_t *f)
{
    return 4u * st_now(f->s);
}
void falcon_at(falcon_t *f, uint32_t event, uint64_t when);

void falcon_video_init(falcon_t *f);
void falcon_video_reset(falcon_t *f);
void falcon_video_run(st_t *s, uint64_t until);
uint64_t falcon_video_due(const st_t *s);
/* The platform's pixels in one of the picture's: across, down. */
void falcon_video_dots(const st_t *s, int32_t out[2]);
/* The registers, by their place in the I/O page. */
void falcon_video_read(falcon_t *f, uint32_t off, uint32_t size, uint32_t *out);
void falcon_video_write(falcon_t *f, uint32_t off, uint32_t size, uint32_t v);

extern const st_digital_t falcon_digital;
void falcon_sound_reset(falcon_t *f);
/* Up to now: before the DSP is asked anything, since they talk. */
void falcon_sound_run(falcon_t *f);
void falcon_sound_event(falcon_t *f);
/* The registers, from FF8900 on: 44 bytes in hexadecimal. */
void falcon_sound_read(falcon_t *f, uint32_t off, uint32_t size, uint32_t *out);
void falcon_sound_write(falcon_t *f, uint32_t off, uint32_t size, uint32_t v);

void falcon_disk_init(falcon_t *f);
void falcon_disk_reset(falcon_t *f);
void falcon_scsi_event(falcon_t *f);
emu_fault_t falcon_ide_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out);
emu_fault_t falcon_ide_write(void *ctx, uint32_t off, uint32_t size, uint32_t v);
/* For st_board_t: the 5380 behind the DMA chip. */
uint8_t falcon_scsi_read(st_t *s, uint32_t reg);
void falcon_scsi_write(st_t *s, uint32_t reg, uint8_t v);
void falcon_dma_moved(st_t *s);

#endif
