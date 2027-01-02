# SPDX-License-Identifier: Apache-2.0
"""
session.py - run by GdbTrace (--script), on the emulator running mtb.c built with
MTB_TOOL: the trace buffer of its Cortex-M0+, found by the ROM table, set up, emptied
and decoded by GdbTrace as a board's is (`--mtb --mtb-autohalt`).

The guest's SysTick counts an instruction a tick, and none for an SVC. GdbTrace has to have rebuilt as many
from the packets of some hundreds of full buffers, with none missing between two.
"""
import time

CVR = 0xE000E018
RVR = 0xE000E014
ROUNDS = 250


def count():
    """The instructions since SysTick was started, or as many less than that as another
    time: its value, what it has been round, and the SVCs."""
    return (int(gdbtrace.eval("g_ticks")) * (session.read_u32(RVR) + 1)
            - session.read_u32(CVR) + int(gdbtrace.eval("g_svcs")))


def kinds(events):
    n = {}
    for e in events:
        n[type(e).__name__] = n.get(type(e).__name__, 0) + 1
    return n


def traced(before):
    """Everything since, once the last buffer has been read, which is beside us."""
    was, quiet = before, 0
    for _ in range(300):
        now = len(etm.history)
        quiet = quiet + 1 if now == was and now > before else 0
        if quiet == 3:
            break
        was = now
        time.sleep(0.1)
    return etm.last(len(etm.history))[before:]


mtb = gdbtrace.trace.mtb
etm = gdbtrace.trace.etm
gdbtrace.check("found by the ROM table", mtb.base == 0xF0000000, hex(mtb.base))

gdbtrace.break_("work")
gdbtrace.go()
gdbtrace.wait(30)
gdbtrace.check("stopped in work", session.frame().func == "work", str(session.frame()))
# The vectors are in RAM by now, two of them written there by the program.
mtb.decoder.handlers = {int(gdbtrace.eval("(unsigned)%s & ~1u" % f)): n for f, n in
                        (("svc", 11), ("pendsv", 14), ("SysTick_Handler", 15))}
before, began = len(traced(0)), count()
errors = mtb.decoder.stats.errors
halts, wraps = mtb.autohalts, mtb.wraps

gdbtrace.break_("finished")
gdbtrace.go()
gdbtrace.wait(60)
gdbtrace.check("stopped in finished", session.frame().func == "finished",
               str(session.frame()))
ran = count() - began
events = traced(before)
n = kinds(events)
steps = [e for e in events if type(e).__name__ == "Step"]
gdbtrace.check("every instruction", len(etm.history) < etm.history.maxlen and
               len(steps) == ran > 100000, "%d traced, %d run; %s" % (len(steps), ran, n))
gdbtrace.check("no gap", n.get("TraceGap", 0) == 0 and mtb.wraps == wraps and
               mtb.decoder.stats.errors == errors, "%s, %s" % (n, mtb.decoder.stats))
gdbtrace.check("emptied", mtb.autohalts - halts > 50, str(mtb.autohalts - halts))

want = {11: int(gdbtrace.eval("g_svcs")), 14: int(gdbtrace.eval("g_pends")),
        15: int(gdbtrace.eval("g_ticks"))}
took = {k: sum(type(e).__name__ == "ExcEntry" and e.number == k for e in events)
        for k in want}
chained = sum(type(e).__name__ == "ExcEntry" and e.tailchain for e in events)
gdbtrace.check("exceptions", took == want and min(want.values()) > 50 and chained > 50,
               "%s, %s, %d in a chain" % (took, want, chained))

calls = gdbtrace.timing(None, unit="cycles").rows("function")
calls = {r.name: r.calls for r in calls}
gdbtrace.check("calls", calls.get("pick") == 9 * ROUNDS and
               calls.get("odd") == 3 * ROUNDS and calls.get("fib") == 9 * ROUNDS,
               str(calls))
print("SESSION-END", len(gdbtrace.checks), "checks,",
      sum(not ok for _, ok, _ in gdbtrace.checks), "failed")
