/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tz.h - the Security Extension's suite: what its two halves share.
 *
 * One program in both states. tz.c is the Secure half, which asks; tz_ns.c
 * the Non-secure one, which is asked; tz.S has the entries, the gates and
 * the ways in and out of a context whose every register is known. The image
 * is the same on the RP2350 and in the emulator but for its console, and
 * at the same addresses, so what is logged is logged as it is.
 */
#ifndef ARMV8M_TZ_SUITE_H
#define ARMV8M_TZ_SUITE_H

#include <stdint.h>

#define REG(a) (*(volatile uint32_t *)(a))
#define NS_VIEW 0x20000u /* from a register's address to the other's */

#define ACTLR REG(0xE000E008u)
#define SYST_CSR REG(0xE000E010u)
#define SYST_RVR REG(0xE000E014u)
#define SYST_CVR REG(0xE000E018u)
#define NVIC_ISER REG(0xE000E100u)
#define NVIC_ICER REG(0xE000E180u)
#define NVIC_ISPR REG(0xE000E200u)
#define NVIC_ICPR REG(0xE000E280u)
#define NVIC_IABR REG(0xE000E300u)
#define NVIC_ITNS REG(0xE000E380u)
#define NVIC_IPR REG(0xE000E400u)
#define ICSR REG(0xE000ED04u)
#define VTOR REG(0xE000ED08u)
#define AIRCR REG(0xE000ED0Cu)
#define SCR REG(0xE000ED10u)
#define CCR REG(0xE000ED14u)
#define SHPR1 REG(0xE000ED18u)
#define SHPR2 REG(0xE000ED1Cu)
#define SHPR3 REG(0xE000ED20u)
#define SHCSR REG(0xE000ED24u)
#define CFSR REG(0xE000ED28u)
#define HFSR REG(0xE000ED2Cu)
#define MMFAR REG(0xE000ED34u)
#define BFAR REG(0xE000ED38u)
#define CPACR REG(0xE000ED88u)
#define NSACR REG(0xE000ED8Cu)
#define MPU_TYPE REG(0xE000ED90u)
#define MPU_CTRL REG(0xE000ED94u)
#define MPU_RNR REG(0xE000ED98u)
#define MPU_RBAR REG(0xE000ED9Cu)
#define MPU_RLAR REG(0xE000EDA0u)
#define SAU_CTRL REG(0xE000EDD0u)
#define SAU_TYPE REG(0xE000EDD4u)
#define SAU_RNR REG(0xE000EDD8u)
#define SAU_RBAR REG(0xE000EDDCu)
#define SAU_RLAR REG(0xE000EDE0u)
#define SFSR REG(0xE000EDE4u)
#define SFAR REG(0xE000EDE8u)
#define STIR REG(0xE000EF00u)
#define FPCCR REG(0xE000EF34u)
#define FPCAR REG(0xE000EF38u)
#define FPDSCR REG(0xE000EF3Cu)
#define NSV(r) REG((uint32_t)&(r) + NS_VIEW)

#define barrier() __asm__ volatile("dsb\n isb" ::: "memory")
#define MRS(reg)                                                               \
    ({                                                                         \
        uint32_t v_;                                                           \
        __asm__ volatile("mrs %0, " #reg : "=r"(v_));                          \
        v_;                                                                    \
    })
#define MSR(reg, v)                                                            \
    __asm__ volatile("msr " #reg ", %0\n isb" ::"r"(v) : "memory")

#define PENDSVSET (1u << 28)
#define PENDSVCLR (1u << 27)
#define PENDSTSET (1u << 26)
#define PENDSTCLR (1u << 25)
#define PENDNMISET (1u << 31)

/* What a register holds before anything has happened to it. */
#define S_PAT 0xA5000000u
#define NS_PAT 0xB6000000u
#define CLOBBER 0xC7000000u
#define S_FP 0x41000000u
#define NS_FP 0x52000000u
#define FILL 0xF1F1F1F1u

/*
 * What a handler is to do, by how many were entered before it. The table is
 * in Non-secure memory, where both states' handlers read it.
 */
typedef struct {
    uint32_t when;
    uint32_t act;
    uint32_t a;
    uint32_t b;
} step_t;

enum {
    ACT_NONE,
    ACT_SKIP,     /* the frame's pc: on to the end of the context */
    ACT_LR_XOR,   /* EXC_RETURN ^= a                              */
    ACT_LR_SET,   /* EXC_RETURN = a                               */
    ACT_WRITE,    /* *a = b, and a barrier                        */
    ACT_READ,     /* log *a                                       */
    ACT_CLOBBER,  /* r4 to r11 to the third pattern               */
    ACT_FP,       /* log every FP register, and FPCCR around it   */
    ACT_FP_WRITE, /* ...and leave this state's own in them        */
    ACT_FRAME,    /* the frame's word a = b                       */
    ACT_CALL_NS,  /* a Secure handler: BLXNS to a                 */
    ACT_GATE,     /* a Non-secure one: the gate a, with b         */
    ACT_CPSIE,    /* clear PRIMASK of the state it is in          */
    ACT_FNC,      /* a BLXNS's frame: its second word ^= a        */
};

/*
 * A word of a stack, which may be an address in this suite's own code: how
 * far a handler has got when the next one comes is the core's to say, and
 * two instructions later on one than on the other is no difference. In a
 * test's own few, `cpsie i` lets go by what is before the `isb`, or not.
 */
#define CODE_AT 0xC0DE0000u

static inline uint32_t place(uint32_t v, const volatile uint32_t *stub,
                             uint32_t code, uint32_t end)
{
    if (v == (uint32_t)stub + 6u && (uint16_t)stub[0] == 0xB662u) {
        return v - 4u;
    }
    return (v & ~1u) >= code && (v & ~1u) < end ? CODE_AT : v;
}

#define NSTEPS 16u
#define NLOG 2048u
#define NSTACK 512u

/* tz_ns.c: in Non-secure memory. */
extern volatile uint32_t ns_log[NLOG];
extern volatile uint32_t ns_nlog;
extern volatile uint32_t ns_entries;
extern volatile step_t ns_steps[NSTEPS];
extern volatile uint32_t ns_nsteps;
extern volatile uint32_t ns_in[16];
extern volatile uint32_t ns_out[16];
extern volatile uint32_t ns_fp[34];
extern volatile uint32_t ns_stub[8];
extern volatile uint32_t ns_msp_stack[NSTACK];
extern volatile uint32_t ns_psp_stack[NSTACK];
extern volatile uint32_t ns_buf[64];
extern void ns_regs(void);
extern void ns_specials(void);
extern void ns_tt(uint32_t addr);
extern void ns_fp_use(void);
extern void ns_nothing(void);

/* tz.S */
extern volatile uint32_t s_saved; /* sp, above the room it then leaves */
#define ROOM 256u
extern void ns_back(void);
extern const uint32_t s_code[], s_code_end[], ns_code[], ns_code_end[];
extern void ns_vectors(void);
extern void ns_fp_read(volatile uint32_t *to);
extern void ns_fp_load(uint32_t pat);
extern void gate_skip(uint32_t excret);
extern uint32_t gate_echo(uint32_t a);
extern uint32_t gate_mid(uint32_t a);
extern void gate_not_sg(void);
extern void gate_bail(void) __attribute__((noreturn));

static inline void logv(uint32_t v)
{
    const uint32_t n = ns_nlog;

    if (n < NLOG) {
        ns_log[n] = v;
        ns_nlog = n + 1u;
    }
}

/* Of n registers from r, base being r0's: which are zero, and which hold
 * each of the three patterns. */
static inline void log_regs(const volatile uint32_t *r, uint32_t n)
{
    uint32_t zero = 0u, s = 0u, ns = 0u, cl = 0u;

    for (uint32_t i = 0u; i < n; i++) {
        zero |= (uint32_t)(r[i] == 0u) << i;
        s |= (uint32_t)(r[i] == S_PAT + i) << i;
        ns |= (uint32_t)(r[i] == NS_PAT + i) << i;
        cl |= (uint32_t)(r[i] == CLOBBER + i) << i;
    }
    logv(zero);
    logv(s);
    logv(ns);
    logv(cl);
}

static inline void log_fp(const volatile uint32_t *f)
{
    uint32_t zero = 0u, s = 0u, ns = 0u;

    for (uint32_t i = 0u; i < 32u; i++) {
        zero |= (uint32_t)(f[i] == 0u) << i;
        s |= (uint32_t)(f[i] == S_FP + i) << i;
        ns |= (uint32_t)(f[i] == NS_FP + i) << i;
    }
    logv(zero);
    logv(s);
    logv(ns);
    logv(f[32]); /* FPSCR */
}

#endif /* ARMV8M_TZ_SUITE_H */
