/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_port.h - the ports, RH850/U2B section 2: which pin does what.
 *
 * R01UH0923EJ0130 sections 2.3 to 2.5, and its attachment "E02-02 List of
 * Port Functions" for which pins and which registers a U2B6 has in its 292
 * pin package. A register is sixteen pins wide and there is a set of them a
 * group; PCRn_m is the same bits the other way, everything about one pin.
 *
 * What a pin does goes out through emu_pins.h, and what is on it comes back
 * the same way; so do the ECM's error triggers, which turn outputs off, and
 * the one alternative function there is a source for, ERROROUT_C.
 *
 * **Not here**: every other alternative function. A pin given to one is
 * neither driven nor shown, and PPRn reads 0 for its output. The LVDS
 * buffers' controls and what a pin is electrically (drive strength, input
 * type, the pulls' voltage) are kept and read back. The noise filters and
 * the edge detection of 2.7 are not there, nor the external interrupts and
 * the ERRORIN inputs behind them.
 */
#ifndef G4MH_PORT_H
#define G4MH_PORT_H

#include <stdbool.h>
#include <stdint.h>

#include "emu/emu_dev.h"
#include "emu/emu_pins.h"

struct g4mh_ecm;

/* Table 2.4. JP0 is laid out as a PORT group 0 of its own. */
#define G4MH_PORT_BASE 0xFFD90000u
#define G4MH_PORT_SIZE 0x8000u
#define G4MH_JPORT_BASE 0xFFDA0000u
#define G4MH_JPORT_SIZE 0x8000u

/* Table 2.11: from a base, and 40H a group. */
#define G4MH_PORT_GROUP 0x40u
#define G4MH_PORT_P 0x0000u
#define G4MH_PORT_PSR 0x0004u
#define G4MH_PORT_PNOT 0x0008u
#define G4MH_PORT_PPR 0x000Cu
#define G4MH_PORT_PM 0x0010u
#define G4MH_PORT_PMC 0x0014u
#define G4MH_PORT_PFC 0x0018u
#define G4MH_PORT_PFCE 0x001Cu
#define G4MH_PORT_PMSR 0x0020u
#define G4MH_PORT_PMCSR 0x0024u
#define G4MH_PORT_PFCAE 0x0028u
#define G4MH_PORT_PFCEAE 0x002Cu
#define G4MH_PORT_PINV 0x0030u
#define G4MH_PORT_PCR 0x2000u /* and 4 a pin */
#define G4MH_PORT_PIBC 0x4000u
#define G4MH_PORT_PBDC 0x4004u
#define G4MH_PORT_PIPC 0x4008u
#define G4MH_PORT_PU 0x400Cu
#define G4MH_PORT_PD 0x4010u
#define G4MH_PORT_PODC 0x4014u
#define G4MH_PORT_PDSC 0x4018u
#define G4MH_PORT_PIS 0x401Cu
#define G4MH_PORT_PISA 0x4024u
#define G4MH_PORT_PUCC 0x4028u
#define G4MH_PORT_PODCE 0x4038u
#define G4MH_PORT_PSFC 0x6000u
#define G4MH_PORT_PEIODC 0x6008u
#define G4MH_PORT_PSFTS 0x6010u
#define G4MH_PORT_PSFTSE 0x6014u
#define G4MH_PORT_PSFTSAE 0x6018u

/* The unit's own. */
#define G4MH_PORT_PKCPROT 0x2F40u
#define G4MH_PORT_PWE 0x2F44u
#define G4MH_PORT_LVDSCTRLC 0x2F58u
#define G4MH_PORT_LVDSCTRLD 0x2F60u
#define G4MH_PORT_PULVSEL5 0x2F80u
#define G4MH_PORT_KEY 0xA5A5A500u /* and PWEE in bit 0 */
#define G4MH_PORT_PWE_LVDS 0x00400000u

/* PCRn_m's bits (table 2.41). */
#define G4MH_PCR_PFC 0x00000001u
#define G4MH_PCR_PFCE 0x00000002u
#define G4MH_PCR_PFCAE 0x00000004u
#define G4MH_PCR_PFCEAE 0x00000008u
#define G4MH_PCR_PM 0x00000010u
#define G4MH_PCR_PIPC 0x00000020u
#define G4MH_PCR_PMC 0x00000040u
#define G4MH_PCR_PPR 0x00000100u
#define G4MH_PCR_P 0x00001000u
#define G4MH_PCR_PIBC 0x00010000u
#define G4MH_PCR_PBDC 0x00020000u
#define G4MH_PCR_PD 0x00040000u
#define G4MH_PCR_PU 0x00080000u
#define G4MH_PCR_PIS 0x00100000u
#define G4MH_PCR_PISA 0x00400000u
#define G4MH_PCR_PDSC 0x01000000u
#define G4MH_PCR_PUCC 0x02000000u
#define G4MH_PCR_PODCE 0x08000000u
#define G4MH_PCR_PODC 0x10000000u
#define G4MH_PCR_PINV 0x40000000u

/* The registers that hold something, a bit a pin. */
enum {
    G4MH_PR_P,
    G4MH_PR_PM,
    G4MH_PR_PMC,
    G4MH_PR_PFC,
    G4MH_PR_PFCE,
    G4MH_PR_PFCAE,
    G4MH_PR_PFCEAE,
    G4MH_PR_PINV,
    G4MH_PR_PIBC,
    G4MH_PR_PBDC,
    G4MH_PR_PIPC,
    G4MH_PR_PU,
    G4MH_PR_PD,
    G4MH_PR_PODC,
    G4MH_PR_PDSC,
    G4MH_PR_PIS,
    G4MH_PR_PISA,
    G4MH_PR_PUCC,
    G4MH_PR_PODCE,
    G4MH_PR_PSFC,
    G4MH_PR_PEIODC,
    G4MH_PR_PSFTS,
    G4MH_PR_PSFTSE,
    G4MH_PR_PSFTSAE,
    G4MH_PR_COUNT
};

/* The groups a U2B6 has, those with pins of the package first. */
#define G4MH_PORT_BANKS 17u
#define G4MH_PORT_GROUPS 32u

typedef struct g4mh_port {
    uint16_t r[G4MH_PORT_GROUPS][G4MH_PR_COUNT];
    uint32_t pwe;
    uint32_t lvds[2]; /* C, D */
    uint16_t pulvsel5;
    bool pwee;

    const struct g4mh_ecm *ecm; /* the triggers and ERROROUT_C, or NULL */
    uint8_t ecm_was; /* a bit each, when the pins were last worked out */
    emu_pin_bank_t bank[G4MH_PORT_BANKS];
    emu_pins_t pins;
} g4mh_port_t;

/* Once, before anything is connected to its pins. */
void g4mh_port_init(g4mh_port_t *p, const struct g4mh_ecm *ecm);

/* Every pin an input again, but P27_0, which is RESETOUT and goes low. */
void g4mh_port_reset(g4mh_port_t *p);

/* The ECM's triggers or its output may have changed. */
void g4mh_port_ecm(g4mh_port_t *p);

/* A context is the g4mh_port_t, mapped at the two bases. */
extern const emu_dev_ops_t g4mh_port_ops;
extern const emu_dev_ops_t g4mh_jport_ops;

#endif /* G4MH_PORT_H */
