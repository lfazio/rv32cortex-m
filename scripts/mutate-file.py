#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Break a source file in every small way there is, and list the breakages
no unit test and no guest notices.

    scripts/mutate-file.py BUILD FILE [--lines A[-B][,C-D]...]
                           [--changed REV] [--guest IMAGE.elf]...
                           [--every N] [--jobs J] [--log OUT]
                           [--test test_NAME]... [--again LOG]
                           [--emu-args "ARG..."] [--only REGEX]
                           [--tool TARGET "COMMAND..."]... [--in SRC.c]

unit-mutant.sh asks about one line somebody chose; this asks about all of
them. Each mutant is one change to one line of FILE -- an operator for its
neighbour, a constant plus one, a term dropped -- compiled alone, linked in
front of BUILD's libemucore.a into an emu-unit of its own, and run. A
mutant the unit tests pass is linked into an emu-host as well and each
guest is run on it: its output and exit status must be the unbroken
build's. The sources are never touched, so mutants run side by side.

BUILD is a configured tree **without LTO**, with only FILE's frontend, or each
link costs seconds. It is built first: a mutant is linked with BUILD's object
of the test, and one made before the test was changed asks the old questions.

    cmake -S . -B build/mut -DCMAKE_BUILD_TYPE=Debug
          -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=OFF -DEMU_JIT=OFF
          -DEMU_GUEST_ARCH_RV32=OFF ...

--again tries only what an earlier run's --log says survived, for after the
tests that were written because of it; FILE has to be as it was then.

--changed asks only about the lines FILE has and REV had not (`HEAD`: what is
not committed yet), for a change spread over a long file.

--in SRC.c is for a FILE that is not compiled but included, as the vector
unit's template is: SRC.c is compiled with the mutant in the original's place.

--emu-args is what the guests need beside themselves (`--ram 0x82000`), and
--only compares the output's lines that begin so: a suite whose own check
reads its `t ` lines is not credited with a count that moved.

--tool is for what neither reaches: BUILD's TARGET linked with the mutant,
and COMMAND run with {} for its path, which has to exit as it does on the
unbroken one, with 0:

    scripts/mutate-file.py build/mut src/frontend/m68k/m68k_fpmath.c
          --test test_m68k_fpu
          --tool m68k-fpu "tests/m68k-check/fpu.py {} --count 300 --jobs 1"

A TARGET of a subdirectory is said with it, which is how a fuzzer is asked
what it would notice (docs/fuzzing.md):

    scripts/mutate-file.py build/fuzz src/frontend/armv7m/armv7m_exc.c
          --lines 418-477 --test test_cpu
          --tool tests/fuzz/fuzz-armv6m-mpu
                 "{} -runs=12000 -seed=5 -artifact_prefix=/tmp/"

Prints each survivor with its line. A survivor is a hole in the tests or a
line that does nothing (CLAUDE.md): read it before writing the test.
"""

import argparse
import concurrent.futures
import os
import re
import shlex
import signal
import subprocess
import sys
import tempfile
import time

SWAPS = [(r"<<", ">>"), (r">>", "<<"), (r"&&", "||"), (r"\|\|", "&&"),
         (r"==", "!="), (r"!=", "=="), (r"<=", "<"), (r">=", ">"),
         (r"(?<![<>=-])<(?![<=])", "<="), (r"(?<![<>=-])>(?![>=])", ">="),
         (r" \+ ", " - "), (r" - ", " + "), (r" & ", " | "), (r" \| ", " & "),
         (r" \^ ", " | "), (r"~", ""), (r"(?<![!=<>])!(?!=)", ""),
         (r"\btrue\b", "false"), (r"\bfalse\b", "true"),
         (r"\+=", "-="), (r"-=", "+="), (r"\|=", "&="), (r"&=", "|=")]
NUMBER = re.compile(r"\b(0x[0-9A-Fa-f]+|\d+)u?\b")
FLAG = re.compile(r"\b[A-Z][A-Z0-9]*_(?:CCR|SR)_[A-Z]+\b")


def changed(path, rev):
    """The ranges of PATH's lines that REV does not have."""
    diff = subprocess.run(["git", "diff", "-U0", rev, "--", path],
                          capture_output=True, text=True, check=True).stdout
    for m in re.finditer(r"^@@ -\S+ \+(\d+)(?:,(\d+))? @@", diff, re.M):
        yield int(m[1]), int(m[1]) + int(m[2] or 1) - 1


def mutants(lines, ranges):
    """(line number, the new line, what was done)."""
    comment = False
    depth = 0
    for n, line in enumerate(lines, 1):
        code = line
        if comment:
            if "*/" not in code:
                continue
            code = " " * (code.index("*/") + 2) + code[code.index("*/") + 2:]
            comment = False
        code = re.sub(r"/\*.*?\*/", lambda m: " " * len(m[0]), code)
        if "/*" in code:
            code = code[:code.index("/*")]
            comment = True
        code = re.sub(r'"(?:\\.|[^"\\])*"', lambda m: '"' * len(m[0]), code)
        inside = depth > 0
        depth += code.count("{") - code.count("}")
        if not inside or code.lstrip().startswith("#") or \
                not any(lo <= n <= hi for lo, hi in ranges):
            continue
        for pat, new in SWAPS:
            for m in re.finditer(pat, code):
                yield n, line[:m.start()] + new + line[m.end():], \
                    "%s -> %s" % (m[0].strip(), new.strip() or "nothing")
        for m in NUMBER.finditer(code):
            v = int(m[1], 0)
            yield n, line[:m.start()] + "%uu" % (v + 1) + line[m.end():], \
                "%s -> %u" % (m[1], v + 1)
        for m in FLAG.finditer(code):
            yield n, line[:m.start()] + "0u" + line[m.end():], "%s -> 0" % m[0]
        s = code.strip()
        if s.endswith(";") and "(" in s and "=" not in s and \
           not s.startswith(("return", "for", "while", "}", "break")):
            yield n, re.match(r"\s*", line)[0] + ";", "call removed"


def entry(n, new, what):
    return "%d: %-22s %s" % (n, what, new.strip())


def flags_of(build, target, src):
    """How BUILD compiles SRC: from the Makefile generator's flags.make."""
    d = os.path.join(build, "CMakeFiles", target + ".dir")
    with open(os.path.join(d, "flags.make"), encoding="utf-8") as f:
        t = f.read()
    out = []
    for k in ("C_DEFINES", "C_INCLUDES", "C_FLAGS"):
        out += shlex.split(re.search(r"^%s = (.*)$" % k, t, re.M)[1])
    if "-flto" in " ".join(out):
        sys.exit("mutate-file: %s is an LTO build; see --help" % build)
    return out + ["-I", os.path.dirname(os.path.abspath(src))]


def link_of(build, sub, target):
    d = os.path.join(build, sub)
    with open(os.path.join(d, "CMakeFiles", target + ".dir", "link.txt"),
              encoding="utf-8") as f:
        a = shlex.split(f.read())
    a = [x for x in a if not x.startswith("-Wl,--dependency-file")]
    return d, a


def run(cmd, cwd=None, limit=20):
    """None if it had to be stopped -- it, and whatever it had started: a
    --tool is often a script with a pool of its own, and killed alone it left
    five mutants in their loops for a day, a core each."""
    with subprocess.Popen(cmd, cwd=cwd, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, text=True, errors="replace",
                          start_new_session=True) as p:
        try:
            out, err = p.communicate(timeout=limit)
            return subprocess.CompletedProcess(cmd, p.returncode, out, err)
        except subprocess.TimeoutExpired:
            return None
        finally:
            try:
                os.killpg(p.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("build")
    ap.add_argument("file")
    ap.add_argument("--lines", default="1-1000000")
    ap.add_argument("--changed", metavar="REV")
    ap.add_argument("--guest", action="append", default=[])
    ap.add_argument("--every", type=int, default=1)
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) - 4))
    ap.add_argument("--log")
    ap.add_argument("--test", action="append", default=[],
                    help="only this one of emu-unit's, test_NAME; of several, "
                    "until one notices")
    ap.add_argument("--emu-args", default="")
    ap.add_argument("--only", metavar="REGEX")
    ap.add_argument("--tool", nargs=2, action="append", default=[],
                    metavar=("TARGET", "COMMAND"))
    ap.add_argument("--again", help="only what this log has")
    ap.add_argument("--in", dest="within", metavar="SRC.c",
                    help="the source that includes FILE")
    a = ap.parse_args()
    ranges = [(int(r.split("-")[0]), int(r.split("-")[-1]))
              for r in a.lines.split(",")]
    if a.changed:
        ranges = list(changed(a.file, a.changed))

    with open(a.file, encoding="utf-8") as f:
        lines = f.read().split("\n")
    todo = list(mutants(lines, ranges))[::a.every]
    if a.again:
        with open(a.again, encoding="utf-8") as f:
            was = set(f.read().split("\n")) - {""}
        todo = [m for m in todo if entry(*m) in was]
        if len({entry(*m) for m in todo}) != len(was):
            sys.exit("mutate-file: %s is not of this file as it is" % a.again)
    targets = (["emu-unit"] + (["emu-host"] if a.guest else []) +
               [os.path.basename(target) for target, _ in a.tool])
    r = run(["cmake", "--build", a.build, "-j", str(a.jobs), "--target"] +
            targets, limit=1800)
    if r is None or r.returncode:
        sys.exit("mutate-file: %s does not build" % a.build)
    cc = flags_of(a.build, "emucore", a.file)
    within = None
    if a.within:
        with open(a.within, encoding="utf-8") as f:
            within = f.read()
        if '#include "%s"' % os.path.basename(a.file) not in within:
            sys.exit("mutate-file: %s does not include it" % a.within)
    unit = link_of(a.build, "tests/unit", "emu-unit")
    host = link_of(a.build, "src/platform/host", "emu-host")
    tools = [(link_of(a.build, *os.path.split(target)), command)
             for target, command in a.tool]

    def link(how, obj, out):
        d, args = how
        args = list(args)
        args[args.index("-o") + 1] = out
        args.insert(args.index("-o"), obj)
        return run(args, cwd=d, limit=120)

    def verdicts(binary):
        out = []
        for g in a.guest:
            r = run([binary, "--max-insn", "50000000"] + a.emu_args.split() +
                    [g], limit=600 if base is None else limit[1])
            if r is None and base is None: # or every mutant would be as it is
                sys.exit("mutate-file: %s takes longer than ten minutes" % g)
            text = "" if r is None else r.stdout
            if a.only:
                text = [s for s in text.split("\n") if re.match(a.only, s)]
                if r is not None and base is None and not text:
                    sys.exit("mutate-file: no line of %s is a %s" %
                             (g, a.only))
            out.append(None if r is None else (r.returncode, text))
        return out

    def units(binary, limit):
        """Its tests, up to the first that fails or takes too long."""
        r = None
        for t in a.test or [None]:
            r = run([binary] + ([t] if t else []), limit=limit)
            if r is None or r.returncode:
                break
        return r

    def try_one(text, d):
        """What became of a source: None if nothing noticed."""
        src, obj = d + "/m.c", d + "/m.o"
        if within is not None: # found first beside what includes it
            with open(os.path.join(d, os.path.basename(a.file)), "w",
                      encoding="utf-8") as f:
                f.write(text)
        with open(src, "w", encoding="utf-8") as f:
            f.write(text if within is None else within)
        # the compiler that links it: clang, for a fuzz tree's flags
        r = run([unit[1][0], *cc, "-w", "-c", src, "-o", obj], limit=120)
        if r is None or r.returncode:
            return "compile"
        r = link(unit, obj, d + "/unit")
        if r is None or r.returncode:
            return "link " + (r.stderr[-200:] if r else "")
        r = units(d + "/unit", limit[0])
        if r is None:
            return "late"
        if r.returncode:
            return "unit"
        if a.guest:
            r = link(host, obj, d + "/host")
            if r is None or r.returncode:
                return "link"
            if verdicts(d + "/host") != base:
                return "guest"
        for tool, command in tools:
            r = link(tool, obj, d + "/tool")
            if r is None or r.returncode:
                return "link"
            r = run([w.replace("{}", d + "/tool")
                     for w in shlex.split(command)], limit=120)
            if r is None or r.returncode:
                return "tool"
        return None

    base = None
    with tempfile.TemporaryDirectory() as d:
        limit = [600, 600]
        began = time.time()
        base = verdicts(link_base(host, a.build, d)) if a.guest else []
        alone = time.time() - began
        why = try_one("\n".join(lines), d)
        if why is not None:
            sys.exit("mutate-file: the unbroken file fails: " + why)
        # A mutant that hangs is noticed; one is not for a busy machine's
        # sake: it has five times what the unbroken file takes, with as many
        # beside it as there will be.
        with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
            began = time.time()
            for r in ex.map(lambda _: units(d + "/unit", 600), range(a.jobs)):
                if r is None or r.returncode:
                    sys.exit("mutate-file: the unbroken file fails beside itself")
            limit[0] = max(5, 5 * (time.time() - began))
            limit[1] = max(60, 5 * alone)

    def job(m):
        n, new, what = m
        text = lines[:n - 1] + [new] + lines[n:]
        with tempfile.TemporaryDirectory() as d:
            return m, try_one("\n".join(text), d)

    count = {}
    log = open(a.log, "w", encoding="utf-8") if a.log else None
    with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
        for (n, new, what), why in ex.map(job, todo):
            k = (why or "survived").split()[0]
            count[k] = count.get(k, 0) + 1
            if why is None:
                s = entry(n, new, what)
                print(s, flush=True)
                if log:
                    log.write(s + "\n")
    print("mutate-file: %d mutants of %s: %s" %
          (len(todo), a.file, ", ".join("%s %d" % (k, v) for k, v in
                                        sorted(count.items()))))


def link_base(host, build, d):
    """The unbroken runner: BUILD's own."""
    p = os.path.join(build, "emu-host")
    return p if os.path.exists(p) else os.path.join(host[0], "emu-host")


if __name__ == "__main__":
    main()
