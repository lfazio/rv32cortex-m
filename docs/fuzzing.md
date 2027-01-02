# Fuzzing

Thirty targets: one per frontend, and a second for the 68020, 68030 and
68040, each the interpreter against the
x86-64 JIT on whatever bytes libFuzzer produces; one for the IR itself,
with no frontend ([below](#the-ir-with-no-frontend)); RV32's
translation and protection against a walk written from the spec, from
M-mode ([below](#translation-and-protection-rv32)) and in running code
([below](#fetch-and-the-jits-data-tlb-rv32)), and twice more with Spike as a
third side ([below](#spike-as-a-third-side-rv32)); one each for G4MH's
and the Cortex-Ms' MPUs and PowerPC's TLB, against references written from
their manuals ([G4MH](#protection-g4mh),
[ARMv7-M and ARMv8-M](#protection-armv7-m-and-armv8-m), [PowerPC](#translation-powerpc)); and
seven for what arrives from outside the guest -- an image, a disk, a
debugger's packets, an upload, a guest's virtio rings, a telnet client's
bytes, a PC's request for an address ([below](#what-arrives-from-outside-the-guest)). The first four of
those found sixteen defects, ten by running and six by being written. The
first ten targets found
eighteen defects in code that every suite passed -- twenty since
fuzz-armv7m-jit was given its program in writable RAM, twenty-one since
fuzz-ppc-jit met `e_lmvsprw` before a compare, twenty-two since the
seeds of fuzz-m68k-jit, twenty-four since fuzz-m68k-later-jit, and nineteen
outside the guest since fuzz-telnet and fuzz-floppy --
nine of them in an interpreter, which is the reference -- and one of
those turned out to be a whole class, which a board then answered
encoding by encoding. Writing fuzz-g4mh-mpu's reference found seven
more before it ran ([below](#protection-g4mh)). One more, in G4MH's interrupt ceiling, was found
by writing a seed for the interrupt controllers each target now maps:
both backends shared it.

| target | the reference, when the two disagree |
|---|---|
| `fuzz-rv32-jit` | the interpreter; Sail and Spike for what it might have wrong (`scripts/run-probe.py`) |
| `fuzz-armv7m-jit` | the interpreter; the Nucleo-F746ZG for what it might have wrong (`tests/armv7m-diff/`) |
| `fuzz-armv6m-jit` | the interpreter, and the manual: no Cortex-M0+ is attached |
| `fuzz-armv8m-jit` | the interpreter; an RP2350's Cortex-M33 for what it might have wrong (`run.py --board rp2350`) |
| `fuzz-armv8m-tz-jit` | the interpreter; the same RP2350, in its Secure state (`run.py --suite tz`) |
| `fuzz-armv81m-jit` | the interpreter; an STM32N6's Cortex-M55 for what it might have wrong (`run.py --board n6`) |
| `fuzz-armv81m-tz-jit` | the interpreter; the same Cortex-M55, in its Secure state (`run.py --board n6 --suite tz`) |
| `fuzz-g4mh-jit` | the interpreter and the manual, and nothing else: no RH850 is attached |
| `fuzz-ppc-jit` | the interpreter and the manual, and nothing else: no e200 is attached; built with `-DPPC_SPE2=ON` as the target `ppc-spe2`, SPE 2.1's ([below](#vector-programs-spe-21)) |
| `fuzz-m68k-jit` | the interpreter; SingleStepTests, an instruction at a time, for what it might have wrong (`tests/m68k-check/sst.py`); no 68000 is attached |
| `fuzz-m68k-later-jit` | the interpreter; a model written apart for what it might have wrong (`tests/m68k-check/later.py`, `fpu.py`); four more bytes say which part, and what its MMU and tables are; no such part is attached |
| `fuzz-ir` | the IR interpreter on the block as built, before any pass; the rules both lowerings state in `emu_ir.h` for what it might have wrong |
| `fuzz-rv32-mmu` | a Sv32 walk and PMP written from the privileged spec, sharing nothing with `rv_mmu.c`; Sail and Spike, through a probe, for what it might have wrong |
| `fuzz-g4mh-mpu` | the MPU's check, the cause codes and the instructions' pages, written from the U2B and G4MH manuals; the manual and nothing else |
| `fuzz-armv7m-mpu` | the architecture's MPU pseudocode, with the F746's answers where it leaves room (`tests/armv7m-diff/sys.c`) |
| `fuzz-armv6m-mpu` | ARMv6-M's of the same, the manual and nothing else |
| `fuzz-armv8m-mpu` | the same for PMSAv8 and for TT, from `MPUCheck()` and `TTResp()` |
| `fuzz-armv8m-tz-mpu` | whose an address is and which of the two MPUs answers for it, from `SecurityCheck()`, `FetchInstr()` and `TTResp()`, with the RP2350's answers where the manual leaves room |
| `fuzz-armv8m-tz-idau-mpu` | the same where the part has an attribution unit of its own, the RP2350's |
| `fuzz-armv81m-mpu` | the same, with sixteen regions, PXN, and a store's bus error imprecise, as the STM32N6 answered (`sys81.h`) |
| `fuzz-armv81m-tz-mpu` | the last two at once: two states, sixteen regions, PXN and late bus errors |
| `fuzz-ppc-tlb` | chapter 10 and the interrupt tables of the e200z7 manual; the manual and nothing else |
| `fuzz-rv32-vm` | `rv32_ref.h`, the same walk as `fuzz-rv32-mmu`'s, with fetch; Sail and Spike, through a probe, for what it might have wrong |
| `fuzz-rv32-spike` | a hart of Spike's, an instruction at a time beside the interpreter, on `fuzz-rv32-jit`'s inputs; Sail and the specification for which of the two is wrong |
| `fuzz-rv32-vm-spike` | `rv32_ref.h` and Spike, on `fuzz-rv32-vm`'s inputs |
| `fuzz-elf` | an ELF32 loader written from the specification, sharing nothing with `emu_elf.c`, applied to a shadow of every buffer the bus has |
| `fuzz-upload` | what a completed TFTP transfer or gdb `load` should run, byte for byte, in an arena that behaves as the F746's |
| `fuzz-floppy` | what the `.MSA`, `.ST` and `.STX` formats say of a disk made here: which sector a command finds, when it is over, its status, every byte of memory and of the file |
| `fuzz-gdb` | the protocol's framing, and that a packet writes no more memory than it carries; the sanitizers for the rest |
| `fuzz-virtio` | the sanitizers and the timeout: a device must neither reach past guest RAM nor follow a chain for ever |
| `fuzz-virtio-board` | the same, and the controller's side of `emu_usbd_ops_t`: nothing on an endpoint that is not open, nothing longer than its buffer, one transfer at a time |
| `fuzz-telnet` | RFC 854 for what the guest reads from the console's byte stream; for what reaches the client, the bytes the guest wrote, in order, within the window |
| `fuzz-dhcpd` | RFC 2131 for who is answered by the board's DHCP server, with what, in which fields and options |

No GPL emulator is consulted, by any of them.

```sh
scripts/fuzz.sh 600 armv7m   # build build/fuzz, seed it, fuzz ten minutes
scripts/fuzz.sh 600 all      # each in turn, and G4MH on three PEs
FUZZ_STATS=1 build/fuzz/tests/fuzz/fuzz-armv7m-jit crash-...   # replay one
cd build/fuzz && ctest -L fuzz   # each target's smoke run and saved regressions
```

`-DEMU_FUZZ=ON` needs clang and the host platform. It builds the *whole*
tree under ASan and UBSan with libFuzzer's coverage instrumentation --
the emulator's own decoder compares are what steer the fuzzer towards
valid encodings -- so it is a build directory of its own, never one a
figure is measured in. `-fsanitize=function` is off: it checks an
indirect call by reading a signature word ahead of the callee, and a
translated block has none, so the first call into the code buffer read
below its start and the harness faulted on its first input.

## What every target shares

`tests/fuzz/fuzz_harness.h` is the part that belongs to no architecture:
the run loop, the rule for a run that did not finish, the report and the
stats line. Each target builds two cores on two buses from identical
state and runs one under each backend:

| | address | what for |
|---|---|---|
| code, read-only | `0x2000_0000`, 4 KiB | the program, then the frontend's stop instruction to the end |
| traps, read-only | `0x2001_0000` | every vector, filled with the stop instruction |
| data RAM, read-write, **not executable** | `0x8000_0000`, 16 KiB | a fixed pseudo-random fill |
| the interrupt controller | where the frontend puts it | each side its own; see [Devices](#devices-and-interrupts) |

| | stops the core | traps go to | lr starts at | first four bytes |
|---|---|---|---|---|
| RV32 | `ecall`, through the ECALL hook | `mtvec` | RAM | the configuration |
| ARMv7-M | `bkpt` | `VTOR`, every vector a `bkpt` | a `bkpt` | the configuration |
| G4MH | `halt` (the run reports WFI) | `RBASE` and `EBASE` | a `halt` | the configuration |
| PowerPC | `wait` (WFI), the same word in VLE and Book E | `IVPR`, `IVORn` = 16n, so the pc says which | a `wait` | the configuration |

The general registers start pointing into RAM, 32 bytes apart, so any
of them is a base. Each choice removes a difference the architecture
permits:

- **Code is ROM**, so a store into it faults on both -- unless the input
  sets `CFG_SMC`, bit 14 of the configuration word, so in half of all
  inputs: then the program is in RAM that is writable and executable, a
  copy on each side, six registers pointing into it, compared as memory.
  Self-modifying code without a synchronising instruction may legally
  differ between an interpreter and a translator, so RV32, G4MH and
  PowerPC compare only what the program synchronised
  ([below](#programs-that-rewrite-themselves)). ARMv7-M has no
  instruction that announces a rewrite, and the frontend detects one
  (`smc_*`); the architecture would let the store's next instructions
  run stale until an ISB, but the interpreter never does, and the JIT is
  held to it. Asked, it found the block that made such a store running
  its own rewritten instructions stale, and then the rerun that stops it
  fetching a store that had rewritten itself. Every device seed and
  guest text runs under it too, and `seeds/armv7m-jit/smc-in-block.S`
  puts the store two instructions ahead of what it rewrites.
- **Data is not executable**, so a jump into it faults rather than
  running bytes the program wrote.
- **A run that does not finish is not compared.** A JIT stops only
  between blocks, so at the budget the two stop at different
  instructions. If one side finished and the other ran *past* that
  point, that is reported; if it stopped short, it is not.

**The configuration word** chooses state no program in this machine can
change, because a block built under one value of it is exactly what to
check: ARMv7-M's privilege, stack, CCR traps, FPU access and modes,
Handler mode, masks and fault enables; G4MH's user mode, FPU and FPSR
-- and with them PE0's FXU and FXSR, whose 32 vector registers start
full of numbers and are compared like the rest -- and virtualization, which
guest it begins as and what `GMCFG` leaves it, and the counters; PowerPC's encoding (VLE
or Book E), user state, SPE and SPEFSCR -- and the SPE's upper halves
and ACC start distinct and are compared like the rest; RV32's
`CFG_SMC` and nothing else, since its programs start in M and can set
the rest themselves. Each target's source lists the
bits. `seeds/g4mh-jit/fxu.asm` is a vector kernel -- the loads and
stores, the pairing forms, a comparison, a mask, a shuffle, TRFSRV --
run on its own once to see it reach the HALT with per-way flags in
FXXP. Four more are for virtualization, `hv-calls`, `hv-guest-interrupt`,
`hv-background` and `pm-counts`; run so, three of the four had stopped short of
what they were written for, and both backends agreed about it. And three of
them were cut: `fuzz.sh` puts a guest's image in the corpus by slices of 256
bytes, and did the same to a seed of 800, whose handlers became inputs of their
own and whose interrupt had none. A seed goes in whole now, or the script stops.
`mpu-areas` is for what a write to the MPU discards
([frontend/g4mh.md](frontend/g4mh.md#mpu)). `FUZZ_STATS=1` says how much of a
corpus was virtualized, and how it moved between the modes.

### Programs that rewrite themselves

An instruction that says code was rewritten is what lets a translator
keep blocks at all, and nothing random had tested one: a store, the
sync and a fetch, in that order. Under `CFG_SMC` RV32's, G4MH's and
PowerPC's programs may do it, and the harness (`fz_smc_t`) decides
which runs the two backends must agree on:

| | what discards the translations |
|---|---|
| RV32 | `fence.i` |
| G4MH | `synci`; `cache` CHBII and CIBII |
| PowerPC | `icbi` |

- The interpreter's side runs an instruction at a time. After each, the
  code is compared with what it was: a byte that changed is
  unsynchronised, on each core separately, until that core runs one of
  the instructions above.
- A run in which a core executes an unsynchronised byte is set aside,
  and counted. Where the next instruction cannot be named before it runs
  -- an interrupt pending, RV32 paged below M, PowerPC under a
  programmed TLB -- any unsynchronised byte sets it aside. Every other
  run is compared exactly, the code as memory with the rest.
- The stats line ends by counting the compared runs that executed an
  instruction, rewrote it, synchronised and executed it again: `N ran
  code they had rewritten`. That is the run that would notice a block
  kept past its sync, and a target that says 0 has tested nothing here.

This is what each frontend *documents*, which is more than the
architectures promise. G4MH's manual wants the instruction cache off as
well, and PowerPC's sequence is `dcbf`, `icbi`, `msync`, `isync` (the
e200z759's section 11.15): a program that leaves out `isync` is held to
the interpreter here all the same, because a rule asking for all four
would set aside nearly every random run that did anything. The judged
runs cost 1.6 to 5.4 times a plain one, nearly all of it in programs
that never finish, so they get a quarter of the instruction budget.

`smc-fencei.S`, `smc-shapes.S` (RV32), `smc-icbi.S` (PowerPC) and
`smc-synci.asm` (G4MH) are the seeds. Three call a function by a direct
and a computed jump, rewrite it and call it again, so the old one is a
block, a chained exit and an entry of the computed jumps' table; then
rewrite it into an instruction the translator declines and back, so a
refusal is remembered for the pc too (RV32's in `smc-shapes.S`).
`smc-shapes.S` also rewrites what moves a block's boundaries: 32 bits into two instructions of 16, an ADDI into
a jump, a loop's own first instruction. Every other seed and guest text
runs under `CFG_SMC` too. `rv32-vec` has its own directory and so had
none of these: its first ten minutes ended with `0 ran code they had
rewritten`, which is what the count is for. `smc-vsetvli.S` rewrites the
`vsetvli` a block takes its element width from, and the operation under
it.

Ten minutes each (2026-12-23), nothing found. The two G4MH runs were
made before the judged runs' budget was quartered:

| target | inputs | compared | ran rewritten code | set aside unsynchronised |
|---|---|---|---|---|
| RV32 | 50,541 | 43,940 | 6 | 18 |
| G4MH | 48,639 | 42,725 | 19 | 173 |
| G4MH, three-PE build | 36,314 | 33,312 | 5 | 43 |
| PowerPC | 130,672 | 117,711 | 14 | 478 |
| RV32 with the vector unit, five minutes, `smc-vsetvli.S` in | 23,753 | 22,066 | 1 | 5 |

The third column is small, and the mutants say what that is worth. Each
of these keeps a translation past its sync:

| mutant | with the seeds, 120 s | without, 300 s |
|---|---|---|
| RV32 `fence.i` discards nothing | a seed | **not found**, 355,123 inputs |
| PowerPC `icbi` asks for no flush | a seed | by fuzzing, input 80,421 |
| PowerPC `icbi` translated to nothing | a seed | not run |
| RV32, the computed jumps' table kept across a flush | a seed | not run |
| G4MH `synci`; `cache` CHBII; `cache` CIBII, each alone | the seed, replayed | not run |

**A seed is a test, and G4MH's passed without testing.** The first
`smc-synci.asm` agreed with `synci` discarding nothing and with `cache`
discarding nothing; the fuzzer found both by changing a byte or two of
it, which read as reach. Only with the two off at once did the seed
itself disagree. Its `stsr` went to r20, the register the rewritten ADDI
had been adding to, so the short sum was overwritten a few instructions
after it was made; and `cache` had only ever followed a refused
instruction, which is interpreted, and so right, whatever was kept. Each
sync stands alone between two translated forms now, and the sum
survives. Keeping the *block* table across a flush hangs on the empty
input, before anything is rewritten, and is no evidence here.

**The one defect came from writing the table of what discards what, not
from a run**: PowerPC's `icbi` emptied the calling core's blocks alone,
and the others, which owe an `isync` and nothing else, kept theirs. Only
cores in parallel have tables of their own, and the harness runs its
cores in turn on one thread
([frontend/ppc.md](frontend/ppc.md), `rewritten-by-core0`).

### The trace of the Cortex-Ms

`fuzz-armv7m-jit` puts the Cortex-M7's trace units on the bus and turns the ETM on
for an input with `CFG_ETM`, bit 15: branch broadcast, cycle counts, timestamps, the
return stack and a cycle threshold by a bit each, a filter, an event or a
trace of conditions by the four from 20, and by 24 and 25 the DWT's packets of
exceptions and their times. What comes out at the pin is taken out of the TPIU's
frames and compared as two streams, the ITM's and the ETM's, by the byte; not as one,
since a block tells the ETM of a branch as it is made and the exceptions' packets at its
end. A difference prints both traces. `fuzz.sh` gives it each
guest's text under two of these configurations and each seed under three
([trace.md](trace.md#stage-6-translated-code-tells-the-etm)). Five of the filters are
by the DWT's comparators of the pc: one address alone, all but one, from one to another,
and the single-shot control, each time or once.

Three more bits of that word are of the debug events
([armv7m.md](frontend/armv7m.md#breakpoints-and-debugmonitor)). Bit 27 has the JIT's side made an
event at a time, as a breakpoint has it, and the other by the interpreter's loop: two ways of
running one program, which have to end alike. Bits 28 and 29 turn DebugMonitor on for both, with a breakpoint in the program and with
steps; its handler is one more piece of random code.

`fuzz-armv6m-jit` has a Cortex-M0+'s trace buffer on the bus, in place of them: r7 has its
address, so that the program reaches it, and bits 15 to 27 of the configuration word turn it on
and say how large it is, where it stops and where it is written, over the code among others.
The buffer is in RAM and its registers are compared, so a packet that one backend writes and
the other does not is a difference. In four processes of 240 s, 55,586 inputs, 52,180 of them compared and none that differs; a
block that goes on behind the store that turns the trace on is found in 13 s. The first
44,729 had said nothing: the bits went through the mask of what the core has, and no input
had the buffer.

`fuzz-armv8m-tz-etm-jit` and `fuzz-armv81m-tz-etm-jit` are the same for an M33 and an M55,
with their Security Extension. The configuration words of those two have no bit left, so
the trace's is one more, the last, and the targets are of their own: the inputs that
`armv8m-tz` and `armv81m-tz` have saved mean what they did. `scripts/fuzz.sh` seeds them
with the same programs, each under seven traces.
The first minute of each found a branch that the interpreter's ETM took for none; corrected,
390,690 inputs of 400 s in five processes each found nothing of the trace, and an index past
the FPU's registers. One input was stopped by the watchdog's 10 s: 15,200 translations under
a sanitizer for as many block entries, 9 s alone and 8 s with the trace turned off.

## What each compares, and may differ in

Every register, the state, the status and system registers each core
keeps, and all of data RAM. Then, per target:

- **RV32.** mstatus is compared whole, FS included. FS was allowed to
  be dirtier under the JIT -- the spec permits tracking it imprecisely,
  and the JIT marked every block holding an FP operation Dirty on every
  exit -- until a program cleared one FS bit and saw Clean against Off,
  with FP traps differing after. Both backends now mark it where the
  state changes, so it is exact (below). Not the run's own instruction
  count, which is budget bookkeeping; minstret is compared. Built with
  the vector unit (`scripts/fuzz.sh SECS rv32-vec`, build/fuzz-vec), the
  32 vector registers a word at a time, `vl`, `vtype`, `vstart`, `vxrm`
  and `vxsat` too, every register starting from a pattern no operation
  leaves -- the JIT's inline vsetvli and `EMU_IR_VOP` against rv_vec.c.
  Its seeds are `seeds/rv32-vec-jit/` (a strip-mined loop, every width
  and grouping, the helper between lowered operations, vl 0 and a kept
  vl, the averages and multiply-adds under a vxrm that changes between
  trips, masked operations and merges under four masks, reductions and
  strided accesses, the widening sum from e32 that is reserved) and
  vecbench's text. `rv32-v` is the same with the whole of V built in
  (build/fuzz-v), and two seeds more in `seeds/rv32-v-jit/`: elements of
  64 bits between narrower ones in a block, with the fractions of a
  register that ELEN 64 alone has, and each kind of access of a
  doubleword, the last leaving RAM. Its first seven minutes, 124,830
  inputs compared, had no divergence. The averages' seed finds vxrm dropped from the block's context
  in 10 s.
- **ARMv7-M.** The flags translated code keeps in four words are packed
  into xPSR before comparing. The core's own retired count is compared,
  because SysTick counts it -- though SysTick itself cannot be enabled
  (below).
- **G4MH.** The reservation tracker is the frontend's, by PE id, so the
  side about to run is registered as PE0 -- a core's own store must
  break its own reservation.
- **PowerPC.** A run that ends in the decrementer's, the fixed-interval
  timer's or the watchdog's slot is not compared. A guest's own start-up
  arms the decrementer, and the interpreter takes it on the instruction
  it expires on while the JIT takes it at a block boundary -- permitted
  for an asynchronous interrupt, and everything after differs by that
  much. Every handler stops the core one instruction in, so where it
  stopped says which interrupt it was (`fz_asynchronous`; the stats
  line counts them).

- **68000. Nothing is set aside**, and nothing may differ: not a clock
  period, not when a device is read, not which instruction an interrupt
  comes before, and not what a program that writes over itself then runs.
  With deadlines on, the core's state at each is compared too, so a
  program that never ends is as good as one that does. SR is stored after
  the program, because what ends it, `STOP #$2700`, writes the flags.
  `-DM68K_BOARD_CODE=1` in `CMAKE_C_FLAGS` is the same against the way a
  board tracks rewritten code. 2026-12-23: 216,827 inputs, then 143,000
  with SR stored, about half of them the board's way, none different after
  the one below.

The smoke tests (`fuzz-<isa>-jit-smoke`) require the stats line to show
runs compared *and* blocks translated: a harness whose runs never
finish, or whose JIT declines everything, passes every input and tests
nothing.

## Devices and interrupts

Each target maps its frontend's own interrupt controller, a separate
instance per side, through `fz_dev_t` in the harness, which sits between
the bus and the device and only watches:

| target | mapped | how a program raises an interrupt |
|---|---|---|
| RV32 | the CLINT at `0x0200_0000`; `mtime` does not advance | `msip`, or `mtimecmp` at or below `mtime`; `mie` starts with both enabled |
| ARMv7-M | the System Control Space: NVIC, SCB, SysTick, MPU | NVIC_ISPR, STIR, ICSR's PendSV and NMI bits |
| G4MH | INTC1 (SELF and PE0's window), INTC2, the IPIR | a channel's EIRF, or the core interrupting itself through the IPIR |
| PowerPC | the core's INTC, both vector modes | the eight software-settable sources (SSCIR) |

Two things a device write can do are allowed to come out differently on
the two backends, and the wrapper notices both as they happen. Either
sets the run aside, finished or not, before anything is compared --
the stats line counts each:

- **make an interrupt deliverable at once.** The interpreter takes it
  before the next instruction; a JIT when the block returns to its
  dispatcher, or later across a chain. The architecture allows either
  for an interrupt raised by a store. ARMv7-M's SYSRESETREQ is the same
  case.
- **change what a translated block assumed, where the architecture
  defers the change to a synchronising instruction**: ARMv7-M's CCR trap
  bits and MPU, which move the JIT's generation and are in force from
  the next ISB.

What stays comparable is an interrupt made deliverable by an
*instruction* -- an enable, a lowered mask, an exception return --
because every translator declines all of those (RV32's CSR writes and
MRET, ARMv7-M's CPS and MSR, G4MH's EI, LDSR and EIRET, PowerPC's
wrteei, mtmsr and the rfis). The interpreter runs them on both sides and
takes the interrupt at the same boundary, through the interpreter's
check or, after a fallback that ends there, the JIT's own -- which for
G4MH is a separate copy of the code (`g4mh_jit_take_irq`) that has
drifted from the interpreter's three times.

**SysTick cannot be enabled on ARMv7-M**, and no timer is mapped on G4MH:
the JIT counts time by the block, by design, and the G4MH timers count
time, which does not pass here. PowerPC's own core timers stay as they
were: a run that stops in their slots is set aside after the fact.

### Seeds

A compiled guest addresses a CLINT or an NVIC through constants the
fuzzer would take a long time to happen on, so each target starts from
hand-written programs that reach its devices:
`tests/fuzz/seeds/<isa>-jit/`. `scripts/fuzz.sh` assembles RV32's,
ARMv7-M's and PowerPC's (Book E, behind configuration word 1) with the
same cross toolchains the guests use; G4MH's are CC-RH assembly with
their binaries committed beside them, as the G4MH guests are, built by
`scripts/g4mh-build-seeds.sh` (`--check` compares).

**Run each seed alone before trusting it.** `FUZZ_SHOW=1` prints every
register the comparison read and how each side ended. Of the first 24,
one computed an address wrong and never reached its device; the first
check of ARMv7-M's seven read their code as the configuration word,
because `objcopy` writing to `/dev/stdout` truncated the four bytes
already there; and one did exactly what it was written for and found a
defect both backends shared (next section). And `fuzz.sh` first linked
them through the gcc drivers, whose default scripts have a `flash`
region that `0x2000_0000` is not in, so the first five-minute run was
seeded with nothing and its stats line said 0 of 37,617 compared runs
had touched a device. That count is in the line for exactly this.

**A mechanism random words reach by accident stops being reached when
it changes.** The computed jumps' stub ([jit/README.md](jit/README.md#computed-jumps-the-stub-emu_jit_ibtc))
was reached by no RV32, ARMv7-M or G4MH input, and by 36,000 PowerPC
ones only while every dispatch filled its table; once it filled only
after a miss, PowerPC's fell to 0 too. `calls-and-returns` in each
frontend's directory calls and returns round a loop, and the summary's
last field, "computed jumps sent on", says whether a run used the stub
-- 17,827 RV32, 24,313 ARMv7-M and 26,511 G4MH in 30 s, and 69 of the
PowerPC seed's 72 returns. Two mutants hold the x86-64 stub to it: its
context compare dropped, found by RV32's seed in 21 s, which turns the
FP unit off once before a return that lands on an f write; and its pc
compare dropped, found in 7 s only once `returns-sharing-a-slot.S` put
two return sites in one entry -- with every target in an entry of its
own, a stub that compared nothing still jumped to the right block.

### Dictionaries

The seeds show the fuzzer whole programs; a dictionary gives it the
words. `tests/fuzz/dict/<isa>-jit.dict` is a libFuzzer dictionary of
the instructions that reach a target's devices -- an address built in
a register, a store through it, a value, the enable the translator
declines -- and `scripts/fuzz.sh` passes it to every run
(`FUZZ_NO_DICT=1` leaves it out). The input is a configuration word and
the program, so an address is no use as bytes: it has to arrive as the
instructions that build it. RV32's, G4MH's and PowerPC's have the words
of a rewrite too -- load an instruction, change it, store it, sync, go
back.

Every token is written as assembly on the `#:` line above it, and
`scripts/fuzz-dict.py` assembles them with the seeds' toolchains --
CC-RH for G4MH -- and rewrites the bytes (`--check` compares, and
fails a token that would need the linker). The `.dict` files are
committed, as the G4MH seeds are. The tokens share the seeds'
registers, so that two dropped into one input compose, and each
dictionary's `#!taken` line names a sequence of them that takes an
interrupt: `fuzz-<isa>-jit-dict`, in the fuzz tree's ctest, composes it
(`fuzz-dict.py --compose`) and requires the run to be compared, to
touch a device and to take an interrupt. A harness change that moved an
initial register would leave every token valid and the dictionary
meaning nothing; that test is what notices. Dropping the enable from
RV32's sequence fails it. The `#!smc` line is the same claim about
rewriting -- a loop that adds to its own first instruction's immediate,
seven times -- and `fuzz-<isa>-jit-smc` requires the run to be compared
and counted as one that ran code it had rewritten. What they buy is
measured under
[Mutants](#mutants): reach, not finds.

### Reads of the image without a call

A translated block reads the image through a call until the guest has read
it 4,096 times (`EMU_JIT_ROM_ARM_AT`), and an input runs 20,000 instructions
at most: until 2026-12-25 no JIT fuzzer had run a block with that window in
it, on any frontend. What asked was a mutant, the window left whole where
half the image is the other Security state's, which 60 s did not find. A
fuzz build arms it after 16.

### A small code cache

At the host's own sizes a fuzz program never fills the code buffer, so
compaction and everything behind it -- eviction, chain unlinking, the
thrash fallback -- is never fuzzed. A fuzz tree configured with the
board's tables first reaches it, since `fuzz.sh` keeps a cache it finds:

```sh
CC=clang cmake -S . -B build/fuzz-small -DEMU_FUZZ=ON \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo "-DCMAKE_C_FLAGS=-DEMU_JIT_MAX_BLOCKS=256u \
  -DEMU_JIT_HASH_SIZE=256u -DEMU_JIT_BLOCK_RESERVE=512u -DEMU_HOST_JIT_CODE_BYTES=8192u"
FUZZ_BUILD=$PWD/build/fuzz-small scripts/fuzz.sh 300 rv32
```

The stats line counts compactions and pcs given up, which is what says
it did: five minutes of RV32 made 188,272 compactions and gave up on
799 pcs, and found nothing.

## More than one core

G4MH and PowerPC can give each side a second core, chosen per input by
bit 11 of the configuration word: both cores run the same program, each
on its own bus over shared memory, and a core gives way only where it
parks -- WFI or halt -- never at a budget or a block boundary, so both
backends interleave the cores identically. A parked core runs again
when something wakes it; the run ends when a whole round retires
nothing (`fz_run` in the harness).

What it is for is the JIT's one table of blocks, which every core on a
thread shares -- as `--serial` and every board with more than one core
share it. A block one core built is found and run by the next, under
whatever that block took from the core that built it.

| | the second core | reached by |
|---|---|---|
| G4MH | PE1, with its own MPU, INTC1 and local RAM, and its stack in that local RAM through the SELF window -- one address, a different memory on each PE | `scripts/fuzz.sh SECS g4mh-smp`: `fuzz-g4mh-jit` built with three PEs, in `build/fuzz-smp`, because G4MH's translated stores are built differently for one PE and for several |
| PowerPC | core 1, with its own INTC; both marked as running together, so stores take the path that breaks the other's reservation | the default build, which has two cores |

PowerPC's cores cannot reach each other's INTC, so a parked core stays
parked; what its second core exercises is the blocks, the reservation
path and the shared memory. A G4MH PE can wake the other through the
IPIR (`pe1-wakes-pe0`).

## The IR, with no frontend

`fuzz-ir` (`tests/fuzz/fuzz_ir.c`) builds IR blocks itself, from the
input, rather than through a translator, and runs each three ways from
one initial state:

| run | what | a difference from `want` means |
|---|---|---|
| `want` | `emu_ir_interp` on the block as built, before any pass | -- |
| `opt` | `emu_ir_interp` on the block after `emu_ir_optimise` | a pass is wrong |
| `got` | the optimised block lowered to x86-64 and called | the lowering is wrong, if `opt` agrees |

`EMU_JIT_DIFF` runs the reference on the *optimised* IR, which cannot
see a defect in a pass -- the zero-register forwarding passed it
([lessons.md](lessons.md)). Here the reference runs the block before any
pass touched it.

`EMU_IR_AESSB` and `EMU_IR_CLMUL`, which x86-64 lowers with AES-NI and
PCLMULQDQ where the CPU has them, are built in the slot `POPCNT` had:
declined by both hosts, it built nothing, and taking it over leaves every
saved input that does not land there decoding as it did. A `clmulr`
shifted by 32 was found at input #243.

The machine is made up, and small on purpose: sixteen registers, a flag
word in one of three layouts (low bits, ARM's N Z C V at the top, none),
eight FP registers held 64 bits wide so the NaN box means something, a
page of RAM, a page of read-only image, a four-byte device whose reads
count and whose writes are logged -- so an access deleted or repeated
shows -- and four helpers which between them read the registers, the pc
and the flags and write a register and the flags. The input chooses
whether r0 reads as zero and whether r15 *is* the pc, as on ARMv7-M, and
how memory is reached: through the target's load and store, the RAM
window whole or in part, the image window, or a four-entry data TLB
with RAM writable or not, and the store guard up or down. Compared:
every register, the flags, the pc, the FP registers, all of RAM, the
device's count and log, every helper call in order, the trap and the
pc it was taken at, and the retired count.

It builds only what the contract in [emu_ir.h](../include/emu/emu_ir.h)
allows, in the orders the frontends use, since anything else would
report a difference no translator can cause. Each instruction writes the
pc first and retires before any exit (a back edge that retires nothing
loops for ever, in compiled code too); a divisor is never zero or -1; a
predicated load's result is selected away with a mask, as ARMv7-M's IT
blocks do. It asks `emu_ir_can_lower` exactly where a frontend would,
and not otherwise -- its default is false, so asked about ADD it says
no. SELECT is left out: no backend lowers all of it and no frontend
emits it. POPCNT and ROTL with a register amount were too, until the
68000's multiply and rotate had x86-64 lower them.

```sh
scripts/fuzz.sh 600 ir     # its regressions are tests/fuzz/regressions/ir/
FUZZ_SHOW=1 build/fuzz/tests/fuzz/fuzz-ir crash-...   # print the block, both ways
```

What it found, in its first hour -- all three by fuzzing from nothing:

| defect | where | held by |
|---|---|---|
| a NaN result was the host's -- 0/0 is x86's 0xFFC00000, and a NaN operand's payload came through -- where both lowerings produce the canonical 0x7FC00000 | the IR **interpreter**, `interp.c`; the rule is in `emu_ir.h` now | `ir/fdiv-nan-not-canonical-in-reference` |
| NEG computed `-(int32_t)a`, undefined for INT_MIN; the Thumb-2 lowering's ADDI had the same expression (by reading, not run) | the IR **interpreter**; `thumb2/ir_lower.c` | `ir/neg-int-min-undefined-in-reference` (UBSan) |
| **a read of the register that is the pc was forwarded across a SETPC**, giving the old pc; and `pass_dead_puts`, seeing no read of it left, deleted the SETPC as overwritten. `emu_ir.h` says a guest register may be the pc; no frontend reads it twice across a SETPC today -- ARMv7-M reads r15 only straight after a helper -- so it waited for the next one that did | `pass_reg_traffic` | `test_pc_register_not_forwarded_across_setpc`, `ir/pc-register-forwarded-across-setpc` |

After the fixes, ten minutes on four workers (`-jobs=4`), from the
regressions: 5,658,718 blocks built, 5,595,340 compared, 63,378 not
lowered; 1,279,298 ran their body more than once and 1,523,363
trapped; 10.1M helper calls and 13.2M accesses through the
target's functions, 907,097 of them to the device. The passes elided
10.6M reloads and 10.5M stores, folded 3.0M constants and 1.9M
displacements and merged 28.1M retirements -- and formed no
multiply-accumulate, below. Nothing found.

Mutants (`scripts/fuzz-mutant.sh 120 ir ...`), each a defect this tree
has had or a guard a lowering keeps, all found:

| mutant | where | found |
|---|---|---|
| the zero register forwarded, as before 2b35810 (`reg_is_zero` answering no) | `pass_reg_traffic` | by fuzzing, 3 s |
| a load not an observer, so a PUT before a faulting load is dropped (riscv-tests' `ma_addr`) | `op_observes_state` | by fuzzing, 4 s |
| a load counted pure, so an unread one is deleted (the device read `pmpsm_cfg_A_tor_zero` caught) | `op_is_pure` | by fuzzing, 3 s |
| RETIREs merged across an observer, so an early exit is charged for what it skipped | `pass_merge_retire` | by fuzzing, 4 s |
| a helper not an observer of the pc, so the SETPC before it is deleted | `pass_dead_puts` | by fuzzing, 3 s |
| an address fold that replaces the displacement instead of adding to it | `pass_fuse` | by fuzzing, 4 s |
| a store probing the data TLB with the load tag, so a read-only page takes it | x86-64 `emit_inline_guard` | by fuzzing, 6 s |
| the window guard bounding the last aligned slot instead of the last byte | x86-64 `emit_window_guard` | by `ram-window-last-byte-held`, 3 s; not by 120 s of fuzzing without it |

The last is the same test as the right one whenever a window's size is
a multiple of four, and the bytes past a window are the same either way
when it is part of a larger buffer -- so the machine has a mode with
4,093 bytes of RAM ending where its buffer does, and the input that
loads across that end is kept, since fuzzing did not build it in two
minutes.

What it cannot see: the FP exception flags, which the reference does not
compute; FSQRT and FMA, which it declines; the Thumb-2 lowering, which
needs a board -- where its corpus is replayed (below); and `pass_mac`,
which forms a multiply-accumulate only where the backend lowers one,
and x86-64 does not.

### The IR corpus on the board

`scripts/ir-board.sh` takes the corpus fuzzing built on the host
(`build/fuzz/corpus/ir`), links it into a firmware of its own with
`fuzz_ir.c` compiled for Thumb-2 (`EMU_IR_BOARD`; `tests/ir-board/`:
start-up, the UART, a packer), flashes it and reads what it prints:
every input built, interpreted as built and as optimised, lowered to
Thumb-2, called and compared, by the same code as on the host -- the
reference and the comparison are the host's exactly, and only the
lowering differs. The F746 runs at its reset clock with the caches off,
so what was emitted is what is fetched; a difference is printed whole
and the next input runs, and a block that faults stops the run with the
case named (`FIRST` resumes past it).

The first run (2026-11-14): 3,574 inputs, **3,263 compared and none
different**, in 71 s -- 839 looped, 654 trapped, 8,792 helper calls --
with 305 that Thumb-2 does not lower and x86-64 does, which is this
replay's blind spot: a block the board refuses is compared only as the
passes made it. The XOR lowering made ORR, the replay reported 87
differences; restored, none.

**With `EMU_IR_VOP`** (2026-11-14): fuzz-ir builds the op within its
contract -- every operation, width and form the host lowers, groups of
1 to 8 each starting a group, vl at most the group's elements and often
a register's edge -- on 32 vector registers in its cpu, compared a word
at a time. On the host it finds the SSE tail mask a byte late at input
#187. Its corpus on the board, 4,656 inputs: **4,199 compared, none
different**, in 119 s; with Thumb-2's mask read a byte off, 274
different, the VOP blocks among them named in the dump.

**And `EMU_IR_VMEM`**: a whole group or part of one, in RAM, at its end
give or take four bytes, or anywhere, through a reference helper that
moves vl elements a byte at a time by the target's own accessors -- and
leaves nothing else a comparison can see: the first version logged its
call, and the inline copy, which makes none, was reported as a
difference. On the host 686,611 blocks compared clean in five minutes,
and the window check 4 bytes loose was found at input #1895; on the
board 4,938 compared clean, and the same mutant gave 21 differences.

**And `EMU_IR_VOPM`**: half the generated vector operations masked,
the mask register outside vd's group, and merges among them. Two
minutes on the host, 265,853 blocks compared clean, and the x86 mask
not ANDed into the tail's found at input #3968. The corpus on the F746,
8,658 inputs clean in two halves; Thumb-2's byte spread a bit off, 72
different in the second half, and its mask not ANDed in, 306 and 317.
Among the `rv32-vec` seeds, `masked.S` makes a masked operation allowed
to write v0 -- reserved, which the interpreter refuses -- a difference
in 5 s; two minutes of `rv32-vec`, 6,997 programs compared clean.

**And `EMU_IR_VRED`, `EMU_IR_VMEMS`** (kinds 20 and 21): a reduction of
any operation, width, group and mask, vd and vs1 anywhere and vd at
vs2's start a quarter of the time; a strided access whose stride -- from
a table of 0, +-1, +-4, 16, -12, 3 and either side of the 2^24 bound, or
three random bytes -- is written to a register first and read back by
the reference helper from the register imm names, as RV32's helper
reads rs2. Two minutes on the host, 246,856 blocks compared clean; the
reduction's identity not filled found at input #1705 and the stride
never added at #186. On the F746 the corpus, 10,370 inputs, found the
Thumb-2 loop's exit for vl 0 patched as an unconditional branch (263
different in one slice), then ran clean. The rv32-vec seed
`reduce-and-stride.S` first reserved its widening sum from e32 in the
middle: the trap ended the run there, and `FUZZ_SHOW=1` said 30
instructions of 52 had run -- the vl-0 case and every strided access
after it never had. A seed takes one trap, at its end; the reserved
sum is `wide-sum-e32.S`'s now. Each translator mutant tried -- the
reductions' operations swapped, the helper's rs1 and rs2 swapped --
diverged in 5 s.

**And `EMU_IR_VFOP`** (kind 22, 2026-11-17): any of the fifteen
operations under RNE, groups of 1 to 8, vs2 at vd half the time, the
mask register anywhere outside vd's group, the scalar a special value or
a value of the block's, and before it, half the time, a `vmv.v.x` of a
special value -- a zero, a subnormal, the largest finite, an infinity, a
quiet or signalling NaN -- into one of its groups. The reference is C's
floats (`f_vfop`), on the host's FPU as the lowering is: it sees which
operand is which, the mask, vl, the fused forms' signs and the NaN, not
the rounding or the flags (integers, rounding and flags since 2027-01-01,
[below](#vectors-of-floats-and-their-flags)). Two minutes on the host, 249,932 blocks
compared clean; SSE's reversed subtract not reversed found at input
#8053, the mask not ANDed in at #220. The corpus on the F746, 14,457
inputs in four slices, clean; on its first slice the fused product's
sign inverted gave 131 differences, a reversed subtract 64, the mask's
sense inverted 167.

**And the masked widening and narrowing forms**: kind 17 masks them as
it does the rest. `masked.S`'s first masked widening ran under a mask
from `vmsne.vi v0, v9, 0`, and v9's reset pattern has no zero element:
every bit was set, and a mutant ignoring the mask was found only by
fuzzing. Its mask is `0xA5` in every byte now, and the same mutant
diverges in 6 s from the seed. Thumb-2's masked widening is reached by
no corpus input at all; `tests/guest/vecmask.c` tests it on the board.

**And Zve32f**: the `rv32-vec` build has the vector unit's floating point
too, and `fp-arith.S` reaches it -- FS on, frm changed between blocks,
special values by integer moves, conversions at SEW 16, a reduction into
an f register, and last an invalid frm. Every one is the helper's call
under the JIT, so the fuzzer holds the call and the state around it,
not the arithmetic, which the probes hold to Spike. Two minutes, 7,409
compared clean.

**And every rounding mode**: kind 17 draws a mode for the averages and
the clips, and a narrowing count of 0 to 3 half the time. It is not
enough for the clips: a random word shifted a few bits saturates, which
hides the rounding, and neither the corpus nor 300 s of fuzzing at a
mutant found an input telling rne from rnu for the signed clip to 16
bits. `tests/guest/vecround.c` is that test instead, ties by
construction, on both host backends and the F746. The rv32-vec seed
`rounding-modes.S` runs each mode's averages and clips.

**And the relation itself (2026-12-06)**: half the time kind 17 moves one
value below 256 into the whole of a narrowing's vs2 group first, and for
a `.wv` form one count of 0 to 3 into vs1's. The `.wx` signed clip's
rne term dropped, not found in 120 s of a fresh run without it, diverges
in 63 s; x86-64's new `.wv` one in 85 s, where the small counts alone
found nothing in 120 s -- the values still saturated.

The corpus outgrew the replay's flash during these sessions -- 7,086
inputs, 1,015,565 bytes packed, the link 29,484 bytes over -- so
`ir-board.sh` given no slice runs one as large as `IR_BOARD_MAX` allows
(700,000 bytes) after another, and is clean only if each is.

**What the blocks not compared were (2026-12-06).** "Not lowered" was
one count, and the replay's 3,154 of 24,237 read as Thumb-2 refusing
what x86-64 lowers. fuzz-ir splits it now by the lowering's own account
of each refusal (`emu_ir_refused`, beside the `unkept` count of broken
promises): an operation refused that `emu_ir_can_lower` declines too, a
broken promise, the code buffer full, or a table of the lowering's own,
the 64 exits a block may have -- and counts the refusals by operation.
The first instruction `emu_ir_can_lower` declines is not the answer:
its default declines everything unlisted, `CONST` among them.

- On the board, every refusal was `BSET`, `BCLR`, `BINV` or `BEXT`:
  2,945 blocks of Zbs's IR operations, which Thumb-2 refuses and no
  frontend emits (RV32 open-codes Zbs because of it). The generator
  drew them there regardless; on the board it no longer does.
  **Nor did it draw any plain operation there from that day to
  2026-12-31**: the four were the last cases of a switch whose first
  sixteen, ADD to ZEXT16, fell into the same `return`, and the "not on the
  board" was for all twenty ([below](#a-replay-with-no-add-in-it)).
- On the host, 634 of 718 were x86-64 refusing a memory bit operation
  (`BITOP_*`) on a target with no Z to report the bit in -- as it
  should, and which `emu_ir_can_lower` cannot know: no frontend without
  flags emits one, and the generator drew them on such targets. It
  draws them only where the target has the flag now.
- Neither backend broke a promise: 0 unkept on either.

Since: the host compares 24,154 of the corpus's 24,238 inputs, the
board 25,044 of 25,294, none different; what neither compares is size
-- 84 and 185 blocks past the 64 exits, 21 past the board's 32 KB of
code.

**And 111 of the board's 185 were not the exits** (the same day). "Past
a table of the lowering's" is every refusal the lowering did not
report -- the exit table, and also a pooled `LDR` whose literal ended
up beyond its 4 KB reach, which refuses the block the same way. The
pool comes down once its oldest load is 3 KB back, leaving 1 KB for the
IR instruction being lowered, and an m8 vector operation is more
([backend/thumb2.md](backend/thumb2.md#from-bytes-and-to-bytes)). With
the vector lowerings checking the pool between words, and lowering the
forms from and to bytes, the replay compares 25,153 of 25,294, none
different: 74 past a table, 23 past the code buffer.

**The vector compares** (`EMU_IR_VCMP`, 2026-12-12) are fuzz-ir's 24th
kind, drawn on the byte 252 -- a single-precision vector operation's
before, which none of the regressions is -- with vd where the IR lets
it be: the mask register, a source's first register, or any register
outside the groups. 300 s on the host, 608,424 runs, none different;
`rv32-vec` 27,864 with the frontend's translator emitting them. The
corpus grew to 26,195 inputs, 389 of them building a compare, and the
replay on the F746 compares 26,048, none different: 80 past a table,
23 past the code buffer. Replayed through those 389 alone, the 8-bit
GE bit taken one place up differs in 50, and the mask ignored in 46.

**What is done with a mask** is kind 25 (2026-12-23), on the bytes 249 to 251: the mask logicals,
`vcpop` and `vfirst`, `vid`, `viota` and the compares of floats. The
nine regressions of the time build the same blocks.

Its first form drew each thing apart -- a width, a group, a vl, whether
the mask is made sparse, how many of its words are clear -- and 242,102
inputs were clean. Then the mutants: an x86-64 `vfirst` one short past
bit 63 lasted a minute unfound, and the F746's replay of the 504 inputs
grown for these missed a `vfirst` that counted every word from 0. Each
needs all of it at once: 128 elements, all active, the first word clear.
Coverage cannot help, since it does not see into compiled code. **One
byte asks for the whole relation now**, and the first of the two falls
at input 114,740; likewise a compare of quiet NaNs alone.

**The FP flags were not compared.** Two more mutants survived that --
`VCMPE` made `VCMP`, and the block no longer known for one with FP, so
its flags never harvested -- over 14 inputs made to show the first. The
harness kept `fe` and left it out of `same()`, with a comment saying so:
the reference does its arithmetic on the host's FPU and reports no
flags. A compare's one flag it can have exactly, and a block whose only
FP is compares is held to it (`fe_exact`). On x86-64 the mutant that
compares the inactive lanes too, which changes nothing but NV, is found
at input 54,125. The flags of `EMU_IR_VFOP` are `test_lower_vfop`'s and the
guests' still -- until 2027-01-01, when it had them as well
([vectors of floats](#vectors-of-floats-and-their-flags)).

`regressions/ir/vfirst-first-bit-past-word-1`,
`vfcmp-inactive-lane-raises-nv` and `vfcmp-ge-of-a-quiet-nan` keep them.
The whole corpus, 28,026 inputs in seven slices of 107 s, then replayed
on the F746 with the flags compared: 27,863 compared, none different, 49
declined by the reference, 89 past a table, 25 past the code buffer.

**What a compiler emits** is kind 26 (2026-12-23), on the bytes 246 to
248: element 0 in and out, the floating reductions, and `EMU_IR_VFN`'s 33
functions, their groups disjoint or meeting where the specification lets
them. With it `EMU_IR_VFOP` draws the minimum, maximum, sign operations
and conversions, and `EMU_IR_VMEM` groups of 2 to 8 bytes and masks. The
float operations and the reductions' minimum and maximum have their
flags compared: the reference is `vf_ref.h`, which works on the bits,
where C floats have none to give. The twelve regressions of the time
build the same blocks; one had not, and the draw was narrowed.

**Its first find was its own**: AddressSanitizer stopped it at a
`vrgatherei16` of bytes at LMUL 8, whose indices would be sixteen
registers. The translator refuses that and the unit test had drawn it
too, reading past its own file for as long as no sanitizer looked; the
contract says "no group is past the file" now (`emu_ir.h`). After it,
433,037 runs and, with the masked accesses, 360,736, none different; the
F746's replay of the whole corpus, 31,266 inputs in seven slices:
31,115 compared, **none different**, 49 declined by the reference, 102
not lowered.

**And said nothing of what it had not asked.** The generator asks
`emu_ir_can_lower` first and draws something else on a no, as a frontend
keeps its helper. The F746's backend declined every minimum and maximum
-- its gate was a macro GCC does not define -- so the clean replay above
holds none, in 633 inputs that build one on x86-64. The report ends now
with what was left out, by operation and by aux (`can`, "left out, not
this target's"), on the host and on the board. Read it before believing
that a new operation was replayed.

**And a count was always a constant** (2026-12-28). The vector kinds set vl by
an immediate, so the optimiser knew it, and every "is vl the whole group?" that
Thumb-2 asks at run time -- and the call it takes when it is not -- was in no
input. The first byte of an instruction at 240, 241 or 242 is now a vector
kind whose count, address and scalar come from registers (`g_rt`), the count
drawn beside the group's, one in three a conversion to sixteen bits. The
streams of the older inputs are read as before but for those three bytes.
The corpus grows by what the *x86-64* lowering covers, which has none of those
paths, so `tests/ir-board/draw-vectors.py DIR COUNT [SEED]` writes inputs that
are mostly these, for `ir-board.sh DIR`. Its first 1,500 found one defect, in
four of them (a group of two bytes stored as a word,
[backend/thumb2.md](backend/thumb2.md#a-whole-group-in-line-the-rest-at-the-blocks-end)).
What fuzz-ir found was in itself: a value planted in vd as if a narrowing's
destination were as large as its source, past the end of the file.

**The replay's firmware is built by a test** (`ir-board-builds`,
`IR_BOARD_BUILD=DIR`): it is the one that CMake does not build, and for a day
it did not compile, an option of the JIT's having become CMake's to define.

**What the corpus could not ask, written by hand** (2026-11-18): the
Thumb-2 lowering's lazy guest pc was clean over 14,457 inputs, and two
of its four mutants went unseen -- no input looped back into a block
that reads the pc (`h_peek`) before writing it, or put r15 while a pc
was pending. The host's lowering stores the pc eagerly, so fuzzing on
the host cannot grow the inputs that tell the two apart. Written to
the generator's byte layout and checked with `FUZZ_SHOW=1`,
`regressions/ir/lazy-pc-loop-back` and `lazy-pc-put-r15` each find
their mutant on the board.

**The loop kernels** (docs/jit/autovectorisation.md): random words never
spell a loop a kernel takes, so the second configuration byte from 240
up builds one -- a 16-bit dot product (240-247) or a byte loop (248-255)
-- with its parameters drawn where the kernel's checks decide: elements
signed, sign-extended, byte-swapped or unsigned; strides constant or a
register shifted; a back edge on a pointer or a counter, an end exact or
not; source and destination overlapping a few bytes either way; the NUL
anywhere; arrays at the window's end. Every kind is on in fuzz-ir
whatever the default. It found the kernel's one defect in minutes (an
iteration left to the body that trapped), and six mutants of eight; a
seventh was equivalent, a change no input can show, and the eighth, the store guard ignored, was invisible
to its model target, whose slow-path store was the same write (since
2026-12-24 that store lowers the guard, as one drops a reservation, and an
inlined one that did not ask leaves it up) --
`seeds/rv32-jit/reservation-across-a-kernel.S` finds it in 5 s through
RV32's reservation. The seed's first version reserved the word the
loop's first iteration writes, which runs in the block before the one
with the kernel, so the reservation was gone before the kernel ran.

**ARMv7-M's flag word** (`flags_arm_carry`, docs/frontend/armv7m.md):
four of fuzz-ir's sixteen targets have ARM's carry and r12 for the flag
word, so SETF and GETCOND meet GET and PUT of the same word. They took
half the inputs of the ARM layout, which no regression input used. They
found a fault in fuzz-ir's own model at once: `h_vmems` read its stride
register as `r[n]`, where the IR's GET went through `reg_offset` -- on
these targets the flag word -- and the inline path and the helper
disagreed (`regressions/ir/vmems-stride-in-a-moved-register`). Seven
mutants of the new IR (ARM's carry in the reference, x86-64's SETF and
GETCOND; the forwarding, dead-store and dead-flag passes ignoring the
flag register; MI forwarded as GE) were found in 5 to 59 s, and four of
the translator (CS and CC swapped, a shifter carry clearing V, IT flags
not chosen against the old, an add's flags as a subtract's) by
fuzz-armv7m-jit in 5 to 11 s.

**The mapped dot product**: `build_dot` draws a map after everything it
drew before maps existed (an input ending there reads 0 and keeps its
meaning) -- none, one chain or two multiplied, up to four of the
fourteen operations each, shifts past 31 and constants with no
immediate form among them -- and the order of the two factors, on a
bit of the trip byte nothing read (ARMv7-M's `mla` puts y first, which
the recogniser refused). And last, a sticky overflow bit: the sum's
signed overflow ORed into r7 at any position, the shift emitted even at
0, sometimes with a mask one bit off that must keep the scalar body.

**A flag word that holds the flags alone** (`flags_alone`): fuzz-ir has
eight more targets, k_targets[16..23], ARMv7-M's shape and G4MH's (the
APSR's places, a borrow for C), chosen on a bit of `cfg2` no regression
input with either layout sets -- `vmems-stride-in-a-moved-register`
keeps its register on the flag word. On those the bits beside the
flags are undefined -- Thumb-2 stores the host's Q and GE there -- so
the word starts with junk in them as often as not, `h_poke` flips
some, and the comparison and `h_peek`'s hash read the four alone
(`flags_seen`): a reader that looked beside them would differ. The
G4MH fuzzers pack the flags after a run, as the frontend's run op does. Four mutants of the C kernel's map and the
recogniser's chain (a shift masked to four bits, a rotate the wrong
way, the second chain dropped, a chain taken outside in) were found in
6 to 35 s; `test_loop_shape` holds CoreMark's map operation by
operation.

**Spans** (`EMU_IR_SPAN`, 2026-12-24) are its 28th kind, first bytes 243
to 245: 4 to 253 bytes, any alignment, a load or a store, at an edge of the
RAM, the image or the device or up to seven bytes to a side, then up to six
accesses in it. **Fuzzing alone hardly builds one**: of the 3,419 inputs a
minute left, 45 held a span, and the board's replay of them all said little
about it. 720 were written to `build()`'s layout instead, every one with a
span, and run on both hosts:

| changed | x86-64: of 720 | Thumb-2: of 720 |
|---|---|---|
| the window's bound, one more | 3 | 3 |
| the page's bound, one more | 5 | -- |
| no bound but the page's size | 12 | -- |
| the alignment not asked, or only for a halfword | 15, 6 | 32 |
| a store looking up the TLB's load tag | 10 | -- |
| the store guard not asked | 14 | 6; none of either before the guard was made visible |
| the target's NULL not stopping the block | over 40 | 494 |
| the address not kept in its slot | over 40 | 56 |

Six of them are regressions (`regressions/ir/span-*`), one for each check.

**PowerPC's CR as eight fields**: fuzz-ppc-jit compares the eight
fields. Of six mutants, three were found by it (a bit within a field
reversed, the CR-logical bit, mtcrf's nibble) and three were not --
mfcr's order in the translator, the pack's, the multiple-volatile store
of CR -- because random words rarely spell mfcr and never the VLE
multiple-volatile forms, and CR starts at zero. isatest covers all
three, and printed `FAIL` for them while its ctest passed: the tests
matched only the end marker (83115b8). Found by it now.

**Mutants of the lowering, one at a time** (`scripts/ir-board-mutant.sh
FILE OLD NEW`, from a worktree): ten of the changes the dumps led to
(2026-11-18) -- G4MH's flags without the borrow (149 inputs different)
or with runs merged across the guest's order (1,106), CMN taken as CMP
(21), r0 forwarded after it was overwritten (141) or its store skipped
when the left operand used it (108), BIC's mask as AND's (11), SETCC
forwarding r0 after zeroing it (25), ORN's as ORR's (30), a load through
the wrong base register (a fault) -- and one not found: an ADDI by a
negative constant beyond ADDW's 4,095 lowered as SUB of the negation,
which no corpus input holds. Written to the generator's layout,
`regressions/ir/addi-negative-past-addw` (0xDEADBEEF plus 0xFFFF0000)
is clean on the board and finds it. The driver's first version stacked nine
mutants in one file (docs/lessons.md); it restores before it prints
now.

### The same replay with no board

`scripts/ir-guest.py EMU [CORPUS]` (2026-12-31) makes a guest of that
firmware: `EMU_IR_GUEST` in `tests/ir-board/main.c` changes the UART for the
one address a host's console has, and the end for a `BKPT`. Compiled for the
M7, the M33 and the M55, it is cut in slices of 100,000 bytes of inputs, and
they run side by side on the emulated core of each. What a slice says is what
the board does; a line a core sums them, and the exit status is 0 only if
every input that was given was reached and none differed.

**The whole corpus, 31,266 inputs, with 1,000 of `draw-vectors.py`'s, 1,000 of
`draw-exits.py`'s and the regressions** (2026-12-31, with the generator below
put right):

| core | given | compared | not lowered | differ |
|---|---|---|---|---|
| M7, M33 | 33,273 | 33,128 | 92 | **0** |
| M55, with Helium's lowerings | 33,273 | 33,136 | 84 | **0** |

And on the F746 itself, the corpus in seven slices of two minutes: 31,266
given, none different.

The rest are blocks that the reference declines, as on the host. The M55's is
the first corpus that Helium's lowerings have had: the N6's checks were
guests.

What it is weaker in than the F746 is said in the script: the frontend that
runs what was emitted is ours as well, so a misreading of the architecture
which it shares with the lowering passes here. It is held to three real cores by
[its own checks](frontend/armv7m.md). And of time it says nothing.

Interpreted is the way to run a corpus: each input's code is new, and
`--jit` spends its time translating what runs once. Three ctests
(`ir-guest-m7`, `-m33`, `-m55`) replay the regressions and 400 drawn inputs on
both backends; under 20 s each. `--mutant` is `ir-board-mutant.sh`'s question
and `--mutate` asks it of every line of a file, `mutate-file.py`'s mutants; a
block refused that was not is noticed too.

**A compare, a branch, the next compare** is what compiled code is made of, and
in the corpus a side exit is one byte in ten and its operands any two values.
`tests/ir-board/draw-exits.py DIR COUNT [SEED]` draws the relations: a branch
on the two values whose flags were set, on their result against nought, on a
condition read of the flags; then the same two again, the other way about, one
of them with another, against a number or its negation. The first way it was
drawn let 145 of 284 mutants of the lowering live that keeps the guest's flags
in the APSR (2026-12-31, 1,500 inputs), among them its taking the flags of
`a - 1` for those of `a - 0`. What was missing was in the draw, each time
found by asking how many inputs reached the line at all (a trap put in it):
numbers that no instruction can hold, and so were never folded; an add behind
another add; nought and the most negative, whose negation is themselves.

### A replay with no ADD in it

Two mutants would not die of anything drawn, so an input was written by hand
for each. On the host it built the block it was meant to; in the replay,
the same bytes built one without its ADD. `lowerable`, which asks what this
target has, had left every plain operation of two registers out of what a
board builds, since 2026-12-06 and in both kinds of replay: ADD, SUB, the
logicals, shifts and extensions came from the constants' and the
compares' kinds alone, or from none. 25,044 blocks had been compared so on the
F746, 5,816 and 32,272 since, all "clean", and nothing looked at what was in
them.

With it put right both mutants fell at once, and an input of 3,226 differed on
all three cores: a SETF kept for a later exit (`emu_ir_sink`) was made there
over a PUT of the flags' word that had come between. It was a defect of
that day's work and in no other version (`test_sink_flag_word`); the whole corpus is the
table above.

What keeps it: the report counts each plain operation in the blocks compared,
`ir-guest.py` adds the counts up, and a replay of 200 inputs or more with none of one
is not clean. With the old switch put back it names ten of the sixteen. For a directory
named on its command line, whose inputs may be for one thing, it says so and no more.

### Vectors of floats, and their flags

Helium's floats need a way out: it flushes subnormals, and what it doubts goes to a
loop of VFP's ([backend/thumb2.md](backend/thumb2.md#floats)). 37,140 blocks were
the same on the emulated M55, and few of them had gone that way: the generator puts one
special value in the first elements of a group, all alike, and what is worth asking is a
doubt that begins at a register that is not the first.

`tests/ir-board/draw-floats.py DIR COUNT [SEED]` fills the three groups of an operation
first: ordinary numbers, one or a few that are not, at a place, and ordinary ones again
under it. It is the third of `ir-guest.py --draw`'s. How many inputs differ with one line
broken, on an ordinary draw of vector operations, on the whole corpus and on this one:

| | of 1,262 | of 31,266 | of 400 |
|---|---|---|---|
| no way out | 21 | 494 | 60 |
| the loop begins at the group's first register | 7 | 20 | 15 |
| the mask not moved on with it | 5 | 34 | 9 |
| an equality of quiet NaNs taken at its word | 2 | 29 | 3 |
| the flags of the registers before it lost | 1 | 1 | 3 |
| FPSCR not put back | 0 | 4 | 2 |

Four of the last column's are kept (`tests/fuzz/regressions/ir/floats-*`).

The last two rows are with what follows. Before it they were nought but for one input, of
the 400. A register that
Helium calls an underflow and is none (an exact subnormal) leaves the flag set, and the
replay kept the flags of vector arithmetic and did not compare them: its reference was C's
floats, on the FPU that the lowering uses too, with no flags at all. Nor did `vecfp`
notice, on the N6 itself. So `vf_ref.h` does the arithmetic in integers now, answer and
flags, with tininess after rounding, and is held to the host's SSE and FMA3 over a million
cases (`test_vf_ref_arith`) -- which wanted a relation of its own, `(1 + k)(1 - k)` of the
least normal, to ask about a number that is tiny before it is rounded and not after.
Nothing else differed for being asked: the 31,266 inputs on x86-64, and VFP's loop on the
M7 and the M33, the F746's own M7 among them for the thousand of floats.

### A Cortex-M's own floating point

`EMU_IR_NATIVE` is an ARM guest's instruction run as itself on an ARM host
([backend/thumb2.md](backend/thumb2.md#the-guests-own-floating-point)). Three values of
the configuration's second byte in 256 have a target for it: its registers are singles, its
FPSCR a word beside them, and on one of the three that is ARMv8.1-M's, LTPSIZE in it and
4 half of the time. Kind 13 is up to four of them in a row there: arithmetic, comparisons,
conversions, an FPUT or an FGET of a register or of FPSCR.

- The reference is `vfp_ref.h`, in integers, over `vf_ref.h`: nothing of the frontend's
  arithmetic, nor of the FPU. ARM's underflow is of what was tiny *before* it was rounded,
  which only an answer of exactly 2^-126 leaves open, and a second fused multiply-add
  settles. All blocks have DN set and round to the nearest; the modes are `fpmix`'s, and the
  boards'.
- On a Cortex-M a call of the reference's function in compiled code is a difference too,
  unless it is for a double on a unit without: an instruction that is always called gives
  every answer right.
- Of Helium's, on the target that has them, `mve_ref.h` has a few of each shape that the
  operation's aux can say -- VADD, VBIC, VQADD, VADD.F32, VPSEL, VMVN, VMOV, VMLA, VDUP,
  two comparisons, three sums across a vector -- and every kind of VLDR, VSTR, VLD2 and
  VLD4. It asks which registers an instruction is given, which bytes it may write and what
  becomes of FPSCR; what each of the 118 computes is `vecmix.py`'s to ask, a guest of random
  blocks that both backends run, here and on the N6.
- `tests/ir-board/draw-native.py DIR COUNT [SEED]` draws for it, the fourth of `ir-guest.py
  --draw`'s: a third of the inputs over all of the registers, which the host's eight doubles
  cannot hold, and a third with nothing in between that makes the lowering forget them.
- **An input has to be read as it was drawn.** The draw's first version was one byte short in
  one instruction of each kind, and its thirty instructions were 2.5 when they were read:
  each replay "clean", and 83 of 385 mutants alive. Count what an input has, not only how
  many there are (`FUZZ_SHOW=1`).

Two differences were met on the way and both were the reference's: VNMUL negates a NaN as
it does a number, and `vf_ref.h` counted no exponent as large as a double's.


## Translation and protection: RV32

`fuzz-rv32-mmu` (`tests/fuzz/fuzz_rv32_mmu.c`) asks a question no other
target can: both of RV32's backends walk page tables and check PMP with
the same `rv_mmu.c` and `rv_pmp.c`, so a misreading there is agreed
with. Its reference is a Sv32 walk and a PMP check written from the
privileged spec, in 34-bit physical addresses, sharing nothing with them.

The input builds page tables in a page of RAM -- two roots, two
second-level tables, megapages and pointers, leaves naming RAM, a
read-only image, a device, nothing, or a page past 4 GiB -- and then runs
a sequence of loads and stores through `rv_hart_load` and
`rv_hart_store`, which is the whole chain: the data TLB probe, the TLB,
the walk, PMP, the bus, the data TLB fill. Between them it writes satp,
SUM, MXR, MPRV and MPP, PMP entries and PTEs, and fences. Each access is
compared on its cause, or on the value at the physical address the
reference computed, and after a store on all of RAM and the device's log.
And after every step **every data TLB entry is checked against what it
claims**: that each aligned access to its page at its table's privilege
is a plain access at the host address it holds -- a load, and a store if
it says so. The data privilege comes from MPRV, as a kernel's copy
routines get it, so the hart stays in M.

Where the spec lets an implementation be stale, the harness does what
software must: a global SFENCE.VMA after a PTE changes -- a store to a
page a walk has read is one -- and after a PMP write. satp, SUM, MXR and
MPRV take effect at once. The reference reads the CSRs back after each
write, so their WARL rules are the CSR file's business, not this one's.
Three choices the spec leaves to the implementation are modelled as this
core makes them, each found by a disagreement first:

- **Svade**: A and D are checked, not written.
- **A table is read wherever a load would read**, a device included:
  which regions may hold page tables is a PMA. Spike reads a table in
  the CLINT as this core does; Sail refuses it (`sv32ppn.S`, case 7).
- **A misaligned access splits at a page only when it is translated**,
  and then each part is its own physical access to PMP; untranslated it
  is one access, held to one entry. And a page past the bus is refused
  by the walk, before a split access's second page is translated.

```sh
scripts/fuzz.sh 600 rv32-mmu   # its regressions are tests/fuzz/regressions/rv32-mmu/
```

What it found:

| defect | where | held by |
|---|---|---|
| **a PTE's PPN reaching past 4 GiB was masked to the bus**, so a leaf naming 0x2_8000_1000 read 0x8000_1000 -- another page, by an alias -- and a pointer past the bus read a table below it. Sv32 addresses 34 bits; nothing is there: an access fault. Found in its first minute; Sail and Spike agree | `rv_mmu.c` | `probes/sv32ppn.S`, `isatest` `sv32-past-bus-*` (both backends and the F746), `rv32-mmu/leaf-past-the-bus-aliased` |
| **an M-mode access half inside an unlocked PMP entry succeeded.** The entry that matches must hold every byte "irrespective of the L, R, W, and X bits", and only then does an unlocked one exempt M; the hart skipped PMP in M whenever nothing was locked. Only an access crossing a four-byte granule can be half in an entry -- misaligned, a doubleword, a cache block -- so those ask now (`rv_pmp_needed`, `pmp_any`) and aligned words still do not; the data path tests one flag where it tested two. Found once the generator reached RAM untranslated; Sail and Spike agree | `rv_pmp.c`, `rv_hart.c` | `probes/pmpstraddle.S`, `isatest` `pmp-straddle-unlocked-*` (both backends and the F746), `rv32-mmu/m-mode-straddle-into-unlocked-entry` |

After both fixes, ten minutes on four workers, from the regressions:
6,196,844 inputs, 65.9M accesses -- 11.1M loads and 6.4M stores done,
48.4M refused -- and 17.6M data TLB entries checked against their claims,
27.4M fences; 584,528 device accesses compared by cause only. Nothing.

Mutants (`scripts/fuzz-mutant.sh 120 rv32-mmu ...`), each a rule these
files keep, all found by fuzzing from an empty corpus:

| mutant | where | found |
|---|---|---|
| SUM ignored: S reads U pages | `leaf_permits` | 5 s |
| MXR ignored | `leaf_permits` | 6 s |
| D not checked for a store (Svade) | `leaf_permits` | 7 s |
| a megapage's misalignment not checked | the walk | 3 s |
| a pointer's reserved D, A, U not checked | the walk | 5 s |
| PMP's straddle rule dropped | `rv_pmp_check` | 35 s |
| unlocked entries binding M | `rv_pmp_check` | 7 s |
| the walk's own reads not PMP-checked | `read_pte` | 4 s |
| a U page filled into S's data TLB | `rv_mmu_dtlb_rights` | 9 s |
| PMP's write permission ignored by a fill | `rv_dtlb_fill` | 10 s |
| the TLB's tag not compared | `rv_mmu_translate` | 6 s |
| the PPN past the bus masked again | the walk | 2 s |
| the M-mode straddle fix taken out | `rv_pmp_refresh` | 125 s, in a 300 s run; not in 120 |

Four of them first went unfound, and each time it was the generator: a
straddle needs an access across a PMP edge, which only half-page
regions and offsets near them made likely; MXR needs execute-only
leaves, which the bias towards readable ones had made rare; and the M
lock rule and the straddle in M need an M-mode access to reach RAM,
which the addresses the tables were built for never were. The last
of these was the defect, found the same way once the generator could
reach it.

What it does not reach: fetch -- the hart never leaves M, so the fetch
table is never filled; the JIT's inlined probe, which reads the same
data TLB (its entries are checked, the probe is not). fuzz-rv32-vm
reaches both ([below](#fetch-and-the-jits-data-tlb-rv32)).

## Protection: G4MH

`fuzz-g4mh-mpu` (`tests/fuzz/fuzz_g4mh_mpu.c`) holds G4MH's MPU to a
reference written from R01UH0923EJ0130 section 3.2.5.1 -- the check,
tables 3.111 to 3.116 -- table 3.103's cause codes, and the instruction
pages of the G4MH software manual, sharing nothing with `g4mh_mpu.c`.
For this frontend the manual is the only authority: no RH850 is
attached, and a reading this file and the core share is invisible here.

Unlike fuzz-rv32-mmu it runs instructions, because what it is after is
in them: one a step, placed in RAM at a pc chosen near an area's end and
followed by HALT, on registers pointing near an area's ends -- loads and
stores of every width, LD.DW and ST.DW, the bit operations, CAXI,
PUSHSP, POPSP, PREPARE, DISPOSE, SLD/SST, a 48-bit MOV, NOP, and the
setting check (`LDSR` to `MCC`, `STSR` from `MCR`). Between them the
input writes entries through the `MPIDX` window, `MPM`, `MPIDn`, the
core's SPID and mode, or builds the areas a program would have:
executable code, readable-writable data, two areas end to end, one over
all of memory. And it is one of three machines: virtualization off, the
host's mode, or a guest's, with `MPCFG.HBE` dividing the entries, `GMMPM.GMPE`
putting the guest behind the host's too, and `GMCFG` saying which refusals are
the host's to handle. Each step runs on two cores, one per backend, with the
JIT's blocks discarded first, and is compared with the reference on
where the core stopped, PSW, FEPC, FEPSW, FEIC with its detail half,
MEA, MEI, the registers, MCR and all of memory. MEI is the reference's
own: table 3.38's row for the instruction it encoded, with the register
a block transfer was moving when it was refused. HALT is SV-privileged,
so a step run in user mode ends in PIE at its HALT, and the SPID is set
through LDSR's path, masked to five bits. Entry 31 is the harness's,
supervisor-executable over the vector table, so every exception reaches
its handler's HALT.

What no memory answers is in the reference too, since 2026-12-31: such an
access is no exception and a load of it reads 0, the core counts it with the
address of the last, and a fetch from there is SYSERR `11H`
([frontend/g4mh.md](frontend/g4mh.md#ecm)). A minute's run met 32,915 such words
in 161,033 instructions.

Readings the reference makes where the manual leaves room, each written
in it: an instruction that both reads and writes, refused, names each
permission it was refused (table 3.115's notes speak of a read violation
and a write violation, not of both); `MCR.OV` is a span passing
`FFFF FFFFH` to 0 or `7FFF FFFFH` to `8000 0000H`, not one that merely
includes either; and DISPOSE restores r31 first, from the lowest
address, PREPARE's inverse, which its page does not spell out. For MEI:
LD.DW and ST.DW name the even register of their pair, and CAXI and the
bit operations report a read (note 2). MS is set for a doubleword
refused at a word boundary that is not a doubleword one, which the
virtualization manual's table 5.6 says and the U2B's does not.
[frontend/g4mh.md](frontend/g4mh.md#what-rests-on-the-manuals-alone)
holds each reading against the second document where there is one.

```sh
scripts/fuzz.sh 600 g4mh-mpu   # its regressions are tests/fuzz/regressions/g4mh-mpu/
```

For the guests' half the reference was the one in error: it cleared
`PSWH.GPID` with `GM` at an exception to the host, where table 4.5 names `GM`
alone, and stopped at its first input. A minute since is 160,731 instructions,
10,036 refused by a core's own entries and 4,774 by its host's, 12,659 of the
two the host's to handle, and 1,780 of the 3,364 entries a guest wrote not its
to write; nothing found.

What it found -- and a note on *how*: every one of these was found
**while writing the reference**, by reading the manual's rule next to
the code that should keep it. The running fuzzer then found none of the
core's -- it found its own harness starting both cores from the
reference's finished registers, and the disassembler printing POPSP as
`di` -- and each fix reverted was found by it in seconds to a minute,
which is what the mutants below are.

| defect | where | held by |
|---|---|---|
| **the cause codes were not table 3.103's**: MIP `30H` for `90H`, MDP `31H` for `91H`, MAE `62H` for `C0H`, FETRAP `90H`+n for `31H`+n -- the last chosen to avoid MDP, a collision of this file's making. A handler reading FEIC was told the wrong exception; the vectors were right | `g4mh_types.h` | `g4mh-mpu/mip-cause-without-detail` |
| **MIP and MDP carried no detail**: table 3.115's `UR`/`UW`/`SR`/`SW`, `UX`/`SX`, `RMW` and `BL` in FEIC's top half | `g4mh_cpu.c`, `g4mh_interp.c` | `test_mpu_manual_rules`, `g4mh-mpu/prepare-mdp-without-bl`, `dispose-mdp-without-bl` |
| **an instruction ran with its second halfword in a refused area**: the check was on the first halfword, argued safe in a comment because bounds are 4-byte aligned -- and a 32-bit instruction at `...E` crosses one anyway; both backends | `g4mh_interp.c`, `g4mh_ir.c` | `test_mpu_manual_rules`, `g4mh-mpu/fetch-32-bit-insn-half-past-its-area`, `jit-fetch-...` |
| **LD.DW and ST.DW were two word accesses to the MPU**, so one across two permitted areas went through, one wrapping past `FFFF FFFFH` under an area over everything went through, and ST.DW refused on its second word had written its first (tables 3.112, 3.114); both backends | `g4mh_cpu.c`, `g4mh_ir.c`, `g4mh_mpu.c` | `test_mpu_manual_rules`, `g4mh-mpu/ld-dw-across-two-areas`, `doubleword-wrapping-past-ffffffff`, `jit-doubleword-as-two-word-accesses` |
| **SET1, NOT1 and CLR1 moved Z before their store was refused**, so FEPSW held the instruction's Z for a resumable exception; and neither they nor CAXI were refused as a read-modify-write | `g4mh_cpu.c`, `g4mh_interp.c`, `g4mh_ir.c` | `test_mpu_manual_rules`, `g4mh-mpu/set1-z-moved-before-refused-store`, `jit-bit-op-inlined-under-mpu`, `caxi-refused-without-rmw` |
| **POPSP loaded sp** partway and put the final value over it, so an MDP between left the handler a loaded sp; the manual never loads it, which is what makes the instruction restartable | `g4mh_interp.c` | `test_mpu_manual_rules`, `g4mh-mpu/popsp-loads-sp-partway` |
| **CAXI set no flags**; the manual sets CY, OV, S and Z from reg2 - token. The translator declines CAXI, so both backends shared it | `g4mh_interp.c` | `test_mpu_manual_rules`, `g4mh-mpu/caxi-sets-no-flags` |

And one thing documented as missing, now there: the setting check
(`MCC` computes `MCR`), with its writes, and `MPIDX`'s, no longer
discarding every translation (`g4mh-mpu/setting-check-not-computed`,
`setting-check-ignores-mci`).

Mutants (`scripts/fuzz-mutant.sh 120 g4mh-mpu ...`), all found by
fuzzing from an empty corpus:

| mutant | where | found |
|---|---|---|
| the fetch asks the first halfword only | `g4mh_fetch_permitted` | 24 s |
| the translator's fetch, likewise | `g4mh_ir_translate` | 6 s |
| a doubleword checked a word at a time | `dw_refused` | 63 s |
| an access wrapping past `FFFF FFFFH` allowed | `g4mh_mpu_permits` | 47 s |
| the JIT's doubleword as two IR accesses under the MPU | `lower_one48` | not in 120 s; 13 s once the generator built adjacent areas |
| a bit operation's Z moved before its refusal | `g4mh_bitop` | 7 s |
| the JIT's EMU_IR_BITOP under the MPU | `lower_bitop` | 12 s |
| CAXI's flags | the interpreter | 7 s |
| CAXI refused a permission at a time | the interpreter | 22 s |
| POPSP loads sp | the interpreter | 24 s |
| PUSHSP's, PREPARE's, DISPOSE's BL dropped | the interpreter, `g4mh_prepare`, `g4mh_dispose` | 6 s, 3 s, 6 s |
| the setting check not computed | `g4mh_mpu_sr_write` | 2 s |
| the setting check ignores MCI's SPID gate | `check_span` | not in 120 s; 152 s once spans were put inside areas |
| the setting check asks only the span's start | `check_span` | 37 s |
| MDP's mode bits swapped, MIP's detail dropped | `g4mh_mdp`, the interpreter | 4 s, 5 s |
| the two gates as alternatives | `g4mh_mpu_permits` | 5 s |
| MPUA exclusive | `g4mh_mpu_permits` | 5 s |
| SVP opening user mode too | `g4mh_mpu_permits` | 3 s |
| a fetch asking the write group | `g4mh_mpu_permits` | 3 s |
| the first matching area decides | `g4mh_mpu_permits` | 7 s |
| a store's check dropped | `g4mh_store` | 7 s |
| MEI not written | `exception_to` | 7 s |
| POPSP's MEI naming r3 for r3 (note 3 says 0) | the interpreter | 7 s |
| MS dropped from a doubleword at a word boundary | `g4mh_load_dw` | 3 s |


## Protection: ARMv7-M and ARMv8-M

`fuzz-armv7m-mpu` (`tests/fuzz/fuzz_armv7m_mpu.c`) holds ARMv7-M's MPU
to `ValidateAddress()`, `CheckPermission()`, `DefaultPermissions()` and
`MemU_with_priv[]` from the architecture manual (DDI 0403E B3.5.8,
B2.3), sharing nothing with `mpu_permits`, and to what the F746 answered
where those leave the implementation room. The shape is fuzz-g4mh-mpu's:
one instruction a step -- every load and store width, LDRSH, the
immediate-offset forms, LDRD, STRD, LDM, STM, LDRT, STRT, LDREX, LDR
from a literal, two NOPs -- placed in ROM at a pc chosen near a region's
end and followed by BKPT, with r0 near a region's end; regions and
MPU_CTRL written through the System Control Space; Thread mode's
privilege and which faults are enabled from the input. Each step runs
on both backends and is compared with the reference on the exception
taken, CFSR, HFSR, MMFAR and BFAR where valid, the stacked return
address, the registers and the RAM. Regions 6 and 7 are the harness's
-- the handlers' BKPT and the stack -- and, being the highest numbered,
nothing the input writes overrides them.

The board was asked first (`tests/armv7m-diff/sys.c`, `mpu-ua-*`): an
unaligned word or halfword across the end of a region into one that
refuses it is a MemManage with MMFAR at the first refused byte, and a
store's bytes before it are written -- MemU's byte-at-a-time sequence,
which is also what the interpreter does. The emulator agreed on every
case, interpreted and under the JIT. Then into nothing (`bus-*`): a
load running off the end of RAM is a precise BusFault with BFAR the
first byte outside, whichever byte it started at -- where the manual
says "the address requested by the instruction" -- and the reference
asserts BFAR there now; a store's BusFault is **imprecise**: the store
retires, IMPRECISERR, no BFAR, the BusFault taken after the instruction
-- or HardFault, FORCED, when BusFault is disabled. The emulator took it
precisely at the store, and the reference had the same reading; both
changed (4,245 of the corpus's steps take one). The pseudocode's
UNPREDICTABLE cases are not asked: AP `100`, regions under 32 bytes,
subregions below 256, HFNMIENA without ENABLE, an unaligned access to
anything but Normal memory. Left unasserted: the registers of an LDM or
LDRD abandoned partway, which are UNKNOWN.

**Out of its reach: the frame.** The stack is region 7, read-write for
everyone, so that every fault can be stacked and its handler run -- and
so no exception entry or return here ever faulted. That is a filter
deciding what cannot be asked, and stacking and unstacking faults went
unasked until the board was (`stk-*`, `unstk-*`, in
[frontend/armv7m.md](frontend/armv7m.md#what-the-board-corrected)):
three behaviours were wrong. `test_stacking_board_answers` holds them;
a stack the input may place, with the derived exception's ranking in
the reference, would be this target's next step.

```sh
scripts/fuzz.sh 600 armv7m-mpu   # its regressions are tests/fuzz/regressions/armv7m-mpu/
```

It found nothing: the MPU agrees with the architecture. That is a
result only because every rule below, broken on purpose, was found by
fuzzing from an empty corpus:

| mutant | where | found |
|---|---|---|
| the lowest-numbered region wins | `mpu_permits` | 16 s |
| subregions from 512 bytes, not 256 | `mpu_permits` | 14 s |
| a quarter of a region per subregion bit | `mpu_permits` | 5 s |
| every region half its size | `mpu_permits` | 3 s |
| PRIVDEFENA's background for unprivileged too | `mpu_permits` | 4 s |
| AP `010` refusing unprivileged reads | `mpu_permits` | 20 s |
| AP `101` letting unprivileged code read | `mpu_permits` | 9 s |
| XN ignored | `mpu_permits` | 3 s |
| LDRT checked as privileged | `armv7m_mem_read_checked` | 4 s |
| MMFAR aligned down | `armv7m_mem_read_checked` | 5 s |
| a disabled fault never escalating | `armv7m_raise` | 3 s |
| an unaligned read checked at its start only | `rd_u` | 29 s |
| a 32-bit instruction's second halfword unchecked | the interpreter | 13 s |
| the translator's, likewise | `fetch` (`armv7m_ir.c`) | 11 s |
| a literal read from ROM folded to a constant under the MPU | `literal_const` | not in 120 s, until the generator had LDR literal; then 17 s |
| a store's bus error precise again, with BFAR | `armv7m_mem_write_checked` | 4 s |
| a disabled BusFault not escalated for an imprecise store | `bus_error_imprecise` | 4 s |

And for the imprecise store under the JIT, fuzz-armv7m-jit: the store
helper not stopping its block after the instruction, and the
interpreter fallback not stopping it, each found within seconds by a
saved input (`armv7m-jit/imprecise-store-in-a-translated-insn`,
`imprecise-store-in-a-stepped-insn`); the second is how the fallback
was found missing in the first place.

**`fuzz-armv8m-mpu` is the same file for a Cortex-M33** (`FUZZ_ARMV8M`),
its reference written from `MPUCheck()`, `CheckPermission()` and `TTResp()`
of the ARMv8-M manual (DDI 0553B, E2.1): regions of a base and a limit, an
address in two of them refused, a store's bus error precise, LDA, LDAH, STL
and STLH, TT and TTT, and the registers a handler begins with -- zeroes,
what they were being in the frame. No region outranks another there, so
what the input writes is cut short of the harness's two and no access is
aimed at them: the one disagreement of the first run was a load of the
harness's own vector table, which the reference had no copy of.

It found nothing in 3.8 million instructions (2026-12-24), and eighteen
mutants vouch for that, each of a line of `armv8m_mpu_permits`, `region_of`
or `armv8m_tt`, all found within 4,000 to 25,000 runs of ten seeds. Two were
not at first, a limit taken as exclusive and TT's answer for an address in
two regions: each wants the MPU on, code still allowed to run and one
address in 32, which bytes drawn apart do not spell. A step draws the whole
relation now, and a region is laid over another's end on purpose.

**`fuzz-armv6m-mpu` is the same file for a Cortex-M0+** (`FUZZ_ARMV6M`), its
reference from the ARMv6-M manual (DDI 0419E, B3.5): regions of 256 bytes and
up, a store's bus error at the store, and every refusal a HardFault with no
register that says why, so it is held to the address stacked, the registers
and the RAM. Its instructions are the sixteen-bit ones, with DMB for one of
32 bits to fetch across a region's end. An access that is not aligned faults
before the MPU is asked, and with r0 drawn as for the others 59% of the
instructions fetched ended in a HardFault that was not the MPU's: seven in
eight are aligned now.

It found nothing in 454,084 instructions (2026-12-27). Asked what it would
have found (`mutate-file.py --tool tests/fuzz/fuzz-armv6m-mpu`, the 86 mutants
of `mpu_permits` that compile): **as first written, 59 in 12,000 runs from an
empty corpus, and every region twice its size was not one of them.** Those runs
are inputs of a few bytes. A step that puts a byte at a region's end was added,
and with it they are 18,000 steps and 16 to 37 data accesses refused; 500 files
of 700 random bytes are 32,000 steps with 854, in five seconds. The 17 mutants
that live those are ARMv7-M's lines, the edges of the core's own registers,
where no memory is, and the priority's, which `v6m.c` and `test_armv6m` have.

**`fuzz-armv81m-mpu` is that again for a Cortex-M55** (`FUZZ_ARMV81M`):
sixteen regions, RLAR's PXN, and stores whose bus error comes after them.
What it found was in its own reference: a load refused after an imprecise
store of the same instruction takes two exceptions, one inside the other,
and the first one's frame is 32 bytes above the sp the second leaves. And
once more, on 2026-12-25, a rule it had and no input had asked: an access of
unprivileged code to the core's own registers is refused at once, and a store
there is not late.

## Two states: ARMv8-M with TrustZone

**`fuzz-armv8m-tz-jit`** is fuzz-armv7m-jit with a program of two halves, one a
state's, and the attribution unit between them. Random words seldom make a way
across, so it has seeds that are one each: a gate called and returned from, a
return refused, an image that is the other state's, both ends of the memory a
block reaches without a call, another state's interrupt.

**`fuzz-armv8m-tz-mpu`** is `fuzz-armv8m-mpu` with two states. The reference
shares nothing with `armv8m_tz_mem.c`; a step writes a region of the
attribution unit or of either MPU, or runs one instruction in a state and at a
privilege, on both backends, and everything it leaves is compared: the
exception and the state it goes to, SFSR, both CFSRs, the frame and whose
stack it is on.

It found nothing, and what vouches for that is sixty faults put into
`armv8m_tz_mem.c`, all in one build, one switched on by an environment
variable. As first written it found 41 in 40 s each. The others wanted an input
that sets FAULTMASK, that follows one access by another -- the core remembers
what it was told of the first -- and that asks of addresses with no memory:
58 with those. The two left change nothing: one makes a window smaller than
it need be, the other is asked again a line later.

**`fuzz-armv8m-tz-idau-mpu`** is that again with the RP2350's own unit beside the
SAU (`--part rp2350`), its table in the reference as the datasheet prints it, the
code over the boot ROM's gates and the memory half in the peripherals. 18 faults
were put in. Eleven were found in 12 s each as first written, and two more once a
step also makes two accesses on either side of a limit. Four of the other five are in
how far the core goes without asking again, which shows only where there is memory
on both sides; `test_armvm_window` asks that directly, and finds them. The last
changes nothing.

## Vector programs: ARMv8.1-M

A random word is a vector instruction of the Cortex-M55 so seldom that
`fuzz-armv81m-jit`, fuzz-armv7m-jit built for that core (`FUZZ_ARMV81M`),
writes its own: a row of the decoder's table and random bits where the row
leaves them, in programs that start in a loop's last turn, inside a VPT
block, or with some beats already done.

**Drawing the rows evenly was not enough.** 44 faults were put into the
translator, all in one build, each switched on by an environment variable,
so that one build asked them all, in parallel. The first version found 26:
a plain load or store, a VCMP, or a write to lr inside a loop is a few rows
of 198. Weighted towards those, it finds 40 of the 41 there are now -- the
last needs an array at address 0. Three more had survived because nothing
reaches them, the core refusing sp or the pc for such a base, and the lines
they broke are gone.

## ARMv8.1-M with TrustZone

Both kinds again, for the core that has both extensions, from the same two
files.

**`fuzz-armv81m-tz-jit`** draws ARMv8.1-M's rows in a program of two halves,
and has two words of configuration where the others have one, so the seeds of
neither parent fit it as they are: `fuzz.sh` puts the second word in front.
It found a defect in its first minute, from a seed of `armv81m`'s own: a store
to FPCCR inside a block did not stop it, and the vector instructions after it
had been translated for an FP context already made. The plain core stopped the
block; the register write that TrustZone's registers have of their own did not
(`regressions/armv81m-tz-jit/fpccr-written-mid-block`). 300,000 programs since,
in twelve processes, and nothing.

**`fuzz-armv81m-tz-mpu`** is `fuzz-armv8m-tz-mpu` with the M55's rules in its
reference: sixteen regions, PXN, the megabyte at `0xE0000000` that is anybody's
own, a store's bus error that comes after it and may be taken beside another
fault. 780,000 instructions found nothing in the core and one rule wrong in the
reference, which had the M33's for the registers a Secure handler begins with.

Nine faults were put in, two of them for the first target, and all were
found -- one only once a step also made loads and stores of the private
peripherals, whose bus errors are not late, and which nothing had aimed at.

## Translation: PowerPC

`fuzz-ppc-tlb` (`tests/fuzz/fuzz_ppc_tlb.c`) holds the e200z7's TLB to
chapter 10 of its manual -- the match of figure 10-1 and table 10-1,
the permissions of figure 10-3, the MAS updates of table 10-15 -- and to
the register settings of tables 7-13, 7-15, 7-23 and 7-24, sharing
nothing with `ppc_mmu.c`. As for G4MH, the manual is the only
authority; no e200 is attached.

It asks what fuzz-ppc-jit cannot: whether a translated block outlives
what it was built under. The input writes up to eight one-instruction
programs (loads and stores of each width, `lmw`, `stmw`) into ROM once;
each step then changes the TLB -- an entry through MAS0-3 and `tlbwe`,
`tlbivax`, MAS4's defaults, `tlbsx` -- or MSR's PR, IS and DS, or PID0,
or runs a slot with r3 near a page's end and r1, whose page a block
takes as its RAM window, chosen afresh. The JIT's blocks are kept across
steps, and its counters show they are found again. Entries 0, 30 and 31
are the harness's: the vectors, and the code in both address spaces,
below anything the input writes, which is made the identity over them.
Every system instruction is made as software makes it -- `ppc_spr_write`
and the TLB instructions' own functions, in supervisor mode, then the
context recomputed as the JIT does after any interpreted instruction.

It found nothing in the core: `ppc_mmu.c` agrees with the manual, and
the JIT's windows and retirement agree with it under every change the
input made. What it found first, five times, was its own harness (see
the lesson on harnesses in [lessons.md](lessons.md)); every rule below,
broken on purpose, it finds.

Mutants (`scripts/fuzz-mutant.sh 120 ppc-tlb ...`):

| mutant | where | found |
|---|---|---|
| TS ignored in the match | `lookup` | 16 s |
| TID 0 not shared | `lookup` | 3 s |
| the highest entry wins | `lookup` | 7 s |
| every page twice its size | `page_mask` | 3 s |
| user stores checked against SW | `ppc_mmu_xlate` | 73 s |
| a TLB error's MAS1 TID always 0 | `tlb_error_update` | 3 s |
| a TLB error's MAS6 without SAS | `tlb_error_update` | 4 s |
| a tlbsx miss's MAS1 without TS | `ppc_tlbsx` | 10 s |
| tlbivax ignoring IPROT | `ppc_tlbivax` | 5 s |
| DEAR written on an ITLB error | `ppc_mmu_xlate` | 3 s |
| tlbwe retiring the old span only | `ppc_tlbwe` | 20 s |
| tlbwe retiring the new span only | `ppc_tlbwe` | 13 s |
| a window over a page a lower entry overlaps | `ppc_mmu_data_page` | 36 s, once the generator put small pages inside others |
| a window over a read-only page | `ppc_mmu_data_page` | 30 s |
| a window not recorded, so a TLB change keeps its blocks | `ppc_fast_mem` | 31 s |
| the block key without PID | `ppc_cpu_ctx` | 93 s, once data pages could be private |
| the block key without DS | `ppc_cpu_ctx` | 21 s, once a step flipped DS alone |
| the block key without PR | `ppc_cpu_ctx` | 61 s |
| a misaligned load across pages of two byte orders | `load_xlate` | 26 s, once a step built such a pair and aimed at its boundary |

## Vector programs: SPE 2.1

`scripts/fuzz.sh SECS ppc-spe2` is fuzz-ppc-jit in a tree of its own,
`build/fuzz-spe2`, with the e200z760n3's vector unit
([frontend/ppc.md](frontend/ppc.md#spe-21-the-e200z760n3s)). Random words
are seldom one of its 792 rows, so a bit of the configuration (`CFG_ROWS`)
has seven words in eight made of a row and random registers; the seeds are
`seeds/ppc-spe2-jit/*.S` and the two guests of the SPE. 132,957 inputs
before its doubleword accesses were lowered and 235,791 after, with no
divergence -- and both backends call one function for its arithmetic, so it
is `spe2.py` that asks whether that is right.

`fuzz.sh ppc`, and `all` with it, had refused to start since fb40d90e, and
nobody had run them after it: a check that a hand-written seed fits one input
was added for G4MH's seeds, and PowerPC's `*-edges` are made to be cut.

## Fetch, and the JIT's data TLB: RV32

`fuzz-rv32-vm` (`tests/fuzz/fuzz_rv32_vm.c`) reaches what fuzz-rv32-mmu
cannot: instruction fetch below M, and the JIT, whose translated loads
and stores probe the data TLB inline. Its reference is fuzz-rv32-mmu's,
moved into `tests/fuzz/rv32_ref.h` so the two cannot drift, with
execute added -- X, U against the mode, SUM never for a fetch -- and a
fetch by 16-bit parcel, each translated and PMP-checked, mtval the
parcel that faulted.

The input's page tables map virtual pages onto a two-page code ROM
whose slots each hold a load or store and an ECALL, one straddling the
ROM's page boundary. A run enters a slot in S or U by MRET from an
M-mode trampoline, and every trap, the slot's ECALL included, goes to
an M-mode ECALL that stops the hart; mcause, mepc, mtval, the registers
and RAM are compared. Between runs the steps change PTEs (then fence),
satp, SUM and MXR, and PMP, and the JIT's blocks are kept: a block, and
the data TLB its probes read, built under one is found again under the
next. The reference decodes what the fetch returned, so a page mapped
onto the wrong part of the ROM is still predicted; what it does not
model -- two instructions' halves a straddle can join, a compressed
parcel -- is compared between the backends only. After a store that
rewrote a live PTE, with no fence, the next fetch may use the old
translation or the new, and the interpreter (its fetch table) and the
JIT (a fresh walk) were seen to choose differently: the store's effect
is still checked, how the run ends is not. And a run the reference does
not model can loop: a side still running at the budget gets 16,384
instructions more, so that a JIT looping where the interpreter stops
is a finding; only a run neither finishes is set aside, as
fuzz_harness.h sets one aside.

It found nothing in the core.

Mutants (`scripts/fuzz-mutant.sh 120 rv32-vm ...`), the late ones found
only after the generator could reach them:

| mutant | where | found |
|---|---|---|
| S's data TLB holding user pages (SUM's) | `rv_mmu_dtlb_rights` | 88 s |
| the data TLB holding execute-only pages (MXR's) | `rv_mmu_dtlb_rights` | 45 s |
| one data table for S and U | `rv_dtlb_table` | 6 s |
| a straddle's second half not translated | the interpreter | 12 s |
| its mtval the instruction's address | the interpreter | 5 s |
| its PMP check skipped | the interpreter | 98 s, once PMP could cover the code's second page and a step mapped the two pages in order |
| SFENCE.VMA keeping the JIT's blocks | `rv_mmu_flush` | 10 s |
| the translator's fetch without PMP | `ir_fetch16` | 14 s |

Two more, on the fetch table's rights -- S running user pages, X ignored
-- are equivalent: `rv_itlb_fill` is called only after the same fetch's
translation succeeded at the same privilege, so the rights it asks of
the TLB entry were established by that walk. That is read from the
code, not measured; a caller that fills the table without a walk would
make them matter.


## Spike as a third side: RV32

`fuzz-rv32-jit` holds the JIT to the interpreter, and what the two have wrong
alike it cannot see. `fuzz-rv32-spike` (`tests/fuzz/rv32_spike.h`) is the same
machine and the same inputs with the interpreter beside a hart of Spike's, and
after every instruction the pc, the mode, the integer and floating-point
registers, fcsr and mstatus are compared; after a SYSTEM instruction or a trap
33 CSRs and the PMP's too; after a store the whole memory and the CLINT; and
after a vector instruction the file. Spike is a library as well as a program:
`spike_side.cc` answers its accesses, and is the one C++ file of the tree.
`fuzz-rv32-vm-spike` (`rv32_vm_spike.h`) is `fuzz-rv32-vm` with Spike at every
run, translation and protection included, since `rv32_ref.h` is by the author
of what it checks.

```sh
scripts/fetch-spike.sh             # once; neither target is built without it
scripts/fuzz.sh 600 rv32-spike     # reads rv32's and rv32-vec's corpora too
scripts/fuzz.sh 600 rv32-v-spike   # with V, and rv32-v's
scripts/fuzz.sh 600 rv32-vm-spike
FUZZ_SPIKE_LIST=1 FUZZ_STATS=1 build/fuzz/tests/fuzz/fuzz-rv32-spike -runs=0 DIR
                                   # every difference of a corpus, not the first
```

What the specification leaves to the hart is in `spk_permit` and
`spk_permit_csr` by name; there Spike's hart is given the interpreter's answer,
so that the run goes on, and where it cannot be the run ends. They are: which
bits of misa, of satp's and pmpaddr's top two, and of a trigger can be written;
a reserved mode of mtvec and stvec, and W without R in pmpcfg; Smepmp's bits,
which Spike always has; the CSRs of PMP entries 16 to 63, none or zero; `medelegh`,
which version 1.13 of the privileged architecture added and this hart, of 1.12, has not got; the
cause of a misaligned atomic access; where an access refused at a page's end
is reported; what an SC.W reserves; medeleg's bit for an error nothing here
raises; and the counters of time and of events. 5,211 inputs of a corpus, 3.4
million instructions, handed over 7,288 answers and were cut short 21 times. A
permit is written as narrow as what it is for: three that asked
only for the CSR hid three of the defects below, which replaying each saved
input on the code from before showed.

Two things cost most of the bringing up. Spike's SoftFloat and this tree's
have the same names, and the executable's were taken for both: the comparison
was of our arithmetic with itself (`fuzz-rv32-spike-softfloat` asks that none
is exported). And Spike runs code from whatever its memory callback
gives, where RAM here has no execute permission: in `fuzz-rv32-vm-spike` it is
given nothing, and asks for each access.

What it found, both backends alike, and Sail with Spike but for tinfo, which it
has not got, and the CLINT, which it was not asked about:

| what | |
|---|---|
| fflags, frm and fcsr read and written with mstatus.FS off, and a write of the value there was leaving FS Clean | `fs_off` |
| mstatus.MPP held 2, which is no mode | `rv_csr_write` |
| the CSR write that stops mcycle and minstret, or starts them, was counted by the new value: "any CSR write takes effect after the writing instruction has otherwise completed" | `CSR_MCOUNTINHIBIT` |
| a refused CBO reported its block's address and not rs1 | `rv_hart_cbo` |
| tinfo's write trapped: "writing this read/write CSR has no effect" | `CSR_TINFO` |
| menvcfg's and senvcfg's FIOM read zero, which is for a hart whose satp.MODE does. Sail had agreed, being told so by this tree's own description of the core | `ENVCFG_WMASK`, `sail.json` |
| medeleg's bit 0 could be set with C, where no jump is misaligned | `MEDELEG_WMASK`, `sail.json` |
| an access over two pages was translated whole before PMP and the bus were asked about any of it, so the second page's page fault came before the first's access fault. `rv32_ref.h` read it the same way, by the same author | `mem_wide` |
| a word at an address in the CLINT that is no multiple of four was read as 0 and written nowhere, and not refused | `rv_clint.c` |
| MISC-MEM's funct3 3 to 7, and 2 with no CBO behind it, did nothing; pmpcfg kept W without R; a reserved mode kept mtvec's and stvec's base as well as their mode. The specification reserves the three, and both models do as this does now | |

Each is held by `test_rv_csr.c`, which needs no Spike, by an input in
`regressions/rv32-spike/` or `rv32-vm/`, and most by `probes/warl.S` and
`probes/misaligned.S`, which ask Sail too.

**Fifty-three million instructions had not asked.** With FIOM and medeleg still
wrong, 14 processes ran for a minute with nothing to say, and then a mutant that let mepc
be odd was not found in 40 s. Random bytes write a CSR often and seldom with
a value that says anything. `every-write-of-*`, seven inputs, write 0, ones,
`AAAAAAAA` and `55555555` to each CSR and set and clear bits of it: FIOM and
medeleg were in the first run, and the mutant is. `every-mret`, `every-sret`
and `every-delegated-ecall` go to each mode and back with each bit of mstatus
that a return takes or leaves: an MRET that kept MPRV had not been found in
25 s, and they find it.

## What arrives from outside the guest

Everything above takes a guest's instructions. These five take what a
person or a program hands the emulator: an image to run, a disk, a
debugger's packets, an upload over the network, and the descriptor rings a
guest's virtio driver writes -- the inputs nothing in the tree had fuzzed, and
on a board the network ones arrive from whoever is on the link.

**`fuzz-elf`** (`tests/fuzz/fuzz_elf.c`) runs `emu_elf_load` (the host:
every segment copied) and `emu_elf_map` (a board: segments in guest RAM
copied, the rest mapped read-only out of the image) on each input, each
on a fresh bus, against a loader written from the ELF32 specification:
whether the image is accepted, every byte of every RAM and ROM buffer
afterwards, a mapped segment read back through the bus, and the bus
itself -- no region past 4 GB, none overlapping, no device written. The
bus has RAM at 0 and at the top of the address space, which no platform
maps, so that an address computed past 0xFFFFFFFF lands where a
comparison sees it. `emu_elf_map` also copies a segment that lies in
another RAM of the bus and runs where it is loaded (the RH850's option
bytes), and a third run gives the guest a page less than its region has,
as a platform that keeps the top for itself does. An input is the image (first byte odd), or a
description serialised to one with addresses near the bus's edges and
the header's table fields at theirs. Seeded with the build's own guests.

**`fuzz-upload`** (`fuzz_upload.c`) drives `src/net/net_tftp.c`'s
callbacks as lwIP's server calls them -- open, a write per DATA block
as a pbuf chain, close when a short block completes the transfer or a
write fails or lwIP's timer gives up, error on an ERROR packet, and the
file's own idle watchdog by a clock the input advances -- and gdb's
vFlashErase, vFlashWrite and vFlashDone at any address and length,
interleaved, with `emu_image_take_pending()` after every event. The
arena is the F746's (begin refuses when it is used up, a byte is
programmed only while erased, commit trusts its length) in a heap
buffer of exactly its size. Held to: a reload after every completed
upload and after nothing else, the image inside the arena, and its
bytes -- TFTP's blocks in order, gdb's accepted writes at their offsets
with erased bytes between. Both sources are `#include`d so their statics
can be reset per input, and lwIP's headers are stood in for
(`tests/fuzz/lwip-stub/`, whose README says what they must match).

**`fuzz-floppy`** (`fuzz_floppy.c`, 2026-12-24) takes a disk's image, which
is always somebody else's file. The host runner's `.MSA` unpacker is held
to a second one written from the format's text, and a disk packed here must
come back. The Atari ST's controller, `st_fdc.c`, reads a `.ST` or a `.STX`
in place at each command, and writes in it: the input describes a disk --
tracks with or without an image of them, IDs anywhere on the turn, two of
one number, sizes that differ, bad CRCs, bits that change, speeds inside a
sector -- and up to 24 commands. The reference knows what it put where, and
says which sector comes round first, when the command is over to 200 clock
periods, its status, and every byte of the machine's memory and of the file
afterwards. A file that is only bytes, or was damaged after it was made, is
held to the sanitizers, to the command ending, and to reads leaving it as
it was. Both sources are `#include`d; time goes from one of the
controller's events to the next.

Of 54 mutants of the two readers it finds 53, in 20 to 50 s; the last,
going on past a record too short to be one, reaches nothing worse. The
first run found 42, and each of the others was a relation the generator
could not spell: a byte off by one and not any other byte, a sector's
length measured, masks that differ by where they are, a data field inside
its track's image, a track just past the last. `seeds/floppy` has the
smallest input for each but that one, run by `fuzz-floppy-regressions`.

**`fuzz-gdb`** (`fuzz_gdb.c`) feeds the stub what a TCP peer can send:
packets from a table of the stub's and gdb's commands with input
appended, framed with the right checksum or the wrong one, escaped or
not, longer than the receive buffer, with raw bytes and ^C between, and
runs the guest where a packet says continue or step. It is configured
as a board's stub is: a real frontend (the first byte picks it), its
target description, and flash ops. Every reply must be framed and no
longer than the advertised PacketSize, and a packet of L bytes may
write at most L bytes of guest memory -- a device stands in for memory
and counts.

**`fuzz-virtio`** (`fuzz_virtio.c`) is a guest driver written by the
fuzzer: it programs the virtio-mmio registers of a console, a read-only
disk, a loopback network interface, a keyboard and a mouse, sets up
queues, writes descriptors and rings into guest RAM, posts and
notifies. Guest RAM ends on no page and no word, which `--ram` allows.
Held to the sanitizers and the timeout. Not virtio-9p, which carries
out a guest's file operations on a host directory: fuzzing it is
fuzzing the host's filesystem. Seeded with one complete console write.

**`fuzz-virtio-board`** is the same guest with the two devices that a board has
([virtio.md](virtio.md)): the network card over frames of the platform's, and the USB
device over a controller. Both are the fuzzer's too -- frames come, a PC resets,
asks, gives up, a transfer ends whole or short or not at all, and sometimes just as it
is stopped -- and a whole request is one step of it, with the tag of the last event,
which no random byte has. Four seeds, each run alone and read. The network's are
TinyEMU's walkers again; of the USB device it found nothing that
`test_virtio_usbd.c` had not as it was written. Broken on purpose: a packet longer than
the controller's buffer is found by fuzzing (input 601), a second transfer on an
endpoint that has one by a seed.

```sh
scripts/fuzz.sh 300 elf      # and upload, floppy, gdb, virtio, virtio-board
```

| defect | found | where | held by |
|---|---|---|---|
| an ELF segment at 0xFFFFFFEA with 2 KiB of `.bss` was zeroed to the top of the address space and on from 0 | running | `emu_elf.c`; `emu_bus_load`/`emu_bus_dump` wrapped too | `elf/segment-past-4gb-wraps-to-0`, `test_bus_no_wrap` |
| a region past 4 GB was accepted: its end, in 32 bits, fell below its base, the overlap test saw nothing, and `in_region` matched it at address 0 | writing | `emu_bus_add` | `test_bus_no_wrap` |
| a gdb write of nothing at offset 0x1501 set the image's length, and vFlashDone committed 5,377 bytes of a 4,096-byte arena: the next guest was read from past its end -- on the F746, past the end of flash | running | `emu_image.c`, `fits_arena` | `upload/gdb-empty-write-sets-length-past-arena` |
| TFTP and gdb shared one upload with no owner: gdb's bytes inside a TFTP transfer's space outlived it, and the next load ran with them | running | `emu_image.c`, `up_begin`/`up_abandon` | `upload/tftp-and-gdb-share-the-upload` |
| a write of one to three bytes that only topped up gdb's carry returned before counting them, so the image was cut short -- gdb's 975-byte packets leave two carried after the second | running | `gdb_flash_write` | `upload/gdb-short-write-into-carry-cut-off-image` |
| a gdb load abandoned before vFlashDone left its length for the next; a gdb load into a full arena had no erase-and-retry | writing | `gdb_flash_erase`, now `up_begin` | -- |
| `qSupported`'s reply was built in 64 bytes and is 76 with a target description and flash ops, which is every board's stub with the network up: each gdb that connected wrote 12 bytes past it | running | `emu_gdb.c`, `cmd_query` | `gdb/qsupported-overruns-its-buffer` |
| `c 0xbb` gave G4MH an odd pc, and its translator fetched a halfword from an odd address; RV32 and PowerPC took one too | running | the `pc_set` and `reg_set` of three gdb targets | `gdb/odd-pc-from-continue` |
| `m0,80000080` doubled its length past 32 bits, passed the cap, and wrote hex past a 1 KB stack buffer | running | `cmd_mem_read` | `gdb/m-read-length-doubles-past-32-bits`, `test_short_packets` |
| `M30000000,80000000:` did the same in the length check, and wrote whatever hex an earlier packet had left in the buffer: 490 bytes from a 19-byte packet | writing, then a hand-made input | `cmd_mem_write` | `gdb/m-length-doubles-past-32-bits`, `test_short_packets` |
| `P1=11` read a 64-bit register's other fourteen digits from past the packet | writing | `cmd_write_one_reg` | `test_short_packets` |
| a descriptor table at the last bytes of a RAM ending mid-page was copied from past the end of the host's buffer: the glue checked one byte, and TinyEMU copies to the page's end | running | `phys_mem_get_ram_ptr`, `virtio_glue.c` | `virtio/descriptor-read-past-ram-end` |
| a block read with nothing writable allocated nothing and wrote its status at `buf[-1]`; a write asserted -- heap corruption or an abort, from one descriptor | running | TinyEMU's block device, refused in `virtio_tinyemu.c` | `virtio/block-read-with-no-status-byte` |
| **a descriptor linked to itself hung the emulator**: TinyEMU follows `next` with no bound | running (the mutant that removes the bound is the original code: found in 22 s) | `virtio.c`'s two walkers, patched (`third_party/tinyemu/bounded-chains.patch`) | `virtio/descriptor-chain-cycle` |
| a `.STX` whose track has an image of no bytes ended the emulator at a Read Track: a turn is that long, and a division by it | running (15 s) | `st_fdc.c` | `floppy/stx-track-image-of-no-bytes`, `test_stx` |
| a `.STX` track that says it has 65,535 fuzzy sectors is looked through as many times as their square at each command | writing | `st_fdc.c`, `MOST_IDS` | -- |
| a network frame shorter than its header had a negative length, which was allocated; a queue address above 4 GB was truncated onto guest RAM | writing | `virtio_tinyemu.c`, `virtio_glue.c` | -- |

Mutants, each a fix reverted (`scripts/fuzz-mutant.sh`):

| mutant | found |
|---|---|
| ELF: no 4 GB check | by fuzzing, 37 s and 14 s |
| ELF: the program header table bounded in 32 bits | by fuzzing, 7 s -- once the generator moved the table's fields; before, not in 60 s |
| ELF: no check that a segment's bytes are in the file | by an input it started from (ASan) |
| ELF: "in guest RAM" computed in 32 bits | by fuzzing, 28 s |
| upload: TFTP writes whoever owns the upload | by an input it started from |
| upload: an abandoned upload's bytes are not skipped | by fuzzing, 3 s |
| upload: a gdb write may run past the arena | not found: vFlashDone's own check catches the same input, and either alone suffices; with neither (the old code) the regression fails |
| virtio: no bound on a chain's length | by fuzzing, 22 s (hung); a second 120 s run did not, and the regression was then written by hand |
| virtio: the glue checks one byte | by an input it started from |

The gdb fixes are held by unit tests as well (`test_short_packets`,
each reverted: 1-2 failures, or a crash). `fuzz-mutant.sh` counts an
AddressSanitizer report as a find now -- it ends a run with no signal,
and the "no segment-in-file check" mutant read as not found until it
did -- and keeps each input that found a mutant in
`build/fuzz-mutant/found/`, since the next run empties the artifacts
directory and twice took the input a regression was to be made of.

Clean runs after the fixes: `fuzz-elf` 400,000 inputs; `fuzz-upload`
3,000,000 (151 million events, 4.7 million reloads checked byte for
byte); `fuzz-gdb` 2,000,000 (11 million packets); `fuzz-virtio` 133,648
in 150 s (286,253 buffers posted).

**`fuzz-telnet`** (`fuzz_telnet.c`) is the telnet console
(`net_telnet.c`, #included, lwIP stood in for by `lwip-stub/`) driven by
a script of what lwIP and the guest do: a client connecting and leaving,
bytes arriving as a pbuf chain cut anywhere, the guest reading and
writing its UART, polls and acknowledgements with a window of the
input's choosing, and a write of one byte many times over, which is
what fills the 4 KiB output ring -- no input short enough to fuzz could
spell it out, and the mutant that lets the ring overwrite its oldest
byte was found only once it existed. The reference reads RFC 854 for
the receive side, with the console's documented simplification for
subnegotiation, and holds the send side to the bytes the guest wrote,
options first, in order, never past the window. Writing it found that
IAC IAC, the data byte 255, was read as a command taking an option
byte; four mutants -- that, an option byte delivered as data, a write
past the window, the ring's overflow -- are each found in seconds.

**`fuzz-dhcpd`** (`fuzz_dhcpd.c`) asks the DHCP server that a board is over USB
(`net_dhcpd.c`, #included): one input in four is the packet as it is, and the others
a good header with the addresses that mean something there, the three options that
decide, and the rest of the input behind them. The reference takes the options apart
another way, all at once, and says who is answered and with what; each packet is as
long as its allocation. 2.9 million in 20 s found nothing. Of 121 mutants of the
server it and `test_dhcpd` miss three, which change nothing; the fourth, a client's
address copied a byte too long into the field behind it, is why both now look at the
fields that are to stay at nought.

Not reached: TFTP's packet parsing and SLIP's framing, which are lwIP's
(only the TFTP callbacks are ours); virtio-9p;
and two clients at once on the gdb stub, which the transport does not
allow. Found writing it, and fixed since: a reload rebuilt the bus
without the virtio devices ([host/README.md](host/README.md)).

### The unit tests, under the same sanitizers

`scripts/fuzz.sh 1 unit` is no fuzzer: it runs each unit test in a process
of its own in the fuzzers' tree, 55 in a minute, and is the last of `all`.
Nobody had run them so, and four read what was not theirs: a row of a table
whose address was before the memory, indexed and then skipped; the fifth
byte of `"rts"`; and, in the TT's and the Falcon's tests, an odd pc, which a
68030 cannot have, given by the test itself. All four were in the tests and
none in the emulator.

## The corpus on the board

A differential fuzzer cannot see what both of its sides share, and
fuzz-armv7m-jit's two sides are this frontend's. Its corpus is replayed
on the M7 instead: `tests/armv7m-diff/run.py --suite raw --from-fuzz
build/fuzz/corpus/armv7m-jit --resume` collects every distinct 32-bit
encoding the inputs spell, after their four-byte configuration word and
following instruction lengths as the core would (rawgen.py's
`fuzz_corpus`), keeps those its filter can run safely -- register-only
operations, loads and stores rebased onto a buffer, and anything the
disassembler does not decode, capped at half -- and runs each on the
F746 and on the emulator in the same harness.

12,322 encodings, 4,000 asked (224 memory, 1,776 register, 2,000
undecoded): **3,998 the same, two different, and both one instruction**
-- `ADD.W`/`SUB.W sp, sp, Rm` with a shift other than `LSL #0`-`#3`,
which the manual calls UNPREDICTABLE and the frontend raises
UNDEFINSTR for. The M7 executes them. One, `eb0d0db3` (`ror #2`),
moved sp where the harness could not come back from, and the board
printed nothing after case 1,557: **a case after which the board says
nothing more is an answer too**, so `--resume` records it and runs the
rest from a new image (rawgen.py `--skip`), until every case has run or
stopped the board. The other, `eb0d5da3` (`asr #22`), moved sp a little
and only CFSR differed.

Asked then on purpose, sp saved and put back around each (`--enc`
halfword sequences): every shift asked -- ROR, LSR, ASR, LSL #4, RRX --
and SUB execute as written (`ror #2` of 0x41 moved sp by 0x40000010),
and **every instruction that writes sp drops its low two bits on the
M7** -- `mov sp, r3`, `add sp, r3`, `add.w sp, sp, #1`, `addw`, `sub.w`,
`mov.w`, `ldr.w sp`, and the writebacks of `ldr`, `ldrb` and `str`
through sp alike -- where the frontend kept them (its MSR path masked;
nothing else did). Both are modelled now, on both backends
([frontend/armv7m.md](frontend/armv7m.md#what-the-board-corrected));
replayed, the corpus's answers and all 31 probes agree.

## What it found

Each fix was confirmed by reverting it with its regression in place.

| defect | where | held by |
|---|---|---|
| a DLSTP or a WLSTP among the vectors of a loop of its own width gave lr another count, and the next vector was still done on as many lanes as the last turn had left | `armv81m_ir.c`, `armv81m_ir_lower` | `armv81m-jit/dlstp-in-a-loop-of-its-width` |
| an exception entered only to lock up in it had an instruction of its handler, which never ran, told to the ETM | the ARMv8-M **JIT**, `armv7m_tu_stops_in` | `armv8m-tz-etm-jit/etm-told-of-a-handler-locked-up-in` |
| a BX, BLX, TBB or ISB whose should-be bits are not, which an M33 and an M55 run, was no branch to the ETM of the **interpreter** | `armv7m_etm.c`, `narrow` and `wide` | `armv81m-tz-etm-jit/bx-of-wrong-should-be-bits`, `armv8m-tz-etm-jit/tbb-of-wrong-should-be-bits`, `test_branches` |
| `VLDM` of a list that begins past S31 copied its no bytes to an address past the registers | `armv81m.c`, in the **interpreter** | `armv81m-tz-etm-jit/vldm-past-the-registers` |
| the DWT's packet of an interrupt that the dispatcher takes between two blocks had the time of an instruction before | the ARMv7-M JIT, `a7_take_irq` | `armv7m-jit/dwt-interrupt-a-step-early` |
| the instruction before an interrupt that the dispatcher takes was told to the ETM twice, when the interpreter had made it | `armv7m_etm.c`, `armv7m_etm_made` | `armv7m-jit/etm-interrupt-by-the-dispatcher`, `test_etm_interrupted` |
| a lockup in a block was told to the ETM as a branch to `EFFFFFFEH` | `armv7m_exc.c`, before it was merged | `armv7m-jit/etm-told-of-a-lockup` |
| **a device asked twice**: a long word half in RAM and half in a device, then a store that is refused. The block gives the instruction to the interpreter with the answers it had, in order; RAM's half, which had gone the bus's long way and was noted, was in the bus's cache the second time and asked for nothing, so its note stood in front of the device's. Found by the seeds in 45 s, before the translator was merged | `m68k_cpu.c`, `done_before` | `test_device_half`, `m68k-jit/device-half-asked-again-after-a-refused-store` |
| a read made the short way was not noted for the frame of a write refused after it, so a bit field over the end of memory, run again, was changed twice | the 68020's **interpreter** | `m68k-later-jit/read-before-a-refused-write` |
| a floating-point store that has something to report in place of storing had asked for its page first, which was then a page written to: the used and modified bits said so, and the interpreter's did not | `m68020_ir_fp.c`, before it was merged | `m68k-later-jit/fp-store-that-reports-touched-its-page` |
| a trapping instruction -- ECALL and EBREAK too -- counted in minstret and mcycle, and so did interrupt entry | the RV32 **interpreter**, `rv_interp.c` | `probes/instret.S` (Sail and Spike: it does not retire), `rv32-jit/trapped-load-minstret` |
| LOAD funct3 3, 6 and 7, STORE funct3 3-7 and JALR funct3 != 0 translated as real instructions | `rv_ir.c`, both hosts | `isatest` `rv32-ld` ... `rv32-jalr-f3-7`, `rv32-jit/lwu-translated` |
| a misaligned RAM or ROM access a cast to `uint16_t *` at an odd address, under a comment saying callers guaranteed alignment | `emu_bus.c`, `emu_bus.h` | `rv32-jit/flh-misaligned-host-load` (UBSan) |
| a block that only moved a float and left by a chained exit skipped the call that marks FS dirty | both JIT backends' `ir_lower.c` | `isatest` `fs-dirty-flw-chained`, `rv32-jit/flw-chained-fs-clean` |
| SMMLA and SMMLS summed `(Ra << 32) +/- Rn * Rm` in `int64_t`, which overflows | the ARMv7-M **interpreter** | `armv7m-jit/smmls-signed-overflow` (UBSan) |
| an instruction the translator steps through the interpreter, and which writes back to the pc, was followed by the rest of its block | `armv7m_ir.c`, `helper_falls_through` | `armv7m-jit/ldrd-pc-writeback-stepped` |
| **sp or pc where the manual says UNPREDICTABLE executed**: `bfi pc, lr, #0, #13` wrote an odd pc, and the next fetch read the host buffer at an odd address. A Cortex-M7 raises UNDEFINSTR for all of them -- see below -- except the shifted `ADD.W`/`SUB.W sp, sp, Rm`, which the corpus on the board found it executes (above) | the ARMv7-M **interpreter** and decoder | `test_sp_pc_board_answers`, `armv7m-jit/bfi-pc-odd-fetch` |
| MAC summed a 64-bit product and accumulator in `int64_t` | the G4MH **interpreter** | `g4mh-jit/mac-signed-overflow` (UBSan) |
| an interrupt a block raised or took cost the interpreter a cycle and the JIT none, so the time base -- which counts cycles once HID0[TBEN] is set -- drifted between them | `ppc_ir.c`, every raise path | `ppc-jit/interrupt-cycle-uncharged` |
| `e_lmvsprw` loads XER and so can set SO, and a block built with SO clear went on past it: a compare after it in the block took SO as 0. The list of what may set SO named the OE forms and `mtxer`. Found fuzzing the SPE's translation, on a tree before it too | `ppc_ir.c`, `sets_so` | `ppc-jit/lmvsprw-sets-so-in-an-so-clear-block` |
| a vector holding a value shaped like EXC_RETURN was read as an exception return; the return failed, the UsageFault went back into the same vector, nothing retired, and the slice **never ended** -- a hang, under both backends | the ARMv7-M **interpreter**, `armv7m_exc_return` | `test_vector_shaped_like_exc_return`, `armv7m-jit/vector-exc-return-shape` |
| **a block one PE built ran on another and read the first PE's memory**: the translator inlines accesses to the region the stack is in by host address, the stack was in local RAM through the SELF window, and the block's context was the user-mode bit alone, so PE1 found PE0's loop and read PE0's stack. Wherever PEs share a table -- `--serial`, a board with more than one -- as soon as a guest keeps its stack where a U2B program does. Found on the first run of the two-PE target, by the seed written for it | `g4mh_jit_ctx_refresh`: the PE is in the context now | `test_mc_self_window_blocks`, `g4mh-jit/stack-through-self` |
| a block holding an FP operation made FS Dirty on every exit, even a side exit taken before it -- permitted by the spec, until the program cleared one FS bit (`csrrc mstatus`) and the JIT showed Clean where the interpreter showed Off. And the interpreter left FS Clean when a compare or a conversion to integer raised a flag, where Sail and Spike both go Dirty (`probes/fsdirty.S`) | `rv_ir.c` (`rv_ir_fp_flags`, FS marked at a block's first f write, `fput`) and the RV32 **interpreter** (`f_accrue`) | `probes/fsdirty.S`, `rv32-jit/side-exit-fs-dirty`; the target now compares mstatus exactly |
| an LDSR lowering the interrupt ceiling (PLMR, ISPR, INTCFG) never made the core look again, so the channel it admitted stayed pending; the manual says the next instruction sees it. **Found by writing a seed, not by a divergence**: both backends run LDSR in the interpreter | the G4MH core, `g4mh_sr_write` | `test_ldsr_lowers_ceiling` |
| a store whose bus error is imprecise, run by the interpreter fallback inside a block, let the block go on: the JIT took the BusFault 68 instructions after the interpreter. Found the hour the imprecise model was written, before it was committed -- the store helper had been taught to stop its block and the fallback had not | `armv7m_ir.c`, `a7_ir_step` | `armv7m-jit/imprecise-store-in-a-stepped-insn` |
| **Q set inside an IT block was lost at the next load or store in it**: the translator put xPSR back, as the IT instruction had found it, around every access in the block, so a multiply-accumulate's saturation vanished -- from the live xPSR and from the frame a fault stacked. Found during the dictionary sessions (below), in an input that touches no device | `armv7m_ir.c`, `it_access` | the `itblock` guest's `IT-Q-across-access` (on the F746 it fails with the old translator), `armv7m-jit/q-set-in-it-lost-at-access` |
| ARMv7-M under the JIT ran a block's own later instructions stale after a store into them -- the hit discarded the translations, but the block that made the store went on | `armv7m_ir.c` (`smc_stop`) | `armv7m-jit/smc-store-ahead-in-block`, seed `smc-in-block.S` |
| the rerun that stops such a block fetched the store again, and a store that had rewritten itself ran as what it wrote (`str r1, [r0]` as `movs r0, #0`) | `armv7m_ir.c` (`finish_imprecise`) | `armv7m-jit/smc-store-rewrites-itself` |
| the telnet console read IAC IAC as a command with an option byte: the data byte 255 was lost, and the byte after it | `net_telnet.c` | `telnet/iac-iac-is-data` |
| an OPFVV instruction -- floating point, which Zve32x has not -- lowered as `vadd.vx`, and the block ran on where the interpreter raised illegal instruction: the translator tested funct3 for OPM and read every other value as OPI. Found in four minutes, the first run of `rv32-vec` | `rv_ir.c`, `rv_ir_vop_of` | `rv32-jit/opfvv-lowered-as-vadd-vx` |
| `ADD.W`/`SUB.W sp, sp, Rm` with a shift the manual calls UNPREDICTABLE raised UNDEFINSTR, where the M7 executes it. **Found by the corpus on the board**, not by a divergence: both of the fuzzer's sides shared the reading | `armv7m_dp_regs_rule` | `test_sp_pc_board_answers`, `spwrite.S` |
| every write to sp kept bits [1:0], which the M7 drops; only MSR masked them. Found asking the board about the first | the ARMv7-M **interpreter** and translator (`sp_write`, `wreg`) | `test_sp_write_board_answers`, `guest-armv7m-spwrite-both` |
| **a handler address taken from memory kept its bit 0**: an interrupt's word from its table, a CALLT entry and a SYSCALL entry were added or used as they stood, where the PC's bit 0 "is fixed to 0, and branching to an odd number address is disabled" (U2B hardware manual, table 3.8; the manual is the only authority here, so a shared misreading would be invisible). An odd word sent the core to an odd pc and the next fetch read the host buffer at an odd address. Both backends agreed -- every path is the interpreter's -- so only UBSan spoke; found as "pre-existing" by a mutant run of the G4MH flag split | `g4mh_cpu_irq_vector`, the G4MH **interpreter**'s CALLT and SYSCALL | `test_irq_vector_methods`, `test_callt`, `test_syscall_odd_entry`, `g4mh-jit/interrupt-table-odd-handler` (UBSan) |

And inputs held for the permitted differences above:
`rv32-jit/flw-fault-fs-dirtier` (no longer a difference: FS is exact), `rv32-jit/trap-first-in-block-run-count`
and `ppc-jit/decrementer-taken-a-block-late`.

**The PowerPC target could not spell an FP instruction.** Its programs
are random words, and a random word is a given EFPU operation about
once in 130,000 -- so when the four operations got a helper each
([frontend/ppc.md](frontend/ppc.md)), mutants that swapped the
operands, computed a subtraction as an addition, dropped rd's top bit,
or named the wrong instruction in an interrupt each ran 180 s
unfound. `seeds/ppc-jit/efpu-mid-block.S` puts the four in the middle
of a block, with operands that are not symmetric, results in r0, r17
and r31, an inexact sum, a denormal and a divide by zero for the
enables the configuration word sets: three of the five were found by
the seed itself, the others in 8 and 111 s. Run alone (`FUZZ_SHOW=1`),
it retires all 16 with no enables and takes the round interrupt at the
first inexact result with all five.

**Nor could it run one block on both sides of XER[SO].** Random words
almost never set SO, and never set it and compare in one block, so
when a block built with SO clear began taking a compare's SO as 0
(PPC_CTX_SO, [frontend/ppc.md](frontend/ppc.md#what-it-is-worth)),
`seeds/ppc-jit/so-under-a-clear-block.S` was written with the change:
one block run every round with SO clear and then set, and an o-form
and mtxer each followed by a compare in its block. Leaving SO out of
the context, or either writer in the block, fails it on its first run.
The seed named the writers the list named: a third, `e_lmvsprw`, which
loads XER, the fuzzer found by itself a month later.

**efsadd and efssub have a seed of their own edges** too,
`seeds/ppc-jit/efsadd-edges.S`, in the same 64-byte cases: shifts of
0, 1, 7, 8, 23 to 25, 31, 32 and 100, a borrow, deep cancellation, ties
both ways, the swap, the signs, 253 rounded into 254, and the general
path's cases. Eight mutants of the fast case: six found by its inputs
within 6 s; the exponent bound only after a tie at 254 rounding into
overflow was added -- every 254 the seed had either carried in the
integer sum or rounded to 2^127, which the wrong bound computes right
too; and the sticky bit ORed in instead of borrowed is equivalent,
which the arithmetic shows and 120 s agreed with.

**And efsdiv's**, `seeds/ppc-jit/efsdiv-edges.S`: exact and inexact
quotients with the leading bit at 25 and at 24, a dividend just either
side of the divisor, exponents 1 and 253, the signs, and the general
path's cases. Of six mutants, five found within 11 s; the sixth, the
exponent bound at 254, is equivalent -- division cannot carry into the
next binade -- and went unfound, as it must. Each case's claim was
checked against exact rationals before the seed was trusted, which
caught two labels that said "rounded up" of quotients that are exact.

**An entropy source would make the two sides differ by design.** Zkr's
`seed` reads the platform's source, and the interpreter and the JIT
polling the host's RDSEED would read different bits and diverge on
every program that folds them. So `fz_run` installs its own source
(`fuzz_harness.h`) and restarts it before each side: a counter's hash,
WAIT one poll in seven, the same sequence for both. It asks nothing of
the bits but that both backends deliver them alike -- the probe and
`test_seed` ask the rest. `seeds/rv32-jit/seed-csr.S` polls it in a
loop past WAIT, folds 24 values and then mutates mseccfg and the
read-only form; with the restart removed from the harness it was found
by its own inputs in 14 s. The fuzzers outside `fz_run` (rv32-vm,
rv32-mmu) set no source, and both sides read DEAD.

**A fast case is held against the general path by a seed of its edges.**
efsmul's translated helper computes two normal operands under round to
nearest before anything else ([frontend/ppc.md](frontend/ppc.md#what-uses-it-and-what-it-costs)),
and the interpreter's efsmul is the general path, so fuzz-ppc-jit holds
one against the other -- but only where the inputs reach the edges.
`seeds/ppc-jit/efsmul-edges.S` has 22 products, each in a block of its
own and SPEFSCR read after it: ties to odd and to even, a sticky bit
only in the product's low word with the leading bit at 46 and at 47,
the carry out of an all-ones significand, exponents at 0, 1, 253 and
254, 253 rounded into 254 and 254 into overflow, and the specials. Its
cases are padded to 64 bytes, so fuzz.sh's 256-byte cuts leave four
whole in each input: unpadded they are 40, and the cuts split one in
six -- which the first version of this paragraph, counting eight
instructions where there are ten, said they did not.
Six mutants of the fast case -- the tie rule, the low word's sticky
bits, the exponent bound, FINXE or FRMC ignored, FG written as FX --
were each found, five by the seed's inputs within 13 s and FRMC by
fuzzing in 6 s; FINXE only once fuzz.sh ran the seeds under a third
configuration word with it set (bit 9), after 120 s of mutating the
word had never set it.

Each run below is after its target's fixes, and found nothing more:

| target | time | inputs | compared | translations | block entries |
|---|---|---|---|---|---|
| RV32 | 10 min | 157,768 | 150,680 | 7.8M | 9.8M |
| ARMv7-M | 20 min | 666,479 | 622,915 | 827,853 | 12.1M |
| G4MH | 20 min | 134,211 | 119,843 | 12.5M | 32.8M |
| PowerPC | 20 min | 1,845,065 | 1,771,551 (113 asynchronous) | 2.1M | 112M |

And with the interrupt controllers mapped and two cores where there are
two, at 3ad607b, five minutes each, nothing found:

| target | inputs | compared | touched a device | took an interrupt | set aside |
|---|---|---|---|---|---|
| RV32 | 34,944 | 31,884 | 127 | 46 | 9 |
| ARMv7-M | 117,931 | 106,074 | 121 | 11 | 22 (7 unsynchronised) |
| G4MH | 26,966 | 23,695 | 107 | 23 | 0 |
| G4MH, three-PE build | 152,704 | 143,576 | 15,631 | 731 | 194 |
| PowerPC | 260,183 | 243,055 | 827 | 60 | 19 |

## Mutants

`scripts/fuzz-mutant.sh SECS TARGET FILE OLD NEW` breaks one line,
fuzzes from a fresh corpus, puts the line back -- and replays whatever
it found on the restored build, because a find the unmutated build
makes too is not the mutant's. Each mutant below ran twice, 300 s,
with the device seeds and without (`FUZZ_NO_DEVICE_SEEDS=1`), in a
worktree so the tree could go on being worked in:

| mutant | with the seeds | without |
|---|---|---|
| A: the dispatcher never takes an interrupt (`emu_jit.c`) | all four targets, by a seed, in 3-7 s | PowerPC, by a saved regression (`decrementer-taken-a-block-late`), 3 s; the other three not in 300 s |
| B: ARMv7-M's dispatcher stacks xPSR without packing the flags translated code keeps apart (`a7_take_irq`) | not found | not found |
| C: G4MH's JIT copy of the interrupt path does not raise the ISPR ceiling (`g4mh_jit_take_irq`) | by a seed, 4 s | not found |

**What the seeds are worth is all of it**: no device mutant was found
by fuzzing that started without them. The interrupt has to be raised
while masked and then enabled by an instruction the translator
declines, with translated code after it; a mutation of guest code does
not stumble on that in five minutes.

**The 68000's, 2026-12-24, 60 s allowed each**, every one found by a
seed in 5 to 10 s with the build: a store into code discards nothing; the
deadline is looked for as if a block took no time; a deadline that a device
moved is not looked at, nor an interrupt it raised; ADDX leaves X out; MULU
leaves its flags out -- which the fuzzer passed before SR was stored ahead
of the STOP.

**B cannot be found by this design, and that is the result.** An
interrupt the dispatcher takes right after an enable finds the flags
just packed by the interpreter fallback that ran the enable, so not
packing them again changes nothing. Stale flags reach the stack only
when the interrupt became deliverable *inside* translated code -- a
store to the NVIC -- and those runs are set aside as asynchronous. The
set-aside rule's blind spot is exactly where B lives.

**And it hid a count the backends disagreed on** (2026-11-07). The
dispatcher charged every interrupt it took a retired instruction;
ARMv7-M's and G4MH's interpreters charge none. Every run that took an
interrupt where the two could differ was one of those set aside, so
no target compared it, and ARMv7-M CoreMark had been retiring 1,114
more under the JIT -- a SysTick each -- on every summary line. A G4MH
unit test that asserts the retired count of an EI followed by an
interrupt found it (`irq_not_retired`, [jit/README.md](jit/README.md)).
Nor did any target see the same kind of difference for an exception
taken partway through a block: the harness compares each core's
`retired` when both sides finish, and those agreed, while what `run`
reports -- the budget's units, the run's total -- was one short under
the JIT for each such exception, on all four frontends. A guest whose
handler stepped over its refused stores found it
(`emu_jit_hot_t::charged`).
The same day fuzz-g4mh-jit stopped comparing `sr[0][PSW]`, the system
register array's copy of PSW: every read of it goes through
`g4mh_sr_read`, which returns `psw`, compared already, and the copy is
refreshed by some interpreter paths and no translated code, so EI
lowered without refreshing it read as a divergence
(`g4mh-jit/ei-after-device-store-psw-copy`). The gdb stub had read the
copy directly, and does not now.

**A dictionary raises reach; it did not find a mutant.** The same three
mutants, without the seeds, 300 s, libFuzzer seeds 1 and 2: without a
dictionary and with the first one at 20a104a, and with the second at
c264744. Compared runs that touched a device, and that took an
interrupt:

| mutant | device: none / first / second | interrupt: none / first / second | found |
|---|---|---|---|
| A, RV32 | 10, 95 / 855, 148 / 83, 657 | 0 / 28 / 0 | no |
| A, ARMv7-M | 972, 748 / 2,956, 2,468 / -, 2,898 | 0 / 0 / 0 | no |
| A, G4MH | 667, 239 / 703, 582 / 1,070, 696 | 0 / 0 / 28 | no |
| C, G4MH | 16, 2,629 / 1,215, 3,998 / 617, 502 | 0 / 20 / 47 | no |

The first dictionary's own `#!` sequence passed under mutant A: its
enable was followed by the ECALL fill, which runs in the interpreter,
so both backends took the interrupt there and a dispatcher that never
takes one went unseen. One translated instruction after the enable and
they disagree. The second form carries that pair as one token, and each
dictionary's sequence was shown by hand to disagree under A on all four
targets and under C on G4MH (the ctest shows only that it takes its
interrupt on the unmutated build). Still, 300 s did not put four or
five tokens in order with nothing between them that traps. **A
dictionary gives the words; the seeds give the sentence**, and they
remain what finds a device mutant. The dictionaries stay: they are
cheap and multiply the runs that reach a device. ARMv7-M's first
session with the second form stopped at a JIT defect instead (the Q
flag, above), in an input with no device in it, so not to the
dictionary's credit that anyone can show.

Three things made the first session's verdicts worthless, each fixed
in the scripts:

- **one input hung for 1,711 s** of a 300 s run -- libFuzzer's default
  timeout is twenty minutes -- and it was a real hang in the ARMv7-M
  interpreter, mutant or not (above). Every run has `-timeout=10` now.
- **a "found by fuzzing" was the FS difference**, which the unmutated
  build made too -- hence the replay.
- **a guest that would not build in a fresh worktree failed the whole
  build**, after the fuzz binary had linked, and the empty log read as
  "not found". Guests only seed the corpus now, and a failed build is
  reported as one.

## Things worth keeping from finding them

- **The interpreter is the reference, and was the one that was wrong
  -- eight times out of eighteen**, two of them the IR's own. The RV32
  probe asked Sail and Spike rather than reasoning about which backend
  to fix. On mcycle they
  disagree with each other -- Sail charges a trap a cycle, Spike does
  not -- and cycles are the implementation's to define, so mcycle
  follows minstret on both backends.
- **A UBSan report in the interpreter is a finding whatever the JIT
  says.** SMMLS and MAC agreed between backends -- ARMv7-M's JIT steps
  SMMLS through the interpreter, so both sides computed the same
  wrapped value -- and only the sanitizer could see that the value came
  from undefined behaviour.
- **What the fuzzer found on ARMv7-M was a class, and the board answered
  it.** `bfi pc` was the first of 557: rawgen's filter keeps every
  operand in r0-r12, because an arbitrary write to sp or pc wanders off,
  so no encoding naming either had ever been asked. Asked
  (`rawgen.py --regs`, then by name), the M7 raised UNDEFINSTR for
  every UNPREDICTABLE register choice but three, which it executed: an
  LDM of one register, an LDM writing back over a base in its list, and
  REV or CLZ with their two Rm copies differing. **A rule read from the
  manual would have been wrong in both directions**; the frontend
  follows the board's table. The cost, and what did not make it cheaper, is in
  [frontend/armv7m.md](frontend/armv7m.md#what-the-board-corrected).
- **A permitted difference has to be recognisable from the end state**,
  or it cannot be excluded without excluding everything near it. Every
  PowerPC vector has its own slot and stops there, so a timer interrupt
  says it was one.
- **A counter nothing reads is not a comparison -- and is a cost.**
  G4MH's `cycles` differed between backends and could not matter;
  PowerPC's differed in the same way and could, because the time base
  counts them. The question is the readers, which a grep answers. G4MH's
  had none, and its interpreter incremented it on every instruction:
  removed, CoreMark runs 4.5% faster interpreted on the F446 and 3.6% on
  the F746.
- **Fixing the RV32 interpreter's count without moving its loop took
  five tries**; each read 0.5-1.1% more host instructions on CoreMark,
  for paths no benchmark takes, until only the function the trap path
  calls changed (`rv_hart_trap_unretire`), with `noipa`.
- **LTO partitioning can move a row by 1% on its own.** With the RV32
  change at 0.00% in a one-partition build (`-flto-partition=one`), the
  default build read ARMv7-M's interpreter 1.07% slower: a change in
  RV32 files moved where the partitions fell. The ARMv7-M cost above is
  quoted both ways for that reason. A host A/B now builds both sides
  `-DEMU_LTO_PARTITION=one`
  ([performance.md](performance.md#one-lto-partition-for-abs)).
- **The bus fix keeps the type.** `memcpy` makes an access a byte
  access, which may alias anything; the alignment-1 typedef keeps
  `uint16_t` and `uint32_t`, and the F746 firmware differs only in four
  compare-and-branches that became `cbnz`.
- **The FS defect was a decision taken before the information it
  needed.** Chainability is fixed in the prologue; "this block writes an
  f register" was learnt while lowering its body. The fix cost
  Whetstone under the x86-64 JIT 2.09% of host instructions, because
  those blocks no longer chained -- until RV32 marked FS in the block
  itself, after which they chain again
  ([jit/floating-point.md](jit/floating-point.md#fs-dirty-and-which-blocks-chain)).

## Adding a finding

Fix it, confirm the fix by reverting it, and copy the input to
`tests/fuzz/regressions/<isa>-jit/` -- `regressions/<target>/` for the
targets with no `-jit` in their name -- under a name that says
what it found; each target's `-regressions` test replays its directory. Where the defect can
reach a board -- a translator or a backend -- add a guest check as well:
the fuzzers run only on x86-64. Where the two backends agree and the
reference might be wrong, ask whatever can answer: Sail and Spike for
RV32, the F746 for ARMv7-M, and for G4MH and PowerPC say in the fix that
the manual is the only authority it had.

## What none of them reaches

Known limits, kept as they are: each says what holds the behaviour instead,
where something does.

**Beside Spike.** What is permitted above; `probes/warl.S` and `misaligned.S`
hold most of it, with each model's answer. Nor are RV32's counters of events
asked, which Spike has not got: `sscofpmf.S` is Sail's.

**Instruction streams.** Time does not pass: SysTick cannot be enabled, and
PowerPC's core timers are set aside. Whether a JIT takes an interrupt by the
point the architecture requires -- one made deliverable by a store, and
ARMv7-M's CCR and MPU before the ISB -- is set aside rather than compared;
`guest-armv7m-isbpend-both` asks the ISB, `isatest`'s `irq-latency-*` the
store. Runs end at 20,000 instructions. There is no third core, PowerPC's
two cannot wake each other, and the harness has one thread, so code that one
core rewrites while another runs it is `ppc-smp`'s `rewritten-by-core0`
alone.

**The IR.**

- What the board does not lower: 102 of the 31,266 inputs replayed on
  2026-12-23, past the 64 exits a block may have, the constant pool's reach
  or the board's buffer. A real block could get there only as 64 RV32
  instructions of nearly nothing but accesses and branches, and it would be
  interpreted, right and slow.
- An operation a target declines is not drawn there; the report's "left out"
  line names each. x86-64's multiply-accumulate was one, so that `pass_mac`
  ran on the boards alone, until 2026-12-24: the host can lower it, gains
  nothing by it (G4MH CoreMark 1.1% more host instructions) and says so to
  every block but this fuzzer's and the unit tests' (`emu_ir_x86_mac`). Its
  first mutant to survive, a product *less* a value taken for an accumulate,
  was a form nothing drew; it is drawn now, and found at #5,165.
- No fuzzer is guided by the Thumb-2 lowering's own branches: the board
  replays what the x86-64's found.
- The FP flags of arithmetic are not compared; those of the compares,
  minimum, maximum, sign operations and conversions are (`fe_exact`), and
  the arithmetic's are the architecture tests' and `fpedge`'s.

**Translation and protection.** PowerPC: VLE pages, `lwarx` and `stwcx.`,
`dcbz` and the cache instructions under the MMU, and a TLB change on one core
retiring another's blocks. RV32: compressed code, and anything but loads and
stores, in `fuzz-rv32-vm`. G4MH: the MPU on a second core. ARMv7-M: an
exception's frame, whose stack `fuzz-armv7m-mpu` keeps open to all;
`test_stacking_board_answers` holds what the board does. TrustZone's gates,
frames and returns are random programs' alone (`fuzz-armv8m-tz-jit`), whose two
backends share the interpreter's code for them: what holds that code is the
RP2350's 4,637 answers.

**What arrives from outside the guest.** TFTP's packets and SLIP's framing
are lwIP's code, and nobody's fuzzing reaches them that we know of: lwIP's
own (`test/fuzz`) names neither. virtio-9p serves
a host directory, and fuzzing it would be fuzzing the host's files.

**ARMv7-M's corpus on the board** asks each encoding alone, in the harness's
state and not in that of the program that reached it.
