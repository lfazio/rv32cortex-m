/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_cpu.h - The ISA frontend contract.
 *
 * Everything a platform needs from a guest core, and nothing about which
 * guest core it is. A frontend supplies one emu_cpu_ops_t; the host runner
 * and the firmware drive it through this table and never name rv_hart_t,
 * g4mh_cpu_t or any other frontend's state.
 *
 * What is deliberately *not* here
 * ------------------------------
 *
 * There is no per-instruction entry point. `run` executes a whole budget
 * (EMU_DEFAULT_BUDGET instructions by default) behind one indirect call,
 * and every other hook is either setup or fires on a trap. That is the rule
 * this interface lives by: an indirect call anywhere on the fetch or
 * execute path would cost more than the entire abstraction saves. The
 * measurements in CLAUDE.md are about exactly that -- 9.3% on CoreMark for
 * one extra *direct* branch on the fetch path. Adding a member here is
 * cheap; adding one that a frontend has to consult per instruction is not.
 *
 * There is also no register-file layout. rv_hart_t keeps x[] and pc at
 * offset 0 because Thumb-2 encodes small displacements off a base register
 * in 16 bits, and a shared header prefix would push them out of range. So
 * emu_cpu_t is opaque, the frontend casts it back, and state is reached
 * through reg_read/reg_write when a platform genuinely needs it.
 *
 * Adding a frontend
 * -----------------
 *
 *   1. include/<isa>/          public headers, <isa>_ prefixed
 *   2. src/frontend/<isa>/     state, decoder, interpreter, devices
 *   3. one emu_cpu_ops_t, registered in src/emu/emu_cpu.c
 *   4. option(EMU_GUEST_ARCH_<ISA>) in the top-level CMakeLists
 *
 * The ISA-agnostic runtime it gets for free: the bus and its region table,
 * passthrough onto real peripherals, the NS16550 console, the ELF loader,
 * platform cache maintenance, and every platform. A JIT is one more
 * file -- a translator to the shared IR -- and both host emitters come
 * with it; see docs/jit/README.md.
 */
#ifndef EMU_CPU_H
#define EMU_CPU_H

#include "emu_types.h"
#include "emu_bus.h"
#include "emu_cache.h"
#include "emu_memmap.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * A guest core. Opaque: the frontend defines the real type and casts.
 * Never dereferenced outside the frontend that owns it.
 */
typedef struct emu_cpu emu_cpu_t;

/*
 * ELF e_machine numbers, so a frontend can name the images it accepts and
 * the host runner can pick a frontend from the file it was handed. Here
 * rather than in emu_elf.h because the loader is host-only and a frontend
 * declares this whether or not it was built into one.
 */
/*
 * RH850 objects carry one of two machine numbers, and which one depends on
 * the toolchain rather than on the part.
 *
 * Renesas CC-RH emits EM_V800 (36), the original NEC V800 number, which is
 * what the RH850 ABI document specifies. GNU's v850 target emits EM_V850
 * (87). readelf prints both as "Renesas V850 (using RH850 ABI)". A
 * frontend that accepts only one rejects half the world's binaries with a
 * message about the wrong architecture, which is how this was found:
 * ccrh's own linker output would not load.
 */
#define EMU_EM_V800 36u /* Renesas CC-RH */
#define EMU_EM_V850 87u /* GNU v850      */
#define EMU_EM_RISCV 243u

/* ------------------------------------------------------------------ */
/* Callbacks the platform installs                                     */
/* ------------------------------------------------------------------ */

/* emu_print_fn is in emu_types.h -- backends report through one too. */

/*
 * A guest system call, in ABI-neutral form.
 *
 * RISC-V puts the number in a7 and the arguments in a0-a3; RH850 encodes a
 * vector in the TRAP instruction. The frontend unpacks whichever it has
 * into this, so a platform's syscall handler -- the newlib write/exit pair
 * the test harnesses need -- is written once and works for any frontend.
 */
typedef struct emu_syscall {
    uint32_t nr;
    uint32_t arg[4];
    uint32_t ret; /* handler's return value, written back by the frontend */
} emu_syscall_t;

/*
 * Return true to consume the call: execution resumes after the
 * instruction and `ret` goes to the ABI's return register. Return false to
 * take the architectural trap, which is what software with its own handler
 * expects.
 */
typedef bool (*emu_syscall_fn)(emu_cpu_t *cpu, emu_syscall_t *sc, void *user);

/*
 * Per-instruction trace. Only called when the frontend is built with
 * EMU_ENABLE_TRACE, which is off by default because it is slow.
 *
 * `insn` is the whole encoding, first halfword in the low bits, and
 * `len` is how many bytes of it are meaningful. Both are needed: RH850
 * runs from 2 to 8 bytes and nothing about the value says where it
 * stops -- a 32-bit form whose second halfword is zero is
 * indistinguishable from a 16-bit one otherwise.
 *
 * **64 bits is enough for every ISA in this tree and is not a general
 * answer.** RH850's widest encoding is 8 bytes, PowerPC VLE's is 4 and
 * RV32's is 4. A frontend needing more would have to pass a pointer,
 * and that is the point at which this becomes the fetch callback it is
 * deliberately not -- see the note on `disasm` below.
 */
typedef void (*emu_trace_fn)(emu_cpu_t *cpu, uint32_t pc, uint64_t insn,
                             unsigned len, void *user);

/*
 * The guest enabled an interrupt source, so the host may need to unmask
 * the line behind it (on the STM32, an NVIC IRQ). `source` is the host
 * interrupt number: the guest names a peripheral's interrupt by the number
 * the host's own vector table uses, so no translation table exists on
 * either side.
 */
typedef void (*emu_unmask_fn)(void *ctx, uint32_t source);

/*
 * Bytes that left by the guest's trace pin, in their order. Called with none,
 * `bytes` NULL, at the end of a run in which some did: what has been given may
 * be handed on then. The guest does not run while this does, so whoever reads
 * slowly loses nothing.
 */
typedef void (*emu_swo_fn)(void *ctx, const uint8_t *bytes, uint32_t n);

/* ------------------------------------------------------------------ */
/* Status                                                              */
/* ------------------------------------------------------------------ */

/*
 * Filled by `status`. One call rather than an accessor per field: the
 * monitor and the exit summary want all of it at once, and a frontend can
 * gather it more cheaply than five indirect calls can.
 */
typedef struct emu_cpu_status {
    /*
     * Which backend is executing. A frontend may ship several -- rv32 has
     * an interpreter and a JIT -- and which one came up is the first thing
     * a performance number has to be read against.
     */
    const char *backend;
    uint32_t pc;
    uint64_t retired; /* instructions retired since reset */
    uint32_t traps; /* 0 unless built with EMU_ENABLE_STATS */
    emu_state_t state;
    /*
     * False when the core is parked and nothing could ever wake it -- no
     * interrupt source enabled. The host runner uses it to stop rather
     * than spin forever on a guest that fell off the end of main().
     */
    bool wakeable;
    /*
     * Set when the core stopped because it could not execute the
     * instruction at `fault_pc`, whose encoding is `fault_insn`.
     *
     * **Generic because the need is.** Every frontend in this tree has
     * had the same defect at least once -- an encoding it did not
     * implement advancing the pc, or vectoring to a handler a bare guest
     * never installed -- and in each case the cost was a guest that kept
     * producing plausible output. A frontend can halt honestly instead,
     * but only if something prints the reason: without these fields the
     * ARMv7-M frontend stopped mid-line and the run looked successful.
     *
     * A frontend that vectors its faults to the guest leaves them clear.
     */
    bool faulted;
    uint32_t fault_pc;
    uint32_t fault_insn;
    /*
     * What stopped it, when `faulted` and it was not an instruction:
     * ARMv7-M's lockup, a fault at a priority that cannot take one.
     * `fault_insn` means nothing then. The lockup was reported as "an
     * instruction it could not execute", at the lockup's pc with the
     * encoding of an earlier fault the guest had handled.
     */
    const char *fault_why;
    /*
     * Set when the core stopped because the guest asked for a system
     * reset, naming what asked: SYSRESETREQ, a watchdog. A reset ends the
     * run -- and a run that ended on one has to say so, or a watchdog that
     * fired reads like a guest that finished.
     */
    const char *reset_by;
    /*
     * ...unless this is set beside it: then the guest starts again, as on
     * the part, with its memory as it left it (emu_session_restart); every
     * core of the system reads as halted until then. The frontend's `reset`
     * is called with `reset_by` still standing, which is how it knows a
     * reset from a power-on.
     */
    bool restarts;
} emu_cpu_status_t;

/* ------------------------------------------------------------------ */
/* The contract                                                        */
/* ------------------------------------------------------------------ */

/*
 * What the platform tells a guest at boot.
 *
 * `dtb` is 0 when no device tree was supplied, which is the case for
 * every bare-metal guest in this tree -- the frontend then falls back to
 * whatever its architecture's convention says, rather than passing a
 * null pointer a kernel would dereference.
 */
typedef struct emu_boot_info {
    uint32_t ram_base;
    uint32_t ram_size;
    uint32_t dtb;

    /*
     * Whether the guest's operating system runs below the highest
     * privilege level -- Linux under OpenSBI, rather than a bare-metal
     * image.
     *
     * It is here because it is a property of the *machine* rather than
     * of the image: what it decides is where an interrupt controller
     * delivers. A frontend with two privilege levels routes external
     * interrupts to the supervisor one when this is set, and to the
     * machine one when it is not.
     *
     * **Getting it wrong is silent.** Every register still reads
     * correctly and the device still says it is pending; the interrupt
     * simply arrives at a privilege the guest is not running at, so the
     * driver waits for ever on a queue that completed. A frontend with
     * only one privilege level ignores it.
     */
    bool supervisor;

    /*
     * The image as the runner was given it -- the file, ELF headers and
     * all -- or NULL where there is none to show.
     *
     * For a frontend that has to read something the loader does not
     * interpret. The loader places segments and reports an entry point,
     * and that is the whole of what an ELF means to it; but a PowerPC
     * ELF also says, per segment, whether its code is VLE or classic
     * Book E, which are two decodings of the same bytes and which only
     * that frontend can do anything about.
     *
     * Read-only, and only valid during the call.
     */
    const void *image;
    uint32_t image_size;
} emu_boot_info_t;

struct emu_machine_io;

typedef struct emu_cpu_ops {
    /* Selector for --frontend and for EMU_FRONTEND in the build. */
    const char *name;
    /* Human-readable, for the banner: "RISC-V RV32IMAFC_Zicsr". */
    const char *desc;
    /* ELF e_machine this frontend accepts. 0 accepts anything. */
    uint16_t elf_machine;
    /* A second e_machine this frontend also answers to, or zero. */
    uint16_t elf_machine_alt;

    /*
     * Cores this frontend models. A platform asks rather than assumes,
     * because the answer is a build-time property of the frontend -- the
     * G4MH one is 3 on a host and 1 on the firmware, where 64 KiB of local
     * RAM per core does not fit.
     */
    unsigned ncores;

    /*
     * And how many a run may ask for (`--cores`), where every core starts
     * at reset: a guest written for one would have all of them run its
     * start-up on one stack, so `ncores` is one and more is asked for.
     * Zero is ncores: cores that the guest releases itself are always there.
     */
    unsigned max_cores;

    /* --- lifecycle ------------------------------------------------- */

    /*
     * The frontend's core state. Statically allocated by the frontend, so
     * neither platform needs an allocator and the firmware's footprint is
     * known at link time. Returns NULL for an index the frontend does not
     * implement; today every frontend is single-core and answers only 0.
     */
    emu_cpu_t *(*instance)(unsigned index);

    void (*init)(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid);
    void (*reset)(emu_cpu_t *cpu, uint32_t reset_pc);

    /*
     * Hand the guest what only the platform knows: a stack pointer at the
     * top of guest RAM, its core id, how much RAM it actually has, and
     * where the device tree is if there is one -- in whichever registers
     * the architecture's boot convention uses. Guests that set up their
     * own stack from a link script and ignore this still work, which is
     * why it is separate from reset.
     *
     * A struct rather than a parameter list because the next thing a
     * booting kernel wants is an initrd, and the one after that a command
     * line; each would otherwise churn a signature that three frontends
     * implement.
     */
    void (*boot)(emu_cpu_t *cpu, const emu_boot_info_t *info);

    /* --- execution ------------------------------------------------- */

    /*
     * Execute at most `budget` instructions through whichever backend the
     * frontend selected. The one hot entry point in this table, and the
     * reason everything else in it can afford to be indirect.
     */
    emu_run_reason_t (*run)(emu_cpu_t *cpu, uint32_t budget, uint32_t *retired);

    /* Guest memory changed underneath any translated code. */
    void (*invalidate)(emu_cpu_t *cpu, uint32_t addr, uint32_t len);

    /* Execute exactly one instruction. For tests and the debug monitor. */
    emu_run_reason_t (*step)(emu_cpu_t *cpu);

    /* --- the architecture's own platform devices -------------------- */

    /*
     * The architecture's own devices, split by what they belong to.
     *
     * `add_shared_devices` maps the ones every core sees the same way -- a
     * RISC-V APLIC, an RH850 INTC2 -- and is called once per bus, because
     * with more than one core there is more than one bus.
     *
     * `add_core_devices` maps the ones that are *per core* and, crucially,
     * may be visible at a core-relative address: a RISC-V CLINT, an RH850
     * INTC1 with its SELF alias. That alias is why each core needs its own
     * bus rather than all of them sharing one -- the same guest address
     * has to resolve to different memory depending on who is executing,
     * and doing that with one bus would mean either an indirection on
     * every access or mutable global state that could not survive
     * threading. See docs/host/g4mh/multicore.md.
     *
     * Either may be NULL. False if the map is full.
     */
    bool (*add_shared_devices)(emu_bus_t *bus);
    bool (*add_core_devices)(emu_cpu_t *cpu, emu_bus_t *bus, unsigned index);

    /*
     * Where the guest image is, for a frontend that has to map it itself.
     *
     * The runner maps every image read-only at EMU_GUEST_ROM_BASE, which
     * is all a portable guest needs and all RV32 uses -- so RV32 leaves
     * this NULL. G4MH cannot: RH850 code flash is architecturally at
     * zero, an address the shared map knows nothing about, and the
     * frontend serves it out of the host's own flash rather than backing
     * 3 MiB with .bss it has no room for.
     *
     * Called before add_shared_devices on every build of the address
     * space, so an uploaded image reaches the frontend the same way the
     * linked-in one did. This used to be a platform hook with an
     * `#if EMU_GUEST_ARCH_G4MH` in it -- a frontend's knowledge sitting
     * in a board's file, which is the shape this contract exists to
     * prevent.
     */
    void (*set_image)(const void *base, uint32_t size);

    /*
     * Where this frontend's guests expect their image, their RAM and any
     * RAM a core has at a fixed address, or NULL for the shared map of
     * emu_memmap.h. ARMv7-M's is the M7's: the image at the F746's flash,
     * a 16 KiB ITCM at zero, RAM from the DTCM's 0x2000_0000 on -- what a
     * program for the part is linked for. The platform builds the address
     * space from it (emu_guest_map(), platform/common) and boots with its
     * RAM; the TCM comes out of the RAM the platform gives.
     */
    const emu_guest_map_t *guest_map;

    /*
     * Which microcontroller the core is in, by its name, for what is the
     * part's and not the architecture's: an RP2350's attribution unit
     * beside its Cortex-M33's own. Once, before a core is made; false for a
     * part that means nothing to it. NULL for a frontend that is the same in
     * every part, which is most.
     */
    bool (*set_part)(const char *name);

    /*
     * What the platform lends a frontend that is a whole machine, with a
     * display, a keyboard and disks of its own making (emu_machine.h).
     * Called once, before anything else of this table but the description
     * of it, and what it is given stays the machine's until the process
     * ends -- a reload changes the image, not what is plugged in. NULL for
     * a frontend that has nowhere to plug it, which is most. Returns NULL,
     * or what is wrong with the options, for the runner to print.
     */
    const char *(*attach)(const struct emu_machine_io *io);

    /*
     * How gdb should see this architecture's registers, or NULL for a
     * frontend with no stub.
     *
     * A function rather than a pointer so a frontend keeps its target
     * description private, and on the ops table rather than selected by
     * the platform because gdb's `g` packet is a **fixed per-architecture
     * concatenation** that gdb never asks about: serving the RV32 layout
     * for a G4MH guest gives an `info registers` that is entirely wrong
     * and entirely plausible. The board that opens the stub has no
     * business choosing which.
     */
    const struct emu_gdb_target *(*gdb_target)(void);

    /*
     * Choose this frontend's execution backend, and initialise it.
     *
     * A frontend prefers its JIT wherever one is compiled in, which is
     * right for firmware -- there it is a speed choice and the backend
     * falls back per instruction for whatever it cannot translate. On a
     * host it is a *coverage* choice: "the suite passes interpreted" and
     * "the suite passes through translated code" are different claims,
     * and a runner that inherited a default could not make either
     * honestly. So the runner states which it wants.
     *
     * Here rather than in the runner because the alternative was a block
     * per frontend guarded on EMU_GUEST_ARCH_*, and those blocks do not
     * stay right: the RV32 one ran unconditionally, so a build with both
     * frontends running a G4MH guest called rv_backend->init with a G4MH
     * core pointer. Harmless only because that init ignores it.
     *
     * NULL for a frontend with one backend. False if init failed.
     */
    bool (*select_backend)(emu_cpu_t *cpu, bool want_jit);

    /*
     * Raise or lower an external interrupt line, from a host ISR.
     *
     * System-wide rather than per core: an interrupt arrives at a
     * *channel*, and which core takes it is the interrupt controller's
     * routing decision (an RH850 INTC2 binds channels to PEs through
     * EIBD), not the platform's. `cpu` is any core of the system.
     */
    void (*set_irq)(emu_cpu_t *cpu, uint32_t source, bool level);

    /*
     * The non-maskable interrupt pin, asserted: an edge, latched by the
     * frontend's interrupt controller, taken when the architecture says.
     * System-wide as set_irq is -- G4MH's FENC asks every PE -- and
     * optional: NULL where the architecture has no such pin.
     */
    void (*set_nmi)(emu_cpu_t *cpu);

    /*
     * The pins of the part this frontend is, for the platform to connect to
     * what it has (emu_pins.h). Optional: NULL for a frontend that is a core
     * and no part, whose guests drive the host's own pins. The same object
     * for as long as the process lives.
     */
    struct emu_pins *(*pins)(void);

    /*
     * Listen to the part's trace pin, a Cortex-M7's SWO (docs/trace.md), as a
     * probe does, or to its `parallel` port of several; NULL to stop. False where this core has none, and the member
     * is NULL for a frontend with no such part. What is given stays for as long
     * as the process does: a reload changes the guest, not who listens.
     */
    bool (*set_swo)(emu_cpu_t *cpu, bool parallel, emu_swo_fn fn, void *ctx);

    /* Called when the guest enables a source. May be left uninstalled. */
    void (*set_unmask_hook)(emu_cpu_t *cpu, emu_unmask_fn fn, void *ctx);

    /*
     * Advance the architecture's timer. The host runner ticks it with
     * retired instructions so runs are reproducible; the firmware ticks it
     * from a real hardware timer.
     *
     * One clock for the system, not one per core: called once per
     * scheduling round, or time runs N times fast.
     */
    void (*advance_time)(emu_cpu_t *cpu, uint32_t ticks);
    void (*set_time)(emu_cpu_t *cpu, uint64_t now);

    /* --- platform services ----------------------------------------- */

    void (*set_syscall)(emu_cpu_t *cpu, emu_syscall_fn fn, void *user);
    void (*set_trace)(emu_cpu_t *cpu, emu_trace_fn fn, void *user);
    void (*set_cache)(emu_cpu_t *cpu, const emu_cache_ops_t *ops);

    /* Stop the core. What a syscall handler calls to implement exit(). */
    void (*halt)(emu_cpu_t *cpu);

    /* --- introspection --------------------------------------------- */

    void (*status)(const emu_cpu_t *cpu, emu_cpu_status_t *out);

    /* General-purpose register file, for the monitor and syscall glue. */
    unsigned nregs;
    const char *(*reg_name)(unsigned r);
    uint32_t (*reg_read)(const emu_cpu_t *cpu, unsigned r);
    void (*reg_write)(emu_cpu_t *cpu, unsigned r, uint32_t v);

    /*
     * Print the architectural state a post-mortem needs: pc, the trap
     * cause decoded into words, and the register file. Formatting is the
     * frontend's job because only it knows what its registers are called
     * and which status registers matter.
     */
    void (*dump)(const emu_cpu_t *cpu, emu_print_fn out, void *ctx);

    /*
     * Anything this frontend counted about its own execution that the
     * shared report cannot know to ask for, printed after the run's
     * figures. NULL for a frontend with nothing to add.
     *
     * It exists for one reason: the framework's counters say how many
     * blocks were translated and how many instructions were interpreted
     * *outside* blocks, and a helper call inside a block is neither. A
     * frontend that keeps its blocks whole by calling its own
     * interpreter can therefore show full coverage while lowering
     * nothing -- and only it knows which instructions those were.
     */
    void (*report)(emu_print_fn out, void *ctx);

    /*
     * Disassemble one instruction. `insn` is the encoding as fetched and
     * `len` its width in bytes. Returns characters written, excluding
     * the NUL. NULL when the frontend was built without its
     * disassembler.
     *
     * **The encoding is passed by value, not fetched.** The alternative
     * -- handing the disassembler the cpu so it can read as far as it
     * likes -- is more general and is wrong here for two reasons. It can
     * disagree with what actually executed, because a guest may have
     * rewritten those bytes since; and it can fault, which turns a
     * diagnostic into a second failure at exactly the moment something
     * is already going wrong. The caller has the bytes already: the
     * trace hook is the only user, and it fetched them to execute them.
     *
     * A monitor that wanted "disassemble N instructions at X" would need
     * the fetch, and would also need to decide what to do about both of
     * those. It does not exist, so this does not either.
     */
    size_t (*disasm)(char *buf, size_t buflen, uint32_t pc, uint64_t insn,
                     unsigned len);
} emu_cpu_ops_t;

/* ------------------------------------------------------------------ */
/* Registry                                                            */
/* ------------------------------------------------------------------ */

/*
 * Every frontend compiled into this build, NULL-terminated. Populated in
 * src/emu/emu_cpu.c from the EMU_FRONTEND_* build flags, which is the one
 * place that needs editing when a frontend is added.
 */
extern const emu_cpu_ops_t *const emu_frontends[];

/* Look one up by name, or NULL. */
const emu_cpu_ops_t *emu_frontend_find(const char *name);

/* The first one compiled in; what a platform uses when not told otherwise. */
const emu_cpu_ops_t *emu_frontend_default(void);

/* The frontend whose ELF e_machine matches, or NULL. */
const emu_cpu_ops_t *emu_frontend_for_elf(uint16_t machine);

/* ------------------------------------------------------------------ */
/* Binding                                                             */
/* ------------------------------------------------------------------ */

/*
 * What a platform holds: a frontend, one of its cores, and the bus they
 * share. Passed around instead of a bare emu_cpu_t so the ops travel with
 * the state.
 */
typedef struct emu_core {
    const emu_cpu_ops_t *ops;
    emu_cpu_t *cpu;
    emu_bus_t *bus;
} emu_core_t;

/*
 * Bind `ops` to core `index` on `bus`. False if the frontend has no such
 * core. Does not reset it; call emu_core_reset next.
 */
bool emu_core_open(emu_core_t *core, const emu_cpu_ops_t *ops, emu_bus_t *bus,
                   unsigned index);

/* ------------------------------------------------------------------ */
/* Systems                                                             */
/* ------------------------------------------------------------------ */

#ifndef EMU_MAX_CORES
#define EMU_MAX_CORES 4u
#endif

/*
 * A whole machine: one frontend, its cores, and a bus each.
 *
 * Single-core is the degenerate case rather than a separate path, so the
 * host runner and the firmware drive one and the same code whether the
 * frontend reports one core or three.
 */
typedef struct emu_system {
    const emu_cpu_ops_t *ops;
    unsigned ncores;
    emu_core_t core[EMU_MAX_CORES];
} emu_system_t;

/*
 * Open `ncores` cores, each on its own bus from `buses[]`. The caller has
 * already placed the shared regions -- RAM, ROM, console, passthrough --
 * in every one of them; this adds the frontend's own devices, shared ones
 * to each bus and per-core ones to the core they belong to.
 *
 * `ncores` of 0 means "whatever the frontend reports"; false for more than
 * it may be asked for.
 */
bool emu_system_open(emu_system_t *sys, const emu_cpu_ops_t *ops,
                     emu_bus_t *buses, unsigned ncores);
unsigned emu_frontend_max_cores(const emu_cpu_ops_t *ops);

void emu_system_reset(emu_system_t *sys, uint32_t reset_pc);
void emu_system_boot(emu_system_t *sys, const emu_boot_info_t *info);
void emu_system_invalidate(emu_system_t *sys, uint32_t addr, uint32_t len);

/*
 * Run one scheduling round: up to `quantum` instructions on each core that
 * has anything to do, in order. Returns the number of instructions retired
 * across all of them, and stores through `all_idle` whether every core is
 * halted or parked with nothing that could wake it -- which is the
 * caller's signal to stop.
 *
 * Deterministic by construction: the same image runs the same way twice,
 * which is what makes a failure reproducible. `quantum` is the interleaving
 * knob -- 1 is instruction-interleaved lockstep, useful for shaking out
 * guest races; larger is faster. A guest whose behaviour changes with it
 * has a race.
 */
uint32_t emu_system_step(emu_system_t *sys, uint32_t quantum, bool *all_idle);

/*
 * One core's share of a round: run it for `quantum` if it is live, and
 * say whether it was. emu_system_step is this, for each core in order;
 * src/platform/common/emu_os.c calls it from one task per core, which is
 * why it exists separately -- the two must decide "live" identically.
 */
uint32_t emu_core_slice(emu_core_t *c, uint32_t quantum, bool *live);

/*
 * Whether a slice of this core would run anything: not halted, not held
 * at reset, not waiting with nothing able to wake it -- the cases
 * emu_core_slice returns from at once. For a scheduler that would
 * otherwise wake a host thread to be told so.
 */
bool emu_core_runnable(emu_core_t *c);

/* Convenience wrappers, so callers read as verbs rather than as tables. */

static inline emu_run_reason_t emu_core_run(emu_core_t *c, uint32_t budget,
                                            uint32_t *retired)
{
    return c->ops->run(c->cpu, budget, retired);
}

static inline void emu_core_reset(emu_core_t *c, uint32_t reset_pc)
{
    c->ops->reset(c->cpu, reset_pc);
}

static inline void emu_core_boot(emu_core_t *c, const emu_boot_info_t *info)
{
    c->ops->boot(c->cpu, info);
}

static inline void emu_core_invalidate(emu_core_t *c, uint32_t addr,
                                       uint32_t len)
{
    if (c->ops->invalidate != NULL) {
        c->ops->invalidate(c->cpu, addr, len);
    }
}

static inline void emu_core_status(const emu_core_t *c, emu_cpu_status_t *out)
{
    /*
     * Cleared here, once, rather than by each frontend.
     *
     * The contract above says a frontend that vectors its faults to the
     * guest "leaves them clear", and that was a statement about fields
     * nobody had cleared: the callers pass a stack variable, and RV32 and
     * G4MH assigned the members they knew about. So every RV32 run ended
     * with "core 0 stopped on an instruction it could not execute" and a
     * pc that changed from run to run -- whatever the stack held -- under
     * a test that looks only for PASS. A member added to this struct is
     * one more for a frontend to forget; this is the place that cannot.
     *
     * Once per slice of a few thousand instructions, never per
     * instruction.
     */
    *out = (emu_cpu_status_t){0};
    c->ops->status(c->cpu, out);
}

static inline void emu_core_advance_time(emu_core_t *c, uint32_t ticks)
{
    if (c->ops->advance_time != NULL) {
        c->ops->advance_time(c->cpu, ticks);
    }
}

static inline void emu_core_set_irq(emu_core_t *c, uint32_t source, bool level)
{
    if (c->ops->set_irq != NULL) {
        c->ops->set_irq(c->cpu, source, level);
    }
}

/* False if the frontend has no NMI pin, which the caller reports. */
static inline bool emu_core_set_nmi(emu_core_t *c)
{
    if (c->ops->set_nmi == NULL) {
        return false;
    }
    c->ops->set_nmi(c->cpu);
    return true;
}

#ifdef __cplusplus
}
#endif

#endif /* EMU_CPU_H */
