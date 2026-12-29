# SPDX-License-Identifier: Apache-2.0
"""
session.py - run by GdbTrace (--script), on the emulator running swotrace.c: what
its trace shows, against what the program is known to do and what its memory says.

`gdbtrace` and `session` are GdbTrace's own objects. check.py starts both, and
says by SWO_SESSION which part this is: `live`; or `record`, in which the pin goes
to a file, and then `replay`, in which GdbTrace reads that file.
"""
import os
import re
import time

from gdbtrace.trace.profile import Profile

ROUNDS = 40
PERIOD = 2000
PART = os.environ["SWO_SESSION"]


def samples():
    return next(iter(gdbtrace.trace.datatrace.vars.values())).samples


def drained():
    """All that left the pin has been decoded: the text's last line is there,
    and nothing has come for a while."""
    was = None
    for _ in range(100):
        now = (len(gdbtrace.itm(0)), len(samples()), prof.total)
        if now == was and "SWOTRACE-HEARD" in gdbtrace.itm(0):
            return
        was = now
        time.sleep(0.2)


prof = Profile(gdbtrace._symbols())
if PART != "replay":
    gdbtrace.trace.set_profile(prof)
gdbtrace.break_("finished")
gdbtrace.go()
gdbtrace.wait(60)
gdbtrace.check("stopped in finished", session.frame().func == "finished",
               str(session.frame()))

if PART != "record":
    drained()

    # The text, whole and in order. The end of its last line is GdbTrace's to
    # show or not.
    text = gdbtrace.itm(0).rstrip("\n").split("\n")
    want = ["round %02d" % i for i in range(ROUNDS)] + ["SWOTRACE-HEARD %d" % ROUNDS]
    gdbtrace.check("text", text == want, repr(text))

    # Every value the variable had, .bss's nought first, and who wrote it.
    sym = gdbtrace._symbols()
    rows = [(s.raw, sym.function_at(s.pc) if s.pc is not None else None)
            for s in samples()]
    gdbtrace.check("values", [v for v, _ in rows] == [0] + [i * i for i in range(ROUNDS)],
                   str([v for v, _ in rows]))
    gdbtrace.check("writer", {f.name if f else "" for _, f in rows[1:]} == {"set_level"},
                   str(rows))

    # As many interrupts as the handler counted, as far apart as they were set.
    # Replayed, the memory is that of the same program run again, untraced and
    # so with less to do.
    ticks = int(gdbtrace.eval("g_ticks"))
    isr = [r for r in gdbtrace.irq_stats() if re.search("SysTick", str(r["exception"]))]
    count = isr[0]["entrees"] if len(isr) == 1 else 0
    gdbtrace.check("interrupts", count > 50 and
                   (count == ticks or (PART == "replay" and count > ticks)),
                   "%s, g_ticks %d" % (isr, ticks))
    gdbtrace.check("period", count > 50 and
                   abs(isr[0]["periode_moy"] - PERIOD) < 2, str(isr))

if PART == "live":
    # Of the samples of the pc, `three` has three times as many as `one`.
    n = {r.name: r.samples for r in prof.top_functions()}
    gdbtrace.check("profile", n.get("one", 0) > 100 and
                   2.7 < n.get("three", 0) / n["one"] < 3.3, str(n))

print("SESSION-END", PART, len(gdbtrace.checks), "checks,",
      sum(not ok for _, ok, _ in gdbtrace.checks), "failed")
