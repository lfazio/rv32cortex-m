/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tz_ask.h - what a file of questions has to ask them with: the Secure
 * half's, which tz.c defines. A test is clean(), what is to be different,
 * what the handlers are to do (step), and a context to run (go, enter).
 */
#ifndef ARMV8M_TZ_ASK_H
#define ARMV8M_TZ_ASK_H

#include "tz.h"

/* Every file's own. */
extern void ask_state(void);
extern void ask_exceptions(void);
extern void ask_corners(void);
extern void ask_v81(void);  /* where TZ_V81M is */
extern void ask_idau(void); /* ...and TZ_IDAU */
extern void ask_debug(void); /* alone, where TZ_DEBUG is */

/* tz.S */
extern void s_vectors(void);
extern void s_back(void);
extern void s_back_lr(void);
extern void ns_back_lr(void);
extern void s_run(uint32_t pc, uint32_t psp);
extern uint32_t ns_run(uint32_t pc);
extern uint32_t call_ns(uint32_t fn, uint32_t arg);
extern void s_fp_read(volatile uint32_t *to);
extern void s_fp_load(uint32_t pat);
extern void s_fp_word(uint32_t v);
extern void s_vlstm(volatile uint32_t *at);
extern void s_vlldm(volatile uint32_t *at);

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

extern volatile uint32_t s_in[16]; /* a Secure context's r0 to r13 and APSR */
extern volatile uint32_t s_out[16];
extern volatile uint32_t s_fp[34];
extern volatile uint32_t s_stub[16]; /* its instructions */
extern volatile uint32_t s_psp_stack[NSTACK];
extern volatile uint32_t s_buf[64];

/* What a run ends with, on top of which its frames are pushed. */
#define TOP(stack) ((uint32_t)&(stack)[NSTACK - 8u])

/* Where nothing answers, in a region that is Non-secure: past the end of the
 * RP2350's RAM, and between two of the N6's. */
#ifndef HOLE
#define HOLE 0x20082000u
#endif

#define S_MEMORY AT(0xD000u) /* nobody's, and not the Non-secure state's */

/* ------------------------------------------------------------------ */
/* A run                                                               */
/* ------------------------------------------------------------------ */

#define KEY 0x05FA0000u
#define PRIS (1u << 14)
#define BFHFNMINS (1u << 13)
#define FAULTS_S 0x000F0000u  /* SHCSR: MemManage to SecureFault */
#define FAULTS_NS 0x00070000u
#define STKOFHFNMIGN (1u << 10)
#define BFHFNMIGN (1u << 8)

/* The gate `echo`: something done for a Non-secure caller, by the top byte
 * of its argument. */
#define OP_ICSR 0x56000000u  /* ICSR = a << 8                                  */
#define OP_ISPR 0x57000000u  /* pend the interrupts of a's low bits            */
#define OP_MPU 0x58000000u   /* MPU_CTRL = a's low bits                        */
#define OP_BASEPRI 0x5A000000u /* BASEPRI = a's low bits, and TZ_DEBUG's alone */
#define OP_SHCSR 0x59000000u /* the Non-secure SHCSR = a's low bits            */

/* Where a context runs: the state, and which of its stacks. */
enum { S_MSP, S_PSP, NS_MSP, NS_PSP };

extern uint32_t s_top, ns_top; /* where the stacks of a run are at first */

extern void emit(const char *name); /* what was logged, as a line */
extern void clean(void);            /* everything as before any test */
extern void clean_all(void);        /* and the MPUs */
extern void step(uint32_t when, uint32_t act, uint32_t a, uint32_t b);
extern void code(uint32_t bg, const uint16_t *hw, uint32_t n);
extern void run(uint32_t bg);
extern void go(uint32_t bg, const char *name);
extern void log_stack(const volatile uint32_t *k);
extern void fp_now(uint32_t write);
extern void fp_in_use(uint32_t bg);

/* The M55 is asked with a barrier where the M33 was not and need not be: a
 * write to AIRCR is late for the store after it, and a store's bus error
 * for the instructions after that. */
#ifdef TZ_V81M
#define LATE_ERRORS 1 /* nothing to step over, and it may be long after */
#define LATE() barrier()
#define DSB_AFTER , 0xF3BFu, 0x8F4Fu
#define DSB_LEN 2u
#define S_HOLE (HOLE | 0x10000000u) /* 0x3000_0000 is its DTCM's */
#define FORGET_R2 , 0x2200u /* what nothing drove is what the bus had last */
#define TICKS(n) ((n) << 4) /* its handlers are slow, in uncached memory */
#else
#define LATE_ERRORS 0
#define LATE() ((void)0)
#define DSB_AFTER
#define DSB_LEN 0u
#define S_HOLE 0x30000000u
#define FORGET_R2
#define TICKS(n) (n)
#endif

#define CODE(bg, ...)                                                          \
    do {                                                                       \
        static const uint16_t hw_[] = {__VA_ARGS__};                           \
        code((bg), hw_, sizeof(hw_) / 2u);                                     \
    } while (0)

/* What is made pending, as a set. */
#define P_SV_S 1u
#define P_SV_NS 2u
#define P_ST_S 4u
#define P_ST_NS 8u
#define P_IRQ_S 16u
#define P_IRQ_NS 32u

extern void pend_set(uint32_t set);
extern void prios(void);
extern void enter(const char *name, uint32_t bg, uint32_t set);

/* One instruction, in each of the contexts of a set of them. */
extern void one(const char *name, uint32_t bgs, uint32_t enc, uint32_t r3);

#define BGS_S 3u
#define BGS_NS 12u

/* The faults there are, and at what priority: 1, none; 2, the lowest. */
extern void faults(uint32_t i);
extern void mend_faults(uint32_t bg);

/* ------------------------------------------------------------------ */
/* The MPUs                                                            */
/* ------------------------------------------------------------------ */

#define MPU_S (&MPU_CTRL)
#define MPU_NS (&NSV(MPU_CTRL))

extern void region(volatile uint32_t *base, uint32_t n, uint32_t lo,
                   uint32_t hi, uint32_t ap);
extern void mpu_clear(volatile uint32_t *base);
extern void refuse(volatile uint32_t *mpu, uint32_t lo, uint32_t hi,
                   uint32_t on);
extern volatile uint32_t *mpu_of(uint32_t bg);
extern uint32_t top_of(uint32_t bg);

/* What is wrong with a stack: nothing answers there, it is the other
 * state's, or the MPU of the state whose it is says no -- to all of the
 * frame, or to one half of it. */
enum { BAD_HOLE, BAD_STATE, BAD_MPU, BAD_MPU_HALF, BAD_MPU_FIRST, BAD_N };
extern void bad_mpu(uint32_t bg, uint32_t bad, uint32_t on);

/* The IDAU's region number and its valid bit are the part's. */
#define TT_MASK 0x007FFFFFu
extern void tt(uint32_t addr); /* the four of them */

/* ------------------------------------------------------------------ */
/* Instructions                                                        */
/* ------------------------------------------------------------------ */

#define BX_R3 0x4718u
#define BLX_R3 0x4798u
#define BXNS_R3 0x471Cu
#define BLXNS_R3 0x479Cu
#define LDR_R2_R3 0x681Au
#define STR_R2_R3 0x601Au
#define SG 0xE97FE97Fu
#define VMOV_S0 0xEEB0u, 0x0A40u /* vmov s0, s0 */
#define VLSTM_R3 0xEC23u, 0x0A00u
#define VLLDM_R3 0xEC33u, 0x0A00u

#endif /* ARMV8M_TZ_ASK_H */
