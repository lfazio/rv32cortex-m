/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv8m_tz.h - what the three files of the Security Extension share, and
 * what the files the Cortex-M cores share call in them: armv8m_tz.c, the
 * exceptions and the gates, armv8m_tz_mem.c, the attribution unit and
 * every access that has to ask it, and armv8m_tz_scs.c, the registers.
 *
 * Written from the pseudocode of the ARMv8-M ARM (ARM DDI 0553B.z,
 * chapter E2), whose names are in the comments. Where it leaves a choice,
 * the one made is the Cortex-M33's of an RP2350, asked in its Secure state
 * by tests/armv7m-diff (tz.c), or said not to have been.
 *
 * **A core with the extension comes here at the top of each function of
 * armv7m_exc.c**, rather than having its rules mixed into ARMv8-M's: with
 * two banks, two sets of priorities and faults that name a state, hardly
 * a line would be left unchanged.
 */
#ifndef ARMV8M_TZ_H
#define ARMV8M_TZ_H

#include "armv7m_exc.h"

#if ARMV8M_TZ_ANY

/* Beside an exception's number: it is, or is for, the Non-secure state. */
#define ARMV8M_EXC_NS 0x200u

/* EXC_RETURN's fields; bits 23:7 and the prefix are ones, bit 1 zero. */
#define TZ_ER_BASE 0xFFFFFF80u
#define TZ_ER_S 0x40u     /* the code interrupted was Secure            */
#define TZ_ER_DCRS 0x20u  /* set: r4-r11 are not on the stack           */
#define TZ_ER_FTYPE 0x10u /* set: a frame without the FP half           */
#define TZ_ER_MODE 0x08u  /* it was in Thread mode                      */
#define TZ_ER_SPSEL 0x04u
#define TZ_ER_ES 0x01u /* the exception was taken to the Secure state */

/* The word under r4-r11 in a frame, FType in its bit 0. */
#define TZ_SIGNATURE 0xFEFA125Au

#define SFSR_INVEP (1u << 0)
#define SFSR_INVIS (1u << 1)
#define SFSR_INVER (1u << 2)
#define SFSR_AUVIOL (1u << 3)
#define SFSR_INVTRAN (1u << 4)
#define SFSR_LSPERR (1u << 5)
#define SFSR_SFARVALID (1u << 6)
#define SFSR_LSERR (1u << 7)

#define SHCSR_SECUREFAULTENA (1u << 19)
#define CCR_TRD (1u << 20) /* ARMv8.1-M, and the Secure state's alone */

/* tz_aircr */
#define AIRCR_SYSRESETREQS (1u << 3)
#define AIRCR_BFHFNMINS (1u << 13)
#define AIRCR_PRIS (1u << 14)

/* FPCCR: the bits each state has, in its bank; the rest in tz_fpccr. */
#define FPCCR_S (1u << 2)
#define FPCCR_SFRDY (1u << 7)
#define FPCCR_TS (1u << 26)
#define FPCCR_CLRONRETS (1u << 27)
#define FPCCR_LSPENS (1u << 29)
#define FPCCR_BANKED                                                     \
    (FPCCR_ASPEN | FPCCR_UFRDY | FPCCR_SPLIMVIOL | FPCCR_MMRDY |         \
     FPCCR_THREAD | FPCCR_USER | FPCCR_LSPACT)

#define NSACR_CP10 (1u << 10)

/* The exceptions there are two of: 3, 4, 6, 11, 14 and 15. */
#define TZ_BANKED 0xC858u

static inline bool tz_banked(uint32_t exc)
{
    return exc < 16u && ((TZ_BANKED >> exc) & 1u) != 0u;
}

/* The register `f` of state `s`: the core's own if it is in it. */
#define TZ_BK(c, s, f) (*((s) == (c)->secure ? &(c)->f : &(c)->o.f))

#define TZ_PRIS(c) (((c)->tz_aircr & AIRCR_PRIS) != 0u)
/* NMI, HardFault and BusFault are the Non-secure state's. */
#define TZ_BFHFNMINS(c) (((c)->tz_aircr & AIRCR_BFHFNMINS) != 0u)
/* DebugMonitor is the Secure state's (DEMCR.SDME). */
#if ARMV7M_TU
#define TZ_SDME(c) armv7m_dbg_sdme(c)
#else
#define TZ_SDME(c) true
#endif

/* ---- armv8m_tz.c ---- */

void tz_reset(armv7m_cpu_t *c);
/* The two banks, and nothing else: sp is not of the state it was. */
void tz_bank_swap(armv7m_cpu_t *c);
/* Change state, sp with it. */
void tz_set_state(armv7m_cpu_t *c, bool s);

/*
 * An exception is a number, with ARMV8M_EXC_NS for the Non-secure one of a
 * pair or for one that targets that state. tz_target makes it of a number
 * alone, for a fault raised in the state `s`.
 */
uint32_t tz_target(const armv7m_cpu_t *c, uint32_t exc, bool s);
int32_t tz_prio(const armv7m_cpu_t *c, uint32_t excn, bool grouped);
int32_t tz_exec_priority(const armv7m_cpu_t *c);
/* IsReqExcPriNeg: NMI or HardFault of that state, or its FAULTMASK. */
bool tz_neg(const armv7m_cpu_t *c, bool s);
uint32_t tz_pending_exc(const armv7m_cpu_t *c, bool *preempts);
uint32_t tz_rettobase(const armv7m_cpu_t *c);
bool tz_active_get(const armv7m_cpu_t *c, uint32_t excn);
void tz_active_put(armv7m_cpu_t *c, uint32_t excn, bool on);
bool tz_pending_get(const armv7m_cpu_t *c, uint32_t excn);
void tz_pend(armv7m_cpu_t *c, uint32_t excn, bool on);

bool tz_take(armv7m_cpu_t *c, uint32_t excn, uint32_t return_pc);
void tz_raise(armv7m_cpu_t *c, armv7m_exc_t x, uint32_t pc);
armv7m_exc_t tz_exc_return(armv7m_cpu_t *c, uint32_t excret);
/*
 * CheckCPEnabled(10) and ExecuteFPCheck, together and apart -- ARMv8.1-M
 * decodes between the two -- and PreserveFPState alone. The first raises
 * its fault in the state that keeps the unit from the one in use.
 */
armv7m_exc_t tz_fp_check(armv7m_cpu_t *c);
armv7m_exc_t tz_cp_check(armv7m_cpu_t *c);
armv7m_exc_t tz_fp_context(armv7m_cpu_t *c);
armv7m_exc_t tz_fp_preserve(armv7m_cpu_t *c);
bool tz_fp_live(const armv7m_cpu_t *c);
/* VLSTM and VLLDM; false for an encoding that is neither. */
bool tz_vlldm_vlstm(armv7m_cpu_t *c, uint16_t w0, uint16_t w1,
                    armv7m_exc_t *x);

bool tz_below_limit(const armv7m_cpu_t *c, uint32_t v);

/* The instructions that change state, and what the run loop does at
 * FNC_RETURN. The two branches are given an address with bit 0 clear, the
 * others being BX and BLX, and `next` is the one BLXNS returns to. */
armv7m_exc_t tz_sg(armv7m_cpu_t *c, uint32_t pc);
void tz_bxns(armv7m_cpu_t *c, uint32_t target);
armv7m_exc_t tz_blxns(armv7m_cpu_t *c, uint32_t target, uint32_t next);
armv7m_exc_t tz_function_return(armv7m_cpu_t *c);

/* MRS and MSR of what only the Secure state names, SYSm 0x88 to 0x9B. */
uint32_t tz_mrs_ns(armv7m_cpu_t *c, uint32_t sysm);
armv7m_exc_t tz_msr_ns(armv7m_cpu_t *c, uint32_t sysm, uint32_t v);
void tz_write_control(armv7m_cpu_t *c, uint32_t v);

/* ---- armv8m_tz_mem.c ---- */

/* SecurityCheck's answer. */
typedef struct {
    bool ns;
    bool nsc;
    int32_t region;  /* the SAU's, or -1 */
    int32_t iregion; /* the part's own unit's, the same */
} tz_attr_t;

tz_attr_t tz_attr(const armv7m_cpu_t *c, uint32_t addr, bool fetch, bool s);

/* emu_cpu_ops_t::set_part: the part with such a unit that there is here. */
bool tz_set_part(const char *name);

/* Forget what the attribution unit last said, once it may say otherwise. */
void tz_windows_drop(armv7m_cpu_t *c);

/* What an access the exception machinery makes for itself was refused by;
 * the status bits are set. */
typedef enum { TZ_F_NONE, TZ_F_SECURE, TZ_F_MEM, TZ_F_BUS } tz_fault_t;
typedef enum { TZ_STACK, TZ_UNSTACK, TZ_LAZY } tz_why_t;

/* One word of a frame of the state `s`. */
/* MMFAR and SFAR of the state `s`, and BFAR if it is that state's, by a
 * read at the address `at`. */
uint32_t tz_fault_addr(const armv7m_cpu_t *c, bool s, uint32_t at);
tz_fault_t tz_frame_write(armv7m_cpu_t *c, bool s, uint32_t addr, uint32_t v,
                          bool priv, tz_why_t why);
tz_fault_t tz_frame_read(armv7m_cpu_t *c, bool s, uint32_t addr, uint32_t *v,
                         bool priv);

armv7m_exc_t tz_mem_read(armv7m_cpu_t *c, uint32_t addr, uint32_t size,
                         bool unpriv, uint32_t *out);
armv7m_exc_t tz_mem_write(armv7m_cpu_t *c, uint32_t addr, uint32_t size,
                          bool unpriv, uint32_t v);
armv7m_exc_t tz_mem_fetch16(armv7m_cpu_t *c, uint32_t addr, uint16_t *out);
/* SG's look at the Secure stack, from the Non-secure state. */
armv7m_exc_t tz_secure_word(armv7m_cpu_t *c, uint32_t addr, bool priv,
                            uint32_t *out);
/* A store's bus error on ARMv8.1-M: pended, and the store has happened. */
void tz_bus_late(armv7m_cpu_t *c);
/* A whole instruction, halfword by halfword, and whether the state may be
 * entered by it. */
armv7m_exc_t tz_fetch_insn(armv7m_cpu_t *c, uint32_t pc, uint16_t *hw,
                           uint16_t *w1, uint32_t *len);
bool tz_fetch_probe(const armv7m_cpu_t *c, uint32_t addr, uint16_t *out);
uint32_t tz_tt(const armv7m_cpu_t *c, uint32_t addr, bool alt, bool unpriv);

/* For the translator: `lo` to `hi`, both included, around `addr`, all of it
 * open to the data accesses of the state the core is in. */
bool tz_data_span(const armv7m_cpu_t *c, uint32_t addr, uint32_t *lo,
                  uint32_t *hi);

/* ---- armv8m_tz_scs.c ---- */

void tz_systick_tick(armv7m_cpu_t *c, uint32_t insns);
extern const struct emu_dev_ops armv8m_tz_scs_ops;
extern const struct emu_dev_ops armv8m_tz_scs_ns_ops;

/* ---- armv7m_nvic.c, for it ---- */

bool scs_word_read(armv7m_cpu_t *c, uint32_t off, uint32_t *out);
bool scs_word_write(armv7m_cpu_t *c, uint32_t off, uint32_t v);
uint32_t scs_part(const armv7m_cpu_t *c, uint32_t off, uint32_t size,
                  uint32_t v, uint32_t was);

#endif /* ARMV8M_TZ_ANY */
#endif /* ARMV8M_TZ_H */
