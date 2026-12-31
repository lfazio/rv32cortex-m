/* SPDX-License-Identifier: Apache-2.0 */
/*
 * lock_act.h - what lock.c does where no fault can be taken, compiled once
 * for each state: lock_ns.c is the Non-secure one's. Each is by itself a
 * fault, an exception that cannot be entered, or a return that cannot be
 * made; most stop the core for good.
 */
#if __ARM_ARCH >= 8 && !defined(LOCK_ONE) /* lock.py's --one-state */
#define LOCK_TZ
#endif
#ifndef HOLE
#define HOLE 0x20082000u
#endif
/* A device's in the default map, and of no peripheral: the RP2350's IDAU
 * leaves its own peripherals out of the question of whose they are. */
#define XN_AT 0xA0000000u

enum { /* run with BFHFNMIGN clear, but for those that say so */
    ACT_UDF,
    ACT_SVC,
    ACT_BUS_LOAD,
    ACT_BUS_LOAD_IGN, /* CCR.BFHFNMIGN */
    ACT_BUS_STORE,
    ACT_BUS_STORE_IGN,
    ACT_MPU_STORE,
    ACT_FETCH_HOLE,
    ACT_FETCH_HOLE_IGN,
    ACT_FETCH_XN,
    ACT_DIVIDE,
    ACT_UNALIGNED,
    ACT_NOCP,
    ACT_INVSTATE,
    ACT_LIMIT,        /* ARMv8-M's                                    */
    ACT_NMI_STACK,    /* an NMI, whose frame goes where nothing is    */
    ACT_NMI_STACK_IGN,
    ACT_NMI_VECTOR,   /* an NMI, whose vector cannot be read          */
    ACT_FAULT_STACK,  /* a UDF, whose frame goes where nothing is     */
    ACT_FAULT_VECTOR, /* a UDF, the vectors where nothing is          */
    ACT_UNSTACK,      /* a handler's return, its frame not there      */
    ACT_BAD_RETURN,   /* a handler's to a handler, there being none   */
    ACT_SECURE,       /* what the state may not: a load, or a branch  */
    ACT_SECURE_ENTRY, /* the Non-secure state's branch past a gate    */
    ACT_LOADS_IGN,    /* loads of other shapes, with BFHFNMIGN        */
    ACT_SVC_VECTOR,   /* an SVC, whose vector cannot be read          */
    ACT_NMI_MPU_IGN,  /* an NMI, whose frame the MPU refuses          */
    ACT_RET_VECTOR,   /* a return refused, the vectors not there      */
    ACT_RET_VECTOR_UF, /* and the UsageFault that it is enabled       */
    ACT_N
};

/* What the program logs. On the emulator (lock_emu) it is printed too, there
 * being no probe to read it after. */
static void l_log(uint32_t v)
{
    static const char hex[] = "0123456789abcdef";
    volatile unsigned char *const uart = (volatile unsigned char *)0x10000000u;

    logv(v);
    if (lock_emu == 0u) {
        return;
    }
    *uart = 'l';
    *uart = ' ';
    for (int i = 28; i >= 0; i -= 4) {
        *uart = (unsigned char)hex[(v >> i) & 0xFu];
    }
    *uart = '\n';
}
#define logv(v) l_log(v)

#ifdef LOCK_NS /* lock.py looks for it by name: MMFAR is said from there */
#define l_low ns_l_buf
#else
#define l_low s_l_buf
#endif
/* Room below it, for the handler whose stack begins there (`nmi-mpu-ign`). */
static uint32_t l_low[256 + 16] __attribute__((aligned(32)));
#define l_buf (&l_low[256])

static void l_mpu(void)
{
    const uint32_t at = (uint32_t)l_buf;

    MPU_RNR = 0u;
#if __ARM_ARCH >= 8
    REG(0xE000EDC0u) = 0x44444444u;     /* MAIR0 */
    MPU_RBAR = at | (2u << 1) | 1u;     /* privileged code reads it */
    MPU_RLAR = at | 1u;
#else
    MPU_RBAR = at;
    MPU_RLAR = (1u << 28) | (5u << 24) | (4u << 1) | 1u; /* RASR: the same */
#endif
    MPU_CTRL = 7u; /* and at a negative priority, over the default map */
    barrier();
}

/* What `act` is, from here. `er`: the EXC_RETURN of the handler this is, or
 * 0. False: there is no such thing from here. */
static int l_act(uint32_t act, uint32_t er)
{
    uint32_t v = 0x11111111u;

    CCR &= ~(1u << 8);
    if (act == ACT_LOADS_IGN || act == ACT_BUS_LOAD_IGN || act == ACT_BUS_STORE_IGN ||
        act == ACT_FETCH_HOLE_IGN || act == ACT_NMI_STACK_IGN ||
        act == ACT_NMI_MPU_IGN) {
        CCR |= 1u << 8;
        logv(CCR & (1u << 8));
    }
    barrier();
    switch (act) {
    case ACT_UDF:
        __asm__ volatile("udf #0");
        break;
    case ACT_SVC:
        __asm__ volatile("svc #0");
        break;
    case ACT_BUS_LOAD:
    case ACT_BUS_LOAD_IGN:
        __asm__ volatile("ldr %0, [%1]\n dsb\n isb" : "+r"(v) : "r"(HOLE + 0x40u));
        logv(v != 0x11111111u); /* what else it holds is the bus's: 0, 0x07000000 */
        break;
    case ACT_LOADS_IGN: { /* one that moves its base; two words; two more */
        uint32_t r[7];

        __asm__ volatile("mov r2, %1\n mov r1, %2\n ldrb r1, [r2], #4\n dsb\n isb\n"
                         "mov r3, %2\n mov r4, %2\n ldrd r3, r4, [%1]\n dsb\n isb\n"
                         "mov r7, %1\n mov r5, %2\n mov r6, %2\n ldmia r7!, {r5, r6}\n"
                         "dsb\n isb\n stmia %0, {r1-r7}"
                         ::"r"(r), "r"(HOLE + 0x40u), "r"(v)
                         : "r1", "r2", "r3", "r4", "r5", "r6", "r7", "memory");
        for (uint32_t i = 0u; i < 7u; i++) { /* the bases, r2 and r7 */
            logv(i == 1u || i == 6u ? r[i] : r[i] != v);
        }
        break;
    }
    case ACT_BUS_STORE:
    case ACT_BUS_STORE_IGN:
        __asm__ volatile("str %0, [%1]\n dsb\n isb" ::"r"(v), "r"(HOLE + 0x40u));
        break;
    case ACT_MPU_STORE:
        l_mpu();
        __asm__ volatile("str %0, [%1]\n dsb\n isb" ::"r"(v), "r"(&l_buf[1]));
        break;
    case ACT_FETCH_HOLE:
    case ACT_FETCH_HOLE_IGN:
        __asm__ volatile("bx %0" ::"r"(HOLE + 0x41u));
        break;
    case ACT_FETCH_XN: /* a device's, which the default map refuses */
        __asm__ volatile("bx %0" ::"r"(XN_AT + 1u));
        break;
    case ACT_DIVIDE:
        CCR |= 1u << 4;
        barrier();
        __asm__ volatile("udiv %0, %0, %1" : "+r"(v) : "r"(0u));
        break;
    case ACT_UNALIGNED:
        CCR |= 1u << 3;
        barrier();
        __asm__ volatile("ldr %0, [%1]" : "+r"(v) : "r"((uint32_t)l_buf + 1u));
        break;
    case ACT_NOCP:
        CPACR = 0u;
        barrier();
        __asm__ volatile(".inst.w 0xEE100A10" ::: "r0"); /* vmov r0, s0 */
        break;
    case ACT_INVSTATE:
        __asm__ volatile("bx %0" ::"r"((uint32_t)l_buf & ~1u));
        break;
    case ACT_LIMIT:
#if __ARM_ARCH >= 8
        if (MRS(ipsr) != 0u) {
            __asm__ volatile("mov r0, sp\n msr msplim, r0\n isb\n push {r0}"
                             ::: "r0", "memory");
        } else {
            __asm__ volatile("mov r0, sp\n bic r0, r0, #7\n mov sp, r0\n"
                             "msr psplim, r0\n isb\n push {r0}" ::: "r0", "memory");
        }
        break;
#else
        return 0;
#endif
    case ACT_NMI_STACK:
    case ACT_NMI_STACK_IGN:
        /* Where it cannot be taken, there is no stack to go on with. */
        __asm__ volatile("mov sp, %0\n str %1, [%2]\n dsb\n isb\n b ."
                         ::"r"(HOLE + 0x100u), "r"(PENDNMISET), "r"(&ICSR));
        break;
    case ACT_NMI_MPU_IGN:
        l_mpu();
        __asm__ volatile("mov sp, %0\n str %1, [%2]\n dsb\n isb\n b ."
                         ::"r"(&l_buf[8]), "r"(PENDNMISET), "r"(&ICSR));
        break;
    case ACT_NMI_VECTOR:
        VTOR = HOLE;
#if defined(LOCK_TZ) && !defined(LOCK_NS)
        NSV(VTOR) = HOLE;
#endif
        barrier();
        ICSR = PENDNMISET;
        barrier();
        break;
    case ACT_FAULT_STACK:
        __asm__ volatile("mov sp, %0\n udf #0" ::"r"(HOLE + 0x100u));
        break;
    case ACT_FAULT_VECTOR:
        VTOR = HOLE;
#if defined(LOCK_TZ) && !defined(LOCK_NS)
        NSV(VTOR) = HOLE;
#endif
        barrier();
        __asm__ volatile("udf #0");
        break;
    case ACT_SVC_VECTOR:
        VTOR = HOLE;
#if defined(LOCK_TZ) && !defined(LOCK_NS)
        NSV(VTOR) = HOLE;
#endif
        barrier();
        __asm__ volatile("svc #0");
        break;
    case ACT_UNSTACK:
    case ACT_BAD_RETURN:
    case ACT_RET_VECTOR:
    case ACT_RET_VECTOR_UF:
        if (er == 0u) {
            return 0;
        }
        if (act == ACT_UNSTACK) {
            __asm__ volatile("msr psp, %0\n isb\n bx %1" ::"r"(HOLE + 0x100u), "r"(er));
        } else {
            if (act == ACT_RET_VECTOR_UF) {
                SHCSR |= 1u << 18;
            }
            if (act != ACT_BAD_RETURN) {
                VTOR = HOLE;
#if defined(LOCK_TZ) && !defined(LOCK_NS)
                NSV(VTOR) = HOLE;
#endif
                barrier();
            }
            /* A thread's frame, and not what the stack happens to hold. */
            __asm__ volatile("mov.w r1, #0x01000000\n push {r1}\n movs r1, #0\n"
                             "push {r1}\n sub sp, sp, #24\n bx %0"
                             ::"r"(er & ~8u) : "r1");
        }
        break;
#ifdef LOCK_TZ
    case ACT_SECURE:
#ifdef LOCK_NS
        __asm__ volatile("ldr %0, [%1]" : "+r"(v) : "r"(AT(0x100u)));
        logv(v);
#else
        __asm__ volatile("bx %0" ::"r"(AT(0x10401u)));
#endif
        break;
#ifdef LOCK_NS
    case ACT_SECURE_ENTRY:
        __asm__ volatile("bx %0" ::"r"(AT(0x201u)));
        break;
#endif
#endif
    default:
        return 0;
    }
    return 1;
}

/* Where the core is left to be read: nothing stopped it, or a handler came. */
static void __attribute__((noreturn)) l_park(uint32_t why)
{
    logv(why);
    ns_log[NLOG - 1u] = 0x600DF00Du;
    __asm__ volatile("dsb");
    for (;;) {
        __asm__ volatile("nop");
    }
}
