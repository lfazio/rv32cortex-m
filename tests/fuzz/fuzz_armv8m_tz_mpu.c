/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_armv8m_tz_mpu.c - whose an address is, and which of two MPUs answers
 * for it: ARMv8-M's Security Extension against a reference written from the
 * architecture's pseudocode.
 *
 * What fuzz_armv8m_mpu.c is to one MPU. The reference is SecurityCheck(),
 * ValidateAddress(), MPUCheck(), CheckPermission(), FetchInstr() and TTResp()
 * of the ARMv8-M ARM (DDI 0553B.z, E2.1), and shares nothing with
 * armv8m_tz_mem.c; what the manual leaves open is what a Cortex-M33 answered
 * (tests/armv7m-diff/tz.c): an unaligned access is bytes in ascending order,
 * a bus error is precise, a fetch by the Non-secure state from a gate that is
 * no SG stops at the first halfword, and the private peripherals exempt from
 * the attribution unit are a list of pages (`tz-tt-pages`).
 *
 * A step writes a region of the attribution unit, of the Secure MPU or of
 * the Non-secure one, through the registers a program writes; or an
 * MPU_CTRL; or sets the state the next instruction runs in, each state's
 * privilege and the faults enabled; or runs one instruction, at a pc chosen
 * near a region's end and followed by BKPT, with r0 near another's. It runs
 * on two cores, one per backend, and is compared with the reference in full:
 * the exception and the state it is taken to, SFSR, SFAR, both CFSRs, HFSR,
 * MMFAR and BFAR, the frame and whose stack it is on, EXC_RETURN, the
 * registers, the memory, and the state the core is left in.
 *
 * The harness's own memory -- each state's vectors and stack -- is one
 * block, region 7 of all three units, and what the input writes is cut
 * short of it: two regions over one address are nobody's here, whatever
 * their numbers. The attribution unit stays on: without it one of the two
 * states has nowhere to run (tz.c `tz-tt-off` asks TT that).
 *
 * **fuzz_armv81m_tz_mpu.c is that again for a Cortex-M55** (FUZZ_ARMV81M):
 * sixteen regions to an MPU, RLAR.PXN, a whole megabyte of private
 * peripherals exempt, and stores whose bus error comes after them (tz.c and tz_v81.c on an STM32N6). A precise fault later in such
 * a store, and which of the two is entered first, is nobody's here but both
 * backends': the board was asked it of a frame alone (`tz-two-wrong`).
 *
 * Built only with -DEMU_FUZZ=ON; see docs/fuzzing.md.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/frontend/armv7m/armv8m_tz.h"
#include "armv7m/armv7m_backend.h"
#include "armv7m/armv7m_cpu.h"
#include "armv7m/armv7m_disasm.h"
#include "emu/emu_backend.h"
#include "emu/emu_bus.h"
#include "emu/emu_jit.h"

#ifndef FUZZ_ARMV81M
#define FUZZ_ARMV81M 0
#endif
#ifndef FUZZ_IDAU
#define FUZZ_IDAU 0
#endif
#if FUZZ_ARMV81M
#define NAME "fuzz-armv81m-tz-mpu"
#elif FUZZ_IDAU
#define NAME "fuzz-armv8m-tz-idau-mpu"
#else
#define NAME "fuzz-armv8m-tz-mpu"
#endif

/* ------------------------------------------------------------------ */
/* The machine                                                         */
/* ------------------------------------------------------------------ */

#if FUZZ_IDAU
/* Over the end of what both states call, or over the gates and the next
 * such, as the input has it; the memory is the SAU's to say, then nobody's. */
static uint32_t g_code_base;
#define CODE_BASE g_code_base
#define RAM_BASE 0x3FFFE000u
#else
#define CODE_BASE 0x20000000u
#define RAM_BASE 0x80000000u
#endif
#define CODE_SIZE 0x1000u
#define RAM_SIZE 0x4000u

/* The harness's: a state's half is its vectors and then its stack. */
#define OWN_BASE 0x30000000u
#define OWN_SIZE 0x2000u
#define HALF(s) (OWN_BASE + ((s) ? 0u : 0x1000u))
#define VEC_STUB 0x400u /* every vector names the BKPT here */
#define STACK_TOP(s) (HALF(s) + 0xF00u)

/* An MPU's regions and the attribution unit's; the last is the harness's. */
#define NREG (FUZZ_ARMV81M ? 16u : 8u)
#define NSAU 8u
#define BKPT 0xBE00u

#define SAU_CTRL 0xE000EDD0u
#define SAU_RNR 0xE000EDD8u
#define SAU_RBAR 0xE000EDDCu
#define SAU_RLAR 0xE000EDE0u
#define MPU_CTRL(s) (0xE000ED94u + ((s) ? 0u : 0x20000u))
#define MPU_RNR(s) (0xE000ED98u + ((s) ? 0u : 0x20000u))
#define MPU_RBAR(s) (0xE000ED9Cu + ((s) ? 0u : 0x20000u))
#define MPU_RLAR(s) (0xE000EDA0u + ((s) ? 0u : 0x20000u))
#define MPU_MAIR0(s) (0xE000EDC0u + ((s) ? 0u : 0x20000u))

#define F_IACCVIOL (1u << 0)
#define F_DACCVIOL (1u << 1)
#define F_MMARVALID (1u << 7)
#define F_IBUSERR (1u << 8)
#define F_PRECISERR (1u << 9)
#define F_IMPRECISERR (1u << 10)
#define F_BFARVALID (1u << 15)
#define F_UNDEFINSTR (1u << 16)
#define F_UNALIGNED (1u << 24)
#define F_FORCED (1u << 30)

#define EN_MEM (1u << 16)
#define EN_BUS (1u << 17)
#define EN_USG (1u << 18)
#define EN_SEC (1u << 19)

#define SENT 0x0BAD0BADu /* in the address registers, until one is written */

typedef struct side {
    const char *name;
    const emu_backend_t *backend;
    armv7m_cpu_t cpu;
    emu_bus_t bus;
    uint8_t code[CODE_SIZE], own[OWN_SIZE], ram[RAM_SIZE];
} side_t;

static side_t g_side[2] = {
    {.name = "interp", .backend = &armv7m_backend_interp},
    {.name = "jit", .backend = &armv7m_backend_jit},
};
static uint8_t g_own[OWN_SIZE];

/* ------------------------------------------------------------------ */
/* The reference                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t base[NREG], limit[NREG]; /* RBAR and RLAR, as read back */
    uint32_t ctrl;
} unit_t;

#define PXN 0x10u /* RLAR's */

static struct {
    uint32_t r[13], lr;
    bool s; /* the state the core is in: true, Secure */
    uint32_t exc; /* the exception taken, or 0 */
    bool exc_s; /* the state it is taken to */
    bool from_s; /* and the state it was taken from */
    uint32_t ret; /* its stacked return address */
    uint32_t cfsr[2], hfsr, sfsr;
    uint32_t far[2]; /* MMFAR; the Secure one is SFAR, and BFAR, too */
    bool unknown_regs; /* an abandoned load of several */
    uint32_t pend; /* a bus error's exception, that comes after its store */
    bool aside; /* and another fault before it: which is first is not asked */
    uint8_t ram[RAM_SIZE];
    /* What software reads back. */
    unit_t sau, mpu[2];
    /* What the harness sets; [1] is the Secure state's. */
    bool npriv[2];
    bool fm[2]; /* FAULTMASK */
    uint32_t shcsr[2];
    bool lockup; /* a fault that nothing is left to take */
} R;

static struct {
    unsigned step;
    const char *what;
    bool s;
    uint32_t pc;
    uint16_t hw[2];
    unsigned nhw;
} g_cur;

static struct {
    uint64_t inputs, steps, insns, completed, memmanage, busfault, usage,
        secure, hardfault, forced, lockups, iacc, dacc, auviol, invep, invtran,
        split, partial, gates, gate_mpu, late, aside, translations, entries;
} g_st;

static void print_stats(void)
{
    fprintf(stderr,
            NAME ": %llu inputs, %llu steps, %llu instructions: "
            "%llu completed, %llu MemManage (%llu IACCVIOL, %llu DACCVIOL), "
            "%llu BusFault, %llu UsageFault, %llu SecureFault (%llu AUVIOL, "
            "%llu INVEP, %llu INVTRAN), %llu lockups, %llu HardFault "
            "(%llu forced); "
            "%llu unaligned accesses across a region's end, %llu stopped "
            "partway; %llu gates gone through, %llu refused by the Secure "
            "MPU; %llu late bus errors, %llu set aside; "
            "jit %llu translations, %llu block entries\n",
            (unsigned long long)g_st.inputs, (unsigned long long)g_st.steps,
            (unsigned long long)g_st.insns, (unsigned long long)g_st.completed,
            (unsigned long long)g_st.memmanage, (unsigned long long)g_st.iacc,
            (unsigned long long)g_st.dacc, (unsigned long long)g_st.busfault,
            (unsigned long long)g_st.usage, (unsigned long long)g_st.secure,
            (unsigned long long)g_st.auviol, (unsigned long long)g_st.invep,
            (unsigned long long)g_st.invtran,
            (unsigned long long)g_st.lockups,
            (unsigned long long)g_st.hardfault, (unsigned long long)g_st.forced,
            (unsigned long long)g_st.split,
            (unsigned long long)g_st.partial, (unsigned long long)g_st.gates,
            (unsigned long long)g_st.gate_mpu,
            (unsigned long long)g_st.late, (unsigned long long)g_st.aside,
            (unsigned long long)g_st.translations,
            (unsigned long long)g_st.entries);
}

typedef enum { A_FETCH, A_READ, A_WRITE } acc_t;

/* The region of a unit that `addr` is in: -1 for none, -2 for several. */
static int ref_region(const unit_t *u, uint32_t addr)
{
    int hit = -1;

    for (unsigned r = 0; r < NREG; r++) {
        if ((u->limit[r] & 1u) != 0u && (addr >> 5) >= (u->base[r] >> 5) &&
            (addr >> 5) <= (u->limit[r] >> 5)) {
            hit = (hit == -1) ? (int)r : -2;
        }
    }
    return hit;
}

typedef struct {
    bool ns, nsc;
    int region;
    int iregion;
} attr_t;

#if FUZZ_IDAU
/*
 * IDAUCheck(): the RP2350's table as its datasheet prints it (10.2.2), for a
 * load and for a fetch. 'E' exempt, 'N' Non-secure, 'C' Non-secure callable.
 */
static char ref_idau(uint32_t addr, bool fetch)
{
    static const struct {
        uint32_t start, end;
        char load, run;
    } table[] = {
        {0x00000000u, 0x000042FFu, 'E', 'E'}, {0x00004300u, 0x00007DFFu, 'E', 'N'},
        {0x00007E00u, 0x00007FFFu, 'C', 'C'}, {0x10000000u, 0x1FFFFFFFu, 'N', 'N'},
        {0x20000000u, 0x20081FFFu, 'N', 'N'}, {0x40000000u, 0x4FFFFFFFu, 'E', 'E'},
        {0x50000000u, 0x5FFFFFFFu, 'E', 'E'}, {0xD0000000u, 0xDFFFFFFFu, 'E', 'E'},
    };
    const uint32_t a = addr < 0x10000000u ? addr % 0x8000u : addr; /* mirrored */

    for (unsigned i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
        if (a >= table[i].start && a <= table[i].end) {
            return fetch ? table[i].run : table[i].load;
        }
    }
    return 'N'; /* "the remaining addresses" */
}
#endif

/* SecurityCheck(), with the unit on. */
static attr_t ref_attr(uint32_t addr, bool fetch, bool s)
{
    static const struct {
        uint32_t base, size;
    } exempt[] = {
        {0xE0000000u, 0x3000u}, /* ITM, DWT and FPB */
        {0xE000E000u, 0x1000u}, /* the SCS */
        {0xE002E000u, 0x1000u}, /* and its alias */
        {0xE0040000u, 0x4000u}, /* TPIU, ETM, and what the M33 has by them */
        {0xE00FF000u, 0x1000u}, /* the ROM table */
    };
    attr_t a = {.region = -1, .iregion = -1};

    if (fetch && (addr >> 28) == 0xFu) {
        return a;
    }
#if FUZZ_IDAU
    if (ref_idau(addr, fetch) == 'E') {
        a.ns = !s;
        return a;
    }
#endif
    if (FUZZ_ARMV81M && (addr >> 20) == 0xE00u) {
        a.ns = !s;
        return a;
    }
    for (unsigned i = 0; i < sizeof(exempt) / sizeof(exempt[0]); i++) {
        if (addr - exempt[i].base < exempt[i].size) {
            a.ns = !s;
            return a;
        }
    }
    if (fetch && (addr >> 28) == 0xEu) {
        a.ns = !s;
        return a;
    }
    a.region = ref_region(&R.sau, addr);
    if (a.region >= 0) {
        a.nsc = (R.sau.limit[a.region] & 2u) != 0u;
        a.ns = !a.nsc;
    } else {
        a.region = -1;
    }
#if FUZZ_IDAU
    if (ref_idau(addr, fetch) == 'C') {
        a.iregion = 2; /* what the part's TT says, and of nothing else */
        if (a.ns) {
            a.ns = false;
            a.nsc = true;
        }
    }
#endif
    return a;
}

/* MPUCheck() and CheckPermission(), of the state `s`'s MPU. */
static bool ref_permits(bool s, uint32_t addr, acc_t acc, bool priv,
                        int *region)
{
    const unit_t *const u = &R.mpu[s];
    const uint32_t top = addr >> 29;
    bool xn = top == 2u || top >= 5u; /* DefaultPermissions() */
    unsigned ap = 1u; /* anyone, anything */
    bool hit = (u->ctrl & 1u) == 0u || (addr >> 20) == 0xE00u ||
               ((u->ctrl & 2u) == 0u && R.fm[s]); /* HFNMIENA */

    *region = -1;
    if (!hit) {
        const int r = ref_region(u, addr);

        if (r >= 0) {
            hit = true;
            ap = (u->base[r] >> 1) & 3u;
            xn = (u->base[r] & 1u) != 0u ||
                 (FUZZ_ARMV81M && priv && (u->limit[r] & PXN) != 0u);
            *region = r;
        } else {
            hit = r == -1 && priv && (u->ctrl & 4u) != 0u;
        }
    }
    if (top == 7u) {
        xn = true;
    }
    if (!hit || (acc == A_FETCH && xn)) {
        return false;
    }
    switch (ap) {
    case 0u:
        return priv;
    case 1u:
        return true;
    case 2u:
        return priv && acc != A_WRITE;
    default:
        return acc != A_WRITE;
    }
}

/* TTResp(). */
static uint32_t ref_tt(uint32_t addr, bool alt, bool forceunpriv)
{
    const bool of = alt != R.s; /* other_domain */
    uint32_t v = 0u;
    bool ns = false;

    if (R.s) {
        const attr_t a = ref_attr(addr, false, true);

        ns = a.ns;
        v |= (a.region >= 0) ? (1u << 17) | ((uint32_t)a.region << 8) : 0u;
        v |= (a.iregion >= 0) ? (1u << 23) | ((uint32_t)a.iregion << 24) : 0u;
        v |= ns ? 0u : 1u << 22; /* S */
    }
    if (!R.npriv[R.s] || alt) {
        const bool priv = !forceunpriv && !R.npriv[of];
        int region;
        const bool rd = ref_permits(of, addr, A_READ, priv, &region);
        const bool wr = ref_permits(of, addr, A_WRITE, priv, &region);

        v |= (region >= 0) ? (1u << 16) | (uint32_t)region : 0u;
        v |= (rd ? 1u << 18 : 0u) | (wr ? 1u << 19 : 0u);
        v |= (R.s && ns && rd) ? 1u << 20 : 0u;
        v |= (R.s && ns && wr) ? 1u << 21 : 0u;
    }
    return v;
}

/* RAM, read-write; the code, which is ROM: read-only to a data access. */
static uint8_t *ref_byte(uint32_t addr, bool write)
{
    if (addr - RAM_BASE < RAM_SIZE) {
        return &R.ram[addr - RAM_BASE];
    }
    if (!write && addr - CODE_BASE < CODE_SIZE) {
        return &g_side[0].code[addr - CODE_BASE];
    }
    return NULL;
}

/* CreateException(), from Thread mode, AIRCR.BFHFNMINS clear: a BusFault
 * and a HardFault are the Secure state's, and a disabled fault is the
 * latter -- as is any fault past the Non-secure FAULTMASK, which is
 * priority 0 here, theirs too; past the Secure one, -1, there is none. */
static bool ref_take(uint32_t exc, bool s, uint32_t pc)
{
    const uint32_t ena = exc == 4u   ? R.shcsr[s] & EN_MEM
                         : exc == 5u ? R.shcsr[1] & EN_BUS
                         : exc == 6u ? R.shcsr[s] & EN_USG
                                     : R.shcsr[1] & EN_SEC;

    g_st.memmanage += exc == 4u;
    g_st.busfault += exc == 5u;
    g_st.usage += exc == 6u;
    g_st.secure += exc == 7u;
    if (exc == 5u || exc == 7u) {
        s = true;
    }
    if (R.fm[1]) {
        R.lockup = true;
        g_st.lockups++;
        return false;
    }
    if (ena == 0u || R.fm[0]) {
        R.hfsr |= F_FORCED;
        exc = 3u;
        s = true;
        g_st.forced++;
        g_st.hardfault++;
    }
    R.exc = exc;
    R.exc_s = s;
    R.from_s = R.s;
    R.ret = pc;
    return false;
}

static bool ref_secure_fault(uint32_t why, uint32_t pc)
{
    R.sfsr |= why;
    g_st.auviol += why == (SFSR_AUVIOL | SFSR_SFARVALID);
    g_st.invep += why == SFSR_INVEP;
    g_st.invtran += why == SFSR_INVTRAN;
    return ref_take(7u, true, pc);
}

/* ValidateAddress() and the bus: one aligned access of data. */
static bool ref_mema(uint32_t pc, uint32_t addr, uint32_t size, acc_t acc,
                     bool unpriv, uint32_t *val)
{
    const bool s = R.s;
    int region;

    if (!s && !ref_attr(addr, false, false).ns) {
        R.far[1] = addr;
        return ref_secure_fault(SFSR_AUVIOL | SFSR_SFARVALID, pc);
    }
    if (!ref_permits(s, addr, acc, !unpriv && !R.npriv[s], &region)) {
        R.cfsr[s] |= F_DACCVIOL | F_MMARVALID;
        R.far[s] = addr;
        g_st.dacc++;
        return ref_take(4u, s, pc);
    }
    uint8_t *const p = ref_byte(addr, acc == A_WRITE);

    if (p == NULL || ref_byte(addr + size - 1u, acc == A_WRITE) == NULL) {
        if (FUZZ_ARMV81M && acc == A_WRITE && (addr >> 20) != 0xE00u) {
            /* The store has happened, and the exception pends: BusFault, or
             * disabled HardFault, which is said at the error. */
            R.cfsr[1] |= F_IMPRECISERR;
            if ((R.shcsr[1] & EN_BUS) == 0u) {
                R.hfsr |= F_FORCED;
            }
            R.pend = (R.shcsr[1] & EN_BUS) != 0u ? 5u : 3u;
            g_st.late++;
            return true;
        }
        R.cfsr[1] |= F_PRECISERR | F_BFARVALID;
        R.far[1] = addr;
        return ref_take(5u, true, pc);
    }
    if (acc == A_WRITE) {
        for (uint32_t i = 0; i < size; i++) {
            p[i] = (uint8_t)(*val >> (8u * i));
        }
    } else {
        *val = 0u;
        for (uint32_t i = 0; i < size; i++) {
            *val |= (uint32_t)p[i] << (8u * i);
        }
    }
    return true;
}

/* MemU_with_priv[]: aligned, or a byte at a time, ascending. */
static bool ref_memu(uint32_t pc, uint32_t addr, uint32_t size, acc_t acc,
                     bool unpriv, uint32_t *val)
{
    uint32_t v = 0u;

    if ((addr & (size - 1u)) == 0u) {
        return ref_mema(pc, addr, size, acc, unpriv, val);
    }
    g_st.split += (addr >> 5) != ((addr + size - 1u) >> 5);
    for (uint32_t i = 0; i < size; i++) {
        uint32_t b = (*val >> (8u * i)) & 0xFFu;

        if (!ref_mema(pc, addr + i, 1u, acc, unpriv, &b)) {
            g_st.partial += i != 0u;
            return false;
        }
        v |= (b & 0xFFu) << (8u * i);
    }
    if (acc == A_READ) {
        *val = v;
    }
    return true;
}

/* MemI[], and who may be there at all. */
static bool ref_memi(uint32_t pc, uint32_t addr)
{
    const attr_t a = ref_attr(addr, true, R.s);
    const bool of = !a.ns; /* the MPU that is asked is the memory's */
    int region;

    if (R.s && a.ns) {
        return ref_secure_fault(SFSR_INVTRAN, pc);
    }
    if (!R.s && !a.ns && !a.nsc) {
        return ref_secure_fault(SFSR_INVEP, pc);
    }
    if (!ref_permits(of, addr, A_FETCH, !R.npriv[of], &region)) {
        R.cfsr[of] |= F_IACCVIOL;
        g_st.iacc++;
        g_st.gate_mpu += of != R.s;
        return ref_take(4u, of, pc);
    }
    if (addr - CODE_BASE >= CODE_SIZE) { /* the harness's own not asked for */
        R.cfsr[1] |= F_IBUSERR;
        return ref_take(5u, true, pc);
    }
    return true;
}

/* FetchInstr(). */
static bool ref_fetch(uint32_t pc, const uint16_t *hw, unsigned n)
{
    const bool in_s = !R.s && !ref_attr(pc, true, false).ns;

    if (!ref_memi(pc, pc)) {
        return false;
    }
    if (in_s && hw[0] != 0xE97Fu) {
        return ref_secure_fault(SFSR_INVEP, pc);
    }
    if (n == 1u) {
        return true;
    }
    if (!R.s && in_s == ref_attr(pc + 2u, true, false).ns) {
        return ref_secure_fault(SFSR_INVEP, pc);
    }
    if (!ref_memi(pc, pc + 2u)) {
        return false;
    }
    return !(in_s && hw[1] != 0xE97Fu) || ref_secure_fault(SFSR_INVEP, pc);
}

/* ------------------------------------------------------------------ */
/* Instructions                                                        */
/* ------------------------------------------------------------------ */

typedef enum {
    K_NOP,
    K_LOAD, /* r2 */
    K_LOADS, /* r2, a signed halfword */
    K_STORE, /* r1 */
    K_LOADM, /* r2 up, `n` words, aligned */
    K_STOREM, /* r1 up */
    K_LITERAL,
    K_TT,
    K_SG,
    K_UNDEF,
} kind_t;

#define ALIGNED 1u /* or a UsageFault */
#define UNPRIV 2u
#define ALT 2u /* and TT's */
#define FORCED 1u

/* r0 is the address, less `imm` for the one that has one. */
static const struct {
    const char *name;
    uint16_t hw[2]; /* the second 0 for one of 16 bits */
    uint8_t kind;
    uint8_t size;
    uint8_t n;
    uint8_t how;
} k_insn[] = {
    {"nop", {0xBF00u, 0u}, K_NOP, 0u, 0u, 0u},
    {"nop.w", {0xF3AFu, 0x8000u}, K_NOP, 0u, 0u, 0u},
    {"ldr", {0x6802u, 0u}, K_LOAD, 4u, 1u, 0u},
    {"ldrh", {0x8802u, 0u}, K_LOAD, 2u, 1u, 0u},
    {"ldrb", {0x7802u, 0u}, K_LOAD, 1u, 1u, 0u},
    {"ldrsh.w", {0xF9B0u, 0x2000u}, K_LOADS, 2u, 1u, 0u},
    {"str", {0x6001u, 0u}, K_STORE, 4u, 1u, 0u},
    {"strh", {0x8001u, 0u}, K_STORE, 2u, 1u, 0u},
    {"strb", {0x7001u, 0u}, K_STORE, 1u, 1u, 0u},
    {"ldrt", {0xF850u, 0x2E00u}, K_LOAD, 4u, 1u, UNPRIV},
    {"ldrbt", {0xF810u, 0x2E00u}, K_LOAD, 1u, 1u, UNPRIV},
    {"strt", {0xF840u, 0x1E00u}, K_STORE, 4u, 1u, UNPRIV},
    {"strbt", {0xF800u, 0x1E00u}, K_STORE, 1u, 1u, UNPRIV},
    {"lda", {0xE8D0u, 0x2FAFu}, K_LOAD, 4u, 1u, ALIGNED},
    {"stlh", {0xE8C0u, 0x1F9Fu}, K_STORE, 2u, 1u, ALIGNED},
    {"ldrex", {0xE850u, 0x2F00u}, K_LOADM, 4u, 1u, ALIGNED},
    {"ldrd", {0xE9D0u, 0x2300u}, K_LOADM, 4u, 2u, ALIGNED},
    {"ldm.w", {0xE890u, 0x003Cu}, K_LOADM, 4u, 4u, ALIGNED},
    {"strd", {0xE9C0u, 0x1200u}, K_STOREM, 4u, 2u, ALIGNED},
    {"stm.w", {0xE880u, 0x001Eu}, K_STOREM, 4u, 4u, ALIGNED},
    {"ldr literal", {0x4A00u, 0u}, K_LITERAL, 4u, 1u, 0u},
    {"tt", {0xE840u, 0xF200u}, K_TT, 0u, 0u, 0u},
    {"ttt", {0xE840u, 0xF240u}, K_TT, 0u, 0u, FORCED},
    {"tta", {0xE840u, 0xF280u}, K_TT, 0u, 0u, ALT},
    {"ttat", {0xE840u, 0xF2C0u}, K_TT, 0u, 0u, ALT | FORCED},
    {"sg", {0xE97Fu, 0xE97Fu}, K_SG, 0u, 0u, 0u},
    {"half of sg", {0xE97Fu, 0xE97Eu}, K_UNDEF, 0u, 0u, 0u},
};
#define NINSN (sizeof(k_insn) / sizeof(k_insn[0]))
#define I_NOP 0u
#define I_LDR 2u /* and the seven after it: STR and their narrow ones */
#define I_TT (NINSN - 6u) /* and the three after it */
#define I_SG (NINSN - 2u) /* and its half */

static bool ref_exec(unsigned k, uint32_t pc, uint32_t imm)
{
    const uint32_t a = R.r[0];
    const uint32_t size = k_insn[k].size;
    const unsigned how = k_insn[k].how;
    const unsigned n = k_insn[k].n;
    uint32_t got[4] = {0u, 0u, 0u, 0u};

    if (k_insn[k].kind != K_TT && (how & ALIGNED) != 0u &&
        (a & (size - 1u)) != 0u) {
        R.cfsr[R.s] |= F_UNALIGNED;
        return ref_take(6u, R.s, pc);
    }
    switch ((kind_t)k_insn[k].kind) {
    case K_LOAD:
    case K_LOADS:
        if (!ref_memu(pc, a, size, A_READ, (how & UNPRIV) != 0u, &got[0])) {
            return false;
        }
        R.r[2] = (k_insn[k].kind == K_LOADS)
                     ? (uint32_t)(int32_t)(int16_t)got[0]
                     : got[0];
        return true;
    case K_STORE:
        got[0] = R.r[1];
        return ref_memu(pc, a, size, A_WRITE, (how & UNPRIV) != 0u, &got[0]);
    case K_LOADM:
        for (unsigned i = 0; i < n; i++) {
            if (!ref_mema(pc, a + 4u * i, 4u, A_READ, false, &got[i])) {
                R.unknown_regs = i != 0u;
                g_st.partial += i != 0u;
                return false;
            }
        }
        memcpy(&R.r[2], got, 4u * n);
        return true;
    case K_STOREM:
        for (unsigned i = 0; i < n; i++) {
            if (!ref_mema(pc, a + 4u * i, 4u, A_WRITE, false, &R.r[1u + i])) {
                g_st.partial += i != 0u;
                return false;
            }
        }
        return true;
    case K_LITERAL: /* Align(PC, 4) + imm32, where PC reads pc + 4 */
        return ref_mema(pc, ((pc + 4u) & ~3u) + imm * 4u, 4u, A_READ, false,
                        &R.r[2]);
    case K_TT:
        if ((how & ALT) != 0u && !R.s) {
            R.cfsr[0] |= F_UNDEFINSTR;
            return ref_take(6u, false, pc);
        }
        R.r[2] = ref_tt(a, (how & ALT) != 0u, (how & FORCED) != 0u);
        return true;
    case K_SG:
        if (!R.s && !ref_attr(pc, true, false).ns) {
            R.lr &= ~1u;
            R.s = true;
            g_st.gates++;
        }
        return true;
    case K_UNDEF:
        R.cfsr[R.s] |= F_UNDEFINSTR;
        return ref_take(6u, R.s, pc);
    default:
        return true;
    }
}

/* ------------------------------------------------------------------ */
/* Input                                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *p;
    size_t n;
} in_t;

static uint32_t byte(in_t *in)
{
    if (in->n == 0u) {
        return 0u;
    }
    in->n--;
    return *in->p++;
}

static uint32_t half(in_t *in)
{
    return byte(in) | (byte(in) << 8);
}

static unsigned regions(const unit_t *u)
{
    return u == &R.sau ? NSAU : NREG;
}

/* A unit, and one of the regions in it that are the input's. */
static const unit_t *pick_unit(uint32_t sel)
{
    return (sel & 1u) ? &R.sau : &R.mpu[(sel >> 1) & 1u];
}

/* Near where things are: code, RAM, or an end of a region of the input's. */
static uint32_t pick_near(in_t *in)
{
    const uint32_t sel = byte(in);
    const uint32_t k = half(in);

    switch (sel & 7u) {
    case 0:
        return CODE_BASE + (k % CODE_SIZE);
    case 1:
    case 2:
        return RAM_BASE + (k % RAM_SIZE);
    case 3:
        return RAM_BASE + RAM_SIZE - 64u + (k & 63u);
    default: { /* a byte or a few either side of a region's end */
        const unit_t *const u = pick_unit(sel >> 3);
        const unsigned r = k % (regions(u) - 1u);
        const uint32_t at =
            (sel & 0x80u) ? (u->limit[r] | 31u) + 1u : u->base[r] & ~31u;

        return at - 4u + ((k >> 8) & 7u);
    }
    }
}

/* ------------------------------------------------------------------ */
/* The two cores                                                       */
/* ------------------------------------------------------------------ */

/* As the Secure state, privileged, writes them. */
static void scs_write(uint32_t addr, uint32_t v)
{
    for (unsigned i = 0; i < 2u; i++) {
        tz_set_state(&g_side[i].cpu, true);
        if (emu_bus_write(&g_side[i].bus, addr, 4u, v) != EMU_FAULT_NONE) {
            fprintf(stderr, NAME ": SCS write 0x%08x faulted\n", addr);
            abort();
        }
    }
}

static uint32_t scs_read(uint32_t addr)
{
    uint32_t v[2] = {0u, 0u};

    for (unsigned i = 0; i < 2u; i++) {
        tz_set_state(&g_side[i].cpu, true);
        (void)emu_bus_read(&g_side[i].bus, addr, 4u, &v[i]);
    }
    if (v[0] != v[1]) {
        fprintf(stderr, NAME ": 0x%08x reads 0x%08x and 0x%08x\n", addr, v[0],
                v[1]);
        abort();
    }
    return v[0];
}

/* Region `r` of a unit whose registers are at `rnr`, RBAR and RLAR after
 * it, which all three units have so. */
static void write_region(unit_t *u, uint32_t rnr, unsigned r, uint32_t base,
                         uint32_t limit)
{
    scs_write(rnr, r);
    scs_write(rnr + 4u, base);
    scs_write(rnr + 8u, limit);
    u->base[r] = scs_read(rnr + 4u);
    u->limit[r] = scs_read(rnr + 8u);
}

/* base to last, less what the harness's own region holds. */
static void write_range(unit_t *u, uint32_t rnr, unsigned r, uint32_t base,
                        uint32_t last, uint32_t base_low, uint32_t limit_low)
{
    if (base < OWN_BASE + OWN_SIZE && last >= OWN_BASE) {
        if (base >= OWN_BASE) {
            limit_low &= ~1u; /* begins in it: off */
        } else {
            last = OWN_BASE - 1u;
        }
    }
    write_region(u, rnr, r, (base & ~31u) | base_low, (last & ~31u) | limit_low);
    /* The others too: a write to one that moved another is a defect. */
    for (unsigned i = 0; i < regions(u); i++) {
        scs_write(rnr, i);
        if (scs_read(rnr + 4u) != u->base[i] ||
            scs_read(rnr + 8u) != u->limit[i]) {
            fprintf(stderr, NAME ": region %u of 0x%08x moved\n", i, rnr);
            abort();
        }
    }
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static uint32_t get32(const uint8_t *p)
{
    uint32_t v;

    memcpy(&v, p, 4u);
    return v;
}

static void build_side(side_t *sd)
{
    armv7m_cpu_t *const c = &sd->cpu;
    const emu_region_t ram = {
        .base = RAM_BASE,
        .size = RAM_SIZE,
        .host = sd->ram,
        .name = "ram",
        .kind = EMU_MEM_RAM,
        .perm = EMU_PERM_RW,
        .widths = EMU_WANY,
    };
    const emu_region_t own = {
        .base = OWN_BASE,
        .size = OWN_SIZE,
        .host = sd->own,
        .name = "own",
        .kind = EMU_MEM_RAM,
        .perm = EMU_PERM_RW | EMU_PERM_X,
        .widths = EMU_WANY,
    };

    emu_bus_init(&sd->bus);
    memcpy(sd->ram, R.ram, RAM_SIZE);
    memcpy(sd->own, g_own, OWN_SIZE);
    for (uint32_t i = 0; i < CODE_SIZE; i += 2u) {
        put16(&sd->code[i], BKPT);
    }
    if (!emu_bus_add(&sd->bus, &ram) || !emu_bus_add(&sd->bus, &own) ||
        !emu_bus_add_rom(&sd->bus, "code", CODE_BASE, sd->code, CODE_SIZE) ||
        !emu_bus_add_mmio(&sd->bus, "scs", ARMV7M_SCS_BASE, ARMV7M_SCS_SIZE,
                          &armv8m_tz_scs_ops, c) ||
        !emu_bus_add_mmio(&sd->bus, "scs-ns", ARMV8M_SCS_NS_BASE,
                          ARMV7M_SCS_SIZE, &armv8m_tz_scs_ns_ops, c)) {
        fprintf(stderr, NAME ": could not build the bus\n");
        abort();
    }
    memset(c, 0, sizeof(*c));
    c->bus = &sd->bus;
    c->v8 = true;
#if FUZZ_ARMV81M
    c->v81 = true;
#endif
    c->tz = true;
    armv7m_reset_state(c);
    c->access_priv = true;
    TZ_BK(c, true, vtor) = HALF(true);
    TZ_BK(c, false, vtor) = HALF(false);
}

static void dump_unit(const char *what, const unit_t *u)
{
    for (unsigned r = 0; r < NREG; r++) {
        if ((u->limit[r] & 1u) != 0u) {
            fprintf(stderr, "  %s region %u  0x%08x to 0x%08x\n", what, r,
                    u->base[r], u->limit[r]);
        }
    }
}

static void dump(void)
{
    char buf[96];

    armv7m_disasm(buf, sizeof(buf), g_cur.pc,
                  (uint64_t)g_cur.hw[0] | ((uint64_t)g_cur.hw[1] << 16),
                  2u * g_cur.nhw);
    fprintf(stderr, "  step %u: %s at 0x%08x (%s), %s\n", g_cur.step,
            g_cur.what, g_cur.pc, buf, g_cur.s ? "Secure" : "Non-secure");
    for (unsigned s = 0; s < 2u; s++) {
        fprintf(stderr, "  %s: %s, SHCSR 0x%08x, MPU_CTRL %u\n",
                s ? "Secure" : "Non-secure",
                R.npriv[s] ? "unprivileged" : "privileged", R.shcsr[s],
                R.mpu[s].ctrl);
        if (R.fm[s]) {
            fprintf(stderr, "    FAULTMASK set\n");
        }
    }
    fprintf(stderr, "  r0 0x%08x r1 0x%08x\n", R.r[0], R.r[1]);
    dump_unit("SAU", &R.sau);
    dump_unit("MPU_S", &R.mpu[1]);
    dump_unit("MPU_NS", &R.mpu[0]);
}

static unsigned g_fails;

static void expect(const side_t *sd, const char *what, unsigned idx,
                   uint32_t got, uint32_t want)
{
    if (got == want) {
        return;
    }
    if (g_fails++ == 0u) {
        fprintf(stderr, NAME ": %s disagrees with the architecture\n",
                sd->name);
        dump();
    }
    fprintf(stderr, "  %-6s %-6s[%2u] got 0x%08x want 0x%08x\n", sd->name, what,
            idx, got, want);
}

static void run_side(side_t *sd, uint32_t pc, const uint32_t *regs, uint32_t lr)
{
    armv7m_cpu_t *const c = &sd->cpu;
    emu_jit_stats_t before, after;
    uint32_t total = 0u;

    tz_set_state(c, g_cur.s);
    memcpy(c->r, regs, 13u * sizeof(c->r[0]));
    c->r[ARMV7M_PC] = pc;
    c->r[ARMV7M_LR] = lr;
    c->xpsr = 1u << 24; /* Thumb, Thread mode */
    c->control = 0u;
    for (unsigned s = 0; s < 2u; s++) {
        const bool b = s != 0u;

        TZ_BK(c, b, msp) = STACK_TOP(s);
        TZ_BK(c, b, psp) = STACK_TOP(s) - 0x200u;
        TZ_BK(c, b, control) = R.npriv[s] ? ARMV7M_CONTROL_NPRIV : 0u;
        TZ_BK(c, b, primask) = 0u;
        TZ_BK(c, b, faultmask) = R.fm[s];
        TZ_BK(c, b, basepri) = 0u;
        TZ_BK(c, b, shcsr) = R.shcsr[s] & (EN_MEM | EN_USG);
        TZ_BK(c, b, cfsr) = 0u;
        TZ_BK(c, b, far) = SENT;
    }
    c->r[ARMV7M_SP] = c->msp;
    c->tz_shcsr = R.shcsr[1] & (EN_BUS | EN_SEC);
    c->tz_bfsr = c->hfsr = c->sfsr = 0u;
    memset(c->active, 0, sizeof(c->active));
    memset(c->pending, 0, sizeof(c->pending));
    c->active_ns = 0u;
    c->excl_open = false;
    c->imprecise = false;
    c->lockup = c->faulted = false;
    c->state = EMU_STATE_RUNNING;
    ARMV7M_CODE_MOVED(c);

    armv7m_backend = sd->backend;
    if (sd->backend->reset != NULL) {
        sd->backend->reset((emu_cpu_t *)c); /* the code is new */
    }
    emu_jit_get_stats(&before);
    while (total < 64u && c->state == EMU_STATE_RUNNING) {
        uint32_t n = 0u;

        (void)sd->backend->run((emu_cpu_t *)c, 16u, &n);
        total += n + 1u;
    }
    armv7m_flags_pack(c);
    emu_jit_get_stats(&after);
    if (sd == &g_side[1]) {
        g_st.translations += after.translations - before.translations;
        g_st.entries += after.block_entries - before.block_entries;
    }
}

static void compare(const side_t *sd)
{
    const armv7m_cpu_t *const c = &sd->cpu;
    const uint32_t exc = c->xpsr & 0x1FFu;
    const bool s = R.exc != 0u ? R.exc_s : R.s;
    const uint8_t *frame = NULL;

    if (R.aside) {
        const armv7m_cpu_t *const o = &g_side[0].cpu;

        for (unsigned i = 0; i < ARMV7M_NREGS; i++) {
            expect(sd, "r", i, c->r[i], o->r[i]);
        }
        expect(sd, "exc", 0u, exc, o->xpsr & 0x1FFu);
        expect(sd, "secure", 0u, c->secure, o->secure);
        expect(sd, "bfsr", 0u, c->tz_bfsr, R.cfsr[1] & 0xFF00u);
        return;
    }
    expect(sd, "lockup", 0u, c->lockup, R.lockup);
    if (R.lockup) {
        return; /* what it leaves is tz.c's to ask */
    }
    expect(sd, "exc", 0u, exc, R.exc);
    expect(sd, "secure", 0u, c->secure, s);
    expect(sd, "pc", 0u, c->r[ARMV7M_PC],
           R.exc ? HALF(s) + VEC_STUB : g_cur.pc + 2u * g_cur.nhw);
    expect(sd, "cfsr", 0u, TZ_BK(c, false, cfsr), R.cfsr[0]);
    expect(sd, "cfsr", 1u, TZ_BK(c, true, cfsr) | c->tz_bfsr, R.cfsr[1]);
    expect(sd, "hfsr", 0u, c->hfsr, R.hfsr);
    expect(sd, "sfsr", 0u, c->sfsr, R.sfsr);
    expect(sd, "far", 0u, TZ_BK(c, false, far), R.far[0]);
    expect(sd, "far", 1u, TZ_BK(c, true, far), R.far[1]);
    if (R.exc != 0u) {
        const uint32_t sp = STACK_TOP(R.from_s) - 0x20u;

        /* Thread mode, MSP, no FP, r4 to r11 not stacked. */
        expect(sd, "lr", 0u, c->r[ARMV7M_LR],
               0xFFFFFFB8u | (R.from_s ? 0x40u : 0u) | (s ? 1u : 0u));
        expect(sd, "sp", 0u, TZ_BK(c, R.from_s, msp), sp);
        frame = &sd->own[sp - OWN_BASE];
        expect(sd, "frame", 5u, get32(&frame[20]), R.lr);
        expect(sd, "frame", 6u, get32(&frame[24]), R.ret);
    } else {
        expect(sd, "lr", 0u, c->r[ARMV7M_LR], R.lr);
        expect(sd, "sp", 0u, c->r[ARMV7M_SP], STACK_TOP(s));
    }
    for (unsigned i = 0; i < 13u; i++) {
        if (R.unknown_regs && i >= 2u && i <= 5u) {
            continue;
        }
        if (frame != NULL && (i < 4u || i == 12u)) {
            expect(sd, "frame", i, get32(&frame[4u * (i & 7u)]), R.r[i]);
            /* Cleared for a Non-secure handler, and left to a Secure one
             * by the M33 alone. */
            expect(sd, "r", i, c->r[i],
                   (s && !FUZZ_ARMV81M) ? R.r[i] : 0u);
            continue;
        }
        expect(sd, "r", i, c->r[i], R.r[i]);
    }
    if (memcmp(sd->ram, R.ram, RAM_SIZE) != 0) {
        for (uint32_t i = 0; i < RAM_SIZE; i += 4u) {
            if (get32(&sd->ram[i]) != get32(&R.ram[i])) {
                expect(sd, "ram@", 0u, RAM_BASE + i, 0u);
                expect(sd, "word", 0u, get32(&sd->ram[i]), get32(&R.ram[i]));
                break;
            }
        }
    }
}

/* A pc for an instruction of `len` bytes and its BKPT: anywhere, or ending
 * at, or straddling, or just inside an end of one of the regions. */
static uint32_t pick_pc(in_t *in, uint32_t len)
{
    const uint32_t room = CODE_SIZE - len - 2u;
    const uint32_t sel = byte(in);
    uint32_t off = (half(in) % room) & ~1u;

    if ((sel & 3u) != 0u) {
        const unit_t *const u = pick_unit(sel);
        const unsigned r = (sel >> 5) % (NSAU - 1u);
        const uint32_t end = (sel & 4u) ? (u->limit[r] | 31u) + 1u
                                        : (u->base[r] & ~31u) + 8u;
        const uint32_t pc = end - 2u * ((sel >> 3) & 3u) - 2u;

        if (pc - CODE_BASE <= room) {
            off = pc - CODE_BASE;
        }
    }
    return CODE_BASE + off;
}

/* One instruction, its address and its pc the input's or those given. */
static void do_insn(in_t *in, unsigned k, bool s, const uint32_t *at,
                    const uint32_t *where)
{
    uint16_t hw[2] = {k_insn[k].hw[0], k_insn[k].hw[1]};
    const unsigned n = hw[1] != 0u ? 2u : 1u;
    const uint32_t len = 2u * n;
    const uint32_t imm = k_insn[k].kind == K_LITERAL ? byte(in) : 0u;
    const uint32_t pc = where != NULL ? *where : pick_pc(in, len);
    uint32_t regs[13];

    for (unsigned i = 0; i < 13u; i++) {
        R.r[i] = 0x9E3779B9u * (i + 13u * g_cur.step);
    }
    R.r[0] = (at != NULL) ? *at : pick_near(in);
    if (R.r[0] + 64u - OWN_BASE < OWN_SIZE + 128u) {
        R.r[0] = RAM_BASE + (R.r[0] & 63u); /* ref_byte has none of that */
    }
    R.lr = 0x12345679u;
    memcpy(regs, R.r, sizeof(regs));
    hw[0] |= (uint16_t)imm;

    R.s = s;
    g_cur.s = s;
    g_cur.what = k_insn[k].name;
    g_cur.pc = pc;
    g_cur.nhw = n;
    g_cur.hw[0] = hw[0];
    g_cur.hw[1] = hw[1];
    for (unsigned i = 0; i < 2u; i++) {
        uint8_t *const code = g_side[i].code;

        for (uint32_t o = 0; o < CODE_SIZE; o += 2u) {
            put16(&code[o], BKPT);
        }
        for (unsigned o = 0; o < n; o++) {
            if (pc - CODE_BASE < CODE_SIZE) {
                put16(&code[pc - CODE_BASE + 2u * o], hw[o]);
            }
        }
    }

    R.exc = 0u;
    R.lockup = false;
    R.cfsr[0] = R.cfsr[1] = R.hfsr = R.sfsr = 0u;
    R.far[0] = R.far[1] = SENT;
    R.unknown_regs = false;
    R.pend = 0u;
    R.aside = false;
    if (ref_fetch(pc, hw, n) && ref_exec(k, pc, imm)) {
        static const uint16_t bkpt[1] = {BKPT};

        /* BusFault is the Secure state's and priority 0, HardFault its -1;
         * the masks are the same two. */
        if (R.pend != 0u && !R.fm[1] && (R.pend == 3u || !R.fm[0])) {
            R.exc = R.pend;
            R.exc_s = true;
            R.from_s = R.s;
            R.ret = pc + len;
        } else {
            g_st.completed += ref_fetch(pc + len, bkpt, 1u);
        }
    } else if (R.pend != 0u && !R.lockup && R.pend < R.exc) {
        R.aside = true;
        g_st.aside++;
    }

    for (unsigned i = 0; i < 2u; i++) {
        run_side(&g_side[i], pc, regs, 0x12345679u);
        compare(&g_side[i]);
    }
    if (g_fails != 0u) {
        abort();
    }
    g_st.insns++;
}

static void do_step(in_t *in)
{
    const uint32_t op = byte(in);

    g_cur.step++;
    g_st.steps++;
    switch (op % 16u) {
    case 0:
    case 1:
    case 2: { /* a region of one of the three */
        const uint32_t sel = byte(in);
        const uint32_t attr = byte(in);
        const bool sau = (op & 0x10u) != 0u;
        const bool s = (op & 0x20u) != 0u;
        unit_t *const u = sau ? &R.sau : &R.mpu[s];
        const unsigned r = byte(in) % (regions(u) - 1u);
        /* One in four over the end of another, whose addresses are then in
         * two; and one of the MPU's where one of the SAU's is. */
        const unit_t *const of = (attr & 0x40u) ? u : &R.sau;
        const unsigned o = (r + 1u + (sel >> 6)) % (regions(of) - 1u);
        const uint32_t pxn =
            (FUZZ_ARMV81M && !sau && (byte(in) & 3u) == 0u) ? PXN : 0u;
        const uint32_t base =
            ((sel & 0x40u) != 0u && (of->limit[o] & 1u) != 0u)
                ? (of->limit[o] & ~31u) - ((attr & 0x20u) ? 32u : 0u)
                : pick_near(in) & ~31u;
        const uint64_t last = (uint64_t)base + (32u << (sel & 7u)) +
                              32u * ((sel >> 3) & 7u) - 1u;

        write_range(u, sau ? SAU_RNR : MPU_RNR(s), r, base,
                    (sel >= 0xF0u || last > UINT32_MAX) ? UINT32_MAX
                                                        : (uint32_t)last,
                    sau ? 0u : attr & 0x1Fu, /* SH, AP, XN */
                    ((attr & 0x80u) ? 0u : 1u) |
                        ((sau && (attr & 3u) == 0u) ? 2u : pxn));
        break;
    }
    case 3: { /* MPU_CTRL: no HFNMIENA without ENABLE */
        const uint32_t v = byte(in);
        const bool s = (v & 8u) != 0u;

        scs_write(MPU_CTRL(s), (v & 1u) ? v & 7u : v & 4u);
        R.mpu[s].ctrl = scs_read(MPU_CTRL(s));
        break;
    }
    case 4: { /* privilege, FAULTMASK one time in four, the fault enables */
        const uint32_t sel = byte(in);

        R.fm[0] = (op & 0xC0u) == 0x40u;
        R.fm[1] = (op & 0xF0u) == 0x80u;

        for (unsigned s = 0; s < 2u; s++) {
            R.npriv[s] = ((sel >> s) & 1u) != 0u;
            R.shcsr[s] = ((sel >> (2u + s)) & 1u ? EN_MEM : 0u) |
                         ((sel >> (4u + s)) & 1u ? EN_USG : 0u);
        }
        R.shcsr[1] |= ((sel & 0x40u) ? EN_BUS : 0u) |
                      ((sel & 0x80u) ? EN_SEC : 0u);
        break;
    }
    case 5: { /* TT at an end of a region, both MPUs on over the default map
               * or not: what it says of the last byte of one, of two at
               * once, and of an address no region has. */
        const uint32_t sel = byte(in);
        const uint32_t which = byte(in);
        const unit_t *const u = pick_unit(sel);
        const unsigned r = which % (regions(u) - 1u);
        const uint32_t end =
            (sel & 4u) ? (u->limit[r] | 31u) + 1u : u->base[r] & ~31u;
        const uint32_t at = end - ((sel >> 3) & 1u);

        do_insn(in, I_TT + ((sel >> 4) & 3u), (sel & 0x40u) != 0u, &at, NULL);
        break;
    }
    case 6: { /* the Non-secure state at the ends of a gate, the Secure MPU
               * with a region of its own there or not */
        const uint32_t sel = byte(in);
        const unsigned r = (sel & 8u) ? 1u : (sel & 7u) % (NSAU - 1u);
        const uint32_t end = (sel & 0x20u) ? (R.sau.limit[r] | 31u) + 1u
                                           : (R.sau.base[r] & ~31u) + 4u;
        const uint32_t pc = end - 2u * ((sel >> 6) & 3u);

        if (op & 0x10u) {
            write_range(&R.mpu[1], MPU_RNR(true), 0u, R.sau.base[r] & ~31u,
                        R.sau.limit[r] | 31u, byte(in) & 0x1Fu,
                        1u | (FUZZ_ARMV81M && (byte(in) & 3u) == 0u ? PXN : 0u));
        }
        if (pc - CODE_BASE < CODE_SIZE - 6u) {
            do_insn(in, (sel & 0x10u) ? byte(in) % NINSN
                                        : I_SG + (sel & 1u),
                    false, NULL,
                    &pc);
        }
        break;
    }
    case 7: { /* a data access and then another, which the core may answer
               * from what it learnt of the first (window()) */
        const uint32_t sel = byte(in);
#if FUZZ_IDAU
        if (op & 0x20u) { /* ...and at an end of what the part's unit says */
            static const uint32_t ends[] = {
                0x00004300u, 0x00007E00u, 0x00008000u, 0x0000FE00u,
                0x10000000u, 0x40000000u, 0x60000000u, 0xD0000000u};
            const uint32_t end = ends[sel & 7u];
            const uint32_t data = CODE_BASE + 0x10u;

            for (unsigned i = 0; i < 2u; i++) {
                const uint32_t below = ((sel >> 3) ^ i) & 1u;
                const uint32_t at = below ? end - 4u : end;
                const uint32_t pc = below ? end - 2u : end;

                if (sel & 0x40u) { /* the same of a fetch */
                    do_insn(in, I_NOP, (sel & 0x20u) != 0u, NULL, &pc);
                } else {
                    do_insn(in, I_LDR, false, &at, &data);
                }
            }
            break;
        }
#endif
        const unsigned r = sel % (NSAU - 1u);
        const unsigned o = (r + (sel >> 5)) % (NSAU - 1u);
        const uint32_t base = R.sau.base[r] & ~31u;
        const uint32_t at[2] = {
            base + 4u * (byte(in) & 7u),
            ((op & 0x10u) ? (R.sau.limit[o] | 31u) + 1u
                          : R.sau.base[o] & ~31u) -
                4u + (byte(in) & 7u)};
        const uint32_t pc = R.sau.base[0] & ~31u;

        if (pc - CODE_BASE < CODE_SIZE - 8u) {
            for (unsigned i = 0; i < 2u; i++) {
                do_insn(in, I_LDR + ((sel >> (3u * i)) & 7u), false, &at[i],
                        &pc);
            }
        }
        break;
    }
    case 8: { /* what there is no memory at, and the private peripherals: a
               * region of a unit's there or not, and TT of it, a fetch or
               * an access -- where no register of the core's answers */
        static const uint32_t pages[] = {
            0xE0000000u, 0xE0002000u, 0xE0003000u, 0xE000E000u,
#if FUZZ_IDAU
            0x0FFFF000u, 0x0FFFE000u, 0x20081000u, 0xCFFFF000u,
            0xD0000000u, 0x5FFFF000u, 0xDFFFF000u, 0x1FFFF000u,
#else
            0xE000F000u, 0xE002E000u, 0xE002F000u, 0xE0040000u,
            0xE0042000u, 0xE0043000u, 0xE0044000u, 0xE00FF000u,
#endif
            0xE0100000u, 0xF0000000u, 0x40000000u, 0x60000000u};
        const uint32_t sel = byte(in);
        const uint32_t which = byte(in);
        const uint32_t base = pages[which & 15u];
        const uint32_t at = base + ((which & 0x80u) ? 0xFFCu : 0u);

        if (op & 0x10u) {
            write_range(&R.sau, SAU_RNR, 3u, base & 0xF0000000u,
                        base | 0x0FFFFFFFu, 0u, (which & 0x40u) ? 3u : 1u);
        }
        if (op & 0x20u) {
            const bool s = (which & 0x20u) != 0u;

            write_range(&R.mpu[s], MPU_RNR(s), 3u, base & 0xFFFF0000u,
                        base | 0xFFFFu, (sel >> 3) & 0x1Eu, 1u);
        }
        if (sel & 2u) {
            do_insn(in, I_NOP, (sel & 1u) != 0u, NULL, &at);
        } else if ((sel & 0x80u) != 0u && (base & 0xFFFDF000u) != 0xE000E000u) {
            do_insn(in, I_LDR + ((sel >> 4) & 7u), (sel & 1u) != 0u, &at, NULL);
        } else {
            do_insn(in, I_TT + ((sel >> 2) & 3u), (sel & 1u) != 0u, &at, NULL);
        }
        break;
    }
    default: { /* mostly in the state the code belongs to */
        const unsigned k = byte(in) % NINSN;
        const uint32_t pc = pick_pc(in, k_insn[k].hw[1] != 0u ? 4u : 2u);
        const bool ns = ref_attr(pc, true, true).ns;

        do_insn(in, k, ((op & 0x70u) != 0u) != ns, NULL, &pc);
        break;
    }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static bool once;
    in_t in = {data, size};
    const uint32_t first = byte(&in);
    const uint32_t attrs = half(&in);
    uint32_t seed = 0x2545F491u;

    if (!once) {
        once = true;
        if (FUZZ_IDAU && !tz_set_part("rp2350")) {
            abort();
        }
        for (uint32_t i = 0; i < OWN_SIZE; i += 2u) {
            put16(&g_own[i], BKPT);
        }
        for (unsigned s = 0; s < 2u; s++) {
            for (uint32_t e = 0; e < ARMV7M_NEXC; e++) {
                const uint32_t v = (HALF(s) + VEC_STUB) | 1u;

                memcpy(&g_own[HALF(s) - OWN_BASE + 4u * e], &v, 4u);
            }
        }
        if (getenv("FUZZ_STATS") != NULL) {
            atexit(print_stats);
        }
        if (armv7m_backend_jit.init != NULL &&
            !armv7m_backend_jit.init((emu_cpu_t *)&g_side[1].cpu)) {
            fprintf(stderr, NAME ": the JIT did not start\n");
            abort();
        }
    }
    g_st.inputs++;
#if FUZZ_IDAU
    g_code_base = (first & 0x40u) ? 0x00003C00u : 0x00007800u;
#endif

    memset(&R, 0, sizeof(R));
    for (uint32_t i = 0; i < RAM_SIZE; i++) {
        seed = seed * 1664525u + 1013904223u;
        R.ram[i] = (uint8_t)(seed >> 24);
    }
    build_side(&g_side[0]);
    build_side(&g_side[1]);
    /* The harness's, and something to begin with: half the code and half
     * the RAM Non-secure, a gate after the code's, and each MPU with both
     * open to all where the input has zeros, on or not. */
    scs_write(SAU_CTRL, 1u);
    write_region(&R.sau, SAU_RNR, NSAU - 1u, HALF(false), (HALF(false) + 0xFE0u) | 1u);
    write_region(&R.sau, SAU_RNR, 0u, CODE_BASE, (CODE_BASE + 0x7E0u) | 1u);
    write_region(&R.sau, SAU_RNR, 1u, CODE_BASE + 0x800u,
                 (CODE_BASE + 0x820u) | 3u);
    write_region(&R.sau, SAU_RNR, 2u, RAM_BASE + 0x2000u,
                 (RAM_BASE + 0x3FE0u) | 1u);
    for (unsigned s = 0; s < 2u; s++) {
        const uint32_t ctrl = (first >> (3u * s)) & 7u;
        const uint32_t a = attrs >> (6u * s);

        scs_write(MPU_MAIR0(s), 0x44444444u); /* Normal, uncached */
        write_region(&R.mpu[s], MPU_RNR(s), NREG - 1u, OWN_BASE | (1u << 1),
                     (OWN_BASE + OWN_SIZE - 32u) | 1u);
        write_region(&R.mpu[s], MPU_RNR(s), 0u, CODE_BASE | ((a & 7u) ^ 2u),
                     (CODE_BASE + CODE_SIZE - 32u) | 1u);
        write_region(&R.mpu[s], MPU_RNR(s), 1u, RAM_BASE | (((a >> 3) & 7u) ^ 2u),
                     (RAM_BASE + RAM_SIZE - 32u) | 1u);
        scs_write(MPU_CTRL(s), (ctrl & 1u) ? ctrl : ctrl & 4u);
        R.mpu[s].ctrl = scs_read(MPU_CTRL(s));
        R.shcsr[s] = EN_MEM | EN_USG;
    }
    R.shcsr[1] |= EN_BUS | EN_SEC;
    g_cur.step = 0u;
    g_fails = 0u;

    for (unsigned i = 0; i < 64u && in.n > 0u; i++) {
        do_step(&in);
    }
    return 0;
}
