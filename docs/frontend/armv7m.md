# The ARMv7-M frontend

`include/armv7m/` and `src/frontend/armv7m/` — ARMv7E-M with FPv5-SP,
the Cortex-M7 as the Nucleo-F746ZG has it.

```sh
cmake -B build/m7 -DEMU_PLATFORM=host \
      -DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV7M=ON
cmake --build build/m7
./build/m7/emu-host        build/m7/guest/armv7m-coremark.bin
./build/m7/emu-host --jit  build/m7/guest/armv7m-coremark.bin
```

It started as the way to execute the Thumb-2 backend's encoder on a
host (`tests/guest/armv7m/t2exec.c`), and is now a complete core,
**checked instruction by instruction against a real Cortex-M7** rather
than against a reading of the manual. The board is the reference: where
this file says what the core does, the number beside it is what the
silicon was asked.

| Area | State |
|---|---|
| Thumb-2, the whole ARMv7E-M space including the DSP extension | implemented |
| FPv5-SP: arithmetic, fused multiply-add, conversions, half precision (IEEE and AHP), VRINT/VCVTx/VSEL/VMAXNM | implemented on SoftFloat |
| Exceptions: priorities with PRIGROUP, BASEPRI/BASEPRI_MAX, PRIMASK, FAULTMASK, escalation to HardFault, lockup | implemented |
| MSP/PSP, CONTROL, unprivileged execution, LDRT/STRT | implemented |
| Fault status: CFSR, HFSR, MMFAR, BFAR | implemented |
| MPU: 8 regions, subregions, AP/XN, PRIVDEFENA, HFNMIENA | implemented |
| Lazy FP stacking: FPCCR, FPCAR, FPDSCR, EXC_RETURN bit 4, and the deferred save refused by the MPU (MLSPERR) or made into no memory | asked of the F746 (`sys.c`, `lazy-*`) |
| Tail-chaining: an exception pending at a return is entered on the frame in place | asked of the F746 (`lazy-mm-pend`, `unstk-*`) |
| Stacking and unstacking faults: a frame into no memory, refused by the MPU, popped from either; the derived exception ranked against the original | asked of the F746 (`sys.c`, `stk-*`, `unstk-*`) |
| Exception return from a 0xFxxxxxxx pc in Handler mode, written by BX, LDR, POP or LDM -- and only those: MOV pc, ADD pc and BLX branch to it, as exception entry and unstacking do, and the fetch faults (`pc_not_exc_return`) | asked of the F746 (`sys.c`, `excret-*`) |
| NVIC (98 lines, 4 priority bits), SysTick | implemented |
| The NMI pin, from outside: `--nmi-at N` (`emu_cpu_ops_t::set_nmi`), pending the NMI as ICSR.NMIPENDSET does | implemented; `guest-armv7m-nmi-pin` on both backends |
| Local exclusive monitor | implemented; keeps no address, as the M7's does |
| DWT, ITM and TPIU: data trace, pc samples, exceptions, a program's own words, on `--swo` ([trace.md](../trace.md#stage-4-the-dwt-the-itm-and-the-tpiu-and-the-pin)) | asked of the F746 (`swo.c`); the Cortex-M7's alone, not the other cores' |
| ETM (ETMv4): the instruction trace, in the TPIU's frames beside the ITM's, on `--swo` or `--trace-port` ([trace.md](../trace.md#stage-5-the-etm-and-the-formatter)) | asked of the F746 (`etm.c`); the Cortex-M7's alone; translated code tells it of its branches ([stage 6](../trace.md#stage-6-translated-code-tells-the-etm)) |
| Two cores (`--cores 2`), on every Cortex-M here | the RP2350's way to share them, asked of its own (`mp.c`) -- [below](#two-cores) |
| The FPB, DebugMonitor, its steps, the DWT's debug events; DFSR, DHCSR, DEMCR | asked of the F746 (`dbg.c`) -- [below](#breakpoints-and-debugmonitor) |
| DCRSR, and DHCSR as a probe uses it | not modelled: a debugger is the [gdb stub](../gdb.md) |
| Caches | not modelled |

---

## How it is checked: the board

`tests/armv7m-diff/` builds the *same* test program twice — as a guest
for this frontend and as native firmware for the Nucleo-F746ZG — runs
both, and compares what each printed. No other emulator is involved:
the reference is silicon.

```sh
tests/armv7m-diff/run.py --seed 1 --count 6000          # generated instructions
tests/armv7m-diff/run.py --suite sys                    # the system level
tests/armv7m-diff/run.py --suite dbg                    # breakpoints and steps, the probe gone
tests/armv7m-diff/run.py --suite raw --from x.elf ...   # encodings, not instructions
tests/armv7m-diff/run.py --rerun --emu-args=--jit ...   # a stored board run, again
tests/armv7m-diff/run.py --self                         # no board: JIT vs interpreter
```

Needs `arm-none-eabi-gcc`, `probe-rs` and pyserial; the board's ST-LINK
virtual COM port at 460800.

Three of its suites here, because they answer different questions.

**Generated instructions** (`gen.py`). Each case loads registers, APSR
and the FP state from a seeded generator, runs one instruction and
prints everything. A quarter of operands come from a table of special
values, because a random 32-bit operand is almost never where carry,
overflow and saturation live. Classes cover data processing, shifts,
multiplies and DSP, every addressing mode, the exclusives, branches,
IT, and the FPU — and a growing set written because the random ones
*missed something*, each confirmed by reintroducing the defect:

| class | what a random operand did not reach |
|---|---|
| `fpspecial` | NaN operand order; 3,000 random FP cases did not detect a reversed one |
| `fphalf` | AHP, a directed rounding mode and a negative value at once |
| `carry` | ADC/SBC whose second addition carries: needs `a + b == ~0` exactly |
| `shedge` | register shifts by exactly 0, 32, 33 and 256 |
| `qflag` | Q, which a random APSR has set half the time already |
| `adr` | `Align(PC, 4)`, at both pc alignments |

**The system suite** (`sys.c`/`sys.S`, `sysret.h`): 211 answers to what an instruction
generator cannot reach — the identification and writable bits of every
configuration register, exception ordering and preemption, BASEPRI and
FAULTMASK, every fault and its status bits, escalation, the MPU, the
process stack, lazy FP stacking, stacking and unstacking faults, and a
set of *encoding probes*.

**Raw encodings** (`rawgen.py`). The generated suite only contains what
an assembler writes, so it says nothing about the rest of the encoding
space — 150 million of the 402 million 32-bit encodings are UNDEFINED.
This writes `.inst.w`: uniform random encodings, and real instructions
with one bit flipped, each filtered by the frontend's own decoder to
what is safe to run. The harness takes the fault, records it, and
resumes, so "UNDEFINED" is a result compared like any other. About
54,000 have been run.

**A thousand of each are in the tree, with what the board answered**
(2026-12-24, `tests/armv7m-diff/answers/`, 296 KB; `sys` again on 2026-12-25): the
system suite's, 1,000 generated instructions and 1,000 raw encodings, each as the
image the F746 ran and the text it printed. `run.py --answers FILE` runs the
image again on an emulator and compares, and ctest's `armv7m-board-*` do on
both backends, with no board, in a second. `--pack` makes such a file from a
run on the board, which is what to do after changing `sys.c` or the
harness. Making them found the script itself wrong: it gave the emulator the
runner's 1 MiB of RAM where the board has 320 KiB, and the 25 system tests
that reach past the end of memory found some there.

**sp and pc as operands** (`--regs N`, `--regs-sp`, `--enc`). The
filter keeps every operand in r0-r12, because an arbitrary write to sp
or pc wanders off -- so no encoding naming either had ever been
asked, and that is where `fuzz-armv7m-jit` found the interpreter
executing `bfi pc, lr, #0, #13`. `--regs` takes real register-only
instructions from the corpus and puts 13 or 15 in each register field,
keeping only what still decodes as a register-only operation (a field
of 15 can turn `and.w` into `bl`); `--regs-sp` adds sp as a
destination where the decoder already calls the encoding UNDEFINED,
because one the board executed would end the run. The memory and
system forms were asked by name, with any that could write sp or pc
last.

### What the board corrected

Every one of these was in an interpreter that had already passed the
generated suites:

| | the board's answer |
|---|---|
| a should-be-zero or should-be-one bit that is not | **UNDEFINSTR**, everywhere it was asked -- where the manual says UNPREDICTABLE |
| except a hint (`NOP.W`, `WFI.W` ...) | executes |
| except VRINT's bit 7 | ignored |
| `LDR` with bit 24 set | UNDEFINSTR; it executed as `LDR` |
| `LDRD rt, rt`; a long multiply with RdLo == RdHi; `VMOV r, r, d` into one register | UNDEFINSTR |
| `MRS`/`MSR` naming a register that does not exist | UNDEFINSTR; it read zero |
| D16 and up, on a 16-register FPU | UNDEFINSTR |
| the Advanced SIMD space and an unallocated coprocessor row | UNDEFINSTR, not NOCP |
| CCR at reset | `0x00040200`: BP is RAO/WI |
| BASEPRI | reads back 8 bits, masks with 4 |
| ICSR.RETTOBASE | whether any exception is active but the one handled, that one active or not; 0 in Thread mode. The two ARMv8-M cores count: one, and it is 1 |
| FPCCR.HFRDY at lazy stacking | set |
| `STREX` to another address than the `LDREX` | succeeds |
| AHP conversion of a negative value under RM | rounded as if positive -- fixed |
| **sp or pc where the manual says UNPREDICTABLE**: Rd, Rn or Rm of the 32-bit data-processing, shift, extend, multiply, divide, saturate and bit-field forms; Rt of a narrow load or any store; LDRD/STRD through pc or onto sp; the exclusives; TBB/TBH; VMOV, VMRS, VMSR, MSR | **UNDEFINSTR**: 557 of 557 in one sweep and every named encoding after. The frontend executed them all (2026-10-26) |
| ...and a write-back onto the transfer register, LDRD with W through pc, STM writing back over a base it stores, VSTR through pc | UNDEFINSTR |
| except the forms that may name sp: ADD, SUB, CMP and CMN of sp, MOV to or from it, `str sp` | execute |
| ...and `ADD.W`/`SUB.W sp, sp, Rm` with a shift other than LSL #0-#3 -- ROR, LSR, ASR, RRX, LSL #4, flags or not | **execute as written**: `ror #2` of 0x41 moves sp by 0x40000010. The frontend raised UNDEFINSTR; fuzz-armv7m-jit's corpus on the board found it (2026-11-08) |
| **any write to sp of a value that is not a multiple of four** -- MOV, ADD (16- and 32-bit), ADDW, SUB, MOV.W, `ldr.w sp`, and a load's or store's writeback through sp | **bits [1:0] dropped**: sp + 1 is sp, sp - 1 and sp - 5 are sp - 4 and sp - 8. Flags are the whole result's. The frontend kept them everywhere but MSR; now `sp_write` in the interpreter and `wreg` in the translator, which spares writes that are sp plus a multiple of four (`spwrite.S`, `test_sp_write_board_answers`) |
| except an LDM of one register, or one writing back over a base in its list, and REV/CLZ with their two Rm copies differing | execute -- UNPREDICTABLE, and not refused |
| 16-bit CMP naming pc, and BLX pc | UNDEFINSTR; CMP with two low registers in the hi-register form executes, as does `add pc, pc` |
| **IT, every encoding**: firstcond 1111, AL with an else, an IT inside an IT block | execute: 1110 and 1111 both mean always, and an inner IT replaces the block. The frontend refused all of them (2026-10-26) |
| B\<cond\> (16- and 32-bit) and CBZ/CBNZ inside an IT block | execute **on their own condition**, ignoring the block's: under `it eq` with Z clear, `bne` branches |
| B, B.W and BL inside an IT block but not last | execute under the block's condition |
| **MOV pc, ADD pc and BLX to EXC_RETURN in Handler mode** | branch: the fetch takes IACCVIOL with the target, bit 0 clear, stacked, and the handler is still active. Only BX, LDR, POP and LDM return, as the manual says. The frontend read the value as a return wherever it came from, and hung (2026-10-26) |
| **a store's BusFault**: into memory that is not there, aligned or not, word or halfword | **imprecise**: IMPRECISERR, BFAR not valid, taken after the instruction *after* the store; an unaligned store's bytes inside RAM are written. The frontend raised it precisely, at the store, with BFAR (2026-10-30) |
| a load's BusFault partway -- an unaligned word or halfword running off the end of RAM, LDRD's second word | precise, BFAR **the first byte past the end** whichever byte the access started at -- where the manual says "the address requested by the instruction". The frontend agreed |
| a store's bus error that cannot be taken yet: under BASEPRI, in a higher-priority handler, under FAULTMASK; and with BusFault disabled | waits, pending, and is taken when the priority falls; disabled, a HardFault with FORCED. The frontend agreed |
| **an exception's frame pushed into memory that is not there**, whole or half | **imprecise, as a store's**: the exception is entered on the frame as far as it got, IMPRECISERR -- never STKERR -- with BFAR not valid, and the BusFault taken after it; the words inside RAM land. The frontend took a precise BusFault, STKERR, in place of the exception (2026-10-31) |
| a frame the MPU refuses | MSTKERR, MMFAR not valid, the words inside the allowed region pushed; **checked with the interrupted code's privilege** -- an unprivileged thread's frame into memory it may only read is refused. The frontend pushed every frame as privileged |
| the MemManage from a refused frame against the exception being entered | ranked as two pending exceptions are: the MemManage entered at equal priority (the lower number), **the original entered when it outranks the MemManage**, the loser left pending. The frontend always entered the MemManage, which an outranking original then preempted before its first instruction |
| **a frame that cannot be popped** on exception return, from no memory or a refused region | a **tail-chain** from the return: no frame pushed, the stack pointer and the frame where they were, LR the EXC_RETURN that failed, UNSTKERR (precise) or MUNSTKERR; a HardFault with FORCED when disabled. Read with the privilege of the code being returned to. The frontend pushed a frame onto the main stack and returned through it, and its recovery looped (2026-10-31) |
| **the deferred FP save refused by the MPU** (MLSPERR, MMFAR not valid) | checked with the privilege recorded at the reservation (FPCCR.USER), and **stopped at the first word refused**: those before it land, FPSCR after it does not. The exception is MMRDY's -- a MemManage, or a FORCED HardFault if none could have been taken when the space was reserved, whatever SHCSR says now -- entered **at the FP instruction**, which has not executed, if it can preempt; pended if not, even disabled, while the instruction goes on. **LSPACT stays set only if a MemManage could be taken now**: an escalated HardFault keeps it when MemManage has been enabled since, and clears it when not. The frontend wrote the half straight to the bus (2026-11-06) |
| the deferred FP save into memory that is not there, whole or half | **a store's bus error**: imprecise, IMPRECISERR -- never LSPERR -- the instruction completed and the BusFault taken after it; the words inside RAM land. A FORCED HardFault when BusFault is disabled |
| **an exception pending at an exception return** | a **tail-chain**: no pop and no push, the frame where it was, and the FP half reserved for the code below still reserved -- LSPACT as the returning handler left it. The frontend popped the frame and pushed it again, which reserved the half again (2026-11-06) |
| a MemManage, BusFault or UsageFault pending while SHCSR has it disabled -- by the lazy save, or by its PENDED bit | waits for its enable, then is taken. The frontend took it at once |
| **MMFAR and BFAR** | **one register read at two addresses.** It keeps the first address until its valid bit is cleared; a second fault sets its own valid bit over the first one's address (`far-*`). The frontend had two (2026-12-25) |
| **a branch to a place with no code and bit 0 clear** | the fetch's fault, not INVSTATE: what is at the address is asked first (`even-no-code`). On the M33 and the M55 as well. The frontend refused the state before it fetched |
| execution from `0xE0000000` up | never, whatever the MPU has a region say; the frontend asked the MPU |
| **a return that stops partway** -- a refused word, the FP half due with the unit off (NOCP), an xPSR that does not agree (INVPC) | leaves in the registers what it had loaded by then, and tail-chains on the same frame. The frontend loaded all or nothing |
| a byte or a halfword written to a system register | writes the whole register, with all 32 bits of what was stored turned to the lane; but the part alone where the register is made of parts: the priorities, the interrupts' banks, CFSR. Never a fault |
| FPCCR's LSPACT, USER, THREAD and RDY bits | writable, as the manual says, so a handler can drop a deferred save -- but a read straight after the write returns LSPACT's old value beside every other bit's new one; after a barrier, the new. The frontend kept them read-only (`fpccr-writable`) |
| **any instruction that can write the pc, inside an IT block** | ends the block whatever happens to it -- taken, not taken, or skipped by the block's condition. Under `itt eq` with Z clear, a skipped `bx`, `blx`, `mov pc`, `add pc`, `pop {pc}`, `pop.w {..,pc}`, `ldm.w {..,pc}`, `ldr pc`, `bl`, `tbb` or `tbh` is followed by an instruction that runs outside the block, unconditionally and setting flags; so is an untaken `bne` or `cbz`; and every one of them *taken* lands on an instruction that runs outside it too |

The IT rules are `it_ignores_condition`, `it_writes_pc` and `it_after`
beside `step()` in the interpreter, which decides them all: the
translator gives back any IT block holding a branch other than a last
B, a CBZ or another IT. Each was asked as
a named halfword sequence (`--enc nbfe4+bf08+2001`), six times over, so
that the flags differ between repetitions, with a `mov` placed to show
which way a branch went; `test_it_board_answers` holds eleven of them
for both values of Z and checks the flags after an untaken `bne`, and
the sp/pc table seven 16-bit ones (29 and 5 failures against ad70a01,
the commit before). The ten pc-writers the first runs left out -- ADD
pc, POP and POP.W, LDM.W and LDR.W into pc, TBB, TBH, and BX, BLX and
MOV pc *taken* -- were asked afterwards (`build/armv7m-it7`), skipped
and taken, every target computed from `mov r5, pc` and the stack
balanced, so they run wherever the probe lands: the board ends the
block for all twenty, as `it_writes_pc` had by analogy, and the
emulator agrees on every field but r5, the address it took from the
pc. `test_it_pc_writers_board_answers` holds them; with the encoding
test removed the ten skipped ones fail, and with the pc test as well
the ten taken ones. The harness resumes a faulting probe at
its end now, not four bytes on, which inside a 16-bit probe was the
middle of the next instruction.

**Exception return is decided by the instruction, not the value.** The
run loop recognises EXC_RETURN in the pc before fetching, so it took
any 0xFxxxxxxx value in Handler mode as a return, whatever wrote it.
The manual names BX, LDR, POP and LDM; MOV pc and ADD pc are
ALUWritePC and BLX is BLXWritePC, plain branches. `sys.c` asks each
from an SVCall handler with lr's EXC_RETURN: the board returns for the
first three and, for the others, fetches the address and takes
IACCVIOL, the target stacked with bit 0 cleared and SVCall still
active (`excret-*`; `xn-fetch` and `excret-mov-scan` show the stacked
pc is the target for ten System-region addresses, from either mode).
The frontend read `mov pc, lr` as a return to 0xFFFFFFE8 -- lr held
0xFFFFFFE9, an FP frame, less bit 0 -- which is invalid, so it raised
INVPC and deactivated SVCall under its own handler, and the suite's
recovery then looped. Those three writers now set `pc_not_exc_return`,
out of line (`branch_not_exc_return`), and the run loop fetches; the
JIT declines all three in Handler mode, so the interpreter decides for
both backends. `test_handler_pc_writers_branch` holds it (13 failures
with the fix reverted); interpreted CoreMark on the F746 read +0.35%,
-0.14% and +0.08% at three layouts, which move the old build by 0.22%
on their own.

**A store's bus error is imprecise.** `sys.c`'s `bus-*` tests run loads
and stores across the end of RAM -- SRAM2's end on the board, the host
runner's megabyte in the emulator -- with no MPU. Every load faulted
precisely with BFAR at the first byte outside; every store raised
IMPRECISERR, no BFAR, taken somewhere after the instruction following
it. So a store's bus error now retires the store, sets IMPRECISERR and
pends the BusFault -- or HardFault with FORCED when BusFault is
disabled, "treated as HardFault exceptions when disabled" (B1.5.4) --
and nothing locks up (`bus_error_imprecise`). The architecture makes no
promise how far after, so the test asks only "at the store or after
it". The interpreter takes it before the next instruction; the JIT must
take it there too, or the two backends disagree on every register the
block goes on to write, and a trapping helper can only stop a block
*before* an instruction retires. So the store helper, and the
interpreter fallback, stop the block after it: the helper runs the
instruction again whole through the interpreter -- its earlier stores
write the same bytes again, its registers are written once, since a
store's writeback follows its accesses, which is what made a precise
fault restartable -- counts it, and returns; the dispatcher takes the
pending fault. A store to a device register in the same instruction as
one into nothing is written twice; nothing else is. fuzz-armv7m-jit
found the fallback path first (`armv7m-jit/imprecise-store-in-a-stepped-insn`).
On the F746 under the JIT, against e8ae834: CoreMark 29.89 to 29.92 host
cycles an instruction, Dhrystone 22.90 to 22.88, the retired counts the
same.

**Stacking and unstacking faults had never been asked.** The frontend
set STKERR, MSTKERR, UNSTKERR and MUNSTKERR, and no test anywhere --
unit, fuzzer or board -- read any of them; `fuzz-armv7m-mpu` keeps its
stack in a region every access may use, so that every fault can be
stacked. `sys.c`'s `stk-*` and `unstk-*` run a thread on the process
stack (`sys_stacking`) and point it past the end of RAM or into an MPU
region, enter by SVC or PendSV, and log which handler ran first, its
EXC_RETURN and frame, the status, and what is left pending; the handler
leaves a good frame on the PSP that resumes the thread. The board
answered three things the frontend had wrong (the table above): a
frame's bus error is a store's, imprecise, so the entry completes and
STKERR is never set; the MPU checks a frame with the privilege of the
code it belongs to, both ways; and a failed pop is a tail-chain
leaving the frame where it was, so a handler can mend it and return --
which is how the board test recovers, and why the frontend's version,
pushing a frame of its own, looped. The ranking of a refused frame's
MemManage against the original, which the frontend got half right, is
the pending exceptions' own rule: the higher priority, then the lower
number. `test_stacking_board_answers` holds every case (2 to 10
failures for each of the five changes reverted), and the pending
walk in `test_pending_summary` now pushes onto both kinds of bad stack.
One case first ran with a mistake of the harness's: `MSR faultmask, 0`
is ignored at priority -1, which FAULTMASK itself sets, so it stayed
set and the next SVC locked the core up -- CPSIE clears it.

**The lazy FP save was the one frame nobody had asked about**, and the
frontend wrote it straight to the bus. `sys.c`'s `lazy-*` run a thread
on the PSP that has used the FPU (`sys_lazy`), with its handlers on a
stack of the test's own: the bus cases put a frame in the last bytes
of RAM, where the main stack starts, which the assembly keeps and puts
back. The thread takes an SVC whose frame reserves the FP half where
it cannot be saved, refused by the MPU (whole, from s8 on, or for
unprivileged code only) or past the end of RAM. The handler's first FP
instruction (`sys_lazy_insn`) makes the save, and then the handler
moves the thread onto a whole frame in good memory so that the return
can unstack. The answers are the table's, and ARMv8-M's pseudocode
(`PreserveFPState`, `TakePreserveFPException`) gives all but one: the
stores in order up to the first fault; a fault that can preempt ends
the instruction, and one that cannot pends while it goes on. The M7
departs from it on LSPACT, which it keeps exactly when a MemManage
could be taken now, where ARMv8-M keeps it whenever the fault
preempts: two cases, `lazy-mm-disabled` and `lazy-mm-on-at-save`, take
the same HardFault at the same instruction and differ only in that.
The bus cases never reach any of it: the M7's stores are imprecise, so
LSPERR is never set.

Three other things came out of it. The return the pended MemManage was
taken from showed that the M7 **tail-chains** where the frontend popped
and pushed again: invisible to the 109 tests before it, since the frame
pushed again is the one popped, but not to LSPACT, which the fresh push
set. `tail_chain` takes it in `armv7m_exc_return`, out of line behind
`pending_any`. A MemManage pended while disabled waited on the board
and was taken by the frontend, so `takeable` leaves out a disabled
fault (`fault-pend-disabled` asked all three). And FPCCR's status bits
were read-only, so the first handler to clear LSPACT for a retry
looped: the board says every defined bit is writable. Its first answer
said LSPACT could not be cleared, because the read came straight after
the write: without a barrier, LSPACT reads its old value.
`test_lazy_board_answers` holds every case, and the 19 mutants in
`tests/mutants/armv7m-lazy.py` are each found by it -- after one, the
tail-chain's LR, needed a check that did not start with LR already
holding the value. 114 of 114 system tests, interpreted and under the
JIT. On the F746, interpreted CoreMark went 155.65, 155.25 and 155.17
host cycles an instruction to 154.51, 154.46 and 154.35 at three
layouts (pads 0, 64, 256), the retired count and CRC the same; under
the JIT, 29.39-29.41 both sides.

**And the save that locks the core up was asked by locking the board
up.** A save refused at priority -2 whose space was reserved at -1
(HFRDY clear) has nothing that can take its HardFault. `sys.c`'s last
test, after `DIFF-END` because it does not return, makes one: a
HardFault handler uses the FPU and pends an NMI, the NMI's entry
reserves the half at -1, and the NMI handler puts a no-access MPU
region over FPCAR, with HFNMIENA, and touches the FPU. `run.py` waits
for `LOCKUP-BEGIN` and reads DHCSR, CFSR, HFSR and FPCCR through the
probe without a reset -- a locked-up M7 answers it -- and the
emulator's from its state dump, which prints FPCCR and FPCAR now. The
M7 locks up with **FORCED and IACCVIOL beside MLSPERR**, LSPACT
cleared; the emulator had neither bit. IACCVIOL is this lockup's
alone: four others asked the same way (`run.py --define
SYS_LOCKUP_PLAIN`, with `SYS_LOCKUP_MPU`, `SYS_LOCKUP_NMI`,
`SYS_LOCKUP_HOLE`) -- a fault in the HardFault handler, that with the
MPU and HFNMIENA on, one in an NMI handler, and that with a no-access
region as well -- leave it clear, and the emulator matched each before
the change. FORCED needed the setup's own status cleared first: the
`udf` that starts the test escalates too. And the branch beside it
(`SYS_LOCKUP_HFRDY`: the NMI preempts the thread, so HFRDY is set)
pends the HardFault and goes on, on both. Six board answers, 115 of
115 system tests in each, interpreted and under the JIT;
`test_lazy_board_answers` holds the two that matter, and four more
mutants in `tests/mutants/armv7m-lazy.py` (23, all found).

None of it runs on CoreMark, and it still cost interpreted CoreMark
1.5% on the F746 as first written -- 155.10 to 157.63 host cycles an
instruction, 155.15 to 157.26 and 155.08 to 157.45 with the layout
moved, the wall clock agreeing. `armv7m_exc_return` is inlined into the
run loop, and `return_fault`, smaller now, was inlined into it at four
sites; LTO balanced the loop's size by moving `t32_dp_reg` out, into a
call through a veneer to flash. With `return_fault` and the new
`unstack_fault` out of line (`EMU_NOINLINE`) the loop calls what it
called before, and the figure is 155.57 and 155.36 -- inside the 0.22%
layout moves this row. Under the JIT, 29.92 to 29.88.

**`t_ids` had been turning on the caches.** It writes `0xFFFFFFFF` to
CCR to see which bits stick, and on the M7 that sets DC, IC and BP: the
caches on, never invalidated. The `logv()` after it wrote into the
D-cache and was lost when CCR was put back -- the board logged one
value twice, a difference every run had shown -- and whatever the
I-cache held ran as code, with an effect that moved with the layout:
adding the `bus-*` tests further down the file hung the board, in a
HardFault loop at an address inside `t_ids` that was the middle of a
`bl`. It writes `0xFFF8FFFF` now, and asks nothing about bits 18:16.

The sp and pc rules are one predicate per group in `armv7m_decode.h`,
called by both decoders, and the board's answers to 36 of them are
held without the board by `test_sp_pc_board_answers` (26 fail with the
rules removed).

**What they cost was measured twice, and the two instruments
disagreed by a factor of four.** Callgrind on x86-64 said 2.3% of the
interpreter's host instructions on CoreMark. The F746 said 10.3%:
143.44 host cycles an instruction at 375f9bf, 158.27 with the rules as
first written, 160.65 with the IT rules beside them, the wall clock
agreeing every time. GCC had moved `armv7m_dp_regs_ok` and the
plain-immediate handler out of the loop, which runs from ITCM, into
calls in flash -- a cost x86-64 has no counterpart for. The fast test
is inline and forced now, the rules out of line and called only by an
encoding naming sp or pc, the handler inlined again: 153.69, so 7.1%
above 375f9bf. A PC profile (`scripts/board-pc-profile.py`) puts about
2% in the predicates and the rest in the loop and the handlers around
them, unchanged code among them (`t16_shift_add` +97 samples), which
is code shape. Callgrind against 375f9bf: +4.45% on CoreMark and
+3.37% on Dhrystone interpreted, +3.67% and +2.52% in one partition,
+0.04% and +0.02% under the JIT -- which is this frontend's default
backend and checks a block once. Variants that read dearer on the
board: the handler placed in ITCM out of line (153.65, no better than
in flash), and a pre-filter on the pc-writer test (155.13).

**Asked again on 2026-11-07, at 154.52, two more did nothing.** A PC
profile put 25.5% of interpreted CoreMark's samples in flash -- 22%
once the console's waiting is set aside -- in helpers the ITCM loop
calls through veneers: `cond_holds` 3.05%, `add_c` 2.96%, `dp_op`
2.75%, `rd_u` 2.65%, `ldm_stm` 1.76%, `t32_mul`, `t32_branch_misc`,
`wr_u`. All eight in ITCM beside the loop (`EMU_INTERP_TEXT`, 2.9 KB;
`nm` showed them there and the loop 630 bytes smaller): 154.88, so the
I-cache already held them. And the run loop's EXC_RETURN test with the
pc compared first, so that Thread mode never reads xPSR for it:
154.21, 155.22 and 154.26 against 154.51, 154.46 and 154.35 at three
layouts -- noise. What is left of the 7.1% is not where the code lives
or which test comes first.

**And on 2026-11-08, for sp's bits [1:0], seven variants of one fix
read from -4.7% to +5.5%** on interpreted CoreMark (against 153.99),
while callgrind read every one of them 1.1% *fewer* host instructions
and the JIT 0.00-1.5%:

| the sp mask, and around it | interpreted | under the JIT |
|---|---|---|
| inline at each writer | +1.03% (`t32_dp_reg` moved to flash) | 0.00% |
| in out-of-line helpers reached from the sp/pc test (shipped) | **+0.94%, +1.01%** | **0.00%** |
| ...and 32-bit compares kept off that path in the handlers | +5.5% (`t32_dp_imm`, `t32_dp_reg`, `t16_special` to flash) | +0.06% |
| ...with those three forced inline | +1.9%, +2.6% | +0.12% |
| ...and the eight flash helpers placed in ITCM | -4.7% | +1.5% |
| the compare test inside the helper instead | +2.55% | +0.12% |
| the old code with the helpers in ITCM, no fix | +1.7%, +1.8% | +1.4% |

The shipped one held at six ITCM offsets (`-DEMU_LAYOUT_PAD_ITCM`, 4 to
128 bytes), so it is not where the loop sits. Two things were learned
on the way: **every 32-bit TST, TEQ, CMN and CMP takes the sp/pc path**,
since their "no destination" is a d of pc -- two calls into flash each,
before and after; and a quarter of the interpreter's samples are in
flash helpers whose placement LTO decides anew at each change.

**Both taken on 2026-11-11**, against be39628 (155.44):

| | interpreted, at .text offsets 0 / 64 / 128 / 256 | under the JIT |
|---|---|---|
| the six interpreter-only helpers in ITCM (`EMU_INTERP_HELPER`) | -4.45%, -4.61% | +1.39%, +1.33% |
| ...and compares off the sp/pc path, the three handlers forced inline (**shipped**) | **-2.58%, -4.50%, -4.72%, -4.65%** | **-0.24% at all four** |

The six are `add_c`, `cond_holds`, `dp_op`, `ldm_stm`, `t32_mul` and
`t32_mull`; `rd_u` and `wr_u` stay where they were, since the JIT's
slow path reaches them through `armv7m_load_u`. What cost the JIT 1.4%
with the six alone is not known -- it was as much with `rd_u` and `wr_u`
placed too, and the JIT does not move with its own ITCM offset (16.47
to 16.53 at six) -- and it went with the forced inlines. That leaves
the interpreter about 3.5% above 375f9bf's 143.44, from 7.1%.

**And `rd_u` and `wr_u` on 2026-11-14**, against 86c2122 (151.57 and
148.82 interpreted, 16.46 under the JIT, at .text offsets 0 and 64);
every guest load and store passes through one:

| | interpreted | under the JIT |
|---|---|---|
| both in ITCM (`EMU_INTERP_HELPER`) | -3.02%, -1.31% | +1.94%, +1.88% |
| both forced inline into their callers | +16.65%, +18.81% | +1.76%, +1.70% |
| in ITCM only where there is no JIT (`EMU_HAVE_JIT`, **shipped**) | **-3.02%, -1.31%** | **0.00%, 0.00%** |

The JIT build's code is unchanged by the shipped form -- it is the
binary measured as the base -- and the interpreter-only build takes the
gain. Why an ITCM move costs the JIT build again is not known; this is
the second time, at about the same size, and it was left there. That left the interpreter
about 2.4% above 375f9bf's 143.44.

<a id="the-trace-units-cost"></a>**The trace units (`armv7m_tu.c`,
2026-12-29), and `rd_u` once more.** Nothing of theirs runs while nothing is
traced but a test of a flag where an access has already left the fast path, and
two at the end of a run of instructions. The F746, against dd285460, host
cycles an instruction:

| | before | as first written | shipped |
|---|---|---|---|
| CoreMark, interpreted | 136.40 | 145.57 | **135.68** |
| Dhrystone, interpreted | 159.45 | 171.74 | **158.86** |
| CoreMark under the JIT | 13.12 | 13.07 | 13.15 |
| Dhrystone under the JIT | 14.55 | 14.61 | 14.54 |
| ARMv8-M's CoreMark, interpreted | 152.45 | -- | **145.87** |

The 6.7% was in none of the new code: a third question in the byte-at-a-time
path of an unaligned access had GCC put that path inside `rd_u` and `wr_u`, which
every load and store goes through, 206 and 234 bytes grown to 374 and 426. Kept
out of line by name (`rd_parts`, `wr_parts`) they are smaller than they ever were.
`t32_dual_excl` forced back into the loop beside that measured 133.90, for 2.4 KB
more of ITCM, and was not kept: that room is every frontend's. 5.6 KB of flash.

**Then a profile, before a fourth decode cache** (2026-11-14,
`-DEMU_PC_PROFILE`, CoreMark x40 interpreted, 8,000 samples): the decode
proper -- `exec16`, `exec32`, the length test -- was about 11% with the
execution it leads into, and the run loop's own work about 40%: the
loop 18%, the fetch 8%, and two helpers inlined into every instruction,
the IT field assembled from xPSR only to be tested for zero
(`armv7m_in_it`, 2.7%) and Handler mode read before the pc it gates
could be 0xFxxxxxxx (`armv7m_handler_mode`, 2.0%). The first tests the
bits where they sit now, `xpsr & 0x06000C00`; the second tests the pc
first. Against 5bea05d at two layouts: **146.93 to 142.44 and 146.86 to
142.22, 3.1% faster, below 375f9bf's 143.44**; under the JIT 13.60 to
13.61 and 13.62, the retired counts the same. No decode cache was
built: it could replace at most part of that 11%, and three forms
already lost to the lookup.

**Then the loop's own per-instruction work** (2026-11-14, the same
profile). SysTick was ticked after every instruction as two loads, two
tests and two branches -- CSR's enable, then the counter above one --
about 6% of the samples; ENABLE is mirrored in the counter's top bit
now (`ARMV7M_SYSTICK_ON`; the counter is 24 bits), so an enabled
counter above one is one load and one compare, still exact per
instruction. And the 64-bit retired count was added to in memory per
instruction where nothing reads it until the run returns: once, at the
end. Against 235e345 at two layouts: **142.44 to 135.79 and 142.22 to
135.90, 4.7% and 4.4%**; under the JIT 13.61 to 13.65 and 13.63 to
13.66; retired counts the same. Every reader and writer of the counter
masks or keeps the mirror: CSR and CVR in the SCS, the tick, the JIT's
bulk count, reset.

---

### Where no fault can be taken

A core that has locked up is so until a reset, so `run.py`, whose suite is one
run, had hardly asked.
`tests/armv7m-diff/lock.py` asks one case a run. It loads `lock.c` into the
part's RAM through the probe, its flash left alone, writes the case's number
beside it and lets it go; then it reads `DHCSR.S_LOCKUP`, halts the core, and
reads what is active, the fault registers and what the program logged. The
emulator prints the same at the end of a run (`--dump`, its line `SCS:`).

```
tests/armv7m-diff/lock.py --board f746 --probe SERIAL --emu build/host/emu-host --out DIR
tests/armv7m-diff/lock.py --board f746 --answers tests/armv7m-diff/answers/m7-lock.txt.xz ...
```

96 cases, 2026-12-31: 26 ways to go wrong, from the thread and at the three
priorities below zero, a HardFault's, an NMI's and FAULTMASK's. 54 lock the M7
up. Six things were wrong here:

| at a priority below zero | the Cortex-M7 | here, before |
|---|---|---|
| a load's bus error with `CCR.BFHFNMIGN` | recorded, PRECISERR and BFAR, and the program goes on: the register has been written, with what was on the bus, and the base moved | a lockup, whatever the bit |
| the same bit and a fetch's | a lockup all the same | the same |
| an NMI, or a HardFault, whose vector cannot be read | it is the active exception; HFSR says VECTTBL, and the core stops at `0xFFFFFFFE` with IACCVIOL, having gone to a vector of all ones | stopped before it, the NMI pending |
| an SVC from the thread, its vector and HardFault's not there | that of HardFault, the SVC pending | stopped before it |
| an NMI whose frame the MPU refuses | the same, with MSTKERR and no VECTTBL | stopped before it |
| a refused return, no vector to be read | the HardFault it becomes, active | went on, as if it had been entered |
| an SVC | stands on the SVC | on what is behind it |

What the register holds after an ignored load is the bus's: the address of the
access on the M7, `0x67000000` on an STM32N6, 0 on an RP2350, and 0 here. The
cases log whether it changed and not to what.

Halted in a lockup the M7 gives a debugger the address of the instruction it
cannot get past, where the M33 and the M55 give `0xEFFFFFFE`. The run's last
lines have the instruction's for all of them.

**The cases were wrong before the core was, four times**, each time because
something was left to chance: a return to a frame that was whatever the stack
held, a buffer whose address the compiler chose, a handler whose stack ran over
the program's own variables, and a board whose start leaves PRIMASK set. A case
that differed between two images of the same program said so each time.

ctest `armv7m-board-lock` and `armv7m-board-lock-jit` replay the answers with no
board. None of it is on a path that a program runs: CoreMark on the F746 takes
135.78 host cycles an instruction interpreted, for 135.88 before, and 13.13
translated, for 13.31.

### Breakpoints, and DebugMonitor

A debug event is a probe's, or else an exception of the program's: DebugMonitor, 12.
`armv7m_debug.c` has what makes one -- BKPT, the breakpoint unit (FPB), a comparator of
the DWT told to (v7-M's functions 4 to 7, ARMv8-M's action 1), a step and the M55's
counters -- and who takes it. `tests/armv7m-diff/dbg.c` asked the three parts,
2027-01-02: 90 lines of the F746's M7, 91 of the RP2350's M33 and 98 of the STM32N6's
M55, all given back on both backends (ctest `armv*-board-dbg`).

| | M7 | M33 | M55 |
|---|---|---|---|
| BKPT, DebugMonitor masked | HardFault, `HFSR.DEBUGEVT` and `DFSR.BKPT` | without `DFSR.BKPT` | as the M33 |
| a comparator of the FPB, DebugMonitor masked or off | HardFault | nothing: the instruction is executed | as the M33 |
| a BKPT that a step has come to, in `DFSR` | `BKPT` | `BKPT` and `HALTED` | `BKPT` |
| a watchpoint that nobody takes: `MATCHED` | set | set if DebugMonitor is on and masked | not set |
| what DHCSR keeps of a program's write | C_MASKINTS | C_HALT, C_STEP, C_MASKINTS | C_HALT |
| `FP_LAR`, the lock | there, and unlocked at power-on | none | none |

On all three:

- **The FPB is version 2 with eight comparators and none for a literal.** One matches
  either half of a 32-bit instruction, and an instruction whose IT condition fails as
  well as another.
- "Cannot be taken" is by the group priority (`PRIGROUP`), not by the subpriority.
- **BKPT is executed whatever its IT condition**, which was wrong here: it was skipped.
- A watchpoint's event comes after the access, when the core gets to it. That moment is
  the pipeline's and is not compared; here it is the next instruction.
- **A watchpoint that DebugMonitor cannot be taken for is lost**; MON_PEND written, and a
  counter's overflow, wait.
- A step is one instruction, or one exception's entry. An SVC and its handler's entry are
  one step, and a handler of a higher priority is not stepped.
- A reset by SYSRESETREQ leaves the FPB and DEMCR's vector catches as they were, and
  clears what is DebugMonitor's (`reset.c`, now 113 lines).

**A BKPT with DebugMonitor off stays the guest's "stop here"**, as every guest of this
repository uses it, where the parts have a HardFault. It is the one line of the suite
that the emulator is not asked.

**Nothing of this is asked while the core runs.** With a breakpoint enabled, a step on, or
a watchpoint of a pc, the core goes one event at a time in `armv7m_dbg_run`, by the switch
that the trace units have already, and translated code stands aside; otherwise there is no
test for it. `test_armvm_debug.c` cuts a run at six strides on both backends and has the
same turns each time; and the three trace fuzzers run one side so and the other
translated, whose traces have to be the same bytes (`CFG_ONE_EACH`).

Attached, [gdb](../gdb.md#a-guests-own-debug-events) has the events, and DebugMonitor none.
Not modelled: VC_CORERESET, and ARMv8.1-M's unprivileged debug but for DEMCR.UMON_EN.

## A system reset

AIRCR.SYSRESETREQ starts the guest again, on all six Cortex-Ms: every core is
reset, each device that the emulator makes is as it was at the start, and
**memory is left alone**, so that a program finds what it kept there. The run
says so and goes on, its count of instructions and its cap with it:

```
emu: core 0: system reset by SYSRESETREQ, pc 08000258; the guest starts again
```

The F746 was asked what it leaves (`tests/armv7m-diff/reset.c`, `run.py --suite
reset`, 2027-01-01 and 02): 113 lines, all given back on both backends, and replayed by
`ctest -R board-reset`. SRAM1 and the ITCM keep what they held, and the
registers of the system are a start's. **The trace units are not reset at all**:
DEMCR.TRCENA, the DWT, the ITM, the TPIU and the ETM are as the program left
them, locks included, and CYCCNT goes on counting -- as the manual has it, and as
nothing here did. With exceptions traced, the DWT says that exception 1 was
entered. What the ETM says through a reset is a reading of its manual: on the
board the reset changes the clock in the middle of the stream, and what came was
not to be read.

`again.c` is a guest that asks for it three times, from a line of a program,
from a loop that is in translated code by then and from SysTick's handler, and
with two cores a fourth, from the second: that one has stopped with the first
and waits in the boot ROM again.

A frontend says that its reset starts the guest again by
`emu_cpu_status_t::restarts`, beside the name of what asked, and the run loop
does the rest (`emu_session_restart`). The watchdogs of PowerPC and G4MH do not
say it: a guest that started again there would hide the one event that a
watchdog's test is about, and the run stops.

## Two cores

`--cores 2` gives any of the Cortex-Ms a second one. The architecture says
what a core is and not how two of them find each other, so that is a part's:
the RP2350's, which has two Cortex-M33 (chapter 3 of its datasheet), or for
the Cortex-M0+ the RP2040's. `ARMV7M_CORE_COUNT` is 2 in a host's build and 1
in a board's, where nothing of this is compiled; and a core that is started
alone asks one flag of its own (`armv7m_cpu_t::mp`).

| each core's own | the pair's |
|---|---|
| registers, NVIC, SysTick, MPU, SAU, the local monitor | RAM and ROM, the console, the passthrough window |
| its half of SIO at `0xD000_0000`: CPUID, the FIFO it reads, its doorbells | 32 spinlocks; the same block again for the Non-secure state, which the Secure one also finds at `0xD002_0000` |
| | a device's interrupt, which goes to both: who has it enabled is the program's affair |

**Core 1 waits in the boot ROM** until core 0 has said six words through the
FIFO -- 0, 0, 1, the vector table, the stack, the entry -- each of which comes
back (5.3); a wrong one begins again. What the ROM does with every other word
is as the part answered and as its code reads.

**The part was asked, 59 lines** (`tests/armv7m-diff/mp.c`, `run.py --suite mp
--board rp2350`), one core telling the other what to do and waiting, so that a
line says what happens when a store comes *between* an LDREX and its STREX. The
emulator gives them all back, on both backends, in turns at five quanta and as
threads; the answers are kept, and `ctest -R board-mp` replays them. What they
said that the manual leaves open or a program would not guess:

- The global monitor's granule is 16 bytes, and a STREX of another size, or
  from another state or privilege than the LDREX, fails.
- **Two STREX to one word both succeed** unless ACTLR.EXTEXCLALL is set or the
  MPU calls the address shareable: without it an exclusive never leaves the
  core.
- **An interrupt whose line is up stays pending when ICPR is written.** It did
  not, here, on any Cortex-M since the first: the F746 said the same as the
  RP2350 when it was asked through TIM7. Only a FIFO that still holds a word
  made it visible.

How they run is [os.md](../os.md#smp-on-the-host)'s: in turns, or at once on a
host's threads and on the RP2350's own two. A store asks what it always asked,
is the address between two bounds, and the other core's reservation widens
them (`publish`). Translated code is one core's and a block's context has the
core's number wherever an MPU could tell them apart. What one core leaves for
the other -- an interrupt, an event, a word -- is a flag read where a run
looks for an interrupt (`ARMV7M_READ_MAIL`), and wherever the program can ask
for it: the SCS of the core with TrustZone did not, and a read of ISPR behind
a FIFO's word had not got it.

**An interrupt that is pending and not enabled halved the interpreter**: every
instruction looked again, for as long as nobody enabled it. A write of the SCS
asks now, and an arrival (12db6a83).

On an RP2350 the platform has already given the guest the part's own SIO.
Its GPIO registers stay the guest's; CPUID and what is from the FIFO to the
doorbells are these two cores' (`map_block`, `emu_bus_clear`), so a guest of
two cores there has not got the part's interpolators.

Held by `tests/guest/armv7m/smp.c` (30 checks, 22 on a Cortex-M0+, at quanta
of 1, 64 and the default, both backends, in turns and at once), the board's
answers, and `test_armv7m_cores.c`, whose models are the datasheet's; of the
module's 623 mutants none of what is left is seen by a program, but for the
moments between two threads that a run may not meet.

## The decoder, twice

The interpreter decodes for itself, and that decode is the one the board
checked. `armv7m_decode` is a second, structured description of the
encoding space, for the consumers that *talk about* an instruction —
the disassembler, the pair statistics, the translator. Two descriptions
drift, so they are held together:

- **One copy of each field rule**: the length rule, DecodeImmShift,
  Shift_C, ThumbExpandImm_C and VFPExpandImm are `static inline` in
  `armv7m_decode.h`, and the interpreter calls them.
- **A property test over the whole space**: `test_decode_agrees_on_undefined`
  runs every 16-bit encoding and a spread of 32-bit ones through both,
  asking each whether it is an instruction, UNDEFINED or NOCP.
  `ARMV7M_UNDEF_FULL=1` runs all 402,712,576 (about a minute); they
  agree on every one. It found twelve slots where they did not, and the
  board settled each.

## The disassembler

`armv7m_disasm` prints unified syntax and is tested by **assembling what
it prints**: `tests/armv7m-diff/disasm-check.py` disassembles every
instruction in an ELF's `$t` ranges, feeds the text to
`arm-none-eabi-as`, and requires the original bytes back. That needs no
second disassembler, and a wrong register, immediate, branch target or
width qualifier produces a different encoding. About 170,000
instructions from the generated cases and two firmware images
round-trip. What it cannot see is an instruction the decoder does not
know, since `.inst` assembles to itself — those are counted and are a
failure.

It follows IT blocks itself (a 16-bit ALU instruction is `adds` outside
one and `addeq` inside), because the trace hook cannot pass ITSTATE.

## The JIT

`--jit` selects `armv7m_backend_jit`, built from `armv7m_ir.c` through
the shared IR pipeline. CoreMark on the x86-64 host, 600 iterations,
interleaved medians:

| | time |
|---|---|
| interpreter | 6,116 ms |
| JIT | 555 ms |

Three outcomes per instruction, counted in the run's report:
**lowered** to IR; **helper**, the interpreter's own single-instruction
core called from inside the block, which keeps the block whole; and
**declined**, which ends the block — the masks, CONTROL, MSR/MRS, CPS,
SVC, BKPT, WFI and IT blocks that cannot be lowered whole. Declining
those is a design decision: it makes the interpreter the single place
the context can change.

What the measurements decided, in order:

| step | CoreMark |
|---|---|
| first version: flags packed into xPSR | 1,994 ms |
| flags as four lazy words (`jit_nf/zf/cf/vf`) | 1,943 ms -- and 21% less code |
| SysTick: subtract per block, walk only a block that wraps | 1,446 ms |
| inlined RAM access | 707 ms |
| native SMULxy/SMLAxy, divide, register shifts, TBB/TBH, CLZ, flash literals | 620 ms |
| the shared optimiser deleting pc writes nothing observes | 555 ms |

The flag representation was the obvious target and the smallest win;
the profile said a loop decrementing SysTick once per instruction was
16% of all host instructions. **Profile before choosing.**

**The flags as one word, 2026-11-20.** Four lazy words kept `cmp`
about twelve host instructions and four stores on Thumb-2 -- N and Z the
result stored twice, C and V derived arithmetically. Now `jit_nzcv`
holds the APSR's four bits and nothing else, as the IR's flag word:
EMU_IR_SETF writes it (SUBS, MRS, a bit-field move, one store) and
EMU_IR_GETCOND reads it, with `flags_arm_carry` saying C is ARM's --
set by a subtract that does *not* borrow, which the shared modes and
every other guest here mean the other way. A logical operation's SETF
defines Z, S and C only, so V is kept; a carry in (ADC, SBC) and an
instruction in an IT block write the word whole. Three passes learnt
that a guest register can *be* the flag word, and the condition
forwarding that after a result's own flags EQ, NE, MI and PL are the
result against zero (`tst; bne`). On the F746 it was 1.6-2.0% *slower*
at first; with SETF taking its operands where they are, not copied into
r0 and r1, CoreMark is **0.62% faster** than the four words at both
layouts (11.27 to 11.20), Dhrystone 0.3%. And since the word holds the
flags alone (`flags_alone`), a SETF defining all four stores the APSR's
top nibble without reading the word first -- SUBS, MRS, AND, store:
CoreMark **6.1% faster** again (11.19 to 10.51, both layouts; G4MH's
flags took the same design, [g4mh.md](g4mh.md#the-flags-apart-from-the-psw-2026-11-21)).
Since 2026-11-22 without the AND: `jit_nzcv`'s bits 27:0 are
undefined, the host's Q and GE left in them, and `armv7m_flags_pack`
takes bits 31:28 alone -- 1.48% / 1.38% faster (10.16 to 10.01).

Its chains go on past the loop cap: `a7_count` runs SysTick, so the
target says `count_events`, and `a7_count_horizon` gives SysTick's next
tick -- the counter's value, or the reload and one at zero, never when
disabled -- as the outer limit of the cap's check in translated code
([../jit/README.md](../jit/README.md#the-loop-cap-checked-in-translated-code-emu_jit_cap_state)).
Without a horizon the check was not emitted and ARMv7-M paid 1.2% for
it all the same (10.03 to 10.15), the dispatcher's loop changing shape;
with it, **9.77 / 9.78, 3.74% faster** at two layouts, the retired count
and CRC equal (2026-11-29). Every write to the SCS sets `irq_maybe`
(`scs_write`), so a chain whose deadline moved sooner -- SYST_CSR, RVR
or CVR written inside it -- ends at its next check, and the next
dispatch reads the deadline again. The nvic guest measures it in
instructions (`systick-cvr-late`, `systick-csr-late`): a write moves
the tick to 64 instructions away at 24 phases of the 512-instruction
window, and the handler keeps the wait loop's count. The worst is 2
instructions late interpreted and 80 under the JIT, on the host and on
the F746 alike; without the flag, 380 and 356 on both, past the test's
bound of 256 (two checks). `test_systick_horizon` holds the horizon to
the interpreter's own count to the tick -- from zero, at the tick and in
flight -- and the flag for RVR, which moves the deadline only from a
counter at zero, which no guest can hold at a dispatch.

The count is applied when a chain returns, so two things differ from
the interpreter by up to a chain: SYST_CVR read inside one is its value
at the dispatch, and a reload the count crosses takes RVR as it is
then -- RVR written within a chain of a CVR write is the period that
follows it, where the interpreter would have reloaded the old value
first. Both are timing, as an interrupt arriving a block late is; the
nvic guest waits for CVR to move before it changes RVR.

CoreMark's ticks are two such readings, and mostly agree with the
interpreter's because both are late by the same two instructions. Where the buffer
has compacted in between, the second is made by the interpreter and is exact: at 57
of 80 sizes of the buffer, 72 KB to 256 on four cores, the total was 2 more. Its
`-both` tests allow a block's 64 (`SAME_NEAR`); the retired count is compared exactly.

What a block may assume, and what invalidates it:

- **Context** (`armv7m_jit_ctx`): Thumb, inside IT, Handler mode,
  privileged. A block is only entered under the context it was built
  for. Anything that changes it from inside a block — a fault from a
  load, a helper, an interworking branch — rewrites `jit_ctx` before
  the dispatcher looks.
- **Generation** (`jit_gen`): any MPU register write, and CCR's
  UNALIGN_TRP or DIV_0_TRP changing. The inlined memory window and the
  native divide are specialised on those. The window is the RAM the stack
  is in, **at any address**: below `0x10000000` it was refused from the
  first commit on, with no reason beside it, and a guest there took the
  checked path for every access. With its RAM at `0x10000` Dhrystone took
  418.5 M host instructions for 117.7 now, CoreMark 319.7 for 144.6
  (callgrind, 2027-01-01; `test_armvm_window`).
- **Self-modifying code**: nothing on this architecture announces it, so
  a store into a page translated code came from (`smc_*`, a bitmap of
  writable pages) discards the translations -- and **stops the block
  that made it** (`smc_stop`), whose own later instructions may be the
  ones rewritten: the interpreter reruns the store from its encoding as
  it was before the store, and the next instruction is fetched again.
  The architecture would let them run stale until an ISB; the
  interpreter never does, and fuzz-armv7m-jit, given the program in
  writable RAM (`CFG_SMC`), found the JIT doing it at once (a `movs`
  two instructions on, r1 5 against 0), and then the rerun fetching a
  store that had rewritten itself (`str r1, [r0]` read back as `movs r0,
  #0`). Code in flash costs one compare per store and nothing else.
- **A block stops before a known entry** (`emu_jit_entry_known`): a pc
  a block begins at, or did until it was evicted, ends the block being
  translated, with a chained exit to it. Two thirds of what CoreMark x200
  translated at 96 KB was a second copy of code already in the buffer;
  with the stop it compacts 2 times where it compacted 32, and runs 42%
  faster on the F746 ([backend/thumb2.md](../backend/thumb2.md#what-a-block-shares-with-the-blocks-already-there)).
- **ISB ends a block through the dispatcher**, so an exception the
  guest has just pended is taken before the next instruction — two
  board tests failed until it did.
- **IT blocks are lowered whole** as straight-line code with
  conditional writes, or not at all. A load or store in one is
  *predicated* rather than selected (`emu_ir_mem_if`): skipped outright
  when the condition fails, because an access cannot be done and then
  undone. And it is the one member that can be observed part way --
  a fault stacks xPSR and the handler returns into the rest of the
  block by the ITSTATE it finds there -- so xPSR carries the member's
  ITSTATE across the access and gets its old value back after it.
  The dead-put pass drops the restore between two accesses. `itblock`
  checks both: a skipped store that lands, and a misaligned `LDRD`
  that faults inside `itee eq` and must come back with the else half
  still skipped.

  **The cheap half was measured first, and took none of it.** These
  were 25 blocks the translator declined (`declined IT:25`), 6.4% of
  Dhrystone under the JIT. A literal load from flash is a constant and
  could select like any ALU result -- and none of the 25 was that:
  Dhrystone's hot blocks hold real accesses, `ittte eq; ldreq; moveq;
  strbeq; movne` in Func_1 and `strls` and `ldreq` elsewhere. With the
  predicate, x86-64 JIT Dhrystone went 0.076 s to 0.050 s.
- **r15 is the pc, and the optimiser has to know it.** The pc slot is
  register 15 in this frontend's register file, and a block that ends
  on a computed target does it with `EXIT` on `GET r15` after something
  has written it. A pass that deletes pc writes nothing observes would
  delete that one — `EXIT` overwrites the pc — unless a `GET` of the
  register whose slot is the pc counts as an observer. It does, and
  `test_setpc_kept_when_a_register_reads_it` is that case.
- **Reads of the image that are not literals go through the image
  window.** A literal from flash is folded to a constant; what is left
  is reads through a pointer -- Dhrystone's string literals byte by
  byte, CoreMark's constant table in `.text` as halfwords -- and they
  used to be a helper call each: 621,495 on Dhrystone, 57,512 on
  CoreMark x40. The frontend counts them and arms the window as RV32
  does ([../backend/x86_64.md](../backend/x86_64.md#the-image-window)).
  On the F746 at 96 KB, Dhrystone 36.78 host cycles an instruction to
  22.73, crypto 30.27 to 26.81, CoreMark 34.65 to 33.51. On Thumb-2 the
  window is in the memory stub rather than in line, because in line it
  took this CoreMark to 49.19
  ([../backend/thumb2.md](../backend/thumb2.md#the-guest-ram-window)).

### The scalar floating point

Every Cortex-M here that has a unit has it in translated code, since 2027-01-01
(`armv7m_ir_fp.c`). Until then each instruction of it was a step of the
interpreter from inside the block, decoded again each time, and a program of
floats was slower translated than interpreted. Whetstone x100, whose guest is new
(`armv7m-whetstone` and the other two cores'):

| host cycles an instruction (and seconds) | before | translated | interpreted |
|---|---|---|---|
| ARMv7-M on the F746, a Cortex-M7 | 358.5 (7.05) | **18.7** (0.36) | 291.2 (5.72) |
| ARMv8.1-M on the N6, a Cortex-M55 | 358.5 (2.61) | **21.4** (0.15) | |

- **What computes is handed on as it stands**, `EMU_IR_NATIVE`: the host's own
  instruction on Thumb-2, whose rounding, NaNs, flushing and flags are then the
  architecture's ([backend/thumb2.md](../backend/thumb2.md#the-guests-own-floating-point)),
  and a call of the interpreter's arithmetic on x86-64 and where the host's unit
  has not got it -- a double on the F746.
- **What only moves bits is the IR's**: VMOV in every form, VABS, VNEG, VSEL, loads,
  stores and lists of up to 16 registers, FPSCR to the APSR.
- **The unit's being ready is in a block's context** (`ARMV7M_CTX_FP`): on, a context
  made, no save deferred. The first instruction of a context is stepped, and leaves
  for the block of the other key; nothing behind it asks anything, and nothing but an
  access can fault.
- **Which encodings are instructions is asked of the interpreter**, by running it once
  as the block is made with the registers put back (`runs`). What the M7 refuses for a
  should-be bit the M33 does not, and a second list would have been a second answer.
  What may not be run is refused first: a VMRS of a register that is not FPSCR may
  change the state it reads (the Secure FPCXT does).

Stepped still, by design: a list of more than 16 registers, and on ARMv8.1-M a write
of FPSCR, which may move LTPSIZE.

**`fpmix` is what holds it.** The boards' answers are each instruction alone, and
what translated code keeps is between two. `fpmix.py` writes rows of them, 160 to a
core: arithmetic in every form, moves, accesses that are quick, slow, misaligned or
refused, integer code, IT blocks, branches out of the middle, changes of mode.
`fpmix.c` runs each 24 times over registers, memory and modes where something
happens, a handler takes the registers that a refused access stacked into the sum,
and then all of it again with CCR.UNALIGN_TRP set, where no access is inline. A line
a row: the same interpreted and translated on the host (`guest-*-fpmix-*-both`), and
translated on the boards:

| | rows, twice each | differ |
|---|---|---|
| F746: an M7's, an M33's and an M55's | 160 each | 0 |
| N6: an M55's, two seeds | 60 each | 0 |

A backend that gave every one to the interpreter would print the same, so
`fp-lowered.py` reads the translator's report. It found two things, both on the M55. IT
blocks with a double in them were given back, 518 times in one run where the M33's had 3:
the decoder that an IT block goes through does not know ARMv8.1-M's. And a program built
for an M33 had every one of its instructions stepped, and ran right: it writes FPSCR as an
M33 has it, which on an M55 leaves LTPSIZE at 0, and only a 4 was lowered.

### The peripheral window

A guest on this frontend is a Cortex-M program, and on the F746 the
peripherals it drives are the board's own, identity-mapped. Translated
blocks inline them on Thumb-2 once the guest has made
`EMU_JIT_PT_ARM_AT` (64) accesses through the bus -- RV32's rule and the
backend's lowering unchanged; the frontend sets `has_pt`, and arms in
`bind` with one flush between slices. The window is under the RAM
window's conditions, so an enabled MPU refuses both.

`mmiobench` (`tests/guest/armv7m/`) runs RV32's four kernels on GPIOB
and on a RAM word with the same code, timed by TIM2, which the guest
starts itself: SysTick counts instructions here, so no guest clock
could tell the kernels apart. TIM2 ticks per kernel on the F746 at
aff384e and after, at three buffer offsets (`EMU_LAYOUT_PAD_BSS` 0, 64,
256):

| kernel | helper | inlined | speedup | after, against its RAM control |
|---|---|---|---|---|
| read | 9.02-9.19M | 1.64M | 5.5-5.6x | 1.22x |
| write | 7.19-7.20M | 1.23M | 5.8x | 1.36x |
| rmw | 21.4-22.8M | 1.76M | 12.2-13.0x | 1.30-1.36x |
| poll | 9.12-9.13M | 1.63-1.66M | 5.5-5.6x | 1.17-1.18x |

62.87-64.78 host cycles an instruction to 16.40-16.52 over the run; the
interpreter is 170.16. The RAM controls move by -1.2% to +2.7% with the
buffer offset, and ARMv7-M CoreMark, which drives no peripheral and
never arms, read 30.60-30.70 before and 29.89-30.01 after -- inside the
29.64-30.86 that the code offset alone gives it at aff384e.

Its checks run before arming and after: a store into a read-only hole
(the RCC clock tree) and one past the window must each raise one
**imprecise** BusFault -- IMPRECISERR, no BFAR, as the M7's store does
([what the board corrected](#what-the-board-corrected)); the hole's
readable, and the word above it writable. 160 checks, 0 failures, both
backends on the F746 (2026-11-08). They asked for a precise fault with
BFAR the address when written, and that was right then: 208 checks, 0
failures at 7223b08, and with the backend's hole tests removed the
second round alone failed, on exactly the two hole checks, eight times
each. The next commit made stores imprecise and nothing ran the guest
again: from then on it failed 96 checks on the board, on both
backends, and its handler stepped over the instruction after each
refused store, since an imprecise fault's stacked pc is past the store
already. It steps over a precise fault only now.

How it is checked: every stored board run again under `--jit`
(`--rerun --emu-args=--jit`), the `armv7m-jit-vs-interp` ctest, which
runs 3,000 generated cases both ways *and requires block entries*, and
JIT variants of every guest. Mutation runs confirm the instrument: each
of seventeen deliberate mistakes in the translator — carry, overflow,
condition codes, IT selection, writeback, shift edges, Q, TBH scaling,
divide by zero — fails at least one of the three. Three first passed
everything, and the `carry`, `shedge` and `qflag` classes exist because
of them.

---

## Guests

`tests/guest/armv7m/`, built with the ARM toolchain, **for the M7's own
map**: the image at the flash's `0x0800_0000`, a 16 KiB ITCM at zero,
RAM from the DTCM's `0x2000_0000` on ([memory.md](../memory.md#armv7-m)).

| Image | Purpose |
|---|---|
| `hello` | hand-written, 16-bit encodings only |
| `alu` | compiled C; found three decode defects the assembly could not |
| `itblock` | IT, ITT, ITE, ITTTT and the in-block flag rule |
| `nvic` | SysTick, exception entry and return, PRIMASK, an external source |
| `t2exec` | the real Thumb-2 encoder, emitting into RAM and executing it |
| `coremark`, `dhrystone`, `crypto` | the shared benchmarks, with SysTick as the clock |
| `mmiobench` | GPIOB against RAM through the passthrough window, timed by TIM2 -- see [the peripheral window](#the-peripheral-window) |
| `tcm` | code copied into the ITCM and run there, rewritten and run again; the DTCM's edges and the SRAM above it |
| `fpmix-m7`, `-m33`, `-m55` | rows of floating-point instructions drawn for the core -- see [the scalar floating point](#the-scalar-floating-point) |
| `whetstone`, `whetstone-digest` | the benchmark, and its results, the same on every core and backend (`compare-digest.py`) |
| `stepover`, `faulthead` | a store's imprecise BusFault stepped over, and a fault at a block's first instruction, then a lockup: the run's total on both backends (`same-on-both-backends.py`) |

The benchmarks keep time with SysTick (`systick_clock.h`), which in this
emulator counts instructions. That makes them tests as well: the
interrupt lands thousands of times a run in the middle of compiled
code, and the benchmark's own checksum has to survive it.

**Each runs as an ELF too, and until recently none of them did.** Reset
reads the vector table at VTOR, and VTOR followed the reset pc -- the
load address for a `.bin`, which is the table, and `e_entry` for an
ELF, which is the reset *handler* with the Thumb bit set. So an ELF read
its stack pointer and reset vector from an odd address inside its own
code and ran 0 to 2 instructions from an address that changed with the
build. ctest ran only the `.bin`s. `boot` now points VTOR at the base of
the segment holding `e_entry`, where the table is, and lets `e_entry`
win when that table's reset vector disagrees; `guest-armv7m-alu-elf`
runs the ELF path. gdb, which needs the ELF for its symbols, is what
found it.

## gdb

`--gdb` serves this frontend: `src/frontend/armv7m/armv7m_gdb.c`
describes r0..r12, sp, lr, pc and xpsr as gdb's
`org.gnu.gdb.arm.m-profile`, so gdb knows it is talking to a Cortex-M.
`xpsr` is packed from the JIT's split flags before it is read. The FP
registers, MSP/PSP and the masks are not described -- see
[../gdb.md](../gdb.md) -- and `scripts/gdb-check.sh` attaches a real gdb
to `armv7m-alu.elf` and checks what it sees.

## Pair statistics

`-DEMU_PAIR_STATS=ON` histograms adjacent executed pairs, as for the
other frontends. Register numbers are biased by one inside the table,
because the shared histogram reads 0 as "no register" and r0 is the
busiest register on ARM. Flags are not registers there, so `cmp; bne`
counts as independent. CoreMark: 29.0% of pairs are dependent, 8.2%
with a dead intermediate, 2.6% address generation into an access.

## Firmware

```sh
cmake -B build/f746-armv7m -DEMU_PLATFORM=stm32f746 \
      -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake \
      -DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV7M=ON -DEMU_NET=OFF \
      -DARMV7M_GUEST=alu
cmake --build build/f746-armv7m --target flash
```

`ARMV7M_GUEST` is `hello`, `alu`, `itblock`, `nvic`, `t2exec`,
`mmiobench`, `crypto`, `dhrystone` or `coremark`, embedded as the flat `.bin`: the
vector table is its first word, so the load address is VTOR.

Run on the Nucleo-F746ZG -- an emulated Cortex-M7 on a real one -- on
both backends, every guest passing with **the retired count the host
gives, to the instruction**, and the firmware's cycle count agreeing
with the wall clock on the host end of the UART:

| guest | interpreter | JIT, 32 KB cache |
|---|---|---|
| `hello`, `alu`, `itblock`, `t2exec` | 22, 190, 218, 2,197 retired | the same |
| `nvic` | 92,709 retired, 288 host cycles each | 81,030 (SysTick is block-granular), **95.5** |
| `crypto` | 2,329,855, **296.0** | 659.6 -- 19,788 translations: the cache is a queue |
| `dhrystone` | 9,056,320, **309.9**, 12.8 s | 9,057,193, **91.2**, 3.7 s; 579,463 interpreted |
| `coremark`, 40 iterations | 11,144,363, **289.8**, 14.7 s, "Correct operation validated" | 11,145,477, **279.2**, 14.2 s |

That table is the first board run. Once IT blocks holding a load or a
store were lowered, every guest was run again on both backends -- all
passing, the retired counts the host's -- and the two benchmarks under
the JIT against a worktree at the commit before, since much else had
moved in between:

| JIT, 32 KB | before | after |
|---|---|---|
| `dhrystone` | **78.31**, 3.20 s, 579,310 interpreted | **40.17**, 1.63 s, 1,033 interpreted |
| `coremark`, 40 iterations | 234.82, 11.90 s, 13,114 interpreted | 238.19, 12.08 s, 1,115 interpreted |

CoreMark at 32 KB is translation-bound (23,000 translations), and +1.4%
on it is inside what layout alone moves on this part.

Two things in the *platform* stood between this frontend and its first
board run, and neither is in the frontend:

- **The board's clock hook called `set_time` unconditionally.** Every
  hook in the contract is optional, ARMv7-M supplies none (SysTick
  counts retired instructions in the core), and the host runner had
  always tested for NULL. The first firmware printed `ARMV7M-ALU-OK`,
  then branched to address 0 at the end of the slice: a HardFault with
  INVSTATE, read off the probe in one `bt`.
- **No staging for an ARMv7-M guest**, so the firmware would not
  configure. `ARMV7M_GUEST` is in `cmake/guest-image.cmake` now, and
  `f746-armv7m` is a build-matrix row.

And one in the guests: `start.S` put the initial stack at 0x8010_0000,
the top of a host's megabyte, where the F746 gives a guest a fifth of
that. The table carries 0 now, meaning **the loader's stack** -- the top
of whatever RAM the machine has, as the RV32 and PowerPC guests already
take it -- and `boot` keeps that rather than loading zero.

At the 32 KB of that first run the JIT only won where the working set
fitted (Dhrystone 3.4x, `nvic` 3x) and lost where it did not (crypto
2.2x slower), the same threshold [../jit/tuning.md](../jit/tuning.md)
describes for the other frontends. At 96 KB it is 34.7 host cycles an
instruction on CoreMark and 31.3 on crypto. **At 64 KB CoreMark does
not fit**: 106.41, with 10,226 translations and 289 compactions in a
40-iteration run, still ahead of the interpreter's 178.3, while crypto
is 32.39. So an ARMv7-M firmware defaults to 96 KB, where an RV32 one,
whose CoreMark fits 64, takes 64.

### The interpreter, profiled on the board

The interpreter cost **2.7x RV32's per instruction** on the F746, and
the profile said why in one run: **a third of the time was the
instruction fetch**, which went through two out-of-line calls per
halfword -- `armv7m_mem_fetch16`, then `mpu_permits`, which re-derived
the privilege level to answer, with the MPU off, nothing more than "not
in an execute-never space". The data accesses took the same route for
another sixth.

Tick-sampled (`-DEMU_PC_PROFILE=8192`), CoreMark interpreted,
`RelWithDebInfo`, both frontends in the same firmware configuration:

| | share of samples |
|---|---|
| `armv7m_run` (the loop, decode and the inlined execute) | 52.3% |
| `mpu_permits` | 16.7% |
| `armv7m_mem_fetch16` | 15.8% |
| `armv7m_mem_read`, `rd_u`, `armv7m_mem_write` | 6.8% |
| the rest of execute (`add_c`, `cond_holds`, `dp_op`, `ldm_stm`) | 7.0% |

RV32's interpreter met this as `fetch_guard` (CLAUDE.md: 9.3% for one
branch), and the shape of the answer is the same: the common case
inline. `armv7m_mem_read`, `armv7m_mem_write` and `armv7m_mem_fetch16`
are inline now, answering from the bus's cache when the MPU is off --
every data access permitted, a fetch refused only from the
execute-never spaces -- and otherwise calling the checked forms, which
raise the fault. They read `mpu_ctrl` itself rather than a flag derived
from it, so there is nothing to keep in step.

Against a worktree at the commit before, same configuration, retired
counts and results identical:

| interpreted | host cycles / guest instruction, before | after | |
|---|---|---|---|
| `nvic` | 307.7 | 211.2 | 1.46x |
| `crypto` | 318.0 | 169.4 | 1.88x |
| `dhrystone` | 334.9, 13.82 s | 212.5, 8.77 s | 1.58x |
| `coremark`, 40 iterations | 302.5, 15.38 s | 178.3, 9.07 s | 1.70x |

The JIT does not move (CoreMark 34.4 to 34.7, crypto 31.5 to 31.3),
which is what to expect: translated code has its own inline RAM path,
and the helpers it calls are a small share. RV32's interpreter, in the
profiling configuration, is **107.5**; ARMv7-M's is 182.5 there, so the
gap is 1.7x now. What is left of it is spread thin -- the scan of the
pending words before every instruction (about 3%), the IT state and
the EXC_RETURN test, SysTick -- and the largest of those would need a
summary of `pending[]` kept by its five writers, which is the derived
state CLAUDE.md warns about.

**A second round** took three per-instruction costs out of the loop,
each measured on the board at three `-falign-functions` layouts against
the one before -- every layout of each step below every layout of the
step before:

- the **whole instruction in one fetch**, both halfwords from the bus's
  window at once (`armv7m_fetch_insn_hit`) where a 32-bit instruction
  made the MPU, execute-never and window tests twice;
- **SysTick's common tick inline**, a decrement when the counter is
  above 1, where every instruction called `armv7m_systick_tick`;
- **no pending-exception scan unless something is pending.** Removing
  the scan outright, as an upper bound, was worth 6-8% -- more than its
  3.3% of samples, through the loop's code and registers. It is gated
  on `pending_any` now, the OR of the pending words, which one helper
  recomputes on every write of them. `test_pending_summary` walks the
  exception model at random -- pend, unpend, a level line, takes onto
  good stacks and bad, returns that re-pend -- and requires the summary
  to equal the OR after every step; each of the five writers bypassed
  fails it, two of which nothing else in the tree noticed. Its first
  version reached none of those paths, because nothing in it was
  enabled, and said so only because it counts what it reached.

Against a worktree at b6724fd, results and retired counts identical:

| interpreted | host cycles / guest instruction, before | after | |
|---|---|---|---|
| `nvic` | 211.7 | 205.9 | -2.7% |
| `crypto` | 169.0 | 158.9 | -6.0% |
| `dhrystone` | 206.9 | 192.7 | -6.9% |
| `coremark`, 40 iterations | 177.9 | 161.9 | -9.0% |

CoreMark has gone 302.5 to 161.9 over both rounds, 1.87x; in the
profiling configuration ARMv7-M is 165.2 against RV32's 107.5, a gap of
1.54x where it was 3.1x. What is left, by the same profile: decode and
execute 53% of samples, the loop and `step` 29%, fetch 9%, data
accesses 9%. The next lever looked like the decode itself -- the
execute functions take raw halfwords and decode as they go -- and was
not: see [the next section](#the-run-loop-in-itcm-and-the-decode-cache-that-lost).

### The run loop in ITCM, and the decode cache that lost

**`armv7m_run` is in the F746's ITCM** (`EMU_INTERP_TEXT_SECTION`, on by
default there and nowhere else). With the decode it inlines it is
8.6 KB, twice the part's 4 KB I-cache, and from flash its figure moved
with where the linker put it. Against a worktree at 22efa80, retired
counts, checksums and `crcfinal` identical, and the wall clock taken
from the host end agreeing:

| interpreted, F746 | before | in ITCM | |
|---|---|---|---|
| `coremark`, 40 iterations, three function alignments | 161.9 / 172.9 / 164.3 | 143.6 / 143.8 / 144.3 | -11 to -17% |
| `coremark`, wall clock | 8.23 s | 7.28 s | |
| `nvic` | 206.0 | 177.8 | -13.7% |
| `crypto` | 158.9 | 139.8 | -12.0% |
| `dhrystone` | 192.7, 7.96 s | 169.9, 7.01 s | -11.9% |

The spread across alignments went from 11 cycles to under 1, which is
the other half of the result: the figure is a property of the code now
and not of the link. The JIT does not move (CoreMark 34.71 against
34.61), since it runs from its buffer.

**The N6 is the opposite**, which is why the option is per platform and
separate from `EMU_HOT_TEXT_SECTION`: 167.2-167.3 from ordinary memory
and 175.2-175.3 from ITCM, 4.8% slower at all three alignments. Its M55
has a 32 KB I-cache, which holds the loop; why ITCM then costs is not
established.

**The decode cache was built three ways and measured worse every time**,
which is a result about the M7 rather than about the idea: PowerPC's
cache is worth 35% on a host, and its decode is a table lookup and an
extended-opcode search. Each version kept the interpreter's own decode
-- the one checked against the M7 -- and moved the fields a leaf
extracts into a 16-byte entry keyed on the pc and the bits:

| CoreMark, F746 | host cycles / instruction |
|---|---|
| no cache, from flash | 161.9 / 172.9 / 164.3 |
| 16-bit instructions cached | 178.1 |
| 32-bit only, inlined into the loop | 182.9 / 184.1 / 182.3 |
| 32-bit only, out of line | 164.8 / 169.9 / 187.4 |
| ...the same binary, every entry "run the leaf" | 190.9 / 194.2 / 223.3 |
| no cache, in ITCM | 143.6 / 143.8 / 144.3 |
| 32-bit only, in ITCM | 148.7 / 147.7 / 148.8 |

Callgrind said the 32-bit cache saved 3.5% of host instructions (441.2M
to 425.7M), and the 16-bit one cost 4.6%. On the board the 16-bit
decode is a few compares and the field extraction is one `UBFX` each,
which costs less than the lookup and the indirect branch that replace
them. The decoded forms do save what they were for -- the
same-binary row, which only toggles whether an entry is decoded, is
25-35 cycles behind -- but the lookup and the code it adds give it all
back, and with the I-cache taken out of the question the cache is still
3% behind. Misses were not the reason: 3.5% of lookups on CoreMark and
3.1% on Dhrystone at the board's 256 entries.

**The execute-never test on the fast path had nothing that could fail
it.** `tests/armv7m-diff`'s `xn-default` fetches from the peripherals,
and passed with the inline test removed: no cache ever holds an address
the checked path refused, so a fetch from one always misses and is
refused there. The only case the inline test decides is a region that
*straddles* an execute-never boundary -- fetching its lower half fills
the cache with all of it -- and `test_fetch_execute_never` builds
exactly that, a RAM region across 0x40000000. With the inline test
removed it fails 5 checks; with the MPU test removed the stored
`sys` answers differ on 4.

## How it began: the encoder, executed

hardware.** It began as a way to test the Thumb-2 backend without hardware, and
that worked first: the real
`src/backend/thumb2/encode.c` compiles into a Cortex-M guest,
runs on this frontend on an x86 host, emits instructions into
guest RAM and **branches to them** --
`tests/guest/armv7m/t2exec.c`, asserting `T2EXEC-OK`.

That closes a gap this file has complained about since the
backend existed. `scripts/t2-check-encodings.sh` compares emitted
bytes against `arm-none-eabi-as`, which catches a wrong
*encoding* and cannot catch a wrong *choice* of encoding -- an
emitter that assembles perfectly and is the wrong instruction for
its operands. Confirmed against the two historical defects by
reintroducing them: removing the shift-by-zero rewrite gives
`FAIL lsr-0-is-a-move`, and reversing the imm3:imm2 split kills
the guest. The first of those originally cost a Nucleo, a flash
cycle and two architecture tests.

Named `armv7m`, not `thumb2`: `src/backend/thumb2/` owns every
`t2_` symbol and those are an *encoder*. This is a decoder.

**What it decodes**: the 16-bit integer set, the 32-bit
encodings a compiler actually emits (chosen by compiling C and
reading the disassembly rather than by working down the manual),
IT blocks, SysTick, the NVIC, and exception entry and return.
Guests in `tests/guest/armv7m/`: hello, alu, itblock, nvic,
t2exec -- 6/6 in an `EMU_GUEST_ARCH_ARMV7M=ON` tree.

**Five defects, every one found by running a program and none by
a unit test**, which is this file's most-repeated lesson arriving
again. Four were the same class -- a field read too few bits wide,
aliasing one group of instructions onto another:

| | read | needs | symptom |
|---|---|---|---|
| shift/add/sub group | 2 bits | 3 | `movs r0,#16` ran as `lsls r0,r2,#0` |
| modified immediate | bits 10:9 | bit 9 | rejected every immediate with `i` set |
| extend group | 6 bits | 8 | swallowed **CBZ**; a branch became a zero-extend |
| MOVW/MOVT | masked 0x7B vs 0x24 | — | provably constant; neither ever decoded |

The fifth is the one worth keeping separately: the whole
0xE8xx-0xEFxx range sat behind `op1 == 3` and is `op1 == 1`, so
`add.w r5, r5, r5` reported as unimplemented while its handler
was forty lines below in a block the decoder could not enter. Two
more of the same shape followed -- the barriers checked *after*
the branch test that swallows them, and a dead duplicate of
MSR/MRS. **An unreachable handler reads exactly like a missing
one**, and only the fault report tells them apart.

Only MOVW/MOVT was caught by the compiler
(`-Wtautological-compare`). The other four needed a guest.

And the instruments were wrong more often than the code:

- an A/B harness that grepped the guest for `FAIL` scored a
  *crashed* guest as a pass, so three real catches read as
  misses. Detection is `ctest` now, which asserts a line only a
  completed run prints.
- the exception-frame check was inline asm and passed with the
  restore of r0 and of r12 broken, because gcc needs registers
  for the operands and chose the ones under test. It is
  `frame.S` now, where nothing is allocated, and it checks `sp`
  too -- the 8-byte alignment bit is otherwise invisible until a
  handler takes a *second* exception.
- three tests used the one input where correct and broken agree:
  `ITTTT EQ` cannot see an ITAdvance that shifts the whole byte
  (EQ is condition 0b0000, so the top three bits are already
  zero), and an IT block with a *true* condition cannot see a
  handler that inherits ITSTATE. The awkward input is the whole
  test.

The question the frontend was also meant to answer -- whether a
Thumb-2 guest on a Thumb-2 host could copy a block rather than
translate it -- is untouched and still a measurement rather than
a plan. The register file is in memory and the guest's pc is not
the host's, so "copy it" is unlikely to survive contact.

## Not done

- **The interpreter is still behind RV32's** on the F746 -- CoreMark
  143.6 host cycles an instruction against RV32's 103.0, both from
  ITCM now ([performance.md](../performance.md#the-interpreters-loops-in-itcm)). A decode cache is not the way to close it; see
  [the run loop in ITCM](#the-run-loop-in-itcm-and-the-decode-cache-that-lost).
- **Interrupt latency under the JIT is a block**, and SysTick advances at
  block boundaries; a guest reading `SYST_CVR` inside a block sees the
  value from its start.
- **IT blocks ending in a computed branch** -- `LDR pc`, `POP {pc}`,
  `BX` under a condition -- are given back to the interpreter. Those
  holding a load or a store are not any more: they were 6.4% of
  Dhrystone's instructions under the JIT, and are 1,033 of 9.06M. What
  is left is measured and is not worth a lowering yet: `declined IT:19`
  on Dhrystone, every one cold, and none on CoreMark or crypto.
- **The whole F746 firmware as a guest**, which was the original
  phrasing of this frontend's purpose and a much larger job: it drives
  366 distinct STM32 peripheral registers, so it needs an STM32F746
  machine model -- a direction change for a tree whose drivers live in
  the guest and reach real silicon through passthrough.
