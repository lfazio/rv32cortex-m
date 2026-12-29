# SPDX-License-Identifier: Apache-2.0
"""
instructions.py - run by GdbTrace (--script), on the emulator running swotrace.c:
the instruction trace of the M7's ETM, beside the text and the values that the same
frames bring.

The emulator counts what it ran in DWT_CYCCNT, an instruction a cycle: GdbTrace has
to have rebuilt as many from the packets, none unknown and none missing, and to have
found every call in them.
"""
import os
import time

from gdbtrace.trace.swo import ITM_PUSH

CYCCNT = 0xE0001004
ITM_PORT31 = 0xE000007C
TRCPRGCTLR = 0xE0041004
ROUNDS = 40
PART = os.environ["SWO_SESSION"]


def samples():
    return next(iter(gdbtrace.trace.datatrace.vars.values())).samples


def kinds(events):
    n = {}
    for e in events:
        n[type(e).__name__] = n.get(type(e).__name__, 0) + 1
    return n


gdbtrace.break_("finished")
began = session.read_u32(CYCCNT)
gdbtrace.go()
gdbtrace.wait(60)
ran = session.read_u32(CYCCNT) - began
gdbtrace.check("stopped in finished", session.frame().func == "finished",
               str(session.frame()))

if PART == "etm-port":
    # What GdbTrace does itself of a serial pin: the ETM lets go of what it holds
    # when it is turned off, and a frame leaves when what is behind it fills it.
    session.write_u32(TRCPRGCTLR, 0)
    for _ in range(8):
        session.write_u32(ITM_PORT31, ITM_PUSH)

if PART != "etm-record":
    etm = gdbtrace.trace.etm
    was, quiet = None, 0
    for _ in range(300):
        now = (len(etm.history), len(gdbtrace.itm(0)), len(samples()))
        # A busy machine's pause is not the end: there are as many as it ran.
        quiet = quiet + 1 if now == was and now[0] >= ran else 0
        if quiet == 3 and "SWOTRACE-HEARD" in gdbtrace.itm(0):
            break
        was = now
        time.sleep(0.2)
    events = etm.last(len(etm.history))
    n = kinds(events)
    ticks = int(gdbtrace.eval("g_ticks"))
    steps = [e for e in events if type(e).__name__ == "Step"]
    replay = PART == "etm-replay"

    # Replayed, what runs beside it has nobody to send its text to, and is shorter.
    gdbtrace.check("every instruction", len(etm.history) < etm.history.maxlen and
                   (len(steps) == ran or (replay and len(steps) > ran > 100000)),
                   "%d traced, %d run; %s" % (len(steps), ran, n))
    gdbtrace.check("no gap", n.get("TraceGap", 0) == 0, str(n))
    gdbtrace.check("interrupts", n.get("ExcEntry") == n.get("ExcReturn") and
                   (n.get("ExcEntry") == ticks or (replay and n["ExcEntry"] > ticks > 50)),
                   "%s, g_ticks %d" % (n, ticks))

    # The last instruction is the call of the function that it stopped in.
    sym = gdbtrace._symbols()
    last = sym.function_at(steps[-1].addr)
    gdbtrace.check("the last one", last is not None and last.name == "main", str(last))

    rows = {r.name: r for r in gdbtrace.timing(None, unit="cycles").rows("function")}
    calls = {f: rows[f].calls if f in rows else 0
             for f in ("one", "three", "set_level", "line", "SysTick_Handler")}
    gdbtrace.check("calls", calls == {"one": ROUNDS, "three": ROUNDS,
                                      "set_level": ROUNDS, "line": ROUNDS + 1,
                                      "SysTick_Handler": n.get("ExcEntry")}, str(calls))

    text = gdbtrace.itm(0).rstrip("\n").split("\n")
    gdbtrace.check("text", text == ["round %02d" % i for i in range(ROUNDS)] +
                   ["SWOTRACE-HEARD %d" % ROUNDS], repr(text))
    gdbtrace.check("values", [s.raw for s in samples()] ==
                   [0] + [i * i for i in range(ROUNDS)], str(len(samples())))

print("SESSION-END", PART, len(gdbtrace.checks), "checks,",
      sum(not ok for _, ok, _ in gdbtrace.checks), "failed")
