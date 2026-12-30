# Open work

What is still wanted, and nothing else. Finished work is described in the
document it changed -- a frontend's in [frontend/](frontend/), the JIT's in
[jit/](jit/README.md), the scheduler's in [os.md](os.md), Linux's in
[linux.md](linux.md), the games' in [games.md](games.md), a board's under its
name -- and what was learned the hard way is in CLAUDE.md, as rules, and
[lessons.md](lessons.md) at length.

**A limit is not open work.** What was measured and found not worth doing,
or cannot be settled with what is here, is recorded where it belongs and is
not listed: what the fuzzers do not reach
([fuzzing.md](fuzzing.md#what-none-of-them-reaches)), what the code
generators leave ([backend/thumb2.md](backend/thumb2.md),
[jit/tuning.md](jit/tuning.md),
[jit/autovectorisation.md](jit/autovectorisation.md#phases)), what only an
RH850 or an e200 could say
([frontend/g4mh.md](frontend/g4mh.md#what-rests-on-the-manuals-alone),
[frontend/ppc.md](frontend/ppc.md#not-done)), and the room left on each
board ([memory.md](memory.md#the-room-left-on-each-board)). An item goes on
this list when someone wants it done, and comes off it when it is done or
decided against; the rounds of 2026-12-24, 2026-12-26 and 2026-12-29 took
off everything that was neither.

On 2026-12-30 the pages of the frontends, the IR and the backends were read
again for what they call not done, not modelled or not there, and it is here,
each with its page: *Small* marks what looks like a change in one place.
What those pages measured and gave up is still not.

## Every frontend

- [ ] **RV32 and ARMv7-M on more than one core**: `ncores` and `instance` are in
      the contract, and only G4MH and PowerPC answer more than one
      ([Architecture.md](Architecture.md#to-do)).
- [ ] **Parallel cores on a board**: the RP2350 has the second core, and it needs
      FreeRTOS's SMP port and the `EMU_SMP` of the host's build
      ([Architecture.md](Architecture.md#to-do)).
- [ ] **What the frontend contract costs**, against the code before the split:
      never measured ([Architecture.md](Architecture.md#investigate)). *Small.*

## The IR and the backends

- [ ] **The guest's flags kept in the APSR** from one instruction to the next on
      Thumb-2, the MRS and the store paid only where something else needs the
      word: what is left of the flags' cost on ARMv7-M, G4MH and PowerPC
      ([backend/thumb2.md](backend/thumb2.md#by-mnemonic-powerpc-and-g4mh)).
- [ ] **MVE for the vector FP and the masked widening and narrowing forms**, which
      take the DSP path on the N6. MVE flushes subnormals whatever FPSCR says, so
      the first needs a guard ([backend/thumb2.md](backend/thumb2.md)).
- [ ] **A test that fails without the I-cache maintenance** on the M7: the
      architecture asks for it, and nothing here has shown it
      ([backend/thumb2.md](backend/thumb2.md#caches)). *Small.*
- [ ] **The register allocator and the lowering run by a guest**: `t2exec` tests
      the encoder alone; `emu_ir_lower` inside it would test Thumb-2's lowering on
      the host, under our own ARMv7-M
      ([frontend/armv7m.md](frontend/armv7m.md#not-done)).
- [ ] **`EMU_JIT_DIFF` past a literal**: the reference stops at a load from the
      image until its window is armed, and declines most of ARMv7-M's blocks for it
      (452 of 542 on CoreMark, [backend/x86_64.md](backend/x86_64.md)). *Small.*
- [ ] **The length of a block where the buffer is small**: PowerPC's cap of 16 on
      a microcontroller has not been measured for ARMv7-M, G4MH and the 68000
      ([jit/tuning.md](jit/tuning.md#block-length--per-frontend-and-shorter-where-the-cache-is-small)).
      *Small.*

## Platforms

### The boards' peripherals, from a PC

Asked for on 2026-12-30, in this order. What it is for: an emulator started on a PC
uses the peripherals that the boards have, with cores that are somewhere else and
peripherals that are somewhere else, and firmware is developed on the PC against real
hardware.

- [ ] **The native network of the Nucleos that have the connector, the F746 and the
      N6**: the part's Ethernet controller and the board's PHY under the lwIP that is
      there. IP goes over the ST-LINK's serial port today, on the F746 by PPP or SLIP
      ([network.md](network.md)), and that port would be a console again.
- [ ] **The native USB device of the same two boards**, on their own USB connector:
      tinyusb (https://github.com/hathach/tinyusb), a network device first. lwIP runs
      on a FreeRTOS task of its own ([network.md](network.md#on-a-task-of-its-own)),
      which the events of either would wake.
- [ ] **virtio devices for the two in the emulator**, so that a guest has one driver
      for them whether the hardware is under it or at the other end of a link. The
      host's runner has virtio's block, network, console, input and 9p over
      virtio-mmio ([linux.md](linux.md#virtio)); the boards have none, and there is
      none for a USB device.
- [ ] **PCIe over USB, and PCIe over Ethernet**: the link that the peripherals and the
      cores are reached by. The design of an emulated PCIe peripheral whose other end
      is on a board, and of the firmware that each board runs to offer the peripherals
      it has; then the same with the guest's cores on the boards and the rest on the
      PC. The MPC5675K's CTU and FlexPWM, the RH850's TAUD and the GTM below, "plugged
      into the PCIe framework", wait for it.

## RV32

- [ ] **rv64**: propose a plan to extend rv32 to handle it, and implement
      it. The plan should include a way to handle the 64-bit registers in
      the IR and the JIT, and a way to handle the 64-bit memory accesses
      in the frontend and the JIT. The RVA profiles wait for it: RVI20U32
      is implemented, and RVA20 and RVA22 are defined for 64 bits alone
      ([frontend/rv32.md](frontend/rv32.md#profiles)).

- [ ] **Zfh**, half precision's arithmetic, where Zfhmin only moves and converts
      ([frontend/rv32.md](frontend/rv32.md#profiles)).
- [ ] **Sstc**, the supervisor's own timer compare, the one option of RVA22S that
      Linux would use and has not got here
      ([frontend/rv32.md](frontend/rv32.md#profiles)).

## PowerPC

- [ ] **The rest of the SPE in translated code**: the `evfs*`, SPE 2.1's but for
      its doubleword loads and stores, and every access under a TLB, whose page
      may be of either byte order
      ([frontend/ppc.md](frontend/ppc.md#not-done)).
- [ ] **The peripheral window inlined**, its accesses swapped, once a guest drives
      a board's peripherals ([frontend/ppc.md](frontend/ppc.md#not-done)).
- [ ] **The debug facility**: IAC, DAC and DBCR hold what is written and stop
      nothing ([frontend/ppc.md](frontend/ppc.md)).
- [ ] **The two cores in lockstep**, a watchdog's timeout to the other core's INTC,
      and FRZ, STP and MAPn of the STM and the SWT
      ([frontend/ppc.md](frontend/ppc.md#not-done)).
- [ ] **The SPRs in gdb's description of the target**, and a test of a wake from
      `wait` whose interrupt is masked again
      ([frontend/ppc.md](frontend/ppc.md#not-done)). *Small.*
- [ ] **A program compiled for VLE**, which no compiler here makes: NXP's or
      CodeWarrior's is needed ([frontend/ppc.md](frontend/ppc.md#not-done)).
- [ ] Use CTU and FlexPWM to implement the MPC5675K's GTM equivalent, and
      plug it into the PCIe framework.

## armvX-m

- [ ] **The rest of the trace units**: the DWT's comparators of an access's address
      and value on the M33 and the M55, whose registers are not the M7's
      ([trace.md](trace.md#the-cortex-m33s-and-the-m55s)); and the M0+'s MTB
      ([frontend/armv6m.md](frontend/armv6m.md)).
- [ ] **The scalar floating point in translated code**, on every Cortex-M: the
      interpreter steps it, for about 1,000 cycles an instruction on the N6, and
      it hides what Helium gains
      ([frontend/armv81m.md](frontend/armv81m.md#measured)). And with it the
      vectors that call the interpreter's function: saturating, floating point, a
      VPT block's.
- [ ] **Breakpoints and the halting debug registers**: the FPB, DHCSR and its
      neighbours ([frontend/armv7m.md](frontend/armv7m.md)); and Secure debug
      ([frontend/armv8m-tz.md](frontend/armv8m-tz.md)).
- [ ] **AIRCR.SYSRESETREQ restarts the guest**, where it stops the run
      ([frontend/armv7m.md](frontend/armv7m.md#not-done)).
- [ ] **The M7 asked about CCR.BFHFNMIGN**, which is kept and does nothing there,
      and the M33 and M55 about their lockups under TrustZone
      ([frontend/armv7m.md](frontend/armv7m.md#not-done),
      [frontend/armv8m-tz.md](frontend/armv8m-tz.md)). *Small.*
- [ ] **The RP2350's IDAU**, beside the SAU
      ([frontend/armv8m-tz.md](frontend/armv8m-tz.md)).
- [ ] **What the M55 answered and is not modelled**: VIWDUP and VDWDUP given what
      the manual forbids, a branch to `0xF0000000`
      ([frontend/armv81m.md](frontend/armv81m.md)); and its performance counters,
      RAS and the TCMs' registers.
- [ ] **Inlined memory for a guest whose RAM is below 0x10000000**
      ([frontend/armv7m.md](frontend/armv7m.md#not-done)). *Small.*
- [ ] **The whole F746 firmware as a guest**: it drives 366 registers of the STM32,
      so it is a model of the part, and a change of direction to be decided first
      ([frontend/armv7m.md](frontend/armv7m.md#not-done)).

## m68k

- [ ] **The Atari ST on a board**: a display, a disk and the RAM. The
      processor runs on all four
      ([frontend/m68k.md](frontend/m68k.md#the-translator)).
- [ ] **The caches of the 68020 and after, and a memory slower than they are**: the
      time they save is given to every program
      ([frontend/m68020.md](frontend/m68020.md),
      [frontend/ataritt.md](frontend/ataritt.md)); and the 68882's two operands at
      once ([frontend/m68881.md](frontend/m68881.md)).
- [ ] **A blitter or a disk that writes over the two words already fetched** is
      seen too soon ([frontend/m68k.md](frontend/m68k.md)). *Small.*
- [ ] **An Atari's picture, what is left of it**: a shifter thrown off its count,
      wait states inside an instruction, an STE's sixteen pixels early
      ([frontend/atarist.md](frontend/atarist.md)); what is round a TT's and a
      Falcon's picture ([frontend/atarifalcon.md](frontend/atarifalcon.md)).
- [ ] **An Atari's lines**: the MFP's synchronous format, break and parity
      ([frontend/m68k.md](frontend/m68k.md)), the LAN port, and the DSP's serial
      interface, interrupt pins and external connector
      ([frontend/dsp56001.md](frontend/dsp56001.md)).
- [ ] **An Amiga's disks and cards**: `.IPF`, the extended `.ADF` and 1.76 MB
      disks; a second drive or a CD, disconnection on the SCSI bus; Zorro and
      PCMCIA cards; something on the parallel port
      ([frontend/amiga.md](frontend/amiga.md)).

## RH850 / G4MH

- [ ] **TAUD on the RH850/U2B6**, built on the STM32 timers that remain
      free and plugged into the PCIe framework. The
      [clocks](frontend/g4mh.md#the-clocks) and the
      [ports](frontend/g4mh.md#the-ports) it would sit between are in; the
      ports have no source yet for a timer's output, or for any alternative
      function but the ECM's.
- [ ] **The pins that make an error or an interrupt**: the external interrupts and
      `ERRORIN` with their filters and edges, FENMI's pin through FENC, the PIC's
      Hi-Z control and its simultaneous start of the OSTMs
      ([frontend/g4mh.md](frontend/g4mh.md#the-ports)).
- [ ] **The guards**: `BRGPROT`, `IPIGPROT` and `TPTGPROT`, and the bus's, by which
      the part keeps a guest from another's peripherals
      ([frontend/g4mh.md](frontend/g4mh.md#what-is-not-there)).
- [ ] **The ECM's software alarms**, 192 to 194, and the data access errors, 255 and
      its like, which are a SYSERR and no alarm
      ([frontend/g4mh.md](frontend/g4mh.md)). *Small.*
- [ ] **HALT ended by a terminating exception's request**, where its acceptance
      conditions are not met ([frontend/g4mh.md](frontend/g4mh.md#what-is-not-there)).
      *Small.*
- [ ] **The debug level**, `DBTRAP` and `DBRET`: waits for a document that
      describes it ([frontend/g4mh.md](frontend/g4mh.md)). Information can be found in
      https://github.com/kaikozlov/ghidra_rh850/blob/main/docs/tooling/processor-module-audit.md
      and https://github.com/kaikozlov/ghidra_rh850/blob/main/docs/tooling/.
- [ ] **An emulated GTM** for the STM32F746ZG and the STM32N657, plugged
      into the PCIe framework.

## GdbTrace

- [ ] **The Cortex-A53 of a Raspberry Pi Zero 2 W**, by the debugprobe and JTAG:
      - the probe's firmware speaks SWD alone (`DAP_JTAG` is 0 in its
        `DAP_config.h`): JTAG has to be written for it, the pins driven one by one
        (bit-bang), as CMSIS-DAP's own `JTAG_DP.c` does;
      - the wiring: JTAG is TCK, TMS, TDI and TDO, two more than the SWD
        connector has, and on the Pi GPIO22 to 27, which its `config.txt` gives
        to JTAG (`enable_jtag_gpio=1`);
      - GdbTrace itself: four cores of 64 bits, ARMv8-A's registers, exception
        levels and MMU, where it knows Cortex-M, RISC-V and programs of
        the host. OpenOCD has the part's description (`target/bcm2837.cfg`).
- [ ] **English and French**: every text it shows is French and written where it is
      used. The window, the command line, what the MCP tools and the VS Code
      extension say and the wiki, in either, chosen by an option or by the
      environment's language.
