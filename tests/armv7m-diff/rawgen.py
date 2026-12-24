#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""rawgen.py - encodings, rather than instructions, for the board diff.

gen.py writes mnemonics and lets the assembler encode them, so everything
it produces is an instruction: it can say whether the frontend executes
an instruction correctly, and nothing at all about the rest of the
encoding space. That rest is most of it -- 150 million of the 402 million
32-bit encodings are UNDEFINED -- and it is where the frontend's two
decoders were found to disagree, and where both were found wrong
together.

So this writes `.inst.w` and asks the board. Three sources of encodings:

  random     uniform over the 32-bit space
  mutants    an instruction the assembler really produced, with one bit
             flipped -- which is how to land on a should-be-zero bit, the
             neighbouring row of a decode table, or a register number one
             past the end of the bank, none of which a uniform draw finds
             in any useful number
  fuzz       every 32-bit encoding in fuzz-armv7m-jit's corpus
             (`--from-fuzz DIR`): what coverage-guided fuzzing kept
             because it reached code nothing else did. That fuzzer holds
             the JIT to the interpreter; this asks the M7 the same
             encodings, so the board stays the oracle for what only it
             can answer

**An arbitrary encoding cannot simply be executed.** It might be a store
through a random register, a branch, a write to CONTROL or a WFI that
never wakes. So each candidate is put through the frontend's own decoder
first -- `armv7m-dis`, as text -- and is kept only if what the decoder
believes makes it safe to run:

  undecoded          expected to fault and do nothing
  register only      every operand in r0-r12 or the FP bank
  load or store      through a base register this case points at
                     diff_mem, immediate offset, never the base itself

That makes the decoder a filter here and not the thing under test: the
answer on every line is still the board's. Where the decoder is wrong
about an encoding being safe, the board says so by faulting somewhere
other than the probe, and the harness reports the address.

    rawgen.py --seed N --count N --dis armv7m-dis --from a.elf --out DIR

`--enc f3af8000,e8510f00:r1,nbf04+f000+b800+bf00` adds named encodings
without the filter -- `n` for halfwords, a 16-bit encoding or a sequence
whose first halfword is the probe --
for a question the filter would refuse to ask, such as what a hint or an
exclusive load does with a should-be bit wrong. `:rN` points that
register at diff_mem first. Each is repeated a few times, because a case
gets its registers from its index and one run of an encoding shows one
set of operands. The filter is what keeps a run from wandering off, so
whoever names an encoding is vouching for it.
"""

import argparse
import importlib.util
import os
import random
import re
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def load(name):
    spec = importlib.util.spec_from_file_location(
        name.replace("-", "_"), os.path.join(HERE, name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


gen = load("gen")
dcheck = load("disasm-check")

# Operations that only move values between registers. Everything else --
# branches, system instructions, hints that wait, anything with a list --
# is left out by not being named.
REG_ONLY = re.compile(
    r"^(and|bic|orr|orn|eor|add|adc|sbc|sub|rsb|mov|mvn|tst|teq|cmn|cmp|"
    r"lsl|lsr|asr|ror|rrx|movw|movt|addw|subw|"
    r"mul|mla|mls|[su]mull|[su]mlal|umaal|[su]div|"
    r"smla[bt][bt]|smul[bt][bt]|smlad|smladx|smuad|smuadx|smlaw[bt]|smulw[bt]|"
    r"smlsd|smlsdx|smusd|smusdx|smmla|smmlar|smmul|smmulr|smmls|smmlsr|"
    r"usad8|usada8|smlal[bt][bt]|smlald|smlaldx|smlsld|smlsldx|"
    r"[su]sat|[su]sat16|qadd|qdadd|qsub|qdsub|sbfx|ubfx|bfi|bfc|"
    r"[su]xt[bh]|[su]xtb16|[su]xta[bh]|[su]xtab16|"
    r"rev|rev16|revsh|rbit|clz|sel|pkhbt|pkhtb|"
    r"(s|q|sh|u|uq|uh)(add8|add16|asx|sub8|sub16|sax)|"
    r"v(add|sub|mul|div|nmul|mla|mls|nmla|nmls|fma|fms|fnma|fnms|sqrt|abs|"
    r"neg|mov|cmp|cmpe|cvt|cvtr|cvtb|cvtt|cvta|cvtn|cvtp|cvtm|"
    r"rinta|rintn|rintp|rintm|rintr|rintz|rintx|maxnm|minnm|"
    r"seleq|selvs|selge|selgt|mrs|msr))"
    r"s?(\.w|\.f32|\.32|(\.[fsu](16|32)){2})?$")

MEM = re.compile(
    r"^(ldr|ldrb|ldrh|ldrsb|ldrsh|str|strb|strh|ldrt|ldrbt|ldrht|ldrsbt|"
    r"ldrsht|strt|strbt|strht|ldrd|strd|vldr|vstr)(\.w)?$")


def candidates(rng, n_random, sources):
    out = []
    for _ in range(n_random):
        w0 = (rng.choice([0x1D, 0x1E, 0x1F]) << 11) | rng.getrandbits(11)
        out.append(((w0 << 16) | rng.getrandbits(16), "random"))
    if sources:
        # Evenly over the *forms* seen, not over the instructions: a
        # corpus is mostly the harness's own prologue, and drawing from
        # it uniformly would mutate `str.w r0, [r12, #n]` ten thousand
        # times.
        forms = {}
        for enc, text in sources:
            forms.setdefault(text.split()[0], []).append((enc, text))
        names = sorted(forms)
        for _ in range(len(out)):
            enc, text = rng.choice(forms[rng.choice(names)])
            bit = rng.randrange(32)
            out.append((enc ^ (1 << bit), "%s ^ bit %d" % (text.split("  ;")[0],
                                                          bit)))
    rng.shuffle(out)
    return out


# The register fields of a 32-bit Thumb data-processing, multiply or
# misc instruction: Rn in the first halfword, then Rm, Rd and Ra/RdLo in
# the second. Not every nibble is a register in every form -- in an
# immediate form the low one is immediate bits -- which only makes the
# variant another encoding to ask about.
REG_NIBBLES = (("rn", 16), ("rm", 0), ("rd", 8), ("ra", 12))


def reg_variants(rng, n, sources, sp_writes=False):
    """Register-only instructions with one register field set to sp or pc.

    The board diff's filter keeps every operand in r0-r12, because an
    arbitrary write to sp or pc wanders off, so the encodings that name
    them were never asked -- and that is where the M7 and the frontend
    were found to disagree: `bfi pc, ...`, `add.w pc, ...` and `ldrd
    ..., [pc]!` are UNDEFINSTR on the board and were executed here. The
    variants that would *write* sp are left out unless `sp_writes`: the
    case reads its own stack straight after the probe, so a write to sp
    the board executes ends the run. With it, they are marked, and the
    caller keeps only those the decoder already calls UNDEFINED -- the
    question being whether the board agrees. A write to pc that the
    board does execute shows up as a fault somewhere other than the
    probe.
    """
    forms = {}
    for enc, text in sources:
        mnem, _, ops = text.split("  ;")[0].partition(" ")
        if (REG_ONLY.match(mnem) and "[" not in ops and "{" not in ops and
                not re.search(r"\b(sp|lr|pc|r13|r14|r15)\b", ops)):
            forms.setdefault(mnem, []).append((enc, text))
    names = sorted(forms)
    out = []
    for _ in range(n):
        if not names:
            break
        enc, text = rng.choice(forms[rng.choice(names)])
        for field, shift in REG_NIBBLES:
            for reg in (13, 15):
                sp_write = reg == 13 and field in ("rd", "ra")
                if sp_write and not sp_writes:
                    continue
                v = (enc & ~(0xF << shift)) | (reg << shift)
                if v != enc:
                    out.append((v, "%s with %s=%d%s" % (
                        text.split("  ;")[0], field, reg,
                        " (sp-write)" if sp_write else "")))
    return out


def corpus(elfs, dis):
    """Every 32-bit instruction in the ELFs' code ranges, with its text."""
    out = []
    for elf in elfs:
        secs, ranges = dcheck.code_ranges(elf)
        base, img = dcheck.flat_image(elf, secs)
        tmp = elf + ".rawgen.bin"
        open(tmp, "wb").write(img)
        r = subprocess.run(dis + [tmp, "0x%x" % base],
                           input="".join("%x %x\n" % x for x in ranges),
                           stdout=subprocess.PIPE, universal_newlines=True)
        os.unlink(tmp)
        for line in r.stdout.splitlines():
            _, n, enc, text = line.split("\t")
            if n == "4" and not text.startswith(".inst"):
                out.append((int(enc, 16), text))
    return out


def fuzz_corpus(dirs):
    """Every distinct 32-bit encoding in fuzz-armv7m-jit inputs.

    An input is a configuration word -- four bytes, the core's state --
    and then Thumb code from its first halfword, as fuzz_armv7m_jit.c
    reads it. A halfword whose top five bits are 0b11101 or above begins
    a 32-bit encoding; the walk follows lengths as the core would, so a
    second halfword is never read as a first. What the configuration
    chose is not carried: a case runs in the harness's own state.
    """
    seen = set()
    out = []
    for d in dirs:
        for name in sorted(os.listdir(d)):
            data = open(os.path.join(d, name), "rb").read()[4:]
            i = 0
            while i + 2 <= len(data):
                hw = data[i] | data[i + 1] << 8
                if (hw >> 11) >= 0x1D:
                    if i + 4 > len(data):
                        break
                    enc = (hw << 16) | data[i + 2] | data[i + 3] << 8
                    if enc not in seen:
                        seen.add(enc)
                        out.append(enc)
                    i += 4
                else:
                    i += 2
    return out


def disassemble(encs, dis, tmpdir):
    path = os.path.join(tmpdir, "rawgen.bin")
    with open(path, "wb") as f:
        for e in encs:
            f.write(struct.pack("<HH", e >> 16, e & 0xFFFF))
    r = subprocess.run(dis + [path, "0x10000000"],
                       input="10000000 %x\n" % (0x10000000 + 4 * len(encs)),
                       stdout=subprocess.PIPE, universal_newlines=True)
    lines = r.stdout.splitlines()
    if len(lines) != len(encs):
        sys.exit("armv7m-dis returned %d lines for %d encodings"
                 % (len(lines), len(encs)))
    return [l.split("\t")[3].split("  ;")[0].strip() for l in lines]


def window(enc):
    """The memory a named encoding is given and answers for: around its
    base, and as far either way as a list of 32 doubles goes."""
    n = 272 if (enc >> 25) == 0x76 else 24
    return (gen.MEM_BASE - (n if n > 24 else 16), gen.MEM_BASE + n)


def classify(enc, text):
    """A gen.Case for this encoding, or None if it is not safe to run."""
    line = [".inst.w 0x%08x" % enc]
    if text.startswith(".inst"):
        c = gen.Case(line, text="%08x  (not decoded)" % enc, fp=True)
        c.raw = True
        return c
    if text.startswith(("sg", "tt", "lda", "stl")):
        # ARMv8-M's own are asked by name (--enc), not by chance: TT's
        # answer is the MPU's, and an exclusive's the monitor's.
        return None
    mnem, _, ops = text.partition(" ")
    if re.search(r"\b(sp|lr|pc|r13|r14|r15)\b", ops):
        return None
    if "[" not in ops and "{" not in ops and REG_ONLY.match(mnem):
        c = gen.Case(line, text="%08x  %s" % (enc, text), fp=True)
        c.raw = True
        return c
    m = MEM.match(mnem)
    if not m:
        return None
    # rt[, rt2], [rn, #off]  |  [rn, #off]!  |  [rn], #off
    a = re.match(r"^((?:[rsd]\d+, )+)\[(r\d+)(?:, #(-?\d+))?\](!?)(?:, #(-?\d+))?$",
                 ops)
    if not a:
        return None
    targets = [t for t in a.group(1).split(", ") if t]
    base = a.group(2)
    # Rt == Rt2 is let through for a load: nothing about it can go
    # anywhere, and whether the core accepts it is exactly the question.
    if base in targets or (len(set(targets)) != len(targets)
                           and not mnem.startswith("ldrd")):
        return None
    pre = int(a.group(3) or 0)
    post = int(a.group(5) or 0)
    at = gen.MEM_BASE + pre
    lo = max(0, min(at, at + post) - 16)
    hi = min(16384, max(at, at + post) + 24)
    b = int(base[1:])
    c = gen.Case(line, text="%08x  %s" % (enc, text), fp=True,
                 setup=["ldr %s, =diff_mem+%d" % (base, gen.MEM_BASE)],
                 addr=1 << b, mem=(lo, hi))
    c.raw = True
    return c


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seed", type=lambda x: int(x, 0), default=1)
    ap.add_argument("--count", type=int, default=2000)
    ap.add_argument("--dis", required=True)
    ap.add_argument("--v8", action="store_true",
                    help="the decoder that filters is ARMv8-M's")
    ap.add_argument("--v81", action="store_true",
                    help="...or ARMv8.1-M's")
    ap.add_argument("--from", dest="src", action="append", default=[],
                    help="an ELF whose instructions are mutated; repeatable")
    ap.add_argument("--enc", default="",
                    help="encodings to run unfiltered: hex[:rN],...")
    ap.add_argument("--repeat", type=int, default=4)
    ap.add_argument("--regs", type=int, default=0,
                    help="this many corpus instructions, each with sp or "
                         "pc put in its register fields, run unfiltered")
    ap.add_argument("--regs-sp", action="store_true",
                    help="--regs: sp as a destination too, where the "
                         "decoder says UNDEFINED")
    ap.add_argument("--from-fuzz", dest="fuzz", action="append", default=[],
                    help="a fuzz-armv7m-jit corpus directory; repeatable")
    ap.add_argument("--fuzz-max", type=int, default=3000,
                    help="--from-fuzz: at most this many of its encodings "
                         "that pass the filter")
    ap.add_argument("--skip", type=int, default=0,
                    help="drop the first N cases, the same seed and "
                         "sources otherwise: run.py --resume, past a case "
                         "after which the board said nothing more")
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    a.dis = [a.dis] + (["--v81"] if a.v81 else ["--v8"] if a.v8 else [])
    rng = random.Random(a.seed)
    sources = corpus(a.src, a.dis) if a.src else []
    cases = []
    kinds = {"undecoded": 0, "register": 0, "memory": 0}
    seen = set()
    named = []
    for item in [x for x in a.enc.split(",") if x]:
        h, _, base = item.partition(":")
        if h.startswith("n"):
            # Halfwords, as `.inst.n`: a 16-bit encoding, or a sequence --
            # an IT and its members, say -- of which the first is the
            # probe. `n4508`, `nbf04+f000+b800+bf00`.
            hws = [int(x, 16) for x in h[1:].split("+")]
            text = "halfwords " + " ".join("%04x" % hw for hw in hws)
            for _ in range(a.repeat):
                c = gen.Case([".inst.n 0x%04x" % hw for hw in hws], fp=True,
                             text="%s    <- named" % text)
                if base:
                    c.setup = ["ldr %s, =diff_mem+%d" % (base, gen.MEM_BASE)]
                    c.mem = window(hws[0] << 16)
                    c.addr = 1 << int(base[1:])
                c.raw = True
                named.append(c)
            continue
        enc = int(h, 16)
        text = disassemble([enc], a.dis, a.out)[0]
        for _ in range(a.repeat):
            c = gen.Case([".inst.w 0x%08x" % enc], fp=True,
                         text="%08x  %s    <- named" % (enc, text))
            if base:
                c.setup = ["ldr %s, =diff_mem+%d" % (base, gen.MEM_BASE)]
                c.mem = window(enc)
                # The base is printed relative to diff_mem -- the two
                # images put it at different addresses -- *unless* the
                # instruction loads over it, when what it holds afterwards
                # is a value. Marking that one as an address printed a
                # correct load as differing by exactly the distance
                # between the two images' RAM, 0xA0000000.
                dests = (text.split(",", 1)[-1] if text.startswith("ldm")
                         else text.split("[")[0].split(None, 1)[-1])
                loads_base = (text.startswith(("ldr", "ldm", "pop", "lda")) and
                              re.search(r"\b%s\b" % base, dests))
                if not loads_base:
                    c.addr = 1 << int(base[1:])
            c.raw = True
            named.append(c)
    if a.regs:
        if not sources:
            sys.exit("--regs needs --from")
        variants = [v for v in reg_variants(rng, a.regs, sources, a.regs_sp)
                    if v[0] not in seen and not seen.add(v[0])]
        texts = disassemble([e for e, _ in variants], a.dis, a.out)
        for (enc, why), text in zip(variants, texts):
            # A register field set to 15 can move an encoding into
            # another class -- `and.w` with the top nibble of its second
            # halfword set is `bl` -- and a branch goes wherever it goes.
            # So only what still decodes as a register-only operation,
            # or as nothing, is asked.
            mnem = text.split(" ")[0]
            if "(sp-write)" in why and not text.startswith(".inst"):
                continue
            if not (text.startswith(".inst") or
                    ("[" not in text and "{" not in text and
                     REG_ONLY.match(mnem))):
                continue
            c = gen.Case([".inst.w 0x%08x" % enc], fp=True,
                         text="%08x  %s    <- %s" % (enc, text, why))
            c.raw = True
            named.append(c)
    if a.fuzz:
        encs = [e for e in fuzz_corpus(a.fuzz) if e not in seen]
        rng.shuffle(encs)
        kept = {"undecoded": 0, "register": 0, "memory": 0}
        texts = disassemble(encs, a.dis, a.out) if encs else []
        for enc, text in zip(encs, texts):
            if sum(kept.values()) >= a.fuzz_max:
                break
            seen.add(enc)
            c = classify(enc, text)
            if c is None:
                continue
            c.text += "    <- fuzz corpus"
            k = ("undecoded" if "(not decoded)" in c.text
                 else "memory" if c.setup else "register")
            # Capped at half, as for a uniform draw.
            if k == "undecoded" and kept[k] >= a.fuzz_max // 2:
                continue
            kept[k] += 1
            named.append(c)
        print("fuzz corpus: %d encodings, %d run (%s)" % (
            len(encs), sum(kept.values()),
            ", ".join("%s %d" % kv for kv in sorted(kept.items()))))
    while len(cases) < a.count:
        cand = [c for c in candidates(rng, 4 * a.count, sources)
                if c[0] not in seen and (c[0] >> 27) in (0x1D, 0x1E, 0x1F)]
        if not cand:
            break
        texts = disassemble([c[0] for c in cand], a.dis, a.out)
        for (enc, why), text in zip(cand, texts):
            if enc in seen:
                continue
            seen.add(enc)
            c = classify(enc, text)
            if c is None:
                continue
            c.text += "    <- " + why
            # Half of what survives a uniform draw is undecoded; cap it so
            # the image is not mostly that.
            k = ("undecoded" if "(not decoded)" in c.text
                 else "memory" if c.setup else "register")
            if k == "undecoded" and kinds[k] >= a.count // 2:
                continue
            kinds[k] += 1
            cases.append(c)
            if len(cases) >= a.count:
                break
    rng.shuffle(cases)
    cases = (named + cases)[a.skip:]
    gen.emit(cases, a.seed, a.out)
    print("raw cases: %d  (%s)" % (len(cases), ", ".join(
        "%s %d" % kv for kv in sorted(kinds.items()))))


if __name__ == "__main__":
    main()
