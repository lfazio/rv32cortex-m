/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_types.h - RH850 G4MH exception causes and PSW layout.
 *
 * The ISA-agnostic vocabulary lives in emu/emu_types.h; this header holds
 * only what is specific to the G4MH frontend.
 */
#ifndef G4MH_G4MH_TYPES_H
#define G4MH_G4MH_TYPES_H

#include "emu/emu_types.h"

#include "g4mh_config.h"

/* ------------------------------------------------------------------ */
/* Exception causes (EIIC / FEIC)                                      */
/* ------------------------------------------------------------------ */

/*
 * The architecture calls these "exception cause codes" and puts them in
 * EIIC or FEIC depending on the level the exception is taken at. As with
 * rv_exc_t, 0 is a real cause, so the sentinel sits outside the encodable
 * range and callers branch on != G4MH_EXC_NONE.
 *
 * **A cause is the whole 32-bit code**, as the manual defines it: the low
 * 16 bits say which exception, the high 16 a detail the exception
 * defines (R01UH0923EJ0130 table 3.103 note 2) -- for MIP and MDP, which
 * permission failed and how (table 3.115). So a g4mh_exc_t can carry
 * detail bits, and anything that asks *which* exception reads
 * G4MH_EXC_CODE(cause). The values below are the low halves, from table
 * 3.103; four of them were not, until fuzz-g4mh-mpu's reference was
 * written from that table (MIP 0x30, MDP 0x31, MAE 0x62, FETRAP 0x90).
 */
typedef uint32_t g4mh_exc_t;

#define G4MH_EXC_CODE(cause) ((cause) & 0xFFFFu)

#define G4MH_EXC_NONE 0xFFFFFFFFu

/* FE level: taken to FEPC/FEPSW/FEIC, and not maskable by PSW.ID. */
#define G4MH_EXC_SYSERR 0x0010u /* system error                 */
/*
 * SYSERR is a range, 10H-1FH (table 3.104), and every reader of a cause
 * must treat it as one -- UCPOP's 81H went to the wrong vector at the
 * wrong level because two switches knew 80H. These two are the register
 * banks': saving onto one at an interrupt (terminating; the interrupt is
 * held) and RESBANK with none in use (resumable).
 */
#define G4MH_EXC_SYSERR_BANK 0x001Cu
#define G4MH_EXC_SYSERR_RESBANK 0x001Du
#define G4MH_EXC_IS_SYSERR(code) (((code) & 0xFFF0u) == G4MH_EXC_SYSERR)
#define G4MH_EXC_MIP 0x0090u /* instruction-fetch protection */
#define G4MH_EXC_MDP 0x0091u /* data protection              */
/*
 * MDP from the table read of an interrupt using the table reference
 * method -- a separate code, 95H, "terminating" rather than resumable,
 * and taken to MIP/MDP's vector (table 3.103; table 3.115 note 6). The
 * read is made with the supervisor privilege whatever PSW.UM was, so its
 * detail is SR.
 */
#define G4MH_EXC_MDP_TABLE 0x0095u
/*
 * The same three, 98H, 99H and 9DH, when it was the host's entries that
 * refused (R01UH0865EJ0140 tables 5.3 and 5.5): in guest mode, where the
 * two kinds are told apart, and always in host mode, whose accesses the
 * host's entries alone judge. So MIP and MDP are ranges too.
 */
#define G4MH_EXC_BY_HOST 0x0008u
#define G4MH_EXC_IS_MIP(code) (((code) & ~G4MH_EXC_BY_HOST) == G4MH_EXC_MIP)
#define G4MH_EXC_IS_MDP(code) (((code) & ~G4MH_EXC_BY_HOST) == G4MH_EXC_MDP)
#define G4MH_EXC_IS_MDP_TABLE(code)                                            \
    (((code) & ~G4MH_EXC_BY_HOST) == G4MH_EXC_MDP_TABLE)
#define G4MH_EXC_RIE 0x0060u /* reserved instruction         */
#define G4MH_EXC_MAE 0x00C0u /* misaligned access            */
#define G4MH_EXC_UCPOP 0x0080u /* coprocessor unusable, +CUn   */
/*
 * Privileged instruction. R01UH0923EJ0130 table 3.103 "Exception Cause
 * List" gives A0H, FE level, resumable -- and it is the only cause here
 * that came from the U2B hardware manual rather than the G4MH software
 * one, because the software manual describes the *instructions* that
 * raise it without ever naming the code.
 *
 * Raised by the SV-privileged instructions in user mode (DI and EI
 * unless MCTL.UIC, EIRET, FERET, HALT, RESBANK, LDM.MP, STM.MP and the
 * CACHE operations other than CHBII), and by LDSR and STSR to a register
 * whose permission is SV -- figure 3.3 and tables 3.3, 3.4 and 3.9 of
 * R01UH0923EJ0130; see g4mh_sr_access.
 */
#define G4MH_EXC_PIE 0x00A0u /* privileged instruction       */

/*
 * EI level: taken to EIPC/EIPSW/EIIC. The synchronous ones are taken
 * whatever PSW.ID says; only the interrupts are masked by it.
 */
#define G4MH_EXC_FPP 0x0071u /* FPE, precise FP operation    */
#define G4MH_EXC_FXE 0x0075u /* FXE, the FXU's; FPE's vector */
#define G4MH_EXC_TRAP0 0x0040u /* TRAP 0..15,  +vector         */
#define G4MH_EXC_TRAP1 0x0050u /* TRAP 16..31, +vector         */
#define G4MH_EXC_SYSCALL 0x8000u /* SYSCALL, +vector             */
/*
 * FETRAP 1..15: 0x31..0x3F, table 3.103 of both the U2B manual and the
 * virtualization manual. This was 0x90 + vector, chosen "because it
 * collides with nothing" when MDP was 0x31 here -- the collision was this
 * file's, not the table's, whose MDP is 0x91 and MIP 0x90.
 */
#define G4MH_EXC_FETRAP 0x0030u /* FETRAP 1..15, +vector        */

/*
 * The detail half of MIP's and MDP's cause, table 3.115: which mode and
 * permission the violation was of, and for MDP what kind of instruction
 * made it. Bits 31:16 of the cause, so these are already shifted.
 */
#define G4MH_EXC_D_UR (1u << 16) /* MDP: a read, user mode          */
#define G4MH_EXC_D_UW (1u << 17) /* MDP: a write, user mode         */
#define G4MH_EXC_D_UX (1u << 18) /* MIP: execution, user mode       */
#define G4MH_EXC_D_SR (1u << 19) /* MDP: a read, supervisor mode    */
#define G4MH_EXC_D_SW (1u << 20) /* MDP: a write, supervisor mode   */
#define G4MH_EXC_D_SX (1u << 21) /* MIP: execution, supervisor mode */
#define G4MH_EXC_D_RMW (1u << 22) /* SET1, NOT1, CLR1, CAXI          */
#define G4MH_EXC_D_BL (1u << 23) /* PREPARE, DISPOSE, PUSHSP, POPSP */
/*
 * MDP: a misaligned access -- which, MAE being raised for every other
 * one, is LD.DW or ST.DW on a word boundary that is not a doubleword
 * one: "applicable when the LD.DW or ST.DW accesses the word boundary
 * address" (R01UH0865EJ0140 table 5.6 note 5; the U2B's table 3.115
 * says only "a misaligned access").
 */
#define G4MH_EXC_D_MS (1u << 24)

/*
 * FEINT, the FE-level maskable interrupt. The U2B gives it cause codes
 * 0xF0..0xFF -- one per FEINT channel -- and this frontend has exactly
 * one source for it, the TPTM's interval interrupt when TPTMSEL routes
 * it away from EIINT31. So channel 0 is the only code used, and the
 * range is written down rather than the single value because a second
 * source is the first thing that would need the rest of it.
 */
#define G4MH_EXC_FEINT 0x00F0u /* FEINT 0..15, +channel        */

/*
 * FENMI, the FE-level non-maskable interrupt from the NMI pin, through
 * FENC (table 3.103; 6.2.2): taken even with PSW.NP set, ahead of FEINT,
 * at offset E0H, and not returnable -- its handler resets or rebuilds
 * FEPC and FEPSW itself.
 */
#define G4MH_EXC_FENMI 0x00E0u

/*
 * An EI interrupt's cause is 0x1000 + channel. The frontend's INTC raises
 * these; the platform sees only a channel number. A guest's own, GMFEINT
 * and GMEIINT, have FEINT's and EIINT's codes, in the guest's registers.
 */
#define G4MH_EXC_EIINT_BASE 0x1000u

/*
 * What comes to the host from a guest, all at EI level (R01UH0865EJ0140
 * tables 4.5 and 4.6): an interrupt of another guest's, "background", with
 * that guest's number in bits 18:16, and HVTRAP.
 */
#define G4MH_EXC_BGEIINT 0xD000u /* +channel                     */
#define G4MH_EXC_BGFEINT 0xD800u /* +channel                     */
#define G4MH_EXC_IS_BG(code) (((code) & 0xF000u) == G4MH_EXC_BGEIINT)
#define G4MH_EXC_HVTRAP 0xF000u /* HVTRAP 0..31, +vector        */
#define G4MH_EXC_IS_HVTRAP(code) (((code) & 0xFFE0u) == G4MH_EXC_HVTRAP)

/*
 * Map a bus fault onto the G4MH exception that reports it.
 *
 * MIP for a fetch and MDP for data: RH850 has no "access fault" separate
 * from a protection violation, so an unmapped address is reported as the
 * memory-protection exception, which is what a part with the MPU covering
 * all of memory would raise. Only ever reached on a fault, so the table
 * lookup stays off the hot path.
 */
static EMU_ALWAYS_INLINE g4mh_exc_t g4mh_exc_from_fault(emu_fault_t f)
{
    static const uint16_t cause[] = {
        [EMU_FAULT_NONE] = 0u, /* never read; the test below shorts it */
        [EMU_FAULT_FETCH] = G4MH_EXC_MIP,
        [EMU_FAULT_LOAD] = G4MH_EXC_MDP,
        [EMU_FAULT_STORE] = G4MH_EXC_MDP,
    };
    return (f == EMU_FAULT_NONE) ? G4MH_EXC_NONE : cause[f];
}

/* ------------------------------------------------------------------ */
/* PSW                                                                 */
/* ------------------------------------------------------------------ */

#define G4MH_PSW_Z (1u << 0) /* result was zero              */
#define G4MH_PSW_S (1u << 1) /* result was negative          */
#define G4MH_PSW_OV (1u << 2) /* signed overflow              */
#define G4MH_PSW_CY (1u << 3) /* carry / borrow               */
#define G4MH_PSW_SAT (1u << 4) /* saturated (sticky)           */
#define G4MH_PSW_ID (1u << 5) /* EI interrupts disabled       */
#define G4MH_PSW_EP (1u << 6) /* in an exception, not an int  */
#define G4MH_PSW_NP (1u << 7) /* in an FE-level exception     */
#define G4MH_PSW_EBV (1u << 15) /* vectors from EBASE, not RBASE*/
#define G4MH_PSW_CU0 (1u << 16)
#define G4MH_PSW_CU1 (1u << 17)
#define G4MH_PSW_CU2 (1u << 18)
#define G4MH_PSW_UM (1u << 30) /* user mode                    */

/*
 * PSW.EIMASK, bits 25:20 -- the priority ceiling in 64-priority mode.
 * Present in EIPSW and FEPSW at the same position, which is what makes
 * EIRET restore it for free: the whole PSW comes back.
 */
#define G4MH_PSW_EIMASK_SHIFT 20u
#define G4MH_PSW_EIMASK_MASK (0x3Fu << G4MH_PSW_EIMASK_SHIFT)

/* The condition-code bits, as a group: what an arithmetic result sets. */
#define G4MH_PSW_FLAGS (G4MH_PSW_Z | G4MH_PSW_S | G4MH_PSW_OV | G4MH_PSW_CY)

/* ------------------------------------------------------------------ */
/* Register conventions                                                */
/* ------------------------------------------------------------------ */

/*
 * r0 is hardwired zero. The rest are conventions the ABI fixes rather
 * than the hardware, but the ones below are architectural enough to name:
 * EP is the base register the 16-bit SLD/SST forms address through, and
 * LP is where JARL leaves the return address by default.
 */
#define G4MH_REG_ZERO 0u
#define G4MH_REG_SP 3u
#define G4MH_REG_GP 4u
#define G4MH_REG_TP 5u
#define G4MH_REG_EP 30u
#define G4MH_REG_LP 31u

/* ------------------------------------------------------------------ */
/* System registers (selID 0 unless noted)                             */
/* ------------------------------------------------------------------ */

#define G4MH_SR_EIPC 0u
#define G4MH_SR_EIPSW 1u
#define G4MH_SR_FEPC 2u
#define G4MH_SR_FEPSW 3u
#define G4MH_SR_PSW 5u
#define G4MH_SR_EIIC 13u
#define G4MH_SR_FEIC 14u
#define G4MH_SR_CTPC 16u
#define G4MH_SR_CTPSW 17u
#define G4MH_SR_CTBP 20u
#define G4MH_SR_EIWR 28u
#define G4MH_SR_FEWR 29u
#define G4MH_SR_BSEL 31u

/* selID 1 */
/*
 * SPID, the system protection identifier the MPU's SPID group compares
 * (table 3.24): five bits, written only with a value SPIDLIST lists.
 * SPIDLIST is read-only and set outside the CPU; this model lists every
 * identifier (section 3.10.7's product values). SVLOCK.SVL makes SPID
 * and the MPU's area registers read-only even to supervisor code, with
 * no exception (3.2.2.5(5)). MCTL.UIC lets user mode run DI and EI.
 */
#define G4MH_SR_SPID 0u
#define G4MH_SR_SPIDLIST 1u
#define G4MH_SR_SVLOCK 8u
#define G4MH_SPIDLIST_RESET 0xFFFFFFFFu
#define G4MH_SVLOCK_SVL (1u << 0)
#define G4MH_MCTL_UIC (1u << 0)
#define G4MH_SR_RBASE 2u
#define G4MH_SR_EBASE 3u
#define G4MH_SR_INTBP 4u

/*
 * RBASE and EBASE carry two flags in the bits the 512-byte alignment
 * leaves free (R01UH0923EJ0130 tables 3.26 and 3.27). Whichever register
 * PSW.EBV selects is the one whose flags apply.
 *
 *   RINT  collapse every user interrupt onto offset 0x100, instead of
 *         spacing them 0x10 apart by *priority*
 *   DV    force the direct vector method even for channels the interrupt
 *         controller has set to table reference
 *
 * The offset is by priority and never by channel: per-channel granularity
 * exists only through the table reference method, which is an indirection
 * rather than a landing pad. Reading `RINT` as "one vector per channel
 * versus one for all" is the easy mistake and gets 2048 vectors where the
 * architecture has 16.
 */
#define G4MH_BASE_RINT (1u << 0)
#define G4MH_BASE_DV (1u << 1)
#define G4MH_SR_MCTL 5u
#define G4MH_SR_PID 6u
#define G4MH_SR_SCCFG 11u
#define G4MH_SR_SCBP 12u

/* selID 2 */
#define G4MH_SR_HTCFG0 0u /* the manual's PEID                  */
#define G4MH_SR_MEA 6u
#define G4MH_SR_ASID 7u
#define G4MH_SR_MEI 8u

/*
 * MEI, what an MDP or MAE leaves for a handler emulating the access
 * (tables 3.37 and 3.38): the instruction's length in bytes, the
 * register it loads or stores, the data size, signedness, a kind and
 * read or write. ITYPE values are table 3.38's.
 */
#define G4MH_MEI(len, reg, ds, u, itype, rw)                                   \
    (((uint32_t)(len) << 28) | ((uint32_t)(reg) << 16) |                       \
     ((uint32_t)(ds) << 9) | ((uint32_t)(u) << 8) |                            \
     ((uint32_t)(itype) << 1) | (uint32_t)(rw))
#define G4MH_MEI_SLD 0x00u /* SLD / SST                          */
#define G4MH_MEI_DISP16 0x01u /* LD / ST disp16                     */
#define G4MH_MEI_DISP23 0x02u /* LD / ST disp23                     */
#define G4MH_MEI_POSTINC 0x04u /* LD / ST [reg1]+                    */
#define G4MH_MEI_POSTDEC 0x05u /* LD / ST [reg1]-                    */
#define G4MH_MEI_LINK 0x07u /* LDL / STC                          */
#define G4MH_MEI_CAXI 0x08u
#define G4MH_MEI_BIT 0x09u /* SET1 / CLR1 / NOT1 / TST1          */
#define G4MH_MEI_PREPARE 0x0Cu /* PREPARE / DISPOSE                  */
#define G4MH_MEI_PUSHSP 0x0Du /* PUSHSP / POPSP                     */
#define G4MH_MEI_GSR 0x0Eu /* STM.GSR / LDM.GSR                  */
#define G4MH_MEI_MP 0x0Fu /* STM.MP / LDM.MP                    */
#define G4MH_MEI_SWITCH 0x10u
#define G4MH_MEI_CALLT 0x11u
#define G4MH_MEI_SYSCALL 0x12u
#define G4MH_MEI_CACHE 0x14u
#define G4MH_MEI_TABLE 0x15u /* an interrupt's table read          */
#define G4MH_MEI_BANK 0x16u /* saving onto a register bank, RESBANK */
#define G4MH_MEI_FXV 0x1Du /* LDV / STV                          */
#define G4MH_MEI_FXVZ 0x1Fu /* LDVZ.H4 / STVZ.H4                 */
#define G4MH_SR_ISPR 10u
#define G4MH_SR_IMSR 11u /* what keeps an interrupt waiting    */
#define G4MH_SR_ICSR 12u
#define G4MH_SR_INTCFG 13u
#define G4MH_SR_PLMR 14u

/*
 * Register banks (3.2.4.5; tables 3.39 to 3.42): an interrupt using the
 * table reference method may save PC, PSW, EIIC, FPSR and r1-r19 and r30
 * -- or every general register, with RBCR0.MD -- to memory below RBIP,
 * one bank per nesting level counted by RBNR.BN, and RESBANK puts them
 * back. RBCR0.BEi chooses the priorities that use a bank and RBCR1.NCi
 * the PSW.ID they run with; priorities 15 and up share bit 15.
 */
#define G4MH_SR_RBCR0 15u
#define G4MH_SR_RBCR1 16u
#define G4MH_SR_RBNR 17u
#define G4MH_SR_RBIP 18u
#define G4MH_RBCR0_MD (1u << 16)
#define G4MH_RBCR1_RESET 0x0000FFFFu
#define G4MH_INTCFG_ULNR(cfg) (((cfg) >> 16) & 0x3Fu)

/*
 * PID (table 3.30), as the U2B's PEs report it (table 3.256 note 3):
 * bit 18 register banks, 11 the FXU, 10 and 9 double and single
 * precision, 8 the MPU. On the U2B6 only PE0 has the FXU.
 */
#define G4MH_PID_FXU 0x07840F01u
#define G4MH_PID_NO_FXU 0x07840701u
#define G4MH_PID_HAS_FXU (1u << 11)
#define G4MH_PID_HV (1u << 23) /* the virtualization function  */

/* The bank all five of the above live in. */
#define G4MH_SELID_INT 2u

/*
 * Interrupt priority ceiling. Three registers decide whether an EI
 * interrupt of priority p is acknowledged, and the manual's own figure
 * 3.17 is the shape: ISPR *or* PSW.EIMASK -- selected by INTCFG.EPL --
 * and then PLMR, with a mask from either one refusing.
 *
 * The two threshold fields count the same way and it is not the obvious
 * way: the value is the number of priorities that *are* acceptable, so
 * an interrupt is taken when `p < value`. PLM = 1 accepts priority 0
 * alone and PLM = 0 accepts nothing (U2B manual table 3.49; EIMASK is
 * table 3.52 and identical). Reading either as "mask p <= value" is off
 * by one at every level and lets priority 63 in, which the architecture
 * never acknowledges.
 */
#define G4MH_ISPR_LEVELS 16u /* ISP15..ISP0; 16..63 set no bit     */

#define G4MH_INTCFG_ISPC (1u << 0) /* stop auto-updating ISPR      */
#define G4MH_INTCFG_EPL (1u << 1) /* 64 priorities, via EIMASK    */
#define G4MH_INTCFG_RESET 0x000F0000u /* ULNR = 0xF                   */

#define G4MH_PLMR_PLM_MASK 0x3Fu
#define G4MH_PLMR_RESET 0x00000010u /* 16: priorities 0..15 pass    */

/* ------------------------------------------------------------------ */
/* The virtualization support function (R01UH0865EJ0140)               */
/* ------------------------------------------------------------------ */

/*
 * What a PE's execution is: with HVCFG.HVE clear, the conventional mode
 * and nothing of what follows; with it set, the host's, a hypervisor, or
 * one of eight guests', PSWH.GM and GPID.
 */
#define G4MH_VM_OFF 0u
#define G4MH_VM_HOST 1u
#define G4MH_VM_GUEST 2u

/* selID 0 */
#define G4MH_SR_PSWH 15u /* GM and GPID; EIRET and FERET alone set it */
#define G4MH_SR_EIPSWH 18u
#define G4MH_SR_FEPSWH 19u
#define G4MH_SR_SNZCFG 21u
#define G4MH_PSWH_GM (1u << 31)
#define G4MH_PSWH_GPID(v) (((v) >> 8) & 7u)
#define G4MH_PSWH_MASK 0x80000700u

/* selID 1 */
#define G4MH_SR_HVCFG 16u
#define G4MH_SR_GMCFG 17u
#define G4MH_SR_HVSB 20u /* a word from the host to its guests          */
#define G4MH_HVCFG_HVE (1u << 0)
#define G4MH_GMCFG_GMP (1u << 0) /* a guest's entry refused: to the host */
#define G4MH_GMCFG_HMP (1u << 1) /* a host's entry refused a guest: too  */
#define G4MH_GMCFG_GSYSE (1u << 4) /* a guest's SYSERR: too               */
#define G4MH_GMCFG_GCU0 (1u << 16) /* PSW.CU0 is the guest's to set       */
#define G4MH_GMCFG_GCU1 (1u << 17)
#define G4MH_GMCFG_MASK 0x00030013u

/* selID 3, and selID 11's two of the counters'. */
#define G4MH_SELID_DBG 3u
#define G4MH_SR_DBGEN 0u
#define G4MH_DBGEN_RESET 0x000001FFu
#define G4MH_SR_TSCTRL 2u
#define G4MH_SR_PMGMCTRL 9u

/*
 * selID 9: the guest context registers, by which the host reaches what a
 * guest calls EIPC, PSW, PLMR ... -- twenty registers that are two each
 * (section 2.5.7; g4mh_hv.c has which is whose).
 */
#define G4MH_SELID_GUEST 9u
#define G4MH_SR_GMEIPSW 1u
#define G4MH_SR_GMFEPSW 3u
#define G4MH_SR_GMPSW 5u
#define G4MH_SR_GMSPID 16u
#define G4MH_SR_GMSPIDLIST 17u
#define G4MH_SR_GMEBASE 19u
#define G4MH_SR_GMINTBP 20u
#define G4MH_SR_GMINTCFG 21u
#define G4MH_SR_GMPLMR 22u
#define G4MH_SR_GMMPM 25u
#define G4MH_SR_GMPEID 30u
#define G4MH_GMINTCFG_RESET 0x000F0002u /* EPL is fixed to 1            */

/*
 * The FPU system registers, selID 0. Numbering from the U2B hardware
 * manual Table 3.50 -- the *software* manual describes the instructions
 * and never says where these live, which is why the reference here is a
 * different document from the one the encodings came from.
 *
 * FPST, FPCC and FPCFG are windows onto FPSR rather than storage: each
 * reflects a subset of its bits, so a write through one has to land in
 * FPSR or the two disagree. g4mh_sr_read/write route them.
 */
#define G4MH_SR_FPSR 6u
#define G4MH_SR_FPEPC 7u
#define G4MH_SR_FPST 8u
#define G4MH_SR_FPCC 9u
#define G4MH_SR_FPCFG 10u

/*
 * Performance measurement, selID 14 (and PMUMCTRL alone at selID 11).
 * Eight channels: a control register each and a counter each, with the
 * counters at SR16 rather than immediately after the controls.
 */
#define G4MH_SR_PMCTRL0 0u /* .. PMCTRL7 at 7, selID 14         */
#define G4MH_SR_PMCOUNT0 16u /* .. PMCOUNT7 at 23, selID 14       */
#define G4MH_SR_PMUMCTRL 8u /* selID 11                          */
#define G4MH_SR_TSCOUNTL 0u /* selID 11: user may read            */
#define G4MH_SR_TSCOUNTH 1u /* selID 11: user may read            */
#define G4MH_PM_CHANNELS 8u
#define G4MH_SELID_PMU 11u
#define G4MH_SELID_PM 14u
#define G4MH_SELID_PMSUB 15u /* PMSUBCND0..7                     */
#define G4MH_SELID_FXU 10u /* the FXU's registers, CU1         */

/*
 * The FXU's registers, selID 10 (R01UH0923EJ0130 table 3.57). FXSR is
 * laid out as FPSR without the CC bits; FXST and FXCFG are windows onto
 * it, as FPST and FPCFG are onto FPSR; FXINFO is a constant; FXXC and
 * FXXP hold the cause and preservation bits per way, a byte each.
 */
#define G4MH_SR_FXSR 6u
#define G4MH_SR_FXST 8u
#define G4MH_SR_FXINFO 9u
#define G4MH_SR_FXCFG 10u
#define G4MH_SR_FXXC 12u
#define G4MH_SR_FXXP 13u
#define G4MH_FXSR_RESET 0x00220000u /* FS, and bit 21 reads 1  */
#define G4MH_FXSR_WRITABLE 0x00CEFFFFu /* FN IF RM FS XC XE XP  */
#define G4MH_FXINFO_VALUE 0x00000003u /* 4-way SIMD, 32 registers */
#define G4MH_FXXC_WRITABLE 0x3F3F3F3Fu
#define G4MH_FXXP_WRITABLE 0x1F1F1F1Fu

/*
 * PMCTRLn: CEN enables the channel and CND says what it counts, by the
 * part's numbers, of which this emulator has those that it can source
 * honestly -- see g4mh_pm.c. OVF is set when the count passes
 * 2^32 and stays until it is written. With HVE set, HE and GE7-GE0 say in
 * whose time it counts: the host's, and each guest's.
 *
 * CND was at bits 7:1 here and all instructions event 01H: a layout from
 * nowhere, which the tests shared, so that a channel set up by the manual
 * counted cycles, whatever it was asked.
 */
#define G4MH_PMCTRL_CEN (1u << 0)
#define G4MH_PMCTRL_OVF (1u << 1)
#define G4MH_PMCTRL_CND_SH 8u
#define G4MH_PMCTRL_CND_MSK 0xFFu
#define G4MH_PMCTRL_GE(gpid) (1u << (16u + (gpid)))
#define G4MH_PMCTRL_HE (1u << 24)
#define G4MH_PMCTRL_MASK 0x01FFFF03u
#define G4MH_PMCTRL_MASK_NO_HV 0x0000FF03u /* with HVE clear        */
#define G4MH_PM_CND_CYCLE 0x00u /* every clock cycle                 */
#define G4MH_PM_CND_INSN 0x10u /* every instruction                 */
#define G4MH_PM_CND_EIINT 0x20u /* EIINT taken; GMEIINT in a guest's */
#define G4MH_PM_CND_FEINT 0x21u /* FEINT; GMFEINT                    */
#define G4MH_PM_CND_TERMINATING 0x22u /* those, BG*, FENMI, 1CH, 95H */
#define G4MH_PM_CND_RESUMABLE 0x23u /* every other exception         */
#define G4MH_PM_CND_BG_ENDED 0x24u /* a guest put aside by a BG*      */
#define G4MH_PM_CND_BG_OF 0x25u /* a BG* that was a guest's          */

/*
 * FPSR, from the same table.
 *
 *   31..24  CC[7:0]  comparison results, written only by CMPF and LDSR
 *   23      FN       flush-to-nearest
 *   22      IF       an input operand was flushed (sticky)
 *   21      reserved, reads 1
 *   19..18  RM       rounding mode, 00 RN / 01 RZ / 10 RP / 11 RM
 *   17      FS       flush subnormals; 1 out of reset
 *   15..10  XC       cause bits      E V Z O U I
 *    9..5   XE       enable bits       V Z O U I
 *    4..0   XP       preservation      V Z O U I
 *
 * The three exception groups are *not* the same width: the cause group
 * has an E (unimplemented operation) bit that the enable and
 * preservation groups do not, so they are six and five bits and the
 * shifts below differ by one. Deriving one from the other by shifting a
 * single five-bit mask puts every cause bit one place out.
 */
#define G4MH_FPSR_CC_SHIFT 24u
#define G4MH_FPSR_CC_MASK 0xFF000000u
#define G4MH_FPSR_FN (1u << 23)
#define G4MH_FPSR_IF (1u << 22)
#define G4MH_FPSR_RSV1 (1u << 21)
#define G4MH_FPSR_RM_SHIFT 18u
#define G4MH_FPSR_RM_MASK (3u << 18)
#define G4MH_FPSR_FS (1u << 17)
#define G4MH_FPSR_XC_SHIFT 10u
#define G4MH_FPSR_XC_MASK (0x3Fu << 10)
#define G4MH_FPSR_XE_SHIFT 5u
#define G4MH_FPSR_XE_MASK (0x1Fu << 5)
#define G4MH_FPSR_XP_SHIFT 0u
#define G4MH_FPSR_XP_MASK 0x1Fu
/* Out of reset: FS set, bit 21 reading 1 (table 3.51); the cause and
 * preservation bits are undefined there and 0 here. */
#define G4MH_FPSR_RESET 0x00220000u
/* The bits an LDSR may change: not 21, 20 or 16. */
#define G4MH_FPSR_WRITABLE 0xFFCEFFFFu

/*
 * The five exception bits, in the order the XE and XP groups use them:
 * bit 0 inexact, 1 underflow, 2 overflow, 3 divide-by-zero, 4 invalid.
 * The cause group adds E above them, at bit 5 of the group.
 */
#define G4MH_FPX_I (1u << 0) /* inexact                     */
#define G4MH_FPX_U (1u << 1) /* underflow                   */
#define G4MH_FPX_O (1u << 2) /* overflow                    */
#define G4MH_FPX_Z (1u << 3) /* divide by zero              */
#define G4MH_FPX_V (1u << 4) /* invalid operation           */
#define G4MH_FPX_E (1u << 5) /* unimplemented; cause only   */

/* Rounding modes, as FPSR.RM encodes them. */
#define G4MH_RM_RN 0u
#define G4MH_RM_RZ 1u
#define G4MH_RM_RP 2u
#define G4MH_RM_RM 3u

/* Number of selID banks this implementation decodes. */
/*
 * System register banks, by selID.
 *
 * Sixteen, not three. The U2B hardware manual puts the performance
 * counters at selID 14 (PMCTRL0-7, PMCOUNT0-7) and PMUMCTRL at selID 11,
 * so with three banks those registers were not merely unimplemented --
 * an LDSR to them had nowhere to be stored and g4mh_sr_write dropped it
 * silently, which reads to a guest exactly like a register hardwired to
 * zero.
 *
 * The cost is 2 KiB per PE against 384 bytes, and it is flat rather than
 * sparse on purpose: the alternative is a switch on every LDSR and STSR,
 * and those are not hot enough to justify one. If this ever needs to
 * shrink, the sparse selIDs are 3..9 and 12..13.
 */
#define G4MH_SR_BANKS 16u
#define G4MH_SR_PER_BANK 32u

#endif /* G4MH_G4MH_TYPES_H */
