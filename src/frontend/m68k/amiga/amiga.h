/* SPDX-License-Identifier: Apache-2.0 */
/*
 * amiga.h - the Commodore Amiga, inside: what its chips have between them.
 *
 * Time is Agnus's colour clocks, one a slot of the chip memory's bus, 3.55
 * million a second (PAL). Nothing here runs by itself: the processor goes on
 * until something is asked of the chips, or until the event that comes next,
 * and they are brought up to that slot.
 */
#ifndef AMIGA_H
#define AMIGA_H

#include "amiga_audio.h"
#include "amiga_blit.h"
#include "amiga_denise.h"

#include "emu/emu_bus.h"
#include "emu/emu_dev.h"
#include "emu/emu_machine.h"
#include "m68k/ata.h"
#include "m68k/m68020.h"
#include "m68k/m68k_cpu.h"
#include "m68k/mos8520.h"
#include "m68k/nibble_rtc.h"
#include "m68k/wd33c93.h"

#define AMIGA_NEVER UINT64_MAX
#define AMIGA_HOLES 6u

typedef struct amiga amiga_t;

/* INTREQ and INTENA */
enum {
    AMIGA_INT_TBE = 0,
    AMIGA_INT_DSKBLK,
    AMIGA_INT_SOFT,
    AMIGA_INT_PORTS,
    AMIGA_INT_COPER,
    AMIGA_INT_VERTB,
    AMIGA_INT_BLIT,
    AMIGA_INT_AUD0,
    AMIGA_INT_RBF = 11,
    AMIGA_INT_DSKSYN,
    AMIGA_INT_EXTER,
    AMIGA_INT_INTEN,
};

/* DMACON */
#define AMIGA_DMA_AUD 0x000Fu
#define AMIGA_DMA_DSK 0x0010u
#define AMIGA_DMA_SPR 0x0020u
#define AMIGA_DMA_BLT 0x0040u
#define AMIGA_DMA_COP 0x0080u
#define AMIGA_DMA_BPL 0x0100u
#define AMIGA_DMA_ON 0x0200u
#define AMIGA_DMA_NASTY 0x0400u

typedef enum {
    AMIGA_COP_STOPPED = 0, /* until the next frame, or a jump */
    AMIGA_COP_FIRST,       /* the first word is fetched next */
    AMIGA_COP_SECOND,
    AMIGA_COP_WAIT, /* for the beam, or the blitter */
} amiga_cop_state_t;

typedef struct {
    /* registers */
    uint16_t dmacon;
    uint16_t bplcon0;
    uint16_t diwstrt;
    uint16_t diwstop;
    uint16_t diwhigh;
    bool high_counts;
    uint16_t ddfstrt;
    uint16_t ddfstop;
    uint16_t fmode;
    uint32_t bplpt[AMIGA_PLANES];
    int16_t bplmod[2]; /* the odd planes', and the even ones' */
    uint32_t sprpt[AMIGA_SPRITES];
    uint32_t coplc[2];
    bool danger; /* COPCON */
    uint16_t blit_height; /* BLTSIZV */

    /* the beam */
    uint64_t at; /* slots done, since it was switched on */
    uint32_t h;
    uint32_t v;
    uint32_t length; /* of this line */
    bool lof;        /* a long frame */
    bool lol;        /* and a long line, every other of an NTSC picture's */
    bool alike;      /* LOLDIS: not so */
    uint64_t frames;

    /* planes */
    bool window;   /* open, vertically */
    bool fetching;
    bool last;     /* the unit that adds the modulos */
    bool asked;    /* DDFSTOP has been passed */
    uint32_t phase;

    /* sprites */
    struct {
        uint16_t pos, ctl;
        bool on;     /* it has a row in each line */
        bool reload; /* this line's words are its next place */
    } spr[AMIGA_SPRITES];

    /* the Copper */
    amiga_cop_state_t cop;
    uint32_t cop_pc;
    uint16_t ir1, ir2;
    bool skip;

    uint32_t starved; /* slots that the blitter had while the processor waited */
    uint32_t stolen;  /* the processor's periods, in this line */
    bool took;        /* its last slot was another's */
    bool had;         /* somebody had the last slot of all */
    bool paying;      /* it waits, and is told how long */
} agnus_t;

#define AMIGA_DRIVES EMU_MACHINE_FLOPPIES
#define AMIGA_TRACK_BYTES 12668u /* of cells: a turn, at 7 colour clocks each */
#define AMIGA_DISK_FIFO 3u

/* A drive, with the track under its head. */
typedef struct {
    emu_media_t disk;
    emu_media_t next; /* the one that is being put in */
    uint64_t next_at; /* 0: none is */
    bool here;        /* it is connected */
    bool motor;
    bool selected;
    bool changed; /* no disk, or one that no step has been made with */
    bool dirty;
    bool told; /* the platform, that it is written on */
    uint8_t did; /* emu_fb_drive_t, since the last picture */
    uint32_t cylinder;
    uint32_t loaded;   /* the track that `track` is */
    uint64_t spins_at; /* the motor is up to speed */
    uint8_t track[AMIGA_TRACK_BYTES];
} amiga_drive_t;

typedef struct {
    amiga_drive_t drive[AMIGA_DRIVES];
    uint8_t pins; /* CIA B's port B */
    uint32_t side;
    /* registers */
    uint32_t pt;
    uint16_t len;
    uint16_t sync;
    /* what it is doing */
    bool on;       /* DSKLEN was written twice */
    bool synced;   /* the sync word has come, if it was waited for */
    uint32_t left; /* words, in memory */
    uint16_t shift;
    bool equal; /* it is the sync word */
    uint32_t bits;
    uint16_t word; /* going out, */
    uint32_t out;  /* so many bits of it */
    uint16_t fifo[AMIGA_DISK_FIFO];
    uint32_t held;
    uint8_t byte;
    bool byte_ready;
    uint64_t at; /* the cells before are done */
    uint32_t cell;
    uint64_t reads, writes; /* words, for the report */
    uint64_t lost;          /* sectors that were written over with something else */
} amiga_disk_t;

#define AMIGA_KEYS 32u

typedef struct {
    /* the keyboard */
    uint8_t queue[AMIGA_KEYS];
    uint32_t have;
    uint32_t state;
    uint64_t at;
    uint64_t low_at;
    uint8_t code;
    bool lost;
    bool caps;
    bool held[128];
    /* the ports */
    uint8_t mouse[2]; /* its counts, across and down */
    uint8_t count[2]; /* and the other port's, from JOYTEST */
    uint32_t buttons; /* left, right, middle */
    uint8_t stick;
    bool stick_keys;
    /* the platform's pointer */
    bool host_seen;
    uint32_t host[2];
    int32_t rest[2];
} amiga_input_t;

/* Who decodes the addresses, and so what is where. */
typedef enum {
    AMIGA_GARY = 0, /* the 500's, and the 1000's and 2000's like it */
    AMIGA_GAYLE,    /* the 600's and the 1200's */
    AMIGA_FAT_GARY, /* the 3000's and the 4000's */
} amiga_gary_t;

typedef enum { AMIGA_NO_CLOCK = 0, AMIGA_OKI, AMIGA_RICOH } amiga_clock_t;

/* The 3000's SCSI port: the DMA controller, the chip and the bus behind it. */
typedef struct {
    scsi_bus_t bus;
    wd33c93_t wd;
    uint32_t words; /* a register, and no more */
    uint32_t addr;
    uint16_t control;
    uint8_t held[4]; /* came in, and not yet a long word */
    uint32_t nheld;
    bool moves; /* a burst is on its way */
    uint32_t waits; /* as wd.wait_us was */
    uint64_t at;
} amiga_scsi_t;

/* What is on the board beside the chips. */
typedef struct {
    amiga_gary_t kind;
    amiga_clock_t clock;
    nibble_rtc_t rtc;
    /* the IDE port, and the machine's hard disk on it */
    bool ide_here;
    bool scsi_here; /* amiga_scsi_t */
    bool ide_was; /* its interrupt line, when it was last looked at */
    ata_disk_t ide;
    uint64_t ide_at; /* it has done what it was busy with */
    /* Gayle's */
    uint8_t change;
    uint8_t enable;
    uint8_t timing;
    uint32_t id_bit;
    /* the large Gary's */
    bool fails;          /* where nothing answers is a bus error */
    bool waits_for_ever; /* or not even that: written, and no more */
    bool timed_out;
    bool cold;
    bool no_irqs;
    uint8_t ramsey;
} amiga_board_t;

struct amiga {
    m68k_cpu_t *cpu;
    emu_bus_t *bus;
    emu_machine_io_t io;

    /* which one it is */
    const char *model;
    amiga_chips_t chips;
    uint32_t drives;
    bool pal;      /* the picture's, which BEAMCON0 may change */
    bool pal_made; /* its crystal's, and Agnus's number says so */
    uint32_t cck; /* the processor's periods in a colour clock */
    uint8_t core; /* m68k_model_t */
    bool fpu;

    /* memory */
    uint8_t *chip;
    uint32_t chip_size;
    uint32_t mask; /* of a word's address in it */
    uint8_t *slow;
    uint32_t slow_size;
    uint8_t *fast;
    uint32_t fast_size;
    uint8_t *near; /* Ramsey's, on the board and below 0800_0000 */
    uint32_t near_size;
    const uint8_t *rom;
    uint32_t rom_size;
    bool overlay; /* and it is at 0 too */
    struct amiga_hole {
        amiga_t *a;
        uint32_t base;
    } hole[AMIGA_HOLES];
    uint32_t mapped[AMIGA_HOLES + 8u]; /* where the bus has something of it */
    uint32_t nmapped;
    uint32_t nholes;
    uint32_t want_chip;
    uint32_t want_slow;
    uint32_t fast_at; /* where the system put its board; 0 before */
    uint32_t place;   /* half of that */

    agnus_t agnus;
    amiga_blit_t blit;
    amiga_audio_t audio;
    amiga_denise_t denise;
    mos8520_t cia[2];
    amiga_disk_t disk;
    amiga_input_t input;
    amiga_board_t board;
    amiga_scsi_t scsi;

    /* Paula's rest */
    uint16_t intreq;
    uint16_t intena;
    uint16_t adkcon;
    uint16_t serper;
    uint16_t serdat;  /* waiting to go */
    uint16_t serdatr; /* what came */
    bool tx_waits;
    bool tx_busy;
    uint64_t tx_at;
    uint64_t rx_at;
    uint16_t tx_shift;
    uint16_t potgo;
    uint32_t levels; /* the processor's lines that are up */

    bool drawn; /* this frame is drawn, */
    bool shown; /* and shown when it is over */
    bool leave;
    bool reset_asked;
    uint64_t host_now;
    uint64_t host_epoch;
    bool host_known;
    uint64_t strange; /* accesses where nothing is */
};

/* ------------------------------------------------------------------ */

/* amiga_machine.c */
amiga_t *amiga_machine(void);
uint64_t amiga_now(const amiga_t *a); /* in colour clocks, by the processor */
/* The chips up to now, and when the processor is to stop next. */
void amiga_catch_up(amiga_t *a, uint64_t now);
void amiga_plan(amiga_t *a);
/* A word that something other than the processor put in chip memory. */
void amiga_wrote(amiga_t *a, uint32_t addr);
void amiga_dma_writes(amiga_t *a, uint32_t addr);
void amiga_line_over(amiga_t *a, uint32_t line);
void amiga_frame_over(amiga_t *a);

static inline uint16_t amiga_get(const amiga_t *a, uint32_t addr)
{
    const uint8_t *const p = a->chip + (addr & a->mask);

    return (uint16_t)(p[0] << 8 | p[1]);
}

/* amiga_regs.c: the chips' registers, by their offset from DFF000. A write is
 * the processor's or the Copper's, in the slot Agnus is at. */
uint16_t amiga_reg_read(amiga_t *a, uint32_t reg);
void amiga_reg_write(amiga_t *a, uint32_t reg, uint16_t v);
void amiga_raise(amiga_t *a, uint32_t bit);
void amiga_interrupts(amiga_t *a);
void amiga_regs_reset(amiga_t *a);

void amiga_serial_run(amiga_t *a, uint64_t now);

/* amiga_agnus.c */
void agnus_reset(amiga_t *a);
void agnus_run(amiga_t *a, uint64_t to);
/* The processor wants the bus: slots until it has had one. */
uint32_t agnus_wait(amiga_t *a);
/* When something of it will ask for an interrupt, or a line ends. */
uint64_t agnus_next(const amiga_t *a);
void agnus_jump(amiga_t *a, uint32_t which);
uint32_t agnus_lines(const amiga_t *a);      /* of this frame */
uint32_t agnus_first_line(const amiga_t *a); /* after the vertical blanking */

/* amiga_disk.c */
void amiga_disk_start(amiga_t *a);
void amiga_disk_reset(amiga_t *a);
void amiga_disk_run(amiga_t *a, uint64_t to);
bool amiga_disk_slot(amiga_t *a);
void amiga_disk_length(amiga_t *a, uint16_t v);
uint16_t amiga_disk_byte(amiga_t *a);
/* CIA B's port, and what CIA A's says of the drives. */
void amiga_disk_port(amiga_t *a, uint8_t pins);
uint8_t amiga_disk_says(amiga_t *a);
void amiga_disk_poll(amiga_t *a);
/* What each drive has done since this was last asked. */
void amiga_disk_lights(amiga_t *a, uint8_t drive[EMU_FB_DRIVES]);

/* amiga_board.c: false when nothing is at that address, or, of `nobody`, when
 * that is a bus error. */
bool amiga_board_read(amiga_t *a, uint32_t addr, uint32_t size, uint32_t *out);
bool amiga_board_write(amiga_t *a, uint32_t addr, uint32_t size, uint32_t v);
bool amiga_board_nobody(amiga_t *a);
bool amiga_board_asks(const amiga_t *a);
uint64_t amiga_board_next(const amiga_t *a);
void amiga_board_run(amiga_t *a);
void amiga_board_reset(amiga_t *a);
void amiga_board_start(amiga_t *a);

/* amiga_scsi.c */
bool amiga_scsi_asks(const amiga_t *a);
bool amiga_scsi_read(amiga_t *a, uint32_t addr, uint32_t size, uint32_t *out);
bool amiga_scsi_write(amiga_t *a, uint32_t addr, uint32_t size, uint32_t v);
void amiga_scsi_run(amiga_t *a);
void amiga_scsi_reset(amiga_t *a);
void amiga_scsi_start(amiga_t *a);

/* amiga_input.c */
void amiga_input_start(amiga_t *a);
void amiga_input_poll(amiga_t *a);
void amiga_input_run(amiga_t *a, uint64_t now);
void amiga_input_handshake(amiga_t *a, bool high);
uint16_t amiga_input_joy(const amiga_t *a, uint32_t port);
uint16_t amiga_input_pots(const amiga_t *a);
uint8_t amiga_input_fire(const amiga_t *a);
void amiga_input_joytest(amiga_t *a, uint16_t v);

#endif /* AMIGA_H */
