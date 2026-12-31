/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_ecm.h - the Error Control Module, RH850/U2B section 56.
 *
 * Every monitor of the part reports here, by a number (table 56.11), and
 * software says what each error does: an interrupt to the cores it names,
 * EI level or FE level, an internal reset, the error output pin, the port
 * safe state, or the start of a timer that does one of the last if the
 * interrupt's handler does not stop it.
 *
 * **It is two units**, a master and a checker, each with its status flags,
 * its error output and its triggers. What the part reports reaches both;
 * only their set and clear registers are written apart, and while the two
 * disagree there is an error of its own, number 20 -- which is why the
 * manual has ECMPEM masked round every such pair of writes.
 *
 * **An interrupt of the ECM is not FENMI**, whatever INTECMNMI is called:
 * EI level is EIINT8 of the cores named, or EIINT9 of a core whose own lock
 * step failed, and FE level is FEINT, which its FEINTMSK masks out of reset
 * (g4mh_intc.h, FEINC).
 *
 * Who reports here: the window watchdogs (228, 260, 292), OSTM1 and OSTM2
 * (80, 81), software through the pseudo error registers, and the ECM itself
 * (2 to 5, 11, 20). A trigger is told to the ports, which turn off the
 * outputs that ask for it, and the checker's error output is on a pin where
 * a program puts it (g4mh_port.h); the master's has a pin of its own, which
 * ECMmSSE0_0 reads.
 */
#ifndef G4MH_ECM_H
#define G4MH_ECM_H

#include <stdbool.h>
#include <stdint.h>

#include "emu/emu_dev.h"

struct g4mh_intc;
struct g4mh_ostm;

/* Table 56.3: the common registers, the master's and the checker's. */
#define G4MH_ECM_BASE 0xFFCCD000u
#define G4MH_ECM_SIZE 0x3000u
#define G4MH_ECMM 0x1000u
#define G4MH_ECMC 0x2000u

/* The U2B6's indices (table 56.2): 3 cores, 10 words of errors. */
#define G4MH_ECM_PES 3u
#define G4MH_ECM_WORDS 10u
#define G4MH_ECM_TRIGGERS 3u

/* The common registers. The arrays are a word an error word, 3CH apart. */
#define G4MH_ECM_EPCFG 0x000u
#define G4MH_ECM_ISCFG(j) (0x004u + 4u * (j))
#define G4MH_ECM_INCFG(i, j) (0x040u + 0x3Cu * (i) + 4u * (j))
#define G4MH_ECM_IRCFG(j) (0x220u + 4u * (j))
#define G4MH_ECM_EMK(j) (0x25Cu + 4u * (j))
#define G4MH_ECM_ETMK(n, j) (0x298u + 0x3Cu * (n) + 4u * (j))
#define G4MH_ECM_ESSTC(j) (0x478u + 4u * (j))
#define G4MH_ECM_KCPROT 0x4B4u
#define G4MH_ECM_PE(j) (0x4B8u + 4u * (j))
#define G4MH_ECM_DTMCTL 0x4F4u
#define G4MH_ECM_DTMR 0x4F8u
#define G4MH_ECM_DTMCMP 0x4FCu
#define G4MH_ECM_DTMCFG(j) (0x500u + 4u * (j))
#define G4MH_ECM_EOCCFG 0x71Cu
#define G4MH_ECM_ETCCFG(n) (0x720u + 4u * (n))
#define G4MH_ECM_PEM 0x740u

/* The master's and the checker's, from ECMM or ECMC. */
#define G4MH_ECM_ESET 0x000u
#define G4MH_ECM_ECLR 0x004u
#define G4MH_ECM_ESETN(n) (0x008u + 8u * (n))
#define G4MH_ECM_ECLRN(n) (0x00Cu + 8u * (n))
#define G4MH_ECM_ESSTR(j) (0x048u + 4u * (j))

#define G4MH_ECM_KEY 0xA5A5A500u /* and KCE in bit 0 */

#define G4MH_ECM_DTMSTA 0x01u
#define G4MH_ECM_DTMSTP 0x02u
#define G4MH_ECM_DTMSTACNTCLK 0x10u

#define G4MH_ECM_PEM_MSKC 0x1u
#define G4MH_ECM_PEM_MSKM 0x2u

/* Error numbers this tree can raise. */
#define G4MH_ECM_ERR_ESET 2u /* and ESETn from 3 */
#define G4MH_ECM_ERR_DELAY 11u
#define G4MH_ECM_ERR_COMPARE 20u
#define G4MH_ECM_ERR_OSTM(n) (79u + (n)) /* OSTM1 and OSTM2 */
#define G4MH_ECM_ERR_DCLS(pe) (224u + 32u * (pe))
#define G4MH_ECM_ERR_WDTB(n) (228u + 32u * (n))
#define G4MH_ECM_ERR_ACCESS(pe) (255u + 32u * (pe))

/* Its interrupts on each core's INTC1 (table 56.5). */
#define G4MH_ECM_CHANNEL 8u
#define G4MH_ECM_DCLS_CHANNEL 9u

/* An error whose internal reset is enabled. */
typedef void (*g4mh_ecm_reset_fn)(void *ctx, unsigned error);

/* A trigger, or an error output, may not be what it was. The dynamic mode's
 * wave is not told of: it is OSTM0's, and is there to be asked for. */
typedef void (*g4mh_ecm_told_fn)(void *ctx);

/* The master's half or the checker's. */
typedef struct g4mh_ecm_half {
    uint32_t sse[G4MH_ECM_WORDS]; /* ECMmESSTRj, bit 0_0 apart */
    bool out;                     /* the error output is at its error level */
    bool trig[G4MH_ECM_TRIGGERS];
} g4mh_ecm_half_t;

typedef struct g4mh_ecm {
    struct g4mh_intc *pe[G4MH_ECM_PES]; /* each core's, or NULL */
    const struct g4mh_ostm *ostm0;      /* the dynamic mode's wave, or NULL */
    g4mh_ecm_reset_fn reset;
    void *reset_ctx;
    g4mh_ecm_told_fn told; /* the ports, or NULL */
    void *told_ctx;

    g4mh_ecm_half_t half[2]; /* the master, the checker */

    uint32_t iscfg[G4MH_ECM_WORDS];
    uint32_t incfg[G4MH_ECM_PES][G4MH_ECM_WORDS];
    uint32_t ircfg[G4MH_ECM_WORDS];
    uint32_t emk[G4MH_ECM_WORDS];
    uint32_t etmk[G4MH_ECM_TRIGGERS][G4MH_ECM_WORDS];
    uint32_t dtmcfg[G4MH_ECM_WORDS];
    uint32_t dtmcmp;
    uint32_t eoccfg;
    uint32_t etccfg[G4MH_ECM_TRIGGERS];
    uint32_t pem;
    bool dynamic; /* EPCFG.ECMSL0 */
    bool kce;

    bool delay;      /* the delay timer runs, from delay_at  */
    bool delay_done; /* and has met its compare value        */
    uint64_t delay_at;

    /* The last error that set each, for its clear to wait on. */
    uint64_t out_at;
    uint64_t trig_at[G4MH_ECM_TRIGGERS];

    uint64_t now; /* in CLK_ECMCNT's periods */
} g4mh_ecm_t;

/*
 * Out of reset, with no core yet: g4mh_ecm_attach names each core's
 * interrupt controller as the core is made.
 */
void g4mh_ecm_init(g4mh_ecm_t *e, const struct g4mh_ostm *ostm0,
                   g4mh_ecm_reset_fn reset, void *reset_ctx);
void g4mh_ecm_attach(g4mh_ecm_t *e, unsigned pe, struct g4mh_intc *intc);

/* Who hears of its triggers and outputs, until the next g4mh_ecm_init. */
void g4mh_ecm_tell(g4mh_ecm_t *e, g4mh_ecm_told_fn told, void *ctx);

/* ERROROUTnZ at its error level: either half's trigger does it. */
bool g4mh_ecm_trigger(const g4mh_ecm_t *e, unsigned n);

/* ERROROUT_C's level: false is an error. */
bool g4mh_ecm_errorout_c(const g4mh_ecm_t *e);

/* Error `number` has occurred: one the part does not have is no error. */
void g4mh_ecm_error(g4mh_ecm_t *e, unsigned number);

/* Up to `now`, in periods of CLK_ECMCNT since the reset. */
void g4mh_ecm_set_time(g4mh_ecm_t *e, uint64_t now);

/* A context is the g4mh_ecm_t, mapped at G4MH_ECM_BASE. */
extern const emu_dev_ops_t g4mh_ecm_ops;

#endif /* G4MH_ECM_H */
