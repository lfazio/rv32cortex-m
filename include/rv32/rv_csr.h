/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rv_csr.h - Control and status register numbers and field layouts.
 *
 * Machine mode only. The hart stores the handful of CSRs that actually have
 * state as named fields rather than a 4096-entry array; everything else is
 * either hardwired or synthesised on read.
 */
#ifndef RV32_RV_CSR_H
#define RV32_RV_CSR_H

#include "rv_types.h"
#include "rv_config.h"

struct rv_hart;

/* ------------------------------------------------------------------ */
/* CSR addresses                                                       */
/* ------------------------------------------------------------------ */

/* Floating-point CSRs (F). fflags and frm are windows onto fcsr. */
#define CSR_FFLAGS 0x001
#define CSR_FRM 0x002
#define CSR_FCSR 0x003
/* The vector unit's (Zve32x): user read-write, then user read-only. */
#define CSR_VSTART 0x008
#define CSR_VXSAT 0x009
#define CSR_VXRM 0x00A
#define CSR_VCSR 0x00F
#define CSR_VL 0xC20
#define CSR_VTYPE 0xC21
#define CSR_VLENB 0xC22

#define FFLAG_NX 0x01u /* inexact          */
#define FFLAG_UF 0x02u /* underflow        */
#define FFLAG_OF 0x04u /* overflow         */
#define FFLAG_DZ 0x08u /* divide by zero   */
#define FFLAG_NV 0x10u /* invalid operation*/

#define FRM_RNE 0u /* nearest, ties to even */
#define FRM_RTZ 1u /* toward zero           */
#define FRM_RDN 2u /* down, toward -inf     */
#define FRM_RUP 3u /* up, toward +inf       */
#define FRM_RMM 4u /* nearest, ties to max magnitude */
#define FRM_DYN 7u /* use fcsr.frm          */

/* Unprivileged counters (Zicntr), read-only shadows of the M-mode ones. */
#define CSR_CYCLE 0xC00
#define CSR_TIME 0xC01
#define CSR_INSTRET 0xC02
#define CSR_CYCLEH 0xC80
#define CSR_TIMEH 0xC81
#define CSR_INSTRETH 0xC82

/* Machine information. */
#define CSR_MVENDORID 0xF11
#define CSR_MARCHID 0xF12
#define CSR_MIMPID 0xF13
#define CSR_MHARTID 0xF14
#define CSR_MCONFIGPTR 0xF15

/* Machine trap setup. */
#define CSR_MSTATUS 0x300
#define CSR_MISA 0x301
#define CSR_MEDELEG 0x302
#define CSR_MIDELEG 0x303
#define CSR_MIE 0x304
#define CSR_MTVEC 0x305
#define CSR_MCOUNTEREN 0x306
#define CSR_MSTATUSH 0x310
#define CSR_MENVCFG 0x30A
#define CSR_MENVCFGH 0x31A
#define CSR_SENVCFG 0x10A

/*
 * Zkr: the entropy source, and who below M may poll it. `seed` reads
 * OPST in [31:30] and sixteen bits of entropy in [15:0], the rest zero,
 * and may be accessed only by an instruction that writes it -- the write
 * is ignored -- so that a read-only CSR access cannot take bits it then
 * drops. mseccfg's USEED and SSEED open it to U and S; its other fields
 * belong to extensions this core does not have (Smepmp, Zicfilp, Smmpm)
 * and read zero, as all of mseccfgh does.
 */
#define CSR_SEED 0x015
#define CSR_MSECCFG 0x747
#define CSR_MSECCFGH 0x757
#define MSECCFG_USEED (1u << 8)
#define MSECCFG_SSEED (1u << 9)
#define SEED_OPST_BIST (0u << 30)
#define SEED_OPST_WAIT (1u << 30)
#define SEED_OPST_ES16 (2u << 30)
#define SEED_OPST_DEAD (3u << 30)

/*
 * The environment-configuration registers, which say what a *lower*
 * privilege level may do. Only the cache-block bits do anything here:
 * FIOM (fence of I/O implies memory) orders what one thread orders, and
 * of the high half this core has Sstc's STCE and no other: PBMTE belongs to
 * Svpbmt and ADUE to Svadu, whose absence is precisely the statement that A
 * and D are software's to set.
 */
#define MENVCFGH_STCE (1u << 31)
#define ENVCFG_FIOM (1u << 0)
#define ENVCFG_CBIE (3u << 4)
#define ENVCFG_CBIE_FLUSH (1u << 4) /* cbo.inval runs, as a flush   */
#define ENVCFG_CBIE_RSVD (2u << 4) /* not a value the field can hold */
#define ENVCFG_CBIE_INVAL (3u << 4) /* cbo.inval runs as written     */
#define ENVCFG_CBCFE (1u << 6)
#define ENVCFG_CBZE (1u << 7)
/*
 * What can be written. FIOM changes nothing here and has to hold what is
 * written all the same: it may be read-only zero "if S-mode is not
 * supported, or if satp.MODE is read-only zero", and with Sv32 neither is
 * so. It read zero, and so did Sail's, which this tree's description of the
 * core (`writable_fiom` in tests/arch-test) had told so; Spike said it.
 */
#if RV_EXT_SV32
#define ENVCFG_WMASK (ENVCFG_FIOM | ENVCFG_CBIE | ENVCFG_CBCFE | ENVCFG_CBZE)
#else
#define ENVCFG_WMASK (ENVCFG_CBIE | ENVCFG_CBCFE | ENVCFG_CBZE)
#endif

/* Machine trap handling. */
#define CSR_MSCRATCH 0x340
#define CSR_MEPC 0x341
#define CSR_MCAUSE 0x342
#define CSR_MTVAL 0x343
#define CSR_MIP 0x344

/* Supervisor trap setup. sstatus/sie/sip are restricted views of the
 * machine registers, not storage of their own. */
#define CSR_SSTATUS 0x100
#define CSR_SIE 0x104
#define CSR_STVEC 0x105
#define CSR_SCOUNTEREN 0x106

/* Supervisor trap handling. */
#define CSR_SSCRATCH 0x140
#define CSR_SEPC 0x141
#define CSR_SCAUSE 0x142
#define CSR_STVAL 0x143
#define CSR_SIP 0x144
#define CSR_STIMECMP 0x14D
#define CSR_STIMECMPH 0x15D

/* Supervisor address translation. */
#define CSR_SATP 0x180
#define SATP_MODE_SV32 0x80000000u
#define SATP_ASID_SHIFT 22
#define SATP_ASID_MASK (0x1FFu << SATP_ASID_SHIFT)
/*
 * 20 bits, not the 22 Sv32 allows. satp.PPN is WARL and its width follows
 * the physical address space: this core's bus is 32-bit, so a page number
 * is PA[31:12] and the top two bits of the architectural field cannot name
 * anything. Masking them off is what makes that visible to software --
 * keeping them would let satp report a root table that the walk then
 * silently truncates when it shifts the PPN back up.
 */
#define SATP_PPN_MASK 0x000FFFFFu

/* Sdtrig debug triggers. */
#define CSR_TSELECT 0x7A0
#define CSR_TDATA1 0x7A1
#define CSR_TDATA2 0x7A2
#define CSR_TDATA3 0x7A3
#define CSR_TINFO 0x7A4

/* Physical memory protection. */
#define CSR_PMPCFG0 0x3A0
#define CSR_PMPADDR0 0x3B0
/*
 * pmpaddr holds bits 33:2 of a physical address, and this bus has 32 of
 * them: the top two bits of the register name memory that cannot exist,
 * so they are read-only zero. Same rule as satp.PPN being 20 bits -- a
 * WARL field's width follows the *physical* address space, and storing
 * more does not widen anything, it reports a boundary nothing can reach.
 */
#define RV_PMPADDR_MASK 0x3FFFFFFFu

/* Machine counters. */
#define CSR_MCYCLE 0xB00
#define CSR_MINSTRET 0xB02
#define CSR_MCYCLEH 0xB80
#define CSR_MINSTRETH 0xB82
#define CSR_MCOUNTINHIBIT 0x320

/*
 * Zihpm: twenty-nine programmable counters, numbered 3 to 31 so that
 * their bit in mcounteren, scounteren and mcountinhibit is their number.
 * Each constant is the CSR that counter *zero* would have, which is why
 * none of these names a register by itself: counter n is at base + n.
 */
#define CSR_MHPMCOUNTER_BASE 0xB00 /* mhpmcounter3..31   0xB03..0xB1F */
#define CSR_MHPMCOUNTERH_BASE 0xB80 /* mhpmcounter3h..31h 0xB83..0xB9F */
#define CSR_MHPMEVENT_BASE 0x320 /* mhpmevent3..31     0x323..0x33F */
#define CSR_HPMCOUNTER_BASE 0xC00 /* hpmcounter3..31    0xC03..0xC1F */
#define CSR_HPMCOUNTERH_BASE 0xC80 /* hpmcounter3h..31h  0xC83..0xC9F */
/* Sscofpmf, RV32: each selector's upper half, and S's view of OF. */
#define CSR_MHPMEVENTH_BASE 0x720 /* mhpmevent3h..31h   0x723..0x73F */
#define CSR_SCOUNTOVF 0xDA0

/*
 * mhpmeventNh. OF is set when the counter wraps and raises LCOFI only on
 * the transition; MINH, SINH and UINH stop it counting events in that
 * mode. VSINH and VUINH are the hypervisor's, which this core does not
 * have: read-only zero. EVENT[25:0], the selector's top, is zero for
 * every event in the list below, so it is read-only zero too.
 */
#define MHPMEVENTH_OF (1u << 31)
#define MHPMEVENTH_MINH (1u << 30)
#define MHPMEVENTH_SINH (1u << 29)
#define MHPMEVENTH_UINH (1u << 28)
#define MHPMEVENTH_WMASK                                                       \
    (MHPMEVENTH_OF | MHPMEVENTH_MINH | MHPMEVENTH_SINH | MHPMEVENTH_UINH)

#define RV_HPM_FIRST 3u
#define RV_HPM_COUNT 29u

/*
 * What a counter can be told to count, written to its mhpmevent.
 *
 * The architecture leaves the events to the platform, and this platform
 * is an emulator: what it can count for nothing is what it already
 * stops to deal with. So the events are traps -- every exception, every
 * interrupt, or one cause exactly -- and deliberately not anything per
 * instruction. A count of loads or taken branches would be a test on
 * the path every guest instruction takes, paid by every guest that
 * never programs a counter; the fetch path has been measured at 9.3%
 * for one branch.
 *
 * **The selector is WARL and the legal set is exactly this list.** Any
 * other value written reads back as zero, "no event", which is how a
 * guest finds out what a platform counts: write the selector, read it
 * back. Storing whatever was written would answer yes to everything and
 * then count nothing. The same list is HPM_EVENTS in the architecture
 * test's description of this core; a change here belongs there.
 */
#define RV_HPM_EVENT_NONE 0x000u
#define RV_HPM_EVENT_EXCEPTION 0x001u /* any synchronous exception    */
#define RV_HPM_EVENT_INTERRUPT 0x002u /* any interrupt                */
#define RV_HPM_EVENT_EXC_CAUSE 0x100u /* | n: exception cause n, 0-15 */
#define RV_HPM_EVENT_IRQ_CAUSE 0x200u /* | n: interrupt cause n, 0-15 */
#define RV_HPM_EVENT_CAUSES 16u

/* ------------------------------------------------------------------ */
/* mstatus fields                                                      */
/* ------------------------------------------------------------------ */

#define MSTATUS_SIE (1u << 1)
#define MSTATUS_MIE (1u << 3)
#define MSTATUS_SPIE (1u << 5)
#define MSTATUS_MPIE (1u << 7)
#define MSTATUS_SPP (1u << 8)
#define MSTATUS_MPP_SHIFT 11
#define MSTATUS_MPP_MASK (3u << MSTATUS_MPP_SHIFT)
#define MSTATUS_MPRV (1u << 17)
#define MSTATUS_SUM (1u << 18)
#define MSTATUS_MXR (1u << 19)
#define MSTATUS_TVM (1u << 20)
#define MSTATUS_TW (1u << 21)
#define MSTATUS_TSR (1u << 22)
#define MSTATUS_FS_SHIFT 13
#define MSTATUS_FS_MASK (3u << MSTATUS_FS_SHIFT)
#define MSTATUS_VS_SHIFT 9
#define MSTATUS_VS_MASK (3u << MSTATUS_VS_SHIFT)
#define MSTATUS_SD (1u << 31)

/* Bits software is allowed to change in mstatus on this implementation. */
#if RV_EXT_F
/* FS must be writable, or software cannot enable the FPU at all. */
#define MSTATUS_WMASK_F MSTATUS_FS_MASK
#else
#define MSTATUS_WMASK_F 0u
#endif
/* MPRV is meaningless without a second privilege level to borrow. */
#if RV_EXT_U
#define MSTATUS_WMASK_U MSTATUS_MPRV
#else
#define MSTATUS_WMASK_U 0u
#endif
/*
 * The S bank.
 *
 * SUM, MXR and TVM belong to address translation, and software probes for
 * paging by setting SUM and MXR and reading them back -- rv32mi/illegal
 * makes exactly that probe and changes what it then demands of SFENCE.VMA.
 * So they are writable exactly when Sv32 is built in, and read as zero
 * when it is not, which is the honest answer to that probe either way.
 */
#if RV_EXT_SV32
#define MSTATUS_WMASK_VM (MSTATUS_SUM | MSTATUS_MXR | MSTATUS_TVM)
#else
#define MSTATUS_WMASK_VM 0u
#endif
#if RV_EXT_S
#define MSTATUS_WMASK_S                                                        \
    (MSTATUS_SIE | MSTATUS_SPIE | MSTATUS_SPP | MSTATUS_TW | MSTATUS_TSR |     \
     MSTATUS_WMASK_VM)
#else
#define MSTATUS_WMASK_S 0u
#endif

/* VS, as FS: writable, or software could never turn the unit on. */
#if RV_EXT_ZVE32X
#define MSTATUS_WMASK_V MSTATUS_VS_MASK
#else
#define MSTATUS_WMASK_V 0u
#endif

#define MSTATUS_WMASK                                                          \
    (MSTATUS_MIE | MSTATUS_MPIE | MSTATUS_MPP_MASK | MSTATUS_WMASK_F |         \
     MSTATUS_WMASK_U | MSTATUS_WMASK_S | MSTATUS_WMASK_V)

/*
 * What sstatus exposes of mstatus. Reads outside this mask return zero and
 * writes to it leave the rest of mstatus alone, which is the whole of what
 * makes sstatus a view rather than a register.
 */
#define SSTATUS_RMASK                                                          \
    (MSTATUS_SIE | MSTATUS_SPIE | MSTATUS_SPP | MSTATUS_SUM | MSTATUS_MXR |    \
     MSTATUS_FS_MASK | MSTATUS_WMASK_V | MSTATUS_SD)
#define SSTATUS_WMASK (SSTATUS_RMASK & MSTATUS_WMASK)

/* ------------------------------------------------------------------ */
/* mie / mip fields                                                    */
/* ------------------------------------------------------------------ */

#define MIP_SSIP (1u << RV_INT_S_SOFT)
#define MIP_STIP (1u << RV_INT_S_TIMER)
#define MIP_SEIP (1u << RV_INT_S_EXT)
#define MIP_MSIP (1u << RV_INT_M_SOFT)
#define MIP_MTIP (1u << RV_INT_M_TIMER)
#define MIP_MEIP (1u << RV_INT_M_EXT)
#define MIP_LCOFIP (1u << RV_INT_LCOF)

#define MIE_SSIE MIP_SSIP
#define MIE_STIE MIP_STIP
#define MIE_SEIE MIP_SEIP
#define MIE_MSIE MIP_MSIP
#define MIE_MTIE MIP_MTIP
#define MIE_MEIE MIP_MEIP

/*
 * The S bits, as a set: everything delegable to S-mode. With Sscofpmf
 * that includes the overflow interrupt, which is not an S-mode interrupt
 * by name but is the one a supervisor's perf driver is built around.
 */
#if RV_EXT_SSCOFPMF
#define MIP_S_ALL (MIP_SSIP | MIP_STIP | MIP_SEIP | MIP_LCOFIP)
#else
#define MIP_S_ALL (MIP_SSIP | MIP_STIP | MIP_SEIP)
#endif

/*
 * What sip lets a supervisor write, of what is delegated: its own
 * software interrupt, and the overflow interrupt -- which software
 * clears once it has dealt with the counters.
 */
#if RV_EXT_SSCOFPMF
#define SIP_WMASK (MIP_SSIP | MIP_LCOFIP)
#else
#define SIP_WMASK MIP_SSIP
#endif

/*
 * mip bits are driven by devices, not by CSR writes -- except the S ones,
 * which have no device behind them here. SSIP and STIP are how M-mode
 * software posts work to a supervisor, so they have to be writable; SEIP
 * is writable in M-mode for the same reason, and LCOFIP because software
 * clears it.
 */
#if RV_EXT_S
#define MIP_WMASK MIP_S_ALL
#define MIE_WMASK (MIE_MSIE | MIE_MTIE | MIE_MEIE | MIP_S_ALL)
#else
#define MIP_WMASK 0u
#define MIE_WMASK (MIE_MSIE | MIE_MTIE | MIE_MEIE)
#endif

/*
 * What may be delegated. Only S-mode interrupts: an M-mode interrupt
 * delegated to S could never be taken, since it is precisely the one the
 * supervisor is not trusted with.
 */
#define MIDELEG_WMASK MIP_S_ALL
/*
 * Every exception this core can raise except ECALL from M, which cannot be
 * delegated to a mode less privileged than the one that took it. That is
 * causes 1 through 9, plus the three page faults -- 12 instruction, 13
 * load, 15 store/AMO -- when this build has Sv32. 14 is reserved. Cause 0,
 * a misaligned jump, is there without C alone: "for exceptions that cannot
 * occur in less privileged modes, the corresponding medeleg bits should be
 * read-only zero", and with C every pc is aligned.
 *
 * **The page faults were left out on the reasoning that with satp Bare
 * nothing can raise them, and Sv32 made that false.** medeleg is WARL, so
 * dropping the bits is silent: OpenSBI delegates the page faults, reads
 * back 0x109, and believes it. Every fault a Linux guest takes on a
 * demand-paged mapping -- which is most of what a kernel does -- then
 * traps to M-mode, where the firmware has no handler and spins. It
 * presents as a kernel that reaches its own virtual addresses and prints
 * nothing: `mepc` in the kernel, `mcause` 15, and 266,416 traps to show
 * for 60M instructions.
 *
 * This is the same defect this tree already recorded in `sail.json`,
 * where `medeleg.delegatable_bits` was 0 for want of an S-mode. **A
 * config value meaning "this cannot happen" stops being a safe default
 * the moment it can** -- and the two masks must stay equal, so a change
 * here is a change to `sail.json` as well.
 */
#if RV_EXT_SV32
#define MEDELEG_WMASK (0x0000B3FEu | (RV_EXT_C ? 0u : 1u))
#else
#define MEDELEG_WMASK (0x000003FEu | (RV_EXT_C ? 0u : 1u))
#endif

/* ------------------------------------------------------------------ */
/* mtvec                                                               */
/* ------------------------------------------------------------------ */

#define MTVEC_MODE_MASK 3u
#define MTVEC_MODE_DIRECT 0u
#define MTVEC_MODE_VECTORED 1u

/* ------------------------------------------------------------------ */
/* misa                                                                */
/* ------------------------------------------------------------------ */

#define MISA_MXL_32 (1u << 30)
#define MISA_EXT(c) (1u << ((c) - 'A'))

/* ------------------------------------------------------------------ */
/* API                                                                 */
/* ------------------------------------------------------------------ */

/*
 * Read/write a CSR on behalf of a CSR instruction. Both enforce the
 * privilege and read-only encodings and return RV_EXC_ILLEGAL_INSN for a
 * bad access, which the interpreter turns into a trap.
 */
rv_exc_t rv_csr_read(struct rv_hart *h, uint32_t csr, uint32_t *out);
rv_exc_t rv_csr_write(struct rv_hart *h, uint32_t csr, uint32_t val);

#if RV_EXT_ZIHPM
/*
 * Recompute which counters are counting, after anything that decides it
 * has changed: an event selector, mcountinhibit, or a reset.
 */
void rv_hpm_rearm(struct rv_hart *h);

/*
 * A trap was taken: advance every armed counter whose event it is.
 * Called from rv_hart_trap, and only when something is armed.
 */
void rv_hpm_note_trap(struct rv_hart *h, uint32_t cause, uint32_t from_priv);
#endif

/* True if the CSR number exists on this implementation. */
bool rv_csr_exists(uint32_t csr);

/* Human-readable CSR name, or NULL. Used by the disassembler and monitor. */
const char *rv_csr_name(uint32_t csr);

#endif /* RV32_RV_CSR_H */
