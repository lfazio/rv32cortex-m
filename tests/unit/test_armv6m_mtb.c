/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_armv6m_mtb.c - the Micro Trace Buffer of a Cortex-M0+ (armv6m_mtb.c).
 *
 * No board has answered these: what they hold it to is the manual's own text and
 * tables (ARM DDI 0486B), a packet at a time -- where each kind of jump, an exception
 * and a return come from and go to, in 2.3.1's words, and where the next packet is
 * written, in Table 3-5's.
 */

#include "tests.h"

#include "armv7m/armv7m_backend.h"
#include "armv7m/armv7m_cpu.h"
#include "emu/emu_bus.h"
#include "emu/emu_cpu.h"
#include "emu/emu_gdb.h"
#include "emu/emu_jit.h"

#include <string.h>

#if ARMV6M_MTB

#define RAM 0x20000000u
#define RAM_SIZE 0x10000u
#define CODE (RAM + 0x1000u)
#define HANDLER (RAM + 0x2000u) /* BX LR, each vector's */
#define HARD (RAM + 0x2100u)    /* but HardFault's, and PendSV's */
#define PENDSV (RAM + 0x2200u)
#define BUFFER 0x8000u /* of the RAM */

#define MTB 0xF0000000u
#define POSITION (MTB + 0x0u)
#define MASTER (MTB + 0x4u)
#define FLOW (MTB + 0x8u)
#define BASE (MTB + 0xCu)
#define EN 0x80000000u
#define HALTREQ 0x200u
#define WRAP 4u
#define AUTOHALT 2u
#define AUTOSTOP 1u

extern const emu_cpu_ops_t armv6m_frontend;

static uint8_t g_ram[RAM_SIZE];
static emu_bus_t g_bus;
static armv7m_cpu_t g_cpu;

static uint32_t ram32(uint32_t off)
{
    uint32_t v;

    memcpy(&v, &g_ram[off], 4u);
    return v;
}

static void put32(uint32_t at, uint32_t v)
{
    memcpy(&g_ram[at - RAM], &v, 4u);
}

static void put16(uint32_t at, uint16_t v) { memcpy(&g_ram[at - RAM], &v, 2u); }

static uint32_t peek(uint32_t at)
{
    uint32_t v = 0xDEADBEEFu;

    CHECK_EQ(emu_bus_read(&g_bus, at, 4u, &v), EMU_FAULT_NONE);
    return v;
}

static void poke(uint32_t at, uint32_t v)
{
    CHECK_EQ(emu_bus_write(&g_bus, at, 4u, v), EMU_FAULT_NONE);
}

/* A core about to run `k` at CODE. */
static armv7m_cpu_t *load(const uint16_t *k, uint32_t n)
{
    armv7m_cpu_t *const c = &g_cpu;

    memset(g_ram, 0, sizeof(g_ram));
    emu_bus_init(&g_bus);
    CHECK(emu_bus_add_ram(&g_bus, "ram", RAM, g_ram, RAM_SIZE));
    armv6m_frontend.init((emu_cpu_t *)(void *)c, &g_bus, 0u);
    CHECK(armv6m_frontend.add_core_devices((emu_cpu_t *)(void *)c, &g_bus, 0u));
    for (uint32_t v = 1u; v < 48u; v++) {
        put32(RAM + 4u * v, HANDLER | 1u);
    }
    put32(RAM + 4u * 3u, HARD | 1u);
    put32(RAM + 4u * 14u, PENDSV | 1u);
    put16(HANDLER, 0x4770u);
    put16(HARD, 0xE7FEu);
    put16(PENDSV, 0x4770u);
    memcpy(&g_ram[CODE - RAM], k, 2u * n);
    c->vtor = RAM;
    c->r[ARMV7M_SP] = RAM + 0x7000u;
    c->msp = RAM + 0x7000u;
    c->r[ARMV7M_PC] = CODE;
    return c;
}
#define LOAD(k) load((k), (uint32_t)(sizeof(k) / sizeof((k)[0])))

static emu_run_reason_t run(armv7m_cpu_t *c, uint32_t n, uint32_t *done)
{
    return armv6m_frontend.run((emu_cpu_t *)(void *)c, n, done);
}

/* On, over 2^(mask + 4) bytes at BUFFER. */
static void on(uint32_t mask)
{
    poke(POSITION, BUFFER);
    poke(FLOW, 0u);
    poke(MASTER, EN | mask);
}

#define A 1u
#define S 1u
typedef struct {
    uint32_t from, to; /* with the A and the S */
} packet_t;

static void has(const packet_t *k, uint32_t n, int line)
{
    for (uint32_t i = 0u; i < n; i++) {
        if (ram32(BUFFER + 8u * i) != k[i].from || ram32(BUFFER + 8u * i + 4u) != k[i].to) {
            printf("  line %d, packet %u: %08x %08x for %08x %08x\n", line, (unsigned)i,
                   (unsigned)ram32(BUFFER + 8u * i), (unsigned)ram32(BUFFER + 8u * i + 4u),
                   (unsigned)k[i].from, (unsigned)k[i].to);
            CHECK(false);
        }
    }
    CHECK_EQ(peek(POSITION), BUFFER + 8u * n);
}
#define HAS(k) has((k), (uint32_t)(sizeof(k) / sizeof((k)[0])), __LINE__)

/* 3.3 and 3.4: what each register keeps, Table 3-2's numbers, and words alone. */
static void test_registers(void)
{
    static const uint16_t k_nop[] = {0xBF00u};
    static const struct {
        uint16_t off;
        uint32_t v;
    } k_id[] = {{0xFF0u, 0x0Du}, {0xFF4u, 0x90u}, {0xFF8u, 0x05u}, {0xFFCu, 0xB1u},
                {0xFE0u, 0x32u}, {0xFE4u, 0xB9u}, {0xFE8u, 0x1Bu}, {0xFECu, 0u},
                {0xFD0u, 0x04u}, {0xFD4u, 0u},    {0xFD8u, 0u},    {0xFDCu, 0u},
                {0xFCCu, 0x31u}, {0xFC8u, 0u},    {0xFBCu, 0x47700A31u},
                {0xFB8u, 0xFu},  {0xFB4u, 0u},    {0xFB0u, 0u}};
    uint32_t v;

    (void)LOAD(k_nop);
    CHECK_EQ(peek(MASTER) & (EN | 0x3E0u), 0u); /* the reset values there are */
    poke(POSITION, 0xFFFFFFFFu);                /* 64 KB: AWIDTH 16 */
    CHECK_EQ(peek(POSITION), 0xFFFCu);
    poke(FLOW, 0xFFFFFFFFu);
    CHECK_EQ(peek(FLOW), 0xFFFBu);
    CHECK_EQ(peek(BASE), RAM);
    poke(BASE, 0x12345678u);
    CHECK_EQ(peek(BASE), RAM);
    CHECK_EQ(peek(MTB + 0x10u), 0u);
    poke(FLOW, 0u);
    poke(MASTER, 0x7FFFFFFFu); /* and not RAMPRIV, SFRWPRIV, nor the reserved */
    CHECK_EQ(peek(MASTER), 0x27Fu);
    poke(MASTER, EN);
    CHECK_EQ(peek(MASTER), EN);
    poke(MASTER, 0u);
    for (uint32_t i = 0u; i < sizeof(k_id) / sizeof(k_id[0]); i++) {
        CHECK_EQ(peek(MTB + k_id[i].off), k_id[i].v);
        poke(MTB + k_id[i].off, ~k_id[i].v);
        CHECK_EQ(peek(MTB + k_id[i].off), k_id[i].v);
    }
    CHECK(emu_bus_read(&g_bus, MASTER, 2u, &v) != EMU_FAULT_NONE);
    CHECK(emu_bus_write(&g_bus, MASTER, 1u, 0u) != EMU_FAULT_NONE);
    CHECK(emu_bus_read(&g_bus, MTB + 0x1000u, 4u, &v) != EMU_FAULT_NONE);
    CHECK(emu_bus_write(&g_bus, MTB + 0x1000u, 4u, 0u) != EMU_FAULT_NONE);
    CHECK(emu_bus_write(&g_bus, MTB + 0x1FFCu, 4u, 0u) != EMU_FAULT_NONE);
    poke(MTB + 0x2000u, 0u);
    /* The table that a debugger starts from: one entry, which leads there. */
    v = peek(MTB + 0x2000u);
    CHECK_EQ(v & 3u, 3u);
    CHECK_EQ(MTB + 0x2000u + (v & ~0xFFFu), MTB);
    CHECK_EQ(peek(MTB + 0x2004u), 0u);
    CHECK_EQ(peek(MTB + 0x2FF0u), 0x0Du);
    CHECK_EQ(peek(MTB + 0x2FF4u), 0x10u);
    CHECK_EQ(peek(MTB + 0x2FF8u), 0x05u);
    CHECK_EQ(peek(MTB + 0x2FFCu), 0xB1u);
    CHECK_EQ(peek(MTB + 0x2FCCu), 1u);
}

/* Each instruction that goes somewhere, and the same where it does not. */
static void test_branches(void)
{
    static const uint16_t k_code[] = {
        0xBF00u, 0xE001u, 0xBF00u, 0xBF00u, /* 00 nop; 02 b 08                 */
        0x2000u, 0xD100u, 0xD000u, 0xBF00u, /* 08 movs r0, #0; 0A bne; 0C beq 10 */
        0xF000u, 0xF802u, 0xBF00u, 0xE7FEu, /* 10 bl 18; 14 nop; 16 b .        */
        0xB500u, 0xBD00u,                   /* 18 push {lr}; 1A pop {pc}       */
    };
    static const packet_t k_want[] = {
        {CODE + 0x02u, (CODE + 0x08u) | S}, {CODE + 0x0Cu, CODE + 0x10u},
        {CODE + 0x10u, CODE + 0x18u},       {CODE + 0x1Au, CODE + 0x14u},
        {CODE + 0x16u, CODE + 0x16u},       {CODE + 0x16u, CODE + 0x16u}};
    static const uint16_t k_far[] = {
        0x468Fu, 0xBF00u, 0xBF00u, 0xBF00u, /* 00 mov pc, r1 (08)              */
        0x4497u, 0xBF00u, 0xBF00u, 0xBF00u, /* 08 add pc, r2 (r2 = 4): 10      */
        0x4718u, 0xBF00u, 0xBF00u, 0xBF00u, /* 10 bx r3 (18)                   */
        0x47A0u, 0xBF00u, 0xBF00u, 0xBF00u, /* 18 blx r4 (20)                  */
        0xBF00u,
    };
    static const packet_t k_went[] = {{CODE, (CODE + 0x08u) | S},
                                      {CODE + 0x08u, CODE + 0x10u},
                                      {CODE + 0x10u, CODE + 0x18u},
                                      {CODE + 0x18u, CODE + 0x20u}};
    /* And to the instruction behind it, taken; and what is no branch. */
    static const uint16_t k_next[] = {
        0xE7FFu, 0x2000u, 0xD0FFu, 0xD1FFu, /* 00 b 02; movs; 04 beq 06; 06 bne 08 */
        0x468Fu, 0x4497u, 0x4718u, 0x47A0u, /* 08 mov pc; 0A add pc; bx; blx       */
        0xB501u, 0xBD01u,                   /* 10 push {r0, lr}; 12 pop {r0, pc}   */
        0xF000u, 0xF800u,                   /* 14 bl 18                            */
        0x4688u, 0x4490u, 0xBC01u,          /* mov r8, r1; add r8, r2; pop {r0}    */
        0xF3EFu, 0x8010u, 0xF3BFu, 0x8F5Fu, /* mrs r0, primask; dmb                */
    };
    static const packet_t k_all[] = {
        {CODE, (CODE + 0x02u) | S},   {CODE + 0x04u, CODE + 0x06u},
        {CODE + 0x08u, CODE + 0x0Au}, {CODE + 0x0Au, CODE + 0x0Cu},
        {CODE + 0x0Cu, CODE + 0x0Eu}, {CODE + 0x0Eu, CODE + 0x10u},
        {CODE + 0x12u, CODE + 0x14u}, {CODE + 0x14u, CODE + 0x18u}};
    armv7m_cpu_t *c = LOAD(k_code);
    uint32_t n = 0u;

    c->r[ARMV7M_LR] = 1u;
    on(6u);
    CHECK_EQ(run(c, 11u, &n), EMU_RUN_BUDGET);
    CHECK_EQ(n, 11u);
    CHECK_EQ(c->retired, 11u);
    HAS(k_want);

    c = LOAD(k_far);
    c->r[1] = CODE + 0x08u;
    c->r[2] = 4u;
    c->r[3] = (CODE + 0x18u) | 1u;
    c->r[4] = (CODE + 0x20u) | 1u;
    on(6u);
    (void)run(c, 5u, &n);
    HAS(k_went);

    c = LOAD(k_next);
    c->r[1] = CODE + 0x0Au;
    c->r[2] = 0xFFFFFFFEu; /* the pc reads as 4 on */
    c->r[3] = (CODE + 0x0Eu) | 1u;
    c->r[4] = (CODE + 0x10u) | 1u;
    on(6u);
    (void)run(c, 9u, &n); /* to the PUSH, whose lr is the BLX's: the 14 it needs */
    put32(c->r[ARMV7M_SP] + 4u, (CODE + 0x14u) | 1u);
    (void)run(c, 7u, &n);
    HAS(k_all);
}

/* "The architecturally-preferred return address": an SVC's is the next one's. */
static void test_exceptions(void)
{
    static const uint16_t k_svc[] = {0xBF00u, 0xDF00u, 0xBF00u, 0xE7FEu};
    static const packet_t k_want[] = {{(CODE + 4u) | A, HANDLER | S},
                                      {HANDLER, 0xFFFFFFF8u},
                                      {0xFFFFFFF8u | A, CODE + 4u},
                                      {CODE + 6u, CODE + 6u}};
    /* One that comes from outside is before the instruction it came at; and one that
     * was waiting is entered from the return of the other. */
    static const packet_t k_chain[] = {
        {(CODE + 4u) | A, HANDLER | S},  {HANDLER, 0xFFFFFFF8u},
        {0xFFFFFFF8u | A, PENDSV},       {PENDSV, 0xFFFFFFF8u},
        {0xFFFFFFF8u | A, CODE + 4u},    {(CODE + 6u) | A, PENDSV}};
    static const uint16_t k_udf[] = {0xBF00u, 0xDE00u};
    static const packet_t k_fault[] = {{(CODE + 2u) | A, HARD | S}, {HARD, HARD}};
    armv7m_cpu_t *c = LOAD(k_svc);
    uint32_t n = 0u;

    on(6u);
    (void)run(c, 5u, &n); /* nop, svc, bx lr, nop, b */
    CHECK_EQ(n, 5u);
    HAS(k_want);

    c = LOAD(k_svc);
    on(6u);
    (void)run(c, 2u, &n); /* the SVC is made, and its handler is next */
    armv7m_set_pending(c, ARMV7M_EXC_PENDSV, true);
    (void)run(c, 3u, &n); /* bx lr, PendSV's, nop */
    armv7m_set_pending(c, ARMV7M_EXC_PENDSV, true);
    (void)run(c, 1u, &n);
    CHECK_EQ(c->r[ARMV7M_PC], 0xFFFFFFF9u); /* its BX LR has been made as well */
    CHECK_EQ(ram32(BUFFER + 48u), PENDSV);
    poke(POSITION, BUFFER + 48u);
    HAS(k_chain);

    c = LOAD(k_udf);
    on(6u);
    (void)run(c, 2u, &n);
    HAS(k_fault);
}

/* Table 3-5: where the one after is, and WRAP. */
static void test_wraps(void)
{
    static const uint16_t k_loop[] = {0xE7FEu};
    static const struct {
        uint32_t mask, pointer, next;
        bool wraps;
    } k[] = {{0u, 0x1u, 0x0u, true},     {0u, 0x5u, 0x4u, true},
             {3u, 0xFu, 0x0u, true},     {3u, 0x1Fu, 0x10u, true},
             {0u, 0x4u, 0x5u, false},    {3u, 0x17u, 0x18u, false},
             {12u, 0x1FFEu, 0x1FFFu, false}, {12u, 0x1FFFu, 0x0u, true},
             {31u, 0x1FFFu, 0x0u, true}, /* as the most there is, 12 */
             {13u, 0x0FFFu, 0x1000u, false}};

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        armv7m_cpu_t *const c = LOAD(k_loop);
        uint32_t n = 0u;

        poke(FLOW, 0x7FF8u);
        poke(POSITION, k[i].pointer * 8u);
        poke(MASTER, EN | k[i].mask);
        (void)run(c, 1u, &n);
        CHECK_EQ(peek(POSITION), k[i].next * 8u | (k[i].wraps ? WRAP : 0u));
        CHECK_EQ(ram32(k[i].pointer * 8u), CODE);
        CHECK_EQ(ram32(k[i].pointer * 8u + 4u), CODE | S);
        (void)run(c, 1u, &n); /* which stays until software takes it away */
        CHECK_EQ(peek(POSITION) & WRAP,
                 k[i].wraps || ((k[i].next + 1u) & ((2u << k[i].mask) - 1u)) == 0u ? WRAP : 0u);
        CHECK_EQ(ram32(k[i].next * 8u + 4u), CODE);
    }
}

/* 3.4.3: for as long as POINTER is there, and before what software writes. */
static void test_watermark(void)
{
    static const uint16_t k_loop[] = {0xE7FEu};
    armv7m_cpu_t *c = LOAD(k_loop);
    uint32_t n = 0u;

    poke(POSITION, BUFFER);
    poke(FLOW, (BUFFER + 24u) | AUTOSTOP);
    poke(MASTER, EN | 6u);
    CHECK_EQ(run(c, 10u, &n), EMU_RUN_BUDGET);
    CHECK_EQ(n, 10u); /* the core goes on */
    CHECK_EQ(peek(MASTER), 6u);
    CHECK_EQ(peek(POSITION), BUFFER + 24u);
    CHECK_EQ(ram32(BUFFER + 24u), 0u);
    poke(MASTER, EN | 6u); /* not while it is there */
    CHECK_EQ(peek(MASTER), 6u);
    poke(FLOW, BUFFER + 24u);
    poke(MASTER, EN | 6u);
    CHECK_EQ(peek(MASTER), EN | 6u);
    (void)run(c, 1u, &n);
    CHECK_EQ(ram32(BUFFER + 28u), CODE | S); /* begun again */
    poke(FLOW, (BUFFER + 32u) | AUTOSTOP);   /* put where it is */
    CHECK_EQ(peek(MASTER), 6u);
    poke(POSITION, BUFFER);
    poke(MASTER, EN | 6u);
    CHECK_EQ(peek(MASTER), EN | 6u);

    /* Halting is for who can be told, and the request stays where nobody is. */
    const emu_gdb_target_t *const gdb = armv6m_frontend.gdb_target();

    c = LOAD(k_loop);
    poke(POSITION, BUFFER);
    poke(FLOW, (BUFFER + 24u) | AUTOHALT);
    poke(MASTER, EN | 6u);
    CHECK_EQ(run(c, 10u, &n), EMU_RUN_BUDGET);
    CHECK_EQ(n, 10u);
    CHECK_EQ(peek(MASTER), EN | HALTREQ | 6u);
    CHECK_EQ(peek(POSITION), BUFFER + 80u);

    for (uint32_t stop = 0u; stop < 2u; stop++) {
        c = LOAD(k_loop);
        armv6m_mtb_debugger(c, true);
        poke(POSITION, BUFFER);
        poke(FLOW, (BUFFER + 24u) | AUTOHALT | stop);
        poke(MASTER, EN | 6u);
        CHECK_EQ(run(c, 10u, &n), EMU_RUN_BREAKPOINT);
        CHECK_EQ(n, 3u);
        CHECK_EQ(peek(MASTER), (stop != 0u ? 0u : EN) | HALTREQ | 6u);
        CHECK_EQ(run(c, 10u, &n), EMU_RUN_BREAKPOINT); /* still asked for */
        CHECK_EQ(n, 1u);
        CHECK_EQ(peek(POSITION), BUFFER + (stop != 0u ? 24u : 32u)); /* but not traced */
        poke(POSITION, BUFFER);
        poke(MASTER, EN | 6u);
        CHECK_EQ(run(c, 2u, &n), EMU_RUN_BUDGET);
        CHECK_EQ(n, 2u);
        poke(MASTER, EN | HALTREQ | 6u);
        gdb->debugged((emu_cpu_t *)(void *)c, false); /* who hangs up */
        CHECK_EQ(run(c, 10u, &n), EMU_RUN_BUDGET);
        CHECK_EQ(n, 10u);
        poke(MASTER, HALTREQ | 6u);
        gdb->debugged((emu_cpu_t *)(void *)c, true); /* and who comes when it has been asked for */
        CHECK_EQ(run(c, 10u, &n), EMU_RUN_BREAKPOINT);
        CHECK_EQ(n, 1u);
    }
}

/* What is asked of the core, which is nothing when there is nothing to tell: each of
 * these is a test that it makes, or translated code standing aside. */
static void looks(const armv7m_cpu_t *c, bool traces, bool watches)
{
    CHECK_EQ(c->tu.exceptions, traces);
    CHECK_EQ(c->tu.watch, watches);
    CHECK_EQ(c->tu.aside, watches);
    CHECK_EQ(c->jit_blocked, watches);
}

static void test_aside(void)
{
    static const uint16_t k_loop[] = {0xE7FEu};
    armv7m_cpu_t *const c = LOAD(k_loop);
    uint32_t n = 0u;

    looks(c, false, false);
    armv6m_mtb_debugger(c, true);
    looks(c, false, false);
    on(6u);
    looks(c, true, true);
    poke(MASTER, EN | 6u); /* it is on, and begins nothing */
    (void)run(c, 1u, &n);
    poke(MASTER, EN | 6u);
    (void)run(c, 1u, &n);
    CHECK_EQ(ram32(BUFFER + 4u), CODE | S);
    CHECK_EQ(ram32(BUFFER + 12u), CODE);
    poke(MASTER, HALTREQ | 6u);
    looks(c, false, true);
    armv6m_mtb_debugger(c, false);
    looks(c, false, false);
    on(6u);
    armv7m_reset_state(c);
    looks(c, false, false);
}

/* Begun and ended by the program, in the middle of what it is run for. */
static void test_by_the_guest(void)
{
    static const uint16_t k_code[] = {
        0xE7FFu, 0x6041u, 0xE7FFu, 0xBF00u, /* b 02; str r1, [r0, #4]; b 06; nop */
        0x6042u, 0xE7FFu, 0x6041u, 0xE7FEu, /* str r2, [r0, #4]; b 0C; str; b .  */
    };
    static const packet_t k_want[] = {{CODE + 4u, (CODE + 6u) | S},
                                      {CODE + 14u, (CODE + 14u) | S},
                                      {CODE + 14u, CODE + 14u}};
    armv7m_cpu_t *const c = LOAD(k_code);
    uint32_t n = 0u;

    c->r[0] = MTB;
    c->r[1] = EN | 6u;
    c->r[2] = 6u;
    poke(POSITION, BUFFER);
    CHECK_EQ(run(c, 9u, &n), EMU_RUN_BUDGET);
    CHECK_EQ(n, 9u);
    CHECK_EQ(c->retired, 9u);
    HAS(k_want);
}

#if EMU_HAVE_JIT
#define STOPS 40u
typedef struct {
    uint32_t at, pc, position, r3;
} stop_t;

/* A program that turns the trace on, every eighth turn of its loop, and is stopped by
 * the buffer: where each time. Whoever stops it turns the trace off again. */
static void stopped(const uint16_t *k, uint32_t words, const emu_backend_t *by, stop_t *out)
{
    armv7m_cpu_t *const c = load(k, words);
    const emu_backend_t *const was = armv7m_backend;
    uint32_t ran = 0u;
    uint32_t i = 0u;

    if (by == &armv7m_backend_jit) {
        CHECK(by->init((emu_cpu_t *)(void *)c));
        by->reset((emu_cpu_t *)(void *)c);
    }
    armv7m_backend = by;
    c->r[0] = MTB;
    c->r[1] = EN | 6u;
    armv6m_mtb_debugger(c, true);
    poke(FLOW, (BUFFER + 40u) | AUTOHALT);
    poke(POSITION, BUFFER);
    memset(out, 0, STOPS * sizeof(*out));
    for (uint32_t slices = 0u; i < STOPS && slices < 4000u; slices++) {
        uint32_t n = 0u;
        const emu_run_reason_t why = run(c, 97u, &n);

        ran += n;
        if (why == EMU_RUN_BREAKPOINT) {
            out[i++] = (stop_t){ran, c->r[ARMV7M_PC], peek(POSITION), c->r[3]};
            poke(POSITION, BUFFER);
            poke(MASTER, 6u);
        } else {
            CHECK_EQ(why, EMU_RUN_BUDGET);
        }
    }
    CHECK_EQ(i, STOPS);
    armv7m_backend = was;
}

static void test_translated(void)
{
    /* The loop's head is what every turn's last branch goes to. With CPSID there, which
     * no block has, in front of the store, the interpreter goes on by itself from it. */
    static const uint16_t k_code[] = {
        0x3301u, 0x2507u, 0x401Du, 0xD101u, /* 1: adds r3, #1; movs r5, #7; ands r5, r3; bne 2f */
        0xB672u, 0x6041u, 0xF000u, 0xF801u, /* cpsid i; str r1, [r0, #4]; 2: bl f    */
        0xE7F6u, 0x3401u, 0x4770u,          /* b 1b; f: adds r4, #1; bx lr           */
    };
    uint16_t code[sizeof(k_code) / sizeof(k_code[0])];
    static stop_t s_want[STOPS];
    static stop_t s_got[STOPS];

    memcpy(code, k_code, sizeof(code));
    for (uint32_t k = 0u; k < 2u; k++) {
        emu_jit_stats_t before;
        emu_jit_stats_t after;

        code[4] = k == 0u ? 0xB672u : 0xBF00u;
        stopped(code, sizeof(code) / sizeof(code[0]), &armv7m_backend_interp, s_want);
        emu_jit_get_stats(&before);
        stopped(code, sizeof(code) / sizeof(code[0]), &armv7m_backend_jit, s_got);
        emu_jit_get_stats(&after);
        CHECK(after.block_entries > before.block_entries + STOPS);
        for (uint32_t i = 0u; i < STOPS; i++) {
            CHECK_EQ(s_got[i].at, s_want[i].at);
            CHECK_EQ(s_got[i].pc, s_want[i].pc);
            CHECK_EQ(s_got[i].position, s_want[i].position);
            CHECK_EQ(s_got[i].r3, s_want[i].r3);
            CHECK_EQ(s_want[i].position, BUFFER + 40u);
        }
        CHECK(s_want[STOPS - 1u].r3 >= 8u * STOPS);
    }
}
#endif

/* What a debugger does to the pc, a reset, and the code under a packet. */
static void test_apart(void)
{
    static const uint16_t k_code[] = {0xBF00u, 0xBF00u, 0xBF00u, 0xBF00u, 0xE7FEu};
    static const packet_t k_want[] = {{(CODE + 2u) | A, (CODE + 6u) | S},
                                      {CODE + 8u, CODE + 8u}};
    armv7m_cpu_t *const c = LOAD(k_code);
    uint32_t n = 0u;

    c->r[ARMV7M_PC] = CODE + 4u; /* before there is anything to trace */
    on(6u);
    c->r[ARMV7M_PC] = CODE;
    (void)run(c, 1u, &n);
    c->r[ARMV7M_PC] = CODE + 6u;
    (void)run(c, 2u, &n);
    HAS(k_want);
    poke(MASTER, 6u); /* nor while nothing was */
    (void)run(c, 1u, &n);
    c->r[ARMV7M_PC] = CODE;
    poke(MASTER, EN | 6u);
    (void)run(c, 1u, &n);
    CHECK_EQ(peek(POSITION), BUFFER + 16u);

    /* Code that a packet is written over is no longer what was translated of it. */
    c->r[ARMV7M_PC] = CODE + 8u;
    c->smc_lo = RAM + BUFFER;
    c->smc_span = 0x100u;
    c->smc_wide = true;
    (void)run(c, 1u, &n);
    CHECK_EQ(c->smc_span, 0u); /* armv7m_smc_hit has seen to it */

    poke(FLOW, 8u);
    armv7m_reset_state(c); /* a system's */
    CHECK_EQ(peek(MASTER), 0u);
    c->r[ARMV7M_PC] = CODE + 8u;
    n = ram32(BUFFER + 40u);
    (void)run(c, 20u, NULL);
    CHECK_EQ(ram32(BUFFER + 40u), n);
    CHECK_EQ(peek(POSITION), 0u);
}

/* ------------------------------------------------------------------ */
/* Every instruction, from the packets and the code alone              */
/* ------------------------------------------------------------------ */

#define WORDS 200u /* halfwords of a drawn program */
#define MADE 2000u /* instructions of each         */

static uint32_t g_seed;
static uint32_t draw(uint32_t n)
{
    g_seed = g_seed * 1664525u + 1013904223u;
    return (g_seed >> 8) % n;
}

/* A halfword of it, mostly something that may go elsewhere. */
static uint16_t drawn(void)
{
    static const uint16_t k_plain[] = {
        0xBF00u, 0x3101u, 0x4291u, 0x4048u, /* nop; adds r1, #1; cmp r1, r2; eors r0, r1 */
        0xB510u, 0xBC10u, 0x46C0u, 0x1892u, /* push {r4, lr}; pop {r4}; mov r8, r8; adds */
    };

    switch (draw(12u)) {
    case 0u:
        return (uint16_t)(0xE000u | ((draw(40u) - 20u) & 0x7FFu));
    case 1u:
    case 2u:
    case 3u:
        return (uint16_t)(0xD000u | draw(14u) << 8 | ((draw(24u) - 12u) & 0xFFu));
    case 4u:
        return (uint16_t)(0x4700u | (4u + draw(4u)) << 3 | draw(2u) << 7); /* BX, BLX r4-r7 */
    case 5u:
        return 0xBD00u; /* pop {pc} */
    case 6u:
        return draw(3u) == 0u ? 0xDF00u : 0xBF00u;
    case 7u:
        return draw(6u) == 0u ? 0xDE00u : (uint16_t)(0x4687u | (4u + draw(4u)) << 3);
    default:
        return k_plain[draw(8u)];
    }
}

/* The program, its handlers, and a stack full of its addresses; drawn from `seed`. */
static armv7m_cpu_t *drawn_program(uint32_t seed)
{
    static const uint16_t k_handler[] = {0xB500u, 0x3201u, 0xD100u, 0xBF00u, 0xBD00u};
    /* ldr r3, [pc, #4]; str r3, [sp, #24]; bx lr: to CODE, whatever was wrong */
    static const uint16_t k_hard[] = {0x4B01u, 0x9306u, 0x4770u, 0xBF00u,
                                      (uint16_t)CODE, (uint16_t)(CODE >> 16)};
    uint16_t code[WORDS];
    armv7m_cpu_t *c;

    g_seed = seed;
    for (uint32_t i = 0u; i < WORDS; i++) {
        code[i] = drawn();
    }
    for (uint32_t i = 6u; i + 2u < WORDS; i += 7u + draw(9u)) { /* and BL */
        code[i] = (uint16_t)(0xF000u | (draw(2u) != 0u ? 0x7FFu : 0u));
        code[i + 1u] = (uint16_t)(0xF800u | (code[i] != 0xF000u ? 0x7F0u : 0u) | draw(12u));
    }
    code[WORDS - 1u] = (uint16_t)(0xE000u | ((0u - WORDS - 1u) & 0x7FFu));
    c = LOAD(code);
    memcpy(&g_ram[HANDLER - RAM], k_handler, sizeof(k_handler));
    memcpy(&g_ram[HARD - RAM], k_hard, sizeof(k_hard));
    for (uint32_t i = 0x4000u; i < 0x8000u; i += 4u) {
        put32(RAM + i, (CODE + 2u * draw(WORDS)) | 1u);
    }
    c->r[ARMV7M_SP] = RAM + 0x5000u;
    c->msp = RAM + 0x5000u;
    for (uint32_t i = 4u; i < 8u; i++) {
        c->r[i] = (CODE + 2u * draw(WORDS)) | 1u;
    }
    for (uint32_t i = 0u; i < 32u; i++) {
        c->prio[i] = (uint8_t)(draw(4u) << 6);
    }
    c->enabled[0] = 0xFFFFFFFFu;
    return c;
}

static uint16_t code_at(uint32_t pc)
{
    uint16_t hw = 0u;

    if (pc - RAM < RAM_SIZE) {
        memcpy(&hw, &g_ram[pc - RAM], 2u);
    }
    return hw;
}

/* Where the pc is after each instruction, read from `n` packets on a start at CODE. */
static uint32_t read_back(uint32_t n, uint32_t *after)
{
    uint32_t pc = CODE;
    uint32_t k = 0u;

    for (uint32_t i = 0u; i <= n && k < MADE; i++) {
        const uint32_t from = i < n ? ram32(BUFFER + 8u * i) : 0u;
        const uint32_t to = i < n ? ram32(BUFFER + 8u * i + 4u) & ~1u : 0u;
        const bool atomic = (from & A) != 0u;

        while (k < MADE && pc != (from & ~1u)) {
            const uint32_t next = pc + armv7m_insn_len(code_at(pc));
            const bool svc = (code_at(pc) & 0xFF00u) == 0xDF00u;

            after[k++] = svc ? to : next; /* whose exception is a part of it */
            pc = next;
        }
        if (i < n) {
            if (!atomic && k < MADE) {
                after[k++] = to;
            }
            pc = to;
        }
    }
    return k;
}

static void test_every_instruction(void)
{
    static uint32_t s_after[MADE + 64u];
    static uint32_t s_want[MADE];
    uint32_t irqs = 0u;
    uint32_t packets = 0u;

    for (uint32_t seed = 1u; seed <= 300u; seed++) {
        armv7m_cpu_t *c = drawn_program(seed);
        uint32_t k = 0u;
        uint32_t n = 0u;

        /* One at a time and untraced, an interrupt now and then. */
        for (uint32_t next = draw(90u); k < MADE && c->state == EMU_STATE_RUNNING; k++) {
            if (k == next) {
                armv7m_set_pending(c, 16u + draw(32u), true);
                next += 1u + draw(90u);
            }
            (void)run(c, 1u, &n);
            s_want[k] = c->r[ARMV7M_PC] & ~1u;
        }
        CHECK_EQ(k, MADE);

        /* The same, traced, in whatever lengths come between two of them. */
        c = drawn_program(seed);
        poke(POSITION, BUFFER);
        poke(MASTER, EN | 11u);
        for (uint32_t at = 0u, next = draw(90u); at < MADE;) {
            uint32_t want = next < MADE ? next - at : MADE - at;

            (void)run(c, want, &n);
            CHECK_EQ(n, want);
            at += want;
            if (at == next) {
                armv7m_set_pending(c, 16u + draw(32u), true);
                next += 1u + draw(90u);
                irqs++;
            }
        }
        n = (peek(POSITION) - BUFFER) / 8u;
        CHECK((peek(POSITION) & WRAP) == 0u);
        packets += n;
        CHECK_EQ(read_back(n, s_after), MADE);
        for (uint32_t i = 0u; i < MADE; i++) {
            if (s_after[i] != s_want[i]) {
                printf("  seed %u, instruction %u: %08x for %08x\n", (unsigned)seed,
                       (unsigned)i, (unsigned)s_after[i], (unsigned)s_want[i]);
                CHECK(false);
                break;
            }
        }
        CHECK_EQ(memcmp(s_after, s_want, sizeof(s_want)), 0);
    }
    CHECK(irqs > 5000u); /* it has been asked */
    CHECK(packets > 200000u);
}

void test_armv6m_mtb(void)
{
    armv7m_backend = &armv7m_backend_interp; /* whoever was before may have left the other */
    test_registers();
    test_branches();
    test_exceptions();
    test_wraps();
    test_watermark();
    test_by_the_guest();
    test_aside();
#if EMU_HAVE_JIT
    test_translated();
#endif
    test_apart();
    test_every_instruction();
}

#else

void test_armv6m_mtb(void) {}

#endif
