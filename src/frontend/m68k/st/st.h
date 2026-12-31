/* SPDX-License-Identifier: Apache-2.0 */
/*
 * st.h - the Atari ST and STE, round the frontend's 68000.
 *
 * One structure for the machine and a file for each of its chips:
 *
 *   st_machine.c  the memory map, the I/O page, the clock and the
 *                 frontend's operations
 *   st_video.c    GLUE's counters, the MMU's address counter, the shifter
 *   st_ikbd.c     the two 6850 ACIAs and the keyboard's processor
 *   st_fdc.c      the DMA chip and the WD1772 floppy controller
 *   st_blit.c     the blitter
 *   st_psg.c      the YM2149's registers and the lines its port drives
 *   st_sound.c    an STE's DMA sound, and the volumes it goes through
 *   st_pads.c     an STE's controller ports
 *
 * Written from Atari's "Engineering Hardware Specification of the ST
 * Computer System" (7 January 1986), its STE developer notes, the
 * "Intelligent Keyboard (ikbd) Protocol", and the chips' data sheets. What
 * none of them says -- where in a line the picture starts -- is marked
 * where it is used. docs/frontend/atarist.md has what is and is not
 * modelled.
 *
 * **Time is the processor's**: m68k_cpu_t::cycles, at 8.021247 MHz. A
 * device that will do something by itself says when, in st_at(); the core
 * runs to the soonest of those and st_events() calls it. Everything else
 * is worked out from the time when a register is touched.
 */
#ifndef ST_H
#define ST_H

#include "emu/emu_dev.h"
#include "emu/emu_machine.h"

#include "m68k/m68k_cpu.h"
#include "m68k/m68k_fpcir.h"
#include "m68k/mc68901.h"

typedef struct st st_t;

/* 32.084988 MHz, a PAL machine's crystal, by four. */
#define ST_HZ 8021247u
#define ST_MFP_HZ 2457600u
#define ST_NEVER UINT64_MAX
#define ST_US(us) ((uint64_t)(us) * (ST_HZ / 1000u) / 1000u)
#define ST_MS(ms) ((uint64_t)(ms) * (ST_HZ / 1000u))

/* What can happen by itself. */
enum {
    ST_EV_VIDEO, /* the next thing in a line                */
    ST_EV_MFP, /* a timer, or the serial port             */
    ST_EV_KBD, /* a byte of the keyboard's, either way    */
    ST_EV_MIDI,
    ST_EV_IKBD, /* the keyboard has something to say       */
    ST_EV_FDC,
    ST_EV_BLIT, /* its turn at the bus: it takes time itself */
    ST_EV_SOUND, /* a frame's last word is fetched, or some */
    ST_EV_BOARD, /* st_board_t's own */
    ST_EV_COUNT
};

/* The MFP's inputs (hardware specification, 10). */
enum {
    ST_LINE_PRINTER = 0, /* busy                            */
    ST_LINE_DCD = 1,
    ST_LINE_CTS = 2,
    ST_LINE_BLITTER = 3, /* high while it is busy          */
    ST_LINE_ACIA = 4, /* either of them, active low          */
    ST_LINE_DISK = 5, /* floppy or hard, active low          */
    ST_LINE_RING = 6,
    ST_LINE_MONO = 7, /* low with a monochrome monitor       */
};

/* ------------------------------------------------------------------ */
/* The chips                                                           */
/* ------------------------------------------------------------------ */

typedef struct {
    /* registers */
    uint32_t base; /* the picture's address, for the next frame */
    uint8_t sync; /* bit 1: 50 Hz                             */
    uint8_t mode; /* 0 low, 1 medium, 2 high                  */
    uint8_t line_offset; /* STE: words to skip after a line          */
    uint8_t hscroll; /* STE: pixels to skip before one           */
    bool prefetch; /* ... with the fetch that makes up for it  */
    uint16_t palette[16];

    /* where the beam is: places in a line are its cycles */
    uint64_t line_at; /* when this line started                      */
    uint32_t line; /* of the frame                                */
    uint32_t place; /* everything before it, and at it, is done    */
    uint32_t what; /* the next event does                         */
    uint16_t de_on; /* the picture, in this line, once it is known */
    uint16_t de_off;
    uint8_t de; /* it is ahead, on or over                     */
    bool rows; /* a line with picture in it                   */
    bool next; /* ... and the next, once it has been looked at */
    bool sixty; /* the line began as one of 60 Hz              */
    uint8_t scroll; /* `hscroll` when the picture started          */
    uint32_t counter; /* the address the line is fetched from        */
    uint64_t frames;

    /* what is shown: lines of a frame, and places of them */
    bool shown; /* this frame will be                          */
    bool seen; /* ... and this line is in it                  */
    bool mono; /* it is the monochrome monitor's              */
    uint32_t top;
    uint32_t bottom;
    uint32_t left;
    uint32_t right;
    uint32_t coloured; /* this line, up to here                       */
    uint32_t fetched; /* bytes of it in `words`                      */
    uint8_t words[240]; /* 230 is the most there are                  */

    uint32_t rgb[16];
    uint64_t spread[256]; /* a byte's bits, a byte each, in memory's order */
} st_video_t;

/* A 6850, and what is on the other end of its two wires. */
typedef struct {
    uint8_t control;
    uint8_t rx_data;
    uint8_t tx_data;
    uint8_t tx_shift;
    bool rx_full;
    bool overrun;
    bool tx_full;
    bool tx_busy;
    uint64_t tx_end;
} st_acia_t;

#define ST_IKBD_QUEUE 256u /* a power of two */
#define ST_IKBD_COMMAND 8u

typedef struct {
    uint8_t out[ST_IKBD_QUEUE]; /* to the ACIA */
    uint32_t head;
    uint32_t count;
    uint64_t wire_free; /* when the last byte sent will have arrived */
    bool on_wire; /* out[head] is on its way                   */

    uint8_t command[ST_IKBD_COMMAND];
    uint32_t have;
    uint32_t want;
    uint32_t skip; /* a memory load's data */

    uint64_t reset_at; /* the self-test's answer is due, or ST_NEVER */
    bool paused;

    uint8_t mouse_mode; /* 0x08, 0x09 or 0x0A; 0x12 off */
    uint8_t mouse_last; /* the mode a status inquiry reports */
    uint8_t button_action;
    uint8_t threshold[2];
    uint8_t scale[2];
    uint8_t key_delta[2];
    uint16_t max[2];
    int32_t pos[2];
    int32_t moved[2]; /* not reported yet, in ticks */
    bool y_up;
    uint8_t buttons; /* bit 1 left, bit 0 right: as reported */
    uint8_t button_edges; /* since the last interrogation         */

    uint8_t joy_mode; /* 0x14, 0x15; 0x17 to 0x19; 0x1A off */
    uint8_t joy_rate;
    uint8_t joy[2];
    uint64_t joy_next;

    bool joy_keys; /* option: the arrows are a joystick */
    uint32_t host[2]; /* where the platform's pointer was */
    int32_t rest[2];
    bool host_seen;

    int64_t clock_base; /* seconds since 1970, at `clock_at` */
    uint64_t clock_at;
    bool clock_known;
} st_ikbd_t;

#define ST_TRACKS 86u /* what a drive's head can reach */
#define ST_TRACK_BYTES 12800u /* of a turn, at the higher density */

typedef struct {
    emu_media_t disk;
    bool pasti; /* a .STX file: each track has a record of its own */
    /* the rest are sectors in order: this many, or 0 if it is not that */
    uint32_t tracks;
    uint32_t sides;
    uint32_t sectors;
    uint32_t record[2][ST_TRACKS]; /* a .STX's, from the file's start */

    uint32_t head;
    bool present; /* the drive, not the disk */
    bool told; /* the platform, that this disk is written on */
    uint8_t did; /* emu_fb_drive_t, since the last picture */

    emu_media_t next; /* the disk being put in, and when it will be */
    uint64_t in_at;
} st_drive_t;

/* A sector where it is on the disk. */
typedef struct {
    uint8_t id[6]; /* track, side, number, size; and their CRC */
    uint8_t flags; /* a .STX's */
    uint8_t *data; /* NULL: an ID with nothing behind it */
    const uint8_t *fuzzy;
    const uint8_t *timing;
    uint32_t size;
    uint32_t at; /* cycles, from the index to its ID */
    uint32_t start; /* ... from its ID to its data      */
    uint32_t takes; /* ... for the data to go by        */
} st_sector_t;

typedef struct {
    /* the WD1772 */
    uint8_t command;
    uint8_t status; /* but for the bits that are lines */
    uint8_t track;
    uint8_t sector;
    uint8_t data;
    bool intrq;
    bool intrq_held; /* by a forced interrupt's condition */
    bool step_out;
    uint8_t step; /* of the command being executed */
    uint64_t motor_until;
    uint64_t index_at; /* a time an index pulse passed */
    st_drive_t drive[EMU_MACHINE_FLOPPIES];

    /* what is going by: a sector, or a whole track in `raw` */
    st_sector_t now;
    uint32_t done; /* bytes of it */
    uint32_t turn; /* bytes in `raw` */
    uint32_t noise; /* the next bits nobody can predict */
    uint8_t raw[ST_TRACK_BYTES];

    /* the DMA chip */
    uint16_t mode;
    uint32_t address;
    uint8_t count;
    uint32_t left; /* bytes, of the count's last one */
    uint8_t fifo[16];
    uint32_t held;

    uint32_t reads; /* sectors, for the report */
    uint32_t writes;
} st_fdc_t;

typedef struct {
    /* registers */
    uint16_t halftone[16];
    uint16_t src_x; /* what an address moves by, signed: in a line, */
    uint16_t src_y; /* and from its last word                       */
    uint16_t dst_x;
    uint16_t dst_y;
    uint32_t src;
    uint32_t dst;
    uint16_t mask[3]; /* a line's first word, the others, its last    */
    uint32_t x_count; /* left in this line, 1 to 65536                */
    uint32_t x_again; /* ... and in the next                          */
    uint32_t y_count; /* lines left; 0 is done                        */
    uint8_t hop;
    uint8_t op;
    uint8_t control; /* busy, hog, smudge, line of the halftone      */
    uint8_t skew; /* and FXSR and NFSR                            */

    uint32_t latch; /* the source's last two words                  */
    uint32_t over; /* bus cycles of its next turn it has had       */
    bool fresh; /* it has not had the bus yet                  */
    uint64_t words;
} st_blit_t;

#define ST_AUDIO 1024u /* samples kept for the platform */

typedef struct {
    uint8_t select;
    uint8_t reg[16];

    uint64_t at; /* the sound is made up to here, in cycles */
    uint32_t tone[3];
    uint32_t noise;
    uint32_t shift;
    uint32_t envelope;
    uint32_t step; /* of an envelope: 32 to a ramp */
    uint8_t high; /* the three square waves, a bit each */
    uint32_t phase; /* of the sample being made */
    uint64_t sum;
    int32_t level; /* of silence, slowly followed */
    int16_t heard; /* its last sample, before anything is added */
    uint32_t have;
    int16_t out[2u * ST_AUDIO];
} st_psg_t;

typedef struct {
    /* registers */
    uint8_t control;
    uint8_t mode;
    uint32_t base; /* the next frame's; the end is past it */
    uint32_t end;
    uint16_t wire_data;
    uint16_t wire_mask;
    uint64_t wire_until; /* when its last transfer is over */

    /* the frame that is being fetched */
    uint32_t at;
    uint32_t until;
    bool fetching;
    uint16_t fifo[4];
    uint32_t first;
    uint32_t have;

    /* what is heard */
    uint64_t next; /* when the sample after this one is, in cycles */
    uint16_t word;
    bool half; /* its second byte is to come, in mono */
    int8_t out[2];
    int64_t sum[2]; /* over the platform's sample */

    /* the LMC1992 */
    bool set_up;
    uint8_t input;
    uint8_t bass;
    uint8_t treble;
    uint8_t master;
    uint8_t side[2];
    int32_t bass_at;
    int32_t treble_at;
    int32_t low[2]; /* the two controls' filters, 256ths */
    int32_t mid[2];

    uint64_t frames;
} st_sound_t;

typedef struct {
    bool plugged; /* option: a pad in the first port */
    uint8_t driven; /* the lines that choose its rows, low */
    uint8_t held[4]; /* a row's keys: four lines, fire, pause */
} st_pads_t;

/* ------------------------------------------------------------------ */
/* Another machine of the family                                       */
/* ------------------------------------------------------------------ */

/* What a register's address has to say. */
typedef enum {
    ST_REFUSED, /* nothing answers there: a bus error */
    ST_ANSWERED,
    ST_NOT_MINE, /* it is as on an STE */
} st_answer_t;

/* A machine's sound that is not the YM2149's: its samples up to `when`; the
 * last of them, for `part` of the time the platform's lasts; and that one,
 * with the YM2149's in it. */
typedef struct {
    void (*to)(st_t *s, uint64_t when);
    void (*last)(st_t *s, uint32_t part);
    void (*mix)(st_t *s, int32_t ym, int32_t out[2]);
} st_digital_t;

/*
 * What a later machine has round these chips, or in the place of one: its
 * video, the way its interrupts take to the processor, and the I/O page's
 * addresses it knows better. An ST and an STE have none of it.
 */
typedef struct {
    st_answer_t (*read)(st_t *s, uint32_t off, uint32_t size, uint32_t *out);
    st_answer_t (*write)(st_t *s, uint32_t off, uint32_t size, uint32_t v);
    /* The RESET line, after the chips described here; and power. */
    void (*reset)(st_t *s);
    void (*power_on)(st_t *s);
    void (*event)(st_t *s, uint64_t when);
    /* The ST's MFP asks for an interrupt, or no longer does. */
    void (*mfp_irq)(st_t *s, bool on);
    uint32_t (*iack)(st_t *s, uint32_t level);
    /* The platform's serial line: the port it is on is ready, and gets
     * what arrived. */
    bool (*serial_ready)(const st_t *s);
    void (*serial_rx)(st_t *s, uint8_t byte);

    void (*video_run)(st_t *s, uint64_t until);
    uint64_t (*video_due)(const st_t *s);
    /* The platform's pixels in one of the picture's: across, down. */
    void (*dots)(const st_t *s, int32_t out[2]);

    /* What follows may be NULL. In the place of an STE's sound: */
    const st_digital_t *sound;
    /* The YM2149's port A was written. */
    void (*port)(st_t *s, uint8_t v);
    /* A hard disk's controller behind the DMA chip, and its registers, by
     * the three lowest bits of 8606; and that chip was told something. */
    uint8_t (*disk_read)(st_t *s, uint32_t reg);
    void (*disk_write)(st_t *s, uint32_t reg, uint8_t v);
    void (*dma_moved)(st_t *s);
} st_board_t;

/* ------------------------------------------------------------------ */
/* The machine                                                         */
/* ------------------------------------------------------------------ */

struct st {
    const st_board_t *board; /* NULL: an ST, or an STE */
    uint32_t fast; /* the processor's clock is ST_HZ times two to this */
    uint32_t space; /* where RAM could be: up to here                  */
    uint32_t blit_cycle; /* what one of the blitter's on the bus takes */
    bool drive_asks; /* a hard disk, on the floppy controller's line   */
    m68k_cpu_t *cpu;
    emu_bus_t *bus;
    emu_machine_io_t io;

    uint8_t *ram; /* the platform's; never NULL once started */
    uint32_t ram_size;
    uint8_t bank[2]; /* what is fitted: 0, or 1 to 3 for 128K to 2M */
    uint8_t memory; /* FF8001                                     */
    bool aliased; /* it does not say what is fitted             */

    bool ste;
    bool mono;
    bool blitter;
    bool fpu; /* option: a 68881 at FFFA40, or a 68882 */
    bool mmu_off; /* option, of a 68030: it translates nothing */
    bool borders; /* option: the picture has them */

    uint64_t at[ST_EV_COUNT];
    uint64_t happening; /* the time of the event that is being seen to */
    bool others_known; /* st_events' soonest but the video's is still it */
    bool leave; /* a frame is over: back to the platform */

    /* The wall's clock, from set_time, in microseconds. */
    uint64_t host_now;
    uint64_t host_epoch;
    bool host_known;

    mc68901_t mfp;
    st_acia_t acia[2]; /* the keyboard's, MIDI's */
    st_video_t video;
    st_ikbd_t ikbd;
    st_fdc_t fdc;
    st_psg_t psg;
    st_blit_t blit;
    st_sound_t sound;
    st_pads_t pads;
    m68k_fpcir_t fpcir;

    uint32_t bus_errors; /* I/O addresses nothing answers at */

    /* the bus cycle a chip is being asked in: st_bus_time */
    uint64_t asked_at; /* by the instruction that started then */
    uint32_t asked[2]; /* the video's reads and writes of it   */
    uint64_t blit_at; /* the blitter's, or 0: the processor's */
};

/* An event's time, or ST_NEVER. */
void st_at(st_t *s, uint32_t event, uint64_t when);
/*
 * Everything that was due by now, soonest first; and the deadline for what
 * comes next.
 *
 * **The video's events may be late.** There are three a line, twenty-six
 * thousand a second for the interrupts of a few hundred, and most change
 * nothing a program could see before it asks. So the processor is stopped
 * for the ones that do -- the frame's end, a line's picture when it is to
 * be drawn, the edge that timer B interrupts at, a line's start when level
 * 2 is not masked -- and the others are made up here, each with its own
 * time, before the I/O page answers, before an interrupt is acknowledged,
 * and before any later event.
 */
void st_events(st_t *s);
/* A time of the machine's by the processor's clock, which may be the faster. */
uint64_t st_cpu_time(const st_t *s, uint64_t when);
/* One of the MFP's input lines. */
void st_line(st_t *s, uint32_t line, bool high);

static inline uint64_t st_now(const st_t *s)
{
    return s->cpu->cycles >> s->fast;
}

/* v * num / den, rounded down, where v may be a year of cycles. */
static inline uint64_t st_scale(uint64_t v, uint32_t num, uint32_t den)
{
    return v / den * num + v % den * num / den;
}

/* The first time at which an MFP's clock reads `next`. */
uint64_t st_mfp_when(uint64_t next);
static inline uint64_t st_mfp_clock(const st_t *s)
{
    return st_scale(st_now(s), ST_MFP_HZ, ST_HZ);
}

/* When the bus cycle that reaches a chip now starts: st_now is when its
 * instruction did. For the video alone, once for each. */
uint64_t st_bus_time(st_t *s, bool write);

/* A picture is over: what the chips do once for each, and the platform's
 * turn. */
void st_frame_over(st_t *s);

/* A word of the machine's memory, for the chips that fetch their own. */
static inline uint32_t st_ram16(const st_t *s, uint32_t addr)
{
    return (addr + 1u < s->ram_size)
               ? ((uint32_t)s->ram[addr] << 8) | s->ram[addr + 1u]
               : 0xFFFFu;
}

/* A bus cycle of the blitter's, which can be anywhere the supervisor's can:
 * the chips' registers too. Nothing there reads as ones. */
uint32_t st_dma_read(st_t *s, uint32_t addr);
void st_dma_write(st_t *s, uint32_t addr, uint32_t v);

/* ------------------------------------------------------------------ */
/* Each chip: at reset, at its event, and its registers. The register  */
/* functions return false where nothing answers, which is a bus error. */
/* ------------------------------------------------------------------ */

void st_video_init(st_t *s);
void st_video_reset(st_t *s);
void st_video_run(st_t *s, uint64_t until);
/* The first time its events may no longer wait for somebody to look: see
 * st_events. */
uint64_t st_video_due(const st_t *s);
bool st_video_read(st_t *s, uint32_t reg, uint32_t size, uint32_t *out);
bool st_video_write(st_t *s, uint32_t reg, uint32_t size, uint32_t v);

void st_acia_event(st_t *s, uint32_t i, uint64_t when);
uint8_t st_acia_read(st_t *s, uint32_t reg);
void st_acia_write(st_t *s, uint32_t reg, uint8_t v);

void st_ikbd_init(st_t *s);
void st_ikbd_event(st_t *s, uint64_t when);
/* A byte the keyboard's ACIA has sent it. */
void st_ikbd_receive(st_t *s, uint8_t v);
/* Once a frame: what the platform's keyboard and mouse have. */
void st_ikbd_poll(st_t *s);

void st_fdc_init(st_t *s);
void st_fdc_reset(st_t *s);
void st_fdc_event(st_t *s, uint64_t when);
/* Once a frame: a disk that has been put in a drive. */
void st_fdc_poll(st_t *s);
/* What each drive has done since this was last asked. */
void st_fdc_lights(st_t *s, uint8_t drive[EMU_FB_DRIVES]);
/* The DMA chip, for a hard disk's controller: whether it is set to move
 * bytes that way, out of memory or into it; one of them; and that
 * controller's interrupt, on the line it shares with the floppy's. */
bool st_dma_flows(const st_t *s, bool out);
bool st_dma_put(st_t *s, uint8_t v);
bool st_dma_get(st_t *s, uint8_t *v);
void st_drive_asks(st_t *s, bool on);
bool st_fdc_read(st_t *s, uint32_t reg, uint32_t size, uint32_t *out);
bool st_fdc_write(st_t *s, uint32_t reg, uint32_t size, uint32_t v);

void st_blit_reset(st_t *s);
void st_blit_event(st_t *s);
bool st_blit_read(st_t *s, uint32_t reg, uint32_t size, uint32_t *out);
bool st_blit_write(st_t *s, uint32_t reg, uint32_t size, uint32_t v);

void st_sound_reset(st_t *s);
void st_sound_event(st_t *s);
/* Its samples up to `when`; the last of them, for `part` of the time the
 * platform's lasts; and that one, with the YM2149's in it. */
void st_sound_to(st_t *s, uint64_t when);
void st_sound_last(st_t *s, uint32_t part);
void st_sound_mix(st_t *s, int32_t ym, int32_t out[2]);
bool st_sound_read(st_t *s, uint32_t reg, uint32_t size, uint32_t *out);
bool st_sound_write(st_t *s, uint32_t reg, uint32_t size, uint32_t v);

void st_pads_reset(st_t *s);
bool st_pads_read(st_t *s, uint32_t reg, uint32_t size, uint32_t *out);
bool st_pads_write(st_t *s, uint32_t reg, uint32_t size, uint32_t v);
/* An evdev code, if it is one of the pad's. */
bool st_pads_key(st_t *s, uint32_t ev, bool down);

void st_psg_reset(st_t *s);
/* The sound up to now, for before it changes; and at a frame's end, given
 * to the platform. */
void st_psg_run(st_t *s);
void st_psg_flush(st_t *s);
uint8_t st_psg_read(st_t *s, uint32_t reg);
void st_psg_write(st_t *s, uint32_t reg, uint8_t v);
/* The drive its port A selects, or NULL, and the side. */
st_drive_t *st_psg_drive(st_t *s, uint32_t *side);

/* ------------------------------------------------------------------ */
/* The machine as a frontend, for one that is made round it            */
/* ------------------------------------------------------------------ */

/* There is one; `board`, or NULL for what is described here. */
st_t *st_machine(void);
/* The options an STE and its successors have. */
const char *st_common_options(st_t *s);
/* ... but for which monitor there is. */
void st_other_options(st_t *s);
/* "mmu", of a machine with a 68030: what is wrong with it, or NULL; and what
 * it asks for, given to the processor. */
const char *st_mmu_option(st_t *s);
void st_mmu(const st_t *s, m68k_cpu_t *c);
/* What there is in place of a ROM, or NULL. */
const char *st_no_rom(const uint8_t *image, uint32_t size);
/* The I/O page at `base`; the cartridge port, and RAM up to where a machine
 * could have had it, from `image` on. Once for each place they answer at. */
bool st_add_io(st_t *s, uint32_t base);
bool st_add_cartridge(st_t *s, uint32_t image);
bool st_map_ram(st_t *s, uint32_t image, uint32_t space);
void st_core_devices(st_t *s, m68k_cpu_t *c, emu_bus_t *bus);
void st_power_on(st_t *s);
void st_set_time(emu_cpu_t *cpu, uint64_t now);
emu_run_reason_t st_run(emu_cpu_t *cpu, uint32_t budget, uint32_t *retired);
emu_run_reason_t st_step(emu_cpu_t *cpu);
void st_report_chips(const st_t *s, emu_print_fn out, void *ctx);

#endif /* ST_H */
