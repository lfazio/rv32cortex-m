/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_gdb.h - a GDB remote-serial-protocol stub for the emulated guest.
 *
 * This debugs the *guest*, not the emulator. A debug probe on the SWD
 * port shows Cortex-M state -- the interpreter's dispatch loop, the
 * JIT's emitted blocks -- which is the right tool for a firmware bug and
 * useless for a guest one. This attaches gdb to the RISC-V (or G4MH)
 * program instead, so `bt`, `info registers` and a breakpoint mean what
 * the guest's source says they mean.
 *
 * Split the way the rest of the tree is split, and for the same reason:
 *
 *   src/emu/emu_gdb.c   the protocol. Packet framing, checksums,
 *                       acknowledgement, the command dispatch, software
 *                       breakpoints and run control. Knows about
 *                       registers only as a count and a width, and about
 *                       memory only through emu_bus. No ISA anywhere.
 *
 *   src/frontend/<isa>/  one emu_gdb_target_t: how many registers gdb
 *                       expects for this architecture, in what order,
 *                       which of them is the PC, and what a trap
 *                       instruction looks like. That is the whole of
 *                       what differs.
 *
 * The register *order* is not ours to choose -- gdb's `g` packet is a
 * fixed concatenation defined per architecture, and getting it wrong
 * does not produce an error, it produces plausible wrong values in
 * `info registers`. For RV32 it is x0..x31 then pc, all 32-bit,
 * little-endian, which is what rv_gdb.c implements; armv7m_gdb.c,
 * ppc_gdb.c and g4mh_gdb.c are the other three.
 *
 * Transport is anything that can move bytes: emu_gdb_rx() takes what
 * arrived and the tx callback is handed what to send. src/net/net_gdb.c
 * binds that to a TCP socket on port 1234, so this needs no lwIP header
 * and builds for a platform with no network at all.
 */
#ifndef EMU_GDB_H
#define EMU_GDB_H

#include "emu/emu_cpu.h"
#include "emu/emu_dev.h"

#include <stdbool.h>
#include <stdint.h>

#ifndef EMU_GDB_MAX_PACKET
/*
 * Big enough for `g`/`G` on the widest target here (PowerPC's, with the
 * SPE: 72 registers, 292 bytes, 584 hex digits; test_gdb_spefscr holds
 * it under this) with room for an `m` reply, and small enough that two
 * of them are not a meaningful share of guest RAM. gdb is told this via
 * PacketSize in the qSupported reply, so it will not send more.
 */
#define EMU_GDB_MAX_PACKET 1024u
#endif

#ifndef EMU_GDB_MAX_BREAK
/* Software breakpoints. gdb reports "Too many" past this rather than
 * silently losing one. */
#define EMU_GDB_MAX_BREAK 16u
#endif

/* ------------------------------------------------------------------ */
/* What a frontend has to say about itself                             */
/* ------------------------------------------------------------------ */

typedef struct emu_gdb_target {
    /*
     * Registers as gdb numbers them for this architecture, which is not
     * necessarily how the frontend numbers them: reg_get/reg_set take a
     * gdb register number and do the mapping. `g_nregs` is the length of
     * the `g` packet in registers, 0 for all of them: gdb asks for the ones
     * past its end one at a time, `p`, and only when it wants one. What a
     * session looks at now and then goes there, or each stop carries it.
     */
    unsigned nregs;
    unsigned g_nregs;
    unsigned reg_bytes; /* per register, unless reg_width says otherwise */

    /*
     * Bytes per register, nregs of them, or NULL when every register is
     * reg_bytes. gdb's VFP feature has d0..d15 at 64 bits beside a 32-bit
     * core file, and a `g` packet is their concatenation at each one's
     * own width -- so a single width cannot describe it, and an offset
     * computed as `regno * reg_bytes` is wrong from the first wide one.
     */
    const uint8_t *reg_width;

    /*
     * gdb's number for the pc, which the stop reply sends along so gdb
     * need not ask. It is *not* "the last register": G4MH has `fp`
     * after it, ARM `xpsr`, PowerPC five control registers. The stub
     * assumed it was, so every G4MH stop reported the pc as `fp`. gdb
     * 17 then fetched the whole register file because it still lacked
     * the pc, which overwrote the bogus `fp` and hid it -- and made the
     * expedite worthless on every stop. scripts/gdb-check.sh compares
     * this with gdb's own remote number for `pc`.
     */
    unsigned pc_regno;

    /*
     * Values, not encodings. The `g` packet carries each register in
     * the *target's* byte order, which the stub takes from the bus --
     * the one place a big-endian frontend already states it -- rather
     * than from a second flag here that could disagree with it.
     */
    uint64_t (*reg_get)(const emu_cpu_t *cpu, unsigned gdb_regno);
    void (*reg_set)(emu_cpu_t *cpu, unsigned gdb_regno, uint64_t v);

    /* Where execution is, for breakpoint matching and the stop reply. */
    uint32_t (*pc_get)(const emu_cpu_t *cpu);
    void (*pc_set)(emu_cpu_t *cpu, uint32_t pc);

    /*
     * Reported to gdb in the initial stop reply. 5 is SIGTRAP, which is
     * what an attach or a breakpoint should look like; a frontend may
     * map a guest trap onto something more specific.
     */
    int stop_signal;

    /*
     * Optional: a debugger is there, said before each run that it has asked for,
     * and that it has gone. For a core with something that stops it when one is,
     * and EMU_RUN_BREAKPOINT to say that it did.
     */
    void (*debugged)(emu_cpu_t *cpu, bool there);

    /* Name for qXfer / the log; not required to be a gdb arch string. */
    const char *arch;

    /*
     * gdb's target description, served through
     * qXfer:features:read:target.xml. Optional, and worth supplying:
     * without it gdb cannot know what it is talking to and every session
     * has to begin with `set architecture riscv:rv32` or an ELF, which
     * is the difference between the stub being usable and being a thing
     * you have to remember how to use.
     */
    const char *target_xml;

    /*
     * There is no memory map here. It was one, and only RV32 had one --
     * a table naming flash at 0x8000_0000, which stopped being where
     * guest code lives when images moved to execute in place at
     * EMU_GUEST_ROM_BASE. The address space is the *platform's*
     * (docs/memory.md), the same for every frontend, so the stub builds
     * the map from the bus and the flash ops; see build_memory_map.
     */
} emu_gdb_target_t;

/* ------------------------------------------------------------------ */
/* Programming the guest image                                         */
/* ------------------------------------------------------------------ */

/*
 * gdb's `load` on a target with flash uses vFlashErase / vFlashWrite /
 * vFlashDone rather than plain memory writes, which is what this is for:
 * it puts a guest image where the read-only half actually lives instead
 * of only where RAM is, so `load` replaces the TFTP path rather than
 * being a smaller version of it.
 *
 * gdb only sends these if a memory map says a region is flash; the stub
 * serves one built from the bus whenever these are set, with the window
 * below described as flash. Without it every write goes through X and
 * lands in RAM.
 *
 * The board's implementation must reach flash through the routine that
 * runs from ITCM. Programming stalls instruction fetch from the bank
 * being written, so a writer executing out of that same bank is the one
 * hazard here, and it is already solved for the TFTP path -- see
 * board_flash_write.
 *
 * done() is where the image is committed and the guest restarted:
 * erase/write can arrive in any number of pieces and only gdb knows when
 * the last one has.
 */
typedef struct emu_gdb_flash_ops {
    bool (*erase)(uint32_t addr, uint32_t len);
    bool (*write)(uint32_t addr, const void *data, uint32_t len);
    bool (*done)(void);
    /*
     * The guest addresses erase and write accept: `base`, for size()
     * bytes. size() rather than a constant because it is the board's
     * flash arena, which only the platform knows; 0 means none, and then
     * the map names no flash.
     */
    uint32_t base;
    uint32_t (*size)(void);
} emu_gdb_flash_ops_t;

/* ------------------------------------------------------------------ */
/* The stub                                                            */
/* ------------------------------------------------------------------ */

typedef void (*emu_gdb_tx_fn)(void *ctx, const uint8_t *data, uint32_t len);

typedef struct {
    uint32_t addr;
    uint32_t len; /* kind, as gdb sends it */
    bool used;
} emu_gdb_break_t;

typedef struct {
    /*
     * The core, not a bare cpu pointer: emu_cpu_t is opaque here by
     * design -- src/emu/ knows no ISA -- so reaching its ops means going
     * through emu_core_t, which carries the ops, the cpu and the bus
     * together.
     */
    emu_core_t *core;
    const emu_gdb_target_t *target;

    emu_gdb_tx_fn tx;
    void *tx_ctx;

    /* Receive framing: everything between '$' and '#', plus the sum. */
    uint8_t rx[EMU_GDB_MAX_PACKET];
    uint32_t rx_len;
    uint8_t sum[2];
    uint8_t sum_len;
    uint8_t raw_sum; /* over the bytes as sent, before unescaping */
    enum { EMU_GDB_WAIT, EMU_GDB_BODY, EMU_GDB_SUM } state;
    bool escaped;

    bool attached; /* a client is connected        */
    bool halted; /* guest is stopped for gdb     */
    bool stepping; /* one instruction, then stop   */
    bool ack_mode; /* +/- acknowledgement in use   */
    bool unchained; /* JIT links undone for stepping */

    const emu_gdb_flash_ops_t *flash;
    bool flash_touched; /* an erase or write has arrived */

    emu_gdb_break_t brk[EMU_GDB_MAX_BREAK];
} emu_gdb_t;

/*
 * Bind the stub to a core. The guest starts *running*: a stub that
 * halted at reset would make a board with no debugger attached look
 * hung, and this one is always compiled in.
 */
void emu_gdb_init(emu_gdb_t *g, emu_core_t *core,
                  const emu_gdb_target_t *target, emu_gdb_tx_fn tx,
                  void *tx_ctx);

/* A client connected or went away. Disconnecting resumes the guest --
 * leaving it stopped would need the next person to know why. */
/* Optional: lets `load` program the guest's flash. */
void emu_gdb_set_flash(emu_gdb_t *g, const emu_gdb_flash_ops_t *ops);

void emu_gdb_attach(emu_gdb_t *g);
void emu_gdb_detach(emu_gdb_t *g);

/* Bytes off the wire. */
void emu_gdb_rx(emu_gdb_t *g, const uint8_t *data, uint32_t len);

/*
 * True while the guest must not be run. The run loop tests this instead
 * of calling ops->run, which is the entire integration on the emulator
 * side: no hook on the execute path, and so nothing paid per
 * instruction by a guest nobody is debugging.
 */
bool emu_gdb_halted(const emu_gdb_t *g);

/* True if a client is connected. */
bool emu_gdb_attached(const emu_gdb_t *g);

/*
 * Run one budget's worth under the stub's control, honouring
 * breakpoints and single-step. Returns what ops->run would have. Call
 * this in place of ops->run when a client is attached; when none is,
 * skip it entirely and run normally.
 */
emu_run_reason_t emu_gdb_run(emu_gdb_t *g, uint32_t budget, uint32_t *retired);

#endif /* EMU_GDB_H */
