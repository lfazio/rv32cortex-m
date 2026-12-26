/* SPDX-License-Identifier: Apache-2.0 */
/*
 * dsp56001.h - the DSP56001: a 24-bit signal processor with three memories
 * that are read at once, two accumulators of 56 bits, loops that cost
 * nothing, and on the chip a port for a host and a synchronous serial one.
 *
 * From Motorola's DSP56000/DSP56001 user's manual of 1990 and the data
 * sheet of 1991. No simulator's source was read.
 *
 * It counts in periods of its oscillator, two to an instruction cycle. The
 * outside reaches it between two calls of dsp56001_run and never during
 * one, so a program that waits for the outside is passed over at once.
 *
 * What the manual leaves open, or what is left out:
 *  - an address register written by a move is not there yet for the next
 *    instruction's address: that one is made from the old value;
 *  - an interrupt is taken between two instructions, and costs what its
 *    own cost; the pipeline is not shown otherwise;
 *  - the serial communication interface has its registers and no line, and
 *    its timer does not run;
 *  - IRQA, IRQB and NMI have no pins.
 */
#ifndef DSP56001_H
#define DSP56001_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { DSP56001_X = 0, DSP56001_Y, DSP56001_P, DSP56001_SPACES };

/* The six-bit codes of the registers, as the instructions have them. */
enum {
    DSP56001_X0 = 0x04,
    DSP56001_X1,
    DSP56001_Y0,
    DSP56001_Y1,
    DSP56001_A0,
    DSP56001_B0,
    DSP56001_A2,
    DSP56001_B2,
    DSP56001_A1,
    DSP56001_B1,
    DSP56001_A,
    DSP56001_B,
    DSP56001_R0 = 0x10,
    DSP56001_N0 = 0x18,
    DSP56001_M0 = 0x20,
    DSP56001_SR = 0x39,
    DSP56001_OMR,
    DSP56001_SP,
    DSP56001_SSH,
    DSP56001_SSL,
    DSP56001_LA,
    DSP56001_LC
};

/* The status register. */
enum {
    DSP56001_SR_C = 1u << 0,
    DSP56001_SR_V = 1u << 1,
    DSP56001_SR_Z = 1u << 2,
    DSP56001_SR_N = 1u << 3,
    DSP56001_SR_U = 1u << 4,
    DSP56001_SR_E = 1u << 5,
    DSP56001_SR_L = 1u << 6,
    DSP56001_SR_I = 3u << 8,
    DSP56001_SR_S = 3u << 10,
    DSP56001_SR_T = 1u << 13,
    DSP56001_SR_LF = 1u << 15,
    DSP56001_SR_BITS = 0xAF7Fu
};

/* The host's side of the port, by its three address lines. */
enum {
    DSP56001_ICR = 0,
    DSP56001_CVR,
    DSP56001_ISR,
    DSP56001_IVR,
    DSP56001_NONE,
    DSP56001_RXH,
    DSP56001_RXM,
    DSP56001_RXL
};

/* What it is doing. */
typedef enum {
    DSP56001_RUNNING = 0,
    DSP56001_BOOTING, /* the bootstrap ROM's program */
    DSP56001_WAITING, /* WAIT: for an interrupt */
    DSP56001_STOPPED, /* STOP, or the reset line held */
} dsp56001_state_t;

typedef struct {
    /* The machine's: the memory outside, a word of 24 bits each, and the
     * address bits it looks at. NULL: nothing there, and it reads zeros. */
    uint32_t *outside[DSP56001_SPACES];
    uint32_t outside_mask[DSP56001_SPACES];
    uint8_t mode; /* MODB and MODA, as they are when the reset ends */
    /* HREQ, the host's interrupt, went on or off; or NULL. */
    void (*hreq)(void *ctx, bool on);
    void *ctx;

    uint64_t cycles; /* periods of the oscillator since it was made */
    uint64_t until; /* what they go to, this time */
    uint64_t retired;
    dsp56001_state_t state;

    /* the data ALU: the accumulators with their sign above bit 55 */
    int64_t acc[2];
    uint32_t in[4]; /* X0, X1, Y0, Y1 */

    /* the address ALU */
    uint16_t r[8];
    uint16_t n[8];
    uint16_t m[8];
    uint8_t late; /* the code of the one the last instruction wrote, or 0 */
    uint8_t fresh; /* the same, for the next instruction */
    uint16_t late_was;
    uint16_t fresh_was;

    /* the program controller */
    uint16_t pc;
    uint16_t sr;
    uint16_t la;
    uint16_t lc;
    uint16_t ssh[16];
    uint16_t ssl[16];
    uint8_t sp;
    uint8_t omr;
    bool jumped;
    bool repeat; /* the next instruction is a REP's */
    uint16_t repeat_lc; /* LC as it was before it */
    uint8_t traps; /* the interrupts nothing masks, that wait */
    bool look; /* something about the interrupts changed */
    uint8_t hold; /* so many instructions yet before the next one is taken */
    uint8_t breaking; /* the level of the one whose two words these are */
    uint16_t back; /* and the program they broke into */
    uint16_t at; /* the instruction under way */
    bool spins; /* it jumps to itself for as long as nothing comes */
    uint32_t bus; /* accesses outside, this instruction */
    uint32_t waits; /* and their wait states */

    /* the memory inside */
    uint32_t x[256];
    uint32_t y[256];
    uint32_t p[512];

    uint32_t boot_at;

    /* the peripherals' registers that are only kept */
    uint16_t ipr;
    uint16_t bcr;
    uint16_t pbc, pbddr, pbd;
    uint16_t pcc, pcddr, pcd;
    uint16_t pc_pins; /* port C's, from outside */
    uint16_t scr, sccr;

    /* the host port */
    uint8_t icr;
    uint8_t cvr;
    uint8_t ivr;
    uint8_t hcr;
    bool txde, rxdf; /* the host's side */
    bool htde, hrdf; /* the processor's */
    uint32_t tx, hrx; /* towards the processor */
    uint32_t htx, rx; /* towards the host */
    bool hreq_is;

    /* the synchronous serial port */
    uint16_t cra;
    uint16_t crb;
    uint8_t ssisr;
    bool tue_seen, roe_seen;
    bool tx_on, rx_on; /* this frame */
    bool tx_skip; /* the time slot register was written */
    uint8_t tx_slot, rx_slot; /* of it */
    uint32_t ssi_tx;
    uint32_t ssi_rx;
} dsp56001_t;

/* As switched on, with the reset line held. The machine's fields first. */
void dsp56001_init(dsp56001_t *d);
/* The reset line: held, and let go. */
void dsp56001_reset(dsp56001_t *d, bool held);
/* Until its clock is at `until` or past it by an instruction; or before, just
 * after a program wrote port C's control register: the serial port's clocks
 * are the machine's, which may have to start them. */
void dsp56001_run(dsp56001_t *d, uint64_t until);

uint8_t dsp56001_host_read(dsp56001_t *d, uint32_t reg);
void dsp56001_host_write(dsp56001_t *d, uint32_t reg, uint8_t v);

/* A time slot of the serial port has gone by: `first` of a frame or not (of
 * which the port has as many words as its program said, whatever comes after),
 * with a word as it is in the register, its first bit at the top. The one
 * sent is false if the port left the line alone. */
void dsp56001_ssi_receive(dsp56001_t *d, uint32_t word, bool first);
bool dsp56001_ssi_send(dsp56001_t *d, uint32_t *word, bool first);

/* A register by its code, without what a read or a write of it does. */
uint32_t dsp56001_peek(const dsp56001_t *d, uint32_t code);
void dsp56001_poke(dsp56001_t *d, uint32_t code, uint32_t v);
/* A word of its memory, inside or out; the peripherals are not touched and
 * read zero. */
uint32_t dsp56001_peek_mem(const dsp56001_t *d, uint32_t space, uint16_t a);
void dsp56001_poke_mem(dsp56001_t *d, uint32_t space, uint16_t a, uint32_t v);

#ifdef __cplusplus
}
#endif

#endif
