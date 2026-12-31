/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_os.c - the runner as FreeRTOS tasks. See emu_os.h.
 *
 * Three things live here and nowhere else: the first task, the core
 * tasks, and the barrier between rounds. Nothing in src/emu/ knows there
 * is an operating system; a frontend still runs a whole quantum behind
 * one indirect call, and the kernel is only ever entered between quanta.
 */

#include "emu_os.h"

#include "emu_console.h"
#include "emu_debug.h"

#include "FreeRTOS.h"
#include "task.h"

#include <stdatomic.h>

#if defined(EMU_OS_PORT_POSIX)
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#endif

/* ------------------------------------------------------------------ */
/* Stacks                                                              */
/* ------------------------------------------------------------------ */

/*
 * What the runner and a core need.
 *
 * On a board the first task runs the run loop, the translator and the
 * console -- everything the main stack used to carry, which now serves
 * interrupts only -- and its stack is reserved by the linker script (see
 * below). A core task's is .bss here, and exists only in a build that
 * can run more than one core. Measured on the F746: 1,312 bytes for
 * CoreMark under the JIT, under 900 for a G4MH core.
 *
 * On the host these are pthread stack sizes. The static buffer holds
 * only the port's thread record at its top and the rest is never
 * touched, so it costs address space and nothing else.
 *
 * emu_os_report prints how much each used.
 */
#ifndef EMU_OS_MAIN_STACK_BYTES
#define EMU_OS_MAIN_STACK_BYTES (8u * 1024u * 1024u) /* the host's */
#endif

#ifndef EMU_OS_CORE_STACK_BYTES
#if defined(EMU_OS_PORT_POSIX)
#define EMU_OS_CORE_STACK_BYTES (1u * 1024u * 1024u)
#else
#define EMU_OS_CORE_STACK_BYTES (4u * 1024u)
#endif
#endif

/*
 * The IP stack's task: lwIP's input path into a callback -- telnet, TFTP
 * writing flash, the gdb stub building a reply in two 1 KiB buffers.
 */
#ifndef EMU_OS_NET_STACK_BYTES
#if defined(EMU_OS_PORT_POSIX)
#define EMU_OS_NET_STACK_BYTES (1u * 1024u * 1024u)
#else
#define EMU_OS_NET_STACK_BYTES (4u * 1024u)
#endif
#endif

#define MAIN_WORDS (EMU_OS_MAIN_STACK_BYTES / sizeof(StackType_t))
#define CORE_WORDS (EMU_OS_CORE_STACK_BYTES / sizeof(StackType_t))
#define NET_WORDS (EMU_OS_NET_STACK_BYTES / sizeof(StackType_t))

/* Notification slots: 0 is the rounds', 1 the network task's. */
#define EMU_OS_NOTIFY_NET 1u

/* Equal priorities, so the order a round's tasks become ready in is the
 * order they run in -- see emu_os_system_step. */
#define EMU_OS_PRIORITY (tskIDLE_PRIORITY + 1u)

static StaticTask_t g_main_tcb;
static TaskHandle_t g_main;

#if defined(EMU_OS_PORT_POSIX)
static StackType_t g_main_stack[MAIN_WORDS];
#define MAIN_STACK g_main_stack
#define MAIN_STACK_WORDS ((uint32_t)MAIN_WORDS)
#else
/*
 * A board's linker script reserves it at the top of RAM, beside the
 * interrupt stack, so that nothing in .bss moves for it -- see
 * stm32f746zgtx.ld for what moving it cost.
 */
extern StackType_t __task_stack_start[];
extern StackType_t __task_stack_end[];
#define MAIN_STACK __task_stack_start
#define MAIN_STACK_WORDS ((uint32_t)(__task_stack_end - __task_stack_start))
#endif

static emu_os_body_fn g_body;
static int g_argc;
static char **g_argv;

/* ------------------------------------------------------------------ */
/* The core tasks                                                      */
/* ------------------------------------------------------------------ */

#if configNUMBER_OF_CORES > 1
/*
 * One side of a round's barrier: a count of the rounds that have got there,
 * and whether the other side sleeps on it.
 */
typedef struct {
    atomic_uint rounds;
    atomic_bool asleep;
} gate_t;
#endif

typedef struct {
    TaskHandle_t handle;
    StaticTask_t tcb;
    uint32_t did;
    bool live;
    unsigned pos; /* where in the round this core actually ran */
#if configNUMBER_OF_CORES > 1
    gate_t begun; /* the coordinator opens it */
    gate_t ended; /* and the core this one */
#endif
} core_task_t;

/*
 * How many cores this build can run, from cmake/freertos.cmake: one
 * unless a frontend with several is compiled in (G4MH at G4MH_PE_COUNT).
 * Not EMU_MAX_CORES, which is 4 everywhere -- a stack per possible core
 * would be 12 KiB of a board's RAM taken from every single-core guest.
 */
#ifndef EMU_OS_MAX_CORES
#define EMU_OS_MAX_CORES EMU_MAX_CORES
#endif

/* Core 0 runs on whichever task calls the round; these are 1..N-1. */
static core_task_t g_core[EMU_OS_MAX_CORES];
#if EMU_OS_MAX_CORES > 1
static StackType_t g_core_stack[EMU_OS_MAX_CORES - 1u][CORE_WORDS];
#endif

/*
 * The round in progress. Written by the coordinator before it releases
 * the cores and read by them after; the task notification that releases
 * each one, or under SMP its gate, is the ordering between the two.
 */
static emu_system_t *g_round_sys;
static uint32_t g_round_quantum;
static TaskHandle_t g_coordinator;

/*
 * Rounds that went through the core tasks, as against inline. Printed by
 * emu_os_report, because a multicore result identical to the
 * single-threaded one is exactly what a round that never used the tasks
 * would also produce.
 */
static uint64_t g_task_rounds;
static unsigned g_task_cores;

/* Position in the round of the next core to run -- see the check in
 * emu_os_system_step. Single-core kernels only: under SMP the round has
 * no order, and this would be a race. */
#if configNUMBER_OF_CORES == 1
static unsigned g_round_pos;
#endif

/* --serial: every round inline, in core order. */
static bool g_serial;

void emu_os_set_serial(bool serial)
{
    g_serial = serial;
}

bool emu_os_parallel(unsigned ncores)
{
    return configNUMBER_OF_CORES > 1 && ncores > 1u &&
           ncores <= EMU_OS_MAX_CORES && !g_serial;
}

#if configNUMBER_OF_CORES > 1
/*
 * How often a side looks before it sleeps. A task put to sleep and woken
 * again is two switches: 4,300 cycles a round on the RP2350, where a round is
 * some 30,000 (docs/rp2350/README.md), and nothing else wants the core. On a
 * host it may be another process that does, and it is none.
 */
#ifndef portROUND_SPINS
#define portROUND_SPINS 0u
#endif

/* Until `rounds` have got to it. What was written before is seen after. */
static void gate_wait(gate_t *g, unsigned rounds)
{
    for (unsigned i = 0u; i < portROUND_SPINS; i++) {
        if (atomic_load(&g->rounds) == rounds) {
            return;
        }
    }
    for (;;) {
        /* Said before the last look, as the other side opens it before it
         * asks: one of the two sees the other. */
        atomic_store(&g->asleep, true);
        if (atomic_load(&g->rounds) == rounds) {
            atomic_store(&g->asleep, false);
            return;
        }
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
}

static void gate_open(gate_t *g, TaskHandle_t other)
{
    (void)atomic_fetch_add(&g->rounds, 1u);
    if (atomic_exchange(&g->asleep, false)) {
        (void)xTaskNotifyGive(other);
    }
}
#endif

static void core_task(void *arg)
{
    const unsigned k = (unsigned)(uintptr_t)arg;
    core_task_t *const t = &g_core[k];

#if configNUMBER_OF_CORES > 1
    for (unsigned round = 1u;; round++) {
        gate_wait(&t->begun, round);
        t->did =
            emu_core_slice(&g_round_sys->core[k], g_round_quantum, &t->live);
        gate_open(&t->ended, g_coordinator);
    }
#else
    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        t->pos = g_round_pos++;
        t->did =
            emu_core_slice(&g_round_sys->core[k], g_round_quantum, &t->live);
        (void)xTaskNotifyGive(g_coordinator);
    }
#endif
}

/* A task on core k and on no other, where the port wants it so. */
static TaskHandle_t create_on(unsigned k, TaskFunction_t code, const char *name,
                              uint32_t words, void *arg, StackType_t *stack,
                              StaticTask_t *tcb)
{
#if configNUMBER_OF_CORES > 1 && configUSE_CORE_AFFINITY
    return xTaskCreateStaticAffinitySet(code, name, words, arg, EMU_OS_PRIORITY,
                                        stack, tcb, (UBaseType_t)1u << k);
#else
    (void)k;
    return xTaskCreateStatic(code, name, words, arg, EMU_OS_PRIORITY, stack, tcb);
#endif
}

static void ensure_core_tasks(unsigned ncores)
{
#if EMU_OS_MAX_CORES > 1
    static const char *const k_name[] = {"core0", "core1", "core2", "core3",
                                         "core4", "core5", "core6", "core7"};

    for (unsigned k = 1u; k < ncores; k++) {
        if (g_core[k].handle != NULL) {
            continue;
        }
        g_core[k].handle =
            create_on(k, core_task, k_name[k & 7u], CORE_WORDS,
                      (void *)(uintptr_t)k, g_core_stack[k - 1u], &g_core[k].tcb);
    }
#else
    (void)ncores;
    (void)core_task;
#endif
}

uint32_t emu_os_system_step(emu_system_t *sys, uint32_t quantum, bool *all_idle)
{
    const unsigned n = sys->ncores;

    /*
     * One core: the round-robin itself, inline. Every single-core guest
     * -- which is every guest but G4MH's multicore builds -- pays the
     * scheduler nothing. And a system with more cores than this build
     * has tasks for runs the same way rather than not at all -- and so
     * does every round under --serial.
     */
    if (n <= 1u || n > EMU_OS_MAX_CORES || g_serial) {
        return emu_system_step(sys, quantum, all_idle);
    }

    /*
     * Only the cores that would run. A core held at reset or parked for
     * good returns from its slice at once, and waking its task to be
     * told so cost a PowerPC guest that never starts core 1 half a
     * percent of everything, in task switches -- once a round for a core
     * that did nothing. A core released during this round runs in the
     * next.
     */
    unsigned run[EMU_OS_MAX_CORES];
    unsigned nrun = 0u;

    for (unsigned k = 1u; k < n; k++) {
        if (emu_core_runnable(&sys->core[k])) {
            run[nrun++] = k;
        }
    }
    if (nrun == 0u) {
        bool live0 = false;
        const uint32_t did = emu_core_slice(&sys->core[0], quantum, &live0);

        if (all_idle != NULL) {
            *all_idle = !live0;
        }
        return did;
    }

    ensure_core_tasks(n);
    g_task_rounds++;
    g_task_cores = n;
    g_round_sys = sys;
    g_round_quantum = quantum;
    g_coordinator = xTaskGetCurrentTaskHandle();

    /*
     * Release the others, then run core 0 here. Under the cooperative
     * scheduler the released tasks are ready but not running: this task
     * keeps the CPU until it blocks below, and they then run in the
     * order they were released. So a round is core 0, 1, 2 ... -- the
     * order emu_system_step runs them in, which is what makes the two
     * interchangeable and every multicore result reproducible.
     *
     * Under SMP each core's task has a FreeRTOS core of its own, waiting
     * for its gate, and the round's quanta run in parallel. The gates are
     * the ordering between this task's writes above and the cores' reads,
     * and the wait below is still the barrier.
     */
#if configNUMBER_OF_CORES == 1
    g_round_pos = 0u;
    for (unsigned i = 0u; i < nrun; i++) {
        (void)xTaskNotifyGive(g_core[run[i]].handle);
    }
#else
    for (unsigned i = 0u; i < nrun; i++) {
        gate_open(&g_core[run[i]].begun, g_core[run[i]].handle);
    }
#endif

    bool live = false;
#if configNUMBER_OF_CORES == 1
    const unsigned pos0 = g_round_pos++;
#endif
    uint32_t total = emu_core_slice(&sys->core[0], quantum, &live);
    bool idle = !live;

#if configNUMBER_OF_CORES > 1
    for (unsigned i = 0u; i < nrun; i++) {
        core_task_t *const t = &g_core[run[i]];

        gate_wait(&t->ended, atomic_load(&t->begun.rounds));
    }
#else
    for (unsigned done = 0u; done < nrun;) {
        done += (unsigned)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }

    /*
     * **The order is checked, not assumed**, every round. Nothing a
     * guest prints can hold it: a multicore test is written to give the
     * same answer at any interleaving, and running core 0 *last* instead
     * of first is a rotation of the round that produced byte-identical
     * output and an identical instruction trace for barrier3 at quanta
     * 1, 4 and 64. A scheduler change -- a priority, preemption, a port
     * that orders its ready list differently -- would be equally
     * invisible, and the reproducibility the multicore design rests on
     * would be gone. An SMP kernel runs the round in parallel and has no
     * order to check.
     */
    configASSERT(pos0 == 0u);
    for (unsigned i = 0u; i < nrun; i++) {
        configASSERT(g_core[run[i]].pos == i + 1u);
    }
#endif
    for (unsigned i = 0u; i < nrun; i++) {
        total += g_core[run[i]].did;
        idle = idle && !g_core[run[i]].live;
    }
    if (all_idle != NULL) {
        *all_idle = idle;
    }
    return total;
}

/* ------------------------------------------------------------------ */
/* The IP stack's task                                                 */
/* ------------------------------------------------------------------ */

#if EMU_NET
static StaticTask_t g_net_tcb;
static StackType_t g_net_stack[NET_WORDS];
static TaskHandle_t g_net;
static TaskHandle_t g_net_caller;
static void (*g_net_fn)(void *);
static void *g_net_arg;
static uint64_t g_net_calls;
/*
 * What the hand-offs cost, apart from the jobs: board_cycles() from the
 * caller's release to the job starting, plus from the job's end to the
 * caller running again. The jobs' own time is the stack's, and would be
 * spent the same on the caller's task.
 */
static uint32_t g_net_t0, g_net_t1, g_net_t2;
static uint64_t g_net_switch;
/* Both at the start of the run, so the report is the run's alone. */
static uint64_t g_net_calls0, g_net_switch0;

/*
 * One job at a time, handed over and handed back by notification -- the
 * same pair the round uses, in a slot of their own. The notification is
 * what orders the caller's writes of the job before the task's reads,
 * on a single core and, by the kernel's guarantees, under SMP.
 */
static void net_task(void *arg)
{
    (void)arg;
    for (;;) {
        (void)ulTaskNotifyTakeIndexed(EMU_OS_NOTIFY_NET, pdTRUE, portMAX_DELAY);
        g_net_t1 = board_cycles();
        g_net_fn(g_net_arg);
        g_net_t2 = board_cycles();
        (void)xTaskNotifyGiveIndexed(g_net_caller, EMU_OS_NOTIFY_NET);
    }
}

void emu_os_net_call(void (*fn)(void *), void *arg)
{
    if (g_net != NULL && xTaskGetCurrentTaskHandle() == g_net) {
        fn(arg); /* a job asking for another: it is already here */
        return;
    }
    if (g_net == NULL) {
        g_net = create_on(0u, net_task, "net", NET_WORDS, NULL, g_net_stack,
                          &g_net_tcb);
    }
    g_net_fn = fn;
    g_net_arg = arg;
    g_net_caller = xTaskGetCurrentTaskHandle();
    g_net_calls++;
    g_net_t0 = board_cycles();
    (void)xTaskNotifyGiveIndexed(g_net, EMU_OS_NOTIFY_NET);
    (void)ulTaskNotifyTakeIndexed(EMU_OS_NOTIFY_NET, pdTRUE, portMAX_DELAY);
    g_net_switch +=
        (uint32_t)(g_net_t1 - g_net_t0) + (uint32_t)(board_cycles() - g_net_t2);
}
#endif /* EMU_NET */

/* ------------------------------------------------------------------ */
/* The first task                                                      */
/* ------------------------------------------------------------------ */

static void main_task(void *arg)
{
    (void)arg;

#if defined(EMU_OS_PORT_POSIX)
    /*
     * The POSIX port's tick is SIGALRM, delivered to whichever task's
     * thread is running, and its handler is installed without
     * SA_RESTART: a read() or write() it lands in fails with EINTR. This
     * runner does file and terminal I/O from the task -- a disk image, a
     * pty, stdout -- and stdio does not retry. Adding the flag to the
     * port's own disposition keeps its handler and makes the interrupted
     * calls restart; what still returns early (poll, nanosleep) is
     * already used here only in loops that tolerate it.
     */
    struct sigaction sa;

    if (sigaction(SIGALRM, NULL, &sa) == 0) {
        sa.sa_flags |= SA_RESTART;
        (void)sigaction(SIGALRM, &sa, NULL);
    }
#endif

    int status = g_body(g_argc, g_argv);

#if defined(EMU_OS_PORT_POSIX)
    /*
     * The scheduler owns the main thread, so main() cannot return the
     * status. exit() from here flushes stdio and ends every thread; the
     * port has no state worth tearing down.
     */
    (void)fflush(stdout);
    (void)fflush(stderr);
    exit(status);
#else
    /*
     * A board has nowhere to return to. main() used to return into the
     * reset handler's `bx lr` and hard-fault; this parks the same way a
     * fatal error does, serving the link if there is one.
     */
    for (;;) {
        emu_board_fatal(&status);
    }
#endif
}

int emu_os_start(emu_os_body_fn body, int argc, char **argv)
{
    g_body = body;
    g_argc = argc;
    g_argv = argv;

    g_main = create_on(0u, main_task, "main", MAIN_STACK_WORDS, NULL, MAIN_STACK,
                       &g_main_tcb);
    vTaskStartScheduler();

    /* Only reached if the scheduler could not start -- no idle task. */
    return 1;
}

/* ------------------------------------------------------------------ */
/* Reporting                                                           */
/* ------------------------------------------------------------------ */

static unsigned used_bytes(TaskHandle_t t, uint32_t size)
{
    const uint32_t free_bytes = (uint32_t)uxTaskGetStackHighWaterMark(t) *
                                (uint32_t)sizeof(StackType_t);

    return (unsigned)((free_bytes < size) ? size - free_bytes : 0u);
}

void emu_os_run_begin(void)
{
#if EMU_NET
    g_net_calls0 = g_net_calls;
    g_net_switch0 = g_net_switch;
#endif
}

void emu_os_report(void)
{
#if EMU_NET
    /*
     * The hand-offs during the run: the stack's whole schedule, and the
     * two switches each costs are what having a task of its own costs
     * the guest. Not since boot -- a park between runs serves the link
     * and an upload, and would bury the run's figure.
     */
    const uint64_t calls = g_net_calls - g_net_calls0;

    if (g_net != NULL) {
        char n[21];
        char c[21];

        emu_console_printf(
            "  os       net on its own task: %s hand-offs, %s cycles in "
            "switches\n",
            emu_u64_str(n, (unsigned long long)calls),
            emu_u64_str(c, (unsigned long long)(g_net_switch - g_net_switch0)));
    }
#endif
    if (g_task_rounds != 0u) {
        char n[21];

        /* The quantum too: its default depends on the run (emu_main). */
        emu_console_printf("  os       %u cores as tasks, %s rounds of %u\n",
                           g_task_cores,
                           emu_u64_str(n, (unsigned long long)g_task_rounds),
                           (unsigned)g_round_quantum);
    }
#if !defined(EMU_OS_PORT_POSIX)
    /*
     * Boards only: on the host the "stack" is the port's thread record
     * and the real one is a pthread's, which the kernel cannot measure.
     */
    const uint32_t main_bytes =
        MAIN_STACK_WORDS * (uint32_t)sizeof(StackType_t);

    emu_console_printf("  os       stack main %u of %u bytes",
                       used_bytes(g_main, main_bytes), (unsigned)main_bytes);
    for (unsigned k = 1u; k < EMU_OS_MAX_CORES; k++) {
        if (g_core[k].handle != NULL) {
            emu_console_printf(
                ", core%u %u of %u", k,
                used_bytes(g_core[k].handle, EMU_OS_CORE_STACK_BYTES),
                (unsigned)EMU_OS_CORE_STACK_BYTES);
        }
    }
#if EMU_NET
    if (g_net != NULL) {
        emu_console_printf(", net %u of %u",
                           used_bytes(g_net, EMU_OS_NET_STACK_BYTES),
                           (unsigned)EMU_OS_NET_STACK_BYTES);
    }
#endif
    emu_console_puts("\n");
#else
    (void)used_bytes;
#endif
}

/* ------------------------------------------------------------------ */
/* The kernel's callbacks                                              */
/* ------------------------------------------------------------------ */

/*
 * The idle task, which runs only when every task is blocked -- never, in
 * a round, since one of them is always running a core. Its stack is the
 * port's minimum.
 */
void vApplicationGetIdleTaskMemory(StaticTask_t **tcb, StackType_t **stack,
                                   configSTACK_DEPTH_TYPE *words)
{
    static StaticTask_t idle_tcb;
    static StackType_t idle_stack[configMINIMAL_STACK_SIZE];

    *tcb = &idle_tcb;
    *stack = idle_stack;
    *words = configMINIMAL_STACK_SIZE;
}

#if configNUMBER_OF_CORES > 1
/*
 * SMP: an idle task per FreeRTOS core. They run whenever a core has no
 * emulated core to run -- between rounds, and on cores past the guest's
 * -- and sleep in the hooks rather than spin, so an idle host core costs
 * the machine nothing (the port's vPortIdleWait).
 */
void vApplicationGetPassiveIdleTaskMemory(StaticTask_t **tcb,
                                          StackType_t **stack,
                                          configSTACK_DEPTH_TYPE *words,
                                          BaseType_t index)
{
    static StaticTask_t idle_tcb[configNUMBER_OF_CORES - 1];
    static StackType_t idle_stack[configNUMBER_OF_CORES - 1]
                                 [configMINIMAL_STACK_SIZE];

    *tcb = &idle_tcb[index];
    *stack = idle_stack[index];
    *words = configMINIMAL_STACK_SIZE;
}

void vApplicationIdleHook(void)
{
    vPortIdleWait();
}

void vApplicationPassiveIdleHook(void)
{
    vPortIdleWait();
}
#endif

void vApplicationStackOverflowHook(TaskHandle_t task, char *name)
{
    (void)task;
    emu_console_printf("\nfatal: FreeRTOS task '%s' overflowed its stack\n",
                       name);
    for (;;) {
        int status = 1;

        emu_board_fatal(&status);
#if defined(EMU_OS_PORT_POSIX)
        exit(status);
#endif
    }
}

void emu_os_assert_failed(const char *file, int line)
{
    emu_console_printf("\nfatal: FreeRTOS assertion at %s:%d\n", file, line);
    for (;;) {
        int status = 1;

        emu_board_fatal(&status);
#if defined(EMU_OS_PORT_POSIX)
        exit(status);
#endif
    }
}
