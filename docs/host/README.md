# Platform: host

The same core the firmware runs, on a development machine. This is where
the instruction-level tests run: iterating here is far faster than
reflashing, and any divergence between host and target is a bug in the
platform layer, not the frontend.

Nothing in `src/platform/host/` names a guest architecture. The session
— argv, the image, the run loop, the report — is
`src/platform/common/`, shared with the firmware; what is here is the
board the host pretends to be.

## Guest memory map

The same map as the firmware, so guest images are portable between the two:

| guest address | kind | what |
|---|---|---|
| `0x1000_0000` | MMIO | NS16550 console, onto stdout — and from stdin |
| `0x2000_0000` | ROM | the image, where a guest linked for flash expects it |
| `0x3000_0000` | MMIO, RAM | framebuffer, keyboard and mouse; an SDL window with `-DEMU_SDL=ON` |
| `0x4000_0000` | RAM | the peripheral window, backed by plain memory |
| `0x8000_0000` | RAM | guest RAM, `--ram` bytes, default 1 MiB |

The host has no ARM peripherals to pass through to, so the peripheral
window is ordinary memory. Guest drivers still run; they just talk to
nothing. Sized to `0x24000` so it reaches RCC at `0x4002_3800` — a driver's
first act is to ungate its own clock, and a window that stops short of RCC
faults on the first store every real guest driver makes.

virtio-mmio devices — block, network, console, input, 9p, and a USB device's
controller — are added on request from `0x1000_1000` upwards; see the README and
[virtio.md](../virtio.md).

**A reload keeps them.** A guest uploaded over TFTP replaces the running
one through `emu_main_reload`, which rebuilds the bus from empty, and
the devices were added once, in `emu_main`: the uploaded guest found
nothing where its device tree said a device was. TinyEMU cannot free a
device to make it again, and the device set is the command line's,
which a reload does not change -- so `emu_virtio_remap` maps the same
devices at the same addresses, and resets each the way a driver does
at probe. The reset is not tidiness: a device reaches RAM through its
own map, not through the bus, so one left off the bus kept the old
guest's queues and a key press landed in the new guest's RAM
(`test_virtio`, which the mutant without the reset fails four ways).
`scripts/check-host-net.sh` uploads `virtiotest` twice to a runner with
a virtio console and grades both runs; with the call taken out of
`emu_main_reload`, both stop at the first register read. A board's two devices
are kept in the same way, and each guest sent to one over TFTP is the check.

## Choosing a frontend

```
--frontend NAME     explicit
(else)              from the image's ELF e_machine
(else)              the first frontend compiled in
```

A flat binary says nothing about its architecture, so it gets the
default. An ELF says more than its machine: PowerPC takes its instruction
encoding from a segment flag, which is why its compiled guests are
loaded as ELF.

**Every frontend is compiled in by default on the host** (each
`EMU_GUEST_ARCH_*` defaults ON for `EMU_PLATFORM=host`, and OFF but RV32
for a firmware, where a frontend costs flash), so a fresh build is the
matrix's `host-all` row. A flat image still runs as RV32 unless
`--frontend` names another: every RV32 flat test relies on it, and the
banner names the ISA chosen.

**What RV32 paid for the company was measured, and was 6.1%** on its
interpreter: the bus tested the guest's byte order on every fetch and
RAM access whenever PowerPC was compiled in. The caches carry the order
now and PowerPC reaches its own directly -- RV32 CoreMark 65.30M host
instructions with all four frontends against 65.15M alone, PowerPC
1,462.8M to 1,381.0M. A new default changes what is common; the
configurations it makes common are the ones to measure.

## One runner, two kinds of platform

The host and the firmware share their whole middle:
`src/platform/common/emu_session.c` opens the cores, chooses the
backend, installs the hooks, places the image, resets, boots and
reports, and `emu_run.c` is the loop. What stays per platform is
acquisition -- argv and a file, against an embedded image and TFTP --
and termination -- an exit status a suite reads, against a park loop
serving a link. Those are genuinely different, and merging them would
put an `#if` per platform inside one `main()`, which is the arrangement
the sharing undid.

## Choosing a backend

`--jit` selects the translating backend, for any frontend; without it,
the interpreter. Here the JIT emits x86-64, and it exists for coverage
rather than speed ([../backend/x86_64.md](../backend/x86_64.md)): it is
what lets the suites and `ctest` run every translator, the IR, the
passes and the framework on a host.

The report at the end of a run says what was translated, entered,
interpreted, declined and overflowed. Read it before believing a pass.

## Time

Guest time is the host's monotonic clock, in microseconds, handed to the
frontend once per slice. It used to be a count of retired instructions,
which is reproducible and wrong for anything that measures time: a Linux
kernel booted with timestamps past 1,500 seconds during driver init and
its watchdogs fired on a machine running perfectly. `--timer-hz` divides
the clock, which is how a guest is deliberately given a slower one — DOOM
wants it.

So a benchmark that times itself here measures this machine, and two
runs of it differ. For a reproducible figure count instructions
(`retired` in the report), and time a run from outside to compare
backends.

A frontend may have a clock of its own that this does not drive: the
PowerPC time base counts instructions unless the guest selects the
platform clock, which is why its guests print the same tick count on
every run.

## System calls

A subset of the newlib ABI — `write` (64) and `exit` (93) — which is what a
bare-metal cross-gcc's crt0 and the standard test harnesses emit. The
frontend unpacks its own calling convention into `emu_syscall_t`, so the
handler is written once and serves any frontend. Anything else falls
through to the architectural trap, so guest software with its own handler
keeps working — and so does a guest with its own *kernel*: the hook
answers only from the most privileged mode, because a call from below
belongs to whatever the guest installed.

## Debugging

`--gdb [port]` serves the guest over RSP, `--dump` prints the register
file on exit, and `-DEMU_ENABLE_TRACE=ON` adds `--trace-skip` and
`--trace-count`. See [../gdb.md](../gdb.md). Read pc deltas in a trace,
not the disassembly: an instruction that changes the pc without retiring
is a trap.

## What the host cannot test

**The Thumb-2 lowering.** Every translator and everything above the
emitter runs here; what turns IR into ARM instructions compiles only for
ARM. Its *encoders* are checked on the host against the assembler, and
executed inside the ARMv7-M frontend, but a decision about which register
or which branch is validated by flashing — see
[../backend/thumb2.md](../backend/thumb2.md).

**A small code cache.** The host's JIT tables are sized so that nothing
is ever evicted, which is right for finding translator bugs and means
the eviction, compaction and overflow paths do not run. A defect in
exactly that path was live on the board for three weeks. A runner can be
built with the microcontroller's sizes, and
`test_overflow_compaction_unlinks` reaches the path with a stub
translator in every build.

**A long run.** The firmware's clock is a 32-bit cycle counter that
wraps in seconds, and for a long time nothing read it correctly. This
runner had the same defect at 71.6 minutes and nobody waited that long.

## Investigate

- **A reference for G4MH and PowerPC.** RV32 has three and ARMv7-M has
  a board; the other two are held against encoders and models, which
  cannot catch a shared misreading of the manual.

## Discarded

- **A second translator per host.** See
  [../Architecture.md](../Architecture.md).
