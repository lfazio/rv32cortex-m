#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""spe2pim.py - the SPE2's own pseudo-code, read off its manual and run.

    tests/ppc-check/spe2pim.py [--show REGEX] [--errata]

NXP's "Signal Processing Engine Auxiliary Processing Unit 2 Programming
Interface Manual" (docs/nxp/SPE2PIM.pdf) gives each of the SPE2's
mnemonics a page, and each page the instruction's RTL. This reads the RTL
out of the PDF -- pdftohtml's XML, with the place and the size of every
word, which is what tells a subscript from what it follows and an `else`
from the `if` it belongs to -- parses it by the manual's own rules and
runs it on the registers it is given. spe2.py puts the answer beside the
emulator's.

So the reference for ppc_spe2.c is the vendor's text, not a second
reading of it by whoever wrote the first, which is all that spe.py can be
for the SPE1. What it cannot say is where the text is wrong, and it is, in
some hundred places: ERRATA has each, the words as printed and as run, and
why -- the page's own prose, its sibling with the same rule, or a width
that cannot hold what it is given. Read it before believing a
disagreement, and read the page before adding to it.

Nothing here comes from an emulator, and no e200 runs SPE2 for this
project.
"""
import html
import json
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
PDF = os.path.join(ROOT, 'docs', 'nxp', 'SPE2PIM.pdf')
FIRST, LAST = 30, 1050          # the pages with an instruction on them
FORM = 2                        # what extract() returns: raise it to read again


# --------------------------------------------------------------------
# The PDF: every line of RTL, with where on the page it starts
# --------------------------------------------------------------------

def _tidy(m):
    """A subscript's own text, without the punctuation set as small as it."""
    i = m.group(1).rstrip()
    tail = ''
    while i and (i[-1] in ';,.-+=' or
                 i[-1] == ')' and i.count(')') > i.count('(')):
        tail = i[-1] + tail
        i = i[:-1].rstrip()
    return f'[{i}]{tail}'


def _text(seg):
    """A line's pieces, small ones between square brackets."""
    o = ''
    small = False
    for q in seg:
        if not q[7].strip():
            o += q[7]
            continue
        sub = q[4] <= 12 and q[5].startswith(('Courier', 'Times', 'Symbol'))
        if sub and not small:
            o += '['
        if not sub and small:
            o += ']'
        small = sub
        o += q[7]
    if small:
        o += ']'
    o = re.sub(r'\[\s*\*\s*\]', '', o)         # a footnote's mark
    return re.sub(r'\[([^\[\]]*)\]', _tidy, o)


def _lines_of(sp, code):
    """The words of a page's RTL, by the line each belongs to."""
    big = [s for s in code if s[4] >= 12]
    lines = []
    for tp in sorted({s[0] for s in big}):
        if not lines or tp - lines[-1][1] > 4:
            lines.append([tp, tp, []])
        else:
            lines[-1][1] = tp
    for s in sp:
        if s[4] >= 20 or not lines:
            continue
        mid = s[0] + s[3] / 2
        if s in code and s[4] >= 12:
            k = min(lines, key=lambda l: abs(l[0] - s[0]))
        else:
            if s[4] <= 12:
                def off(l):
                    return min(abs(l[0] + 5 - s[0]), abs(l[0] - 2 - s[0]))
            else:
                def off(l):
                    return abs(l[0] + 6 - mid)
            k = min(lines, key=off)
            if off(k) > (4 if s[4] <= 12 else 7):
                continue
        if not s[5].startswith('Helvetica'):
            k[2].append(s)
    return [(l[0], l[2]) for l in lines]


def extract(pdf=PDF):
    """Every intrinsic's page: its name, mnemonics, RTL and prose."""
    with tempfile.TemporaryDirectory() as d:
        subprocess.run(['pdftohtml', '-xml', '-i', '-q', '-f', str(FIRST),
                        '-l', str(LAST), pdf, os.path.join(d, 'pim')],
                       check=True)
        with open(os.path.join(d, 'pim.xml'), encoding='utf8') as f:
            raw = f.read()
    fonts = {}
    entries = []
    cur = None
    for pm in re.finditer(r'<page number="(\d+)".*?</page>', raw, re.S):
        pg = int(pm.group(1))
        t = pm.group(0)
        for f in re.finditer(r'<fontspec id="(\d+)" size="(\d+)" '
                             r'family="[A-Z]+\+?([^"]*)"', t):
            fonts[f.group(1)] = (int(f.group(2)), f.group(3))
        sp = []
        for m in re.finditer(
                r'<text top="(-?\d+)" left="(-?\d+)" width="(-?\d+)" '
                r'height="(\d+)" font="(\d+)">(.*?)</text>', t, re.S):
            top, left, w, h = map(int, m.groups()[:4])
            sz, fam = fonts[m.group(5)]
            sp.append((top, left, w, h, sz, fam, '<b>' in m.group(6),
                       html.unescape(re.sub(r'<[^>]+>', '', m.group(6)))))
        sp = [s for s in sp if 75 < s[0] < 1070]
        code = [s for s in sp if s[5].startswith('Courier')]
        ev = [(s[0], 0, s) for s in sp if s[4] >= 20 and s[6] and
              s[1] < 100 and s[7].startswith('__')]
        ev += [(tp, 1, ss) for tp, ss in _lines_of(sp, code)]
        for s in sp:
            if s[5].startswith('Helvetica') and \
                    re.match(r'^(ev|brinc|circinc|ef)\w* ', s[7]):
                ev.append((s[0], 2, s))
            if s[5].startswith('Times') and s[4] >= 13 and s[1] < 90:
                ev.append((s[0], 4, s))
        ev.sort(key=lambda e: e[:2])
        for tp, k, s in ev:
            if k == 0:
                if cur is None or cur['name'] != s[7].strip():
                    cur = dict(name=s[7].strip(), page=pg, rtl=[], maps=[],
                               prose='')
                    entries.append(cur)
            elif cur is None:
                continue
            elif k == 4:
                # what follows the RTL is prose and diagrams
                if cur['rtl'] and len(s[7].strip()) > 25:
                    cur['shut'] = True
                cur['prose'] += s[7].strip() + ' '
            elif k == 1 and not cur.get('shut'):
                seg = []
                end = None
                for q in sorted(s, key=lambda q: q[1]):
                    if not q[7].strip() and end is not None and \
                            q[1] > end + 30:
                        continue
                    if end is not None and q[1] - end > 30:
                        cur['rtl'].append((pg, tp, seg[0][1], seg))
                        seg = []
                    seg.append(q)
                    end = q[1] + q[2]
                if seg:
                    cur['rtl'].append((pg, tp, seg[0][1], seg))
            elif k == 2:
                cur['maps'].append(s[7].strip())
    for e in entries:
        r = []
        for pg, tp, x, seg in e['rtl']:
            tx = _text(seg)
            if tx.strip():
                r.append((pg, x + 8 * (len(tx) - len(tx.lstrip())),
                          tx.strip()))
        if e['name'] == '__ev_srs':
            r = r[:-4]                         # its figure's letters
        e['rtl'] = []
        for pg in sorted({z[0] for z in r}):
            z = [q for q in r if q[0] == pg]
            # a page may be set in two columns: the second after the first,
            # and from the same margin
            c2 = [q for q in z if q[1] >= 430 and not q[2].startswith('//')]
            c1 = [q for q in z if q not in c2]
            if len(c2) >= 4:
                by = min(q[1] for q in c2) - min(q[1] for q in c1)
                c2 = [(p, x - by, t) for p, x, t in c2]
            e['rtl'] += [(x, t) for _, x, t in c1 + c2]
        e.pop('shut', None)
    return entries


# --------------------------------------------------------------------
# What is wrong with the text
# --------------------------------------------------------------------
# (mnemonics, [(as printed, as run)], why). A mnemonic is a page's first;
# each printed string has to be on the page, and every one there is changed.

_W = [('d[0:15]', 'd[0:31]'), ('d[16:31]', 'd[32:63]'),
      ('temp[0:31]', 'temp[0:32]')]
_BOVL = [('ovl ← ovh4 | ovh5', 'ovl ← ovb4 | ovb5')]
_POS32 = [('0xFFFF_FFFF', '0x7FFF_FFFF')]

ERRATA = [
    # results and temporaries of the wrong width
    ('evaddwss evaddwus evaddwxss evaddwxus evaddsubfwss evsubfaddwss',
     _W, 'word results, in the halfword pages\' bits'),
    ('evsubfwxss', _W, 'the same'),
    ('evsubfwxus', _W + [(' x0000', ' 0x0000')], 'the same'),
    ('evsubfwus', [(' x0000', ' 0x0000')], 'a digit dropped'),
    ('evaddsubfwxss', [('rD[', 'd[')] + _W + [('temp[11]', 'temp[1]')],
     'the same, and a digit doubled'),
    ('evsubfaddwxss', _W + [('temp[11]', 'temp[1]')], 'the same'),
    ('evaddssiaa', [('d[0:31]', 'd[0:63]'), ('d[0:6]', 'd[0:63]')],
     'one doubleword is written, and copied to ACC'),
    ('evdotpwcssi evdotpwcsmi evdotpwcssiaaw evdotpwcsmiaaw '
     'evdotpwcssiaaw3 evdotpwcsmiaaw3',
     [('templ1[0:31]', 'templ1[0:63]'), ('templ2[0:31]', 'templ2[0:63]')],
     'products of words, read as 0:63 two lines on'),
    ('evdotpwasmi evdotpwaumi evdotpwssmi', [('temp[0:31]', 'temp[0:63]')],
     'a doubleword, read as 0:63 on the next line'),
    ('evsum2hs evsum2hu evsum2hsaaw evsum2huaaw', [('a[16:315]', 'a[16:31]')], 'a digit too many'),
    ('evsubifb', [('d[4:31]', 'd[24:31]')], 'a digit dropped'),
    ('evlbbsplatb', [('d[23:31]', 'd[24:31]')], 'eight bits are loaded'),
    ('evswaphhilo', [('b[32:48]', 'b[32:47]')], 'a halfword'),
    ('evpkswshilvs', [('d[16:23]', 'd[16:31]')], 'a halfword'),
    ('evdotpwausiaa', [('b[2:63]', 'b[32:63]')], 'a digit dropped'),
    ('evsatuwuh', [('d[0:15]', 'd[0:31]'), ('d[16:31]', 'd[32:63]')],
     'halfwords zero-extended to words, as evsatswuh'),
    ('evlwbe', [('0x0000', '0x00')], 'a byte is cleared'),
    ('evaddhxss', [('// h1', 'temp[0:31] ← EXTS(a[0:15]) + EXTS(b[16:31])\n'
                    'ovh0 ← temp[15]⊕ temp[16]\n'
                    'd[0:15] ← SATURATE(ovh0, temp[15], 0x8000, 0x7fff, '
                    'temp[16:31])')],
     'its first halfword is left out: as evaddhx and evaddhxus have it'),
    # an operand or a variable that is another
    ('evavgwu evavgwur', [('EXTS(b', 'EXTZ(b')], 'the unsigned average'),
    ('evsad4ub', [('raA[', 'a[')], 'a register\'s name'),
    ('evmbeumiaah evmboumiaah', [('rD[', 'd[')], 'a register\'s name'),
    ('evabsds', [('| ovl', '| ov')], 'ov is the page\'s one flag'),
    ('evsatsbub evsatubsb', [('ovh4', 'ovb4')], 'the byte\'s flag'),
    ('evaddbss evaddbus evsubfbss evsubfbus', _BOVL, 'the bytes\' flags'),
    ('evsatshsb', [('ovb2 | ovb3', 'ovh2 | ovh3')], 'the halfwords\' flags'),
    ('evrndhbus', [('ovh02', 'ovh2')], 'a digit doubled'),
    ('evdotpwcssfraaw evdotpwcssfraaw3', [('ovl ← chk_ovf(temph[0:3])',
                          'ovh ← chk_ovf(temph[0:3])')],
     'the high word\'s flag is the high one'),
    ('evmwhssfaaw evmwhssfanw',
     [('d[32:63]← 0x7FFF_FFFF_FFFF_FFFF',
       'templ[0:63]← 0x7FFF_FFFF_FFFF_FFFF')],
     'the saturated product, as the high word\'s'),
    ('evmwhssfanw3',
     [('a[32:63]← 0x7FFF_FFFF_FFFF_FFFF',
       'templ[0:63]← 0x7FFF_FFFF_FFFF_FFFF'),
      ('EXTS[64](d[0:31])', 'EXTS[64](a[0:31])')],
     'the same; and the accumulation is from the old rD, which is a'),
    ('evsadsw evsaduw evsadswaa evsaduwaa',
     [('EXTZ(temph[0:31]) + EXTZ(temph[0:31])',
       'EXTZ(temph[0:31]) + EXTZ(templ[0:31])')],
     'the sum of the pair'),
    ('evldhx', [('temp0 + (a)', 'temp0 + (b)')], 'base plus index'),
    ('evldh', [('MEM(EA+6,4)', 'MEM(EA+6,2)')], 'halfwords'),
    ('evlhhsplath', [('EA ← b', 'EA ← temp')], 'the base computed above it'),
    ('evlwhsplatw', [('EA ← b', 'EA ← temp')], 'the base computed above it'),
    ('evilveoh', [('a[0:15] || b[0:15] || a[32:47] || b[32:47]',
                   'a[0:15] || b[16:31] || a[32:47] || b[48:63]')],
     'evilveh\'s operands; the prose has rB\'s odd halfwords'),
    ('evdotpwxgssmfaa3', [('EXTS[66](temph[0:64]) + ', 'EXTS[66](temph[0:64]) - ')],
     'a difference, by its title, its figure and the other three'),
    ('evdotpwcssfraaw3', [('b[32:63]×[sf] a[0:31]', 'b[32:63]×[sf] c[0:31]')],
     'a is what is added to; the test under it is of c'),
    ('evsrwis', [('b[32:63', 'a[32:63')], 'b is the count'),
    ('evdotphasumi', [('[siu]', '[sui]')], 'as the other three products'),
    ('evdotpwassiaa evdotpwsssiaa',
     [('if A = 1 then ACC', 'ACC'), ('mov | ov', 'ov')],
     'accumulating, it always writes ACC; an integer product has no mov'),
    ('evdotpwassiaa3', [('mov | ov', 'ov')], 'the same'),
    ('evdotp4hgasumi evdotp4hgasumiaa', [('EXTS(temp1[0:31]) + EXTS(temp1[0:31])',
      'EXTS(temp0[0:31]) + EXTS(temp1[0:31])')],
     'four products, of which it adds one twice'),
    ('evdotp4hgaumi evdotp4hgaumiaa', [('EXTZ(temp1[0:31]) + EXTZ(temp1[0:31])',
      'EXTZ(temp0[0:31]) + EXTZ(temp1[0:31])')],
     'four products, of which it adds one twice'),
    ('evdotp4hgasumiaa3', [('EXTS[64](temp1[0:31]) + EXTS[64](temp1[0:31])',
      'EXTS[64](temp0[0:31]) + EXTS[64](temp1[0:31])')],
     'four products, of which it adds one twice'),
    ('evdotp4hgaumiaa3', [('EXTZ[64](temp1[0:31]) + EXTZ[64](temp1[0:31])',
      'EXTZ[64](temp0[0:31]) + EXTZ[64](temp1[0:31])')],
     'four products, of which it adds one twice'),
    ('evdotpbasumiaaw3', [('b[32:39]×[sui] a[32:39]', 'b[32:39]×[sui] c[32:39]')],
     'c is the other factor of all the others'),
    ('evdotpbaumiaaw', [('a[0:7]×[ui] a[0:7]', 'a[0:7]×[ui] b[0:7]')],
     'and b here'),
    ('evaddsubfw', [('a[32:63] - b[32:63]', 'b[32:63] - a[32:63]')],
     'a is subtracted from b, by its title, its text and the other seven'),
    ('evsl', [('EXTZ(a[0:63-sh])', 'SL(a[0:63], sh)')], 'to the left'),
    ('evsli', [('EXTZ(a[0:63-n])', 'SL(a[0:63], n)')], 'to the left'),
    ('evmhoumianw', [('a[0:15]×[ui] b[0:15]', 'a[16:31]×[ui] b[16:31]'),
                     ('a[32:47]×[ui] b[32:47]', 'a[48:63]×[ui] b[48:63]')],
     'the odd halfwords: these are evmheumianw\'s lines'),
    ('evlbbsplatbx', [('d[23:31]', 'd[24:31]')], 'a byte'),
    ('evdotphihcssfraaw3 evdotplohcssfraaw3',
     [('ovl ← chk_ovf(temph[30:32])', 'ovl ← chk_ovf(templ[30:32])')],
     'the low sum\'s own overflow, as without the third operand'),
    ('evdotphasusi', _POS32, 'a signed word\'s greatest value'),
    ('evdotphasusiaaw evdotphassfaaw',
     [('temph[31]⊕ temph[32]', 'chk_ovf(temph[30:32])'),
      ('templ[31]⊕ templ[32]', 'chk_ovf(templ[30:32])'),
      ('(ovh, temph[31]', '(ovh, temph[30]'),
      ('(ovl, templ[31]', '(ovl, templ[30]')],
     'three words\' sum is more than two bits can tell, and the forms of '
     'three operands look at three'),
    ('evdotphasusiaaw', _POS32, 'as evdotphasusi'),
    ('evmwhssfaaw3',
     [('a[32:63]← 0x7FFF_FFFF_FFFF_FFFF', 'templ[0:63]← 0x7FFF_FFFF_FFFF_FFFF')],
     'the low product, as temph is the high one'),
    ('evmwohgsmfan', [('0x0000_8000_0000_0000 + ACC[0:63]',
                       'ACC[0:63] - 0x0000_8000_0000_0000')],
     'negated: the line is evmwohgsmfaa\'s'),
    ('evsetgtbs', [('c1 ← (d[0:7]', 'c1 ← (a[0:7]')], 'a, as c0 and c3 have'),
    ('evmhegsmfaa evmhegsmfan evmhogsmfaa evmhogsmfan',
     [('temp[0:63]← EXTS(temp[0:31])', 'temp[0:63]← EXTS(temp[0:32])'),
      ('temp[0:31]←', 'temp[0:32]←')],
     '-1.0 squared is +1.0, as the e200z759n3\'s manual has it and as every '
     'guarded product of this book\'s own is; the 33rd bit has the sign'),
    ('evsrois evsroiu', [('a[n:63]', 'a[0:63-n]')],
     'to the right, as in figures 3-666 and 3-667'),
    ('evpksdsws', [('then ovh=1 else', 'then ovh=1\nelse ovh=0'), ('ovh=0;', ''),
                   ('then ovl=1 else', 'then ovl=1\nelse ovl=0'), ('ovl=0;', '')],
     'the line goes on'),
    ('evdotp4hgasmi evdotp4hgasmiaa', [('EXTS(temp1[0:31]) + EXTS(temp1[0:31])',
                                    'EXTS(temp0[0:31]) + EXTS(temp1[0:31])')],
     'four products, of which it adds one twice'),
    ('evdotp4hgasmf evdotp4hgasmfaa',
     [('EXTS(temp1[0:31]) + EXTS(temp1[0:31]) + EXTS(temp2[0:31]) + '
       'EXTS(temp3[0:31])',
       'EXTS(temp0[0:32]) + EXTS(temp1[0:32]) + EXTS(temp2[0:32]) + '
       'EXTS(temp3[0:32])')],
     'the same; and the products are of 33 bits, as evdotp4hgasmfaa3 adds '
     'them'),
    ('evdotp4hgasmiaa3',
     [('EXTS[64](temp1[0:31]) + EXTS[64](temp1[0:31])',
       'EXTS[64](temp0[0:31]) + EXTS[64](temp1[0:31])')], 'the same'),
    ('evdotp4hgasmfaa3',
     [('EXTS[64](temp1[0:32]) + EXTS[64](temp1[0:32])',
       'EXTS[64](temp0[0:32]) + EXTS[64](temp1[0:32])')], 'the same'),
    ('evdotp4hgssmf evdotp4hgssmfaa evdotp4hgssmfaa3', [('×[si]', '×[sf]')],
     'four fractional products: the low two are of the high two\'s kind'),
    ('evpkswshilvfrs', [('ovh1 ← 1; temph2', 'ovh1 ← 1; temph1')],
     'the halfword that the next line but one writes'),
    ('evmwssiw', [('temp1[0:63]← a[0:31]×[si] b[0:31]',
                   'temp1[0:63]← a[32:63]×[si] b[32:63]')],
     'the low words\' product'),
    ('evmwusiw', [('temp1[0:63]← a[0:31]×[ui] b[0:31]',
                   'temp1[0:63]← a[32:63]×[ui] b[32:63]')],
     'the low words\' product'),
    # an operation or a constant that is another
    ('evmwssiw evsatsdsw', [('0xFFFF_FFFF_FFFF_8000',
                             '0xFFFF_FFFF_8000_0000')],
     'a word\'s least value, not a halfword\'s'),
    ('evsatuwsw', [('((a[32:63]>[ui] 0x7FFFFFFFF)', '(a[32:63]>[ui] 0x7FFFFFFF)')],
     'a digit too many, and a bracket'),
    ('evdotphassf evdotphassfaaw evdotphassi evdotphassiaaw evdotphsssiaaw',
     _POS32, 'a signed word\'s greatest value, as in the aaw3 forms'),
    ('evmaxhpuw evmaxbpuh', [('MAX[si]', 'MAX[ui]')], 'the unsigned maximum'),
    ('evsetltwu', [('[16]1', '[32]1'), ('[16]0', '[32]0')],
     'a word of ones, as evsetgtwu\'s'),
    ('evclrbe', [('& ([8](mask[3])', '& (¬[8](mask[3])')],
     'the other three are complemented'),
    ('evclrbo', [('(¬[8]1 || [8](mask', '([8]1 || ¬[8](mask')],
     'the complement is the mask\'s, as in figure 3-89 and in evclrbe'),
    ('evsubfusiaa', [('0xffff_ffff_ffff_ffff, 0xffff_ffff_ffff_ffff',
                      '0x0, 0x0')],
     'the only way out of range is below nought, and the word form '
     '(evsubfusiaaw) goes to 0'),
    ('evdotpwausiaa',
     [('temp[0:64]', 'temp[0:65]'), ('ov ← temp[0]', 'ov ← temp[0] | temp[1]'),
      ('temp[1:64]', 'temp[2:65]')],
     'two products and ACC come to 66 bits: bit 0 of 65 is clear again at '
     'twice 2^64, and "saturating if overflow occurs" is the prose; the '
     'aa3 form has 67'),
    ('evdotpwasusiaa',
     [('temp[0:64]', 'temp[0:65]'),
      ('ov ← (temp[0]⊕ temp[1])', 'ov ← chk_ovf(temp[0:2])'),
      ('temp[1:64]', 'temp[2:65]')], 'the same, signed'),
    # brackets, and words left out, where only one reading parses
    ('evaddbss', [('temp[ 1:8]', 'temp[1:8]'), ('temp[1:8]', 'temp[1:8])'),
                  ('temp[1:8]))', 'temp[1:8])'), ('temp[1:]', 'temp[1:8])'),
                  ('d48:55', 'd[48:55]')], ''),
    ('evaddbus', [('temp[1:8]', 'temp[1:8])'), ('temp[1:8]))', 'temp[1:8])'),
                  ('temp[ 1:8]', 'temp[1:8]')],
     'and three lines of evaddbss before its own, which write over them'),
    ('evaddsmiaaw', [('a[0:31//] low', 'a[0:31]')], ''),
    ('evneghs', [('0x8000) then else', '0x8000) then')], ''),
    ('evpkswshilvs', [('then ovh1 else', 'then ovh1=1 else')], ''),
    ('evpkswshs evpkswuhs', [('then ovh21 else', 'then ovh2=1 else')], ''),
    ('evpkuwuhs', [('if ((', 'if (')], ''),
    ('evsatuwuh', [('if ((', 'if (')], ''),
    ('evsatswgsdf', [('[16]0)', '[16]0')], ''),
    ('evsplatfib', [('[3]0)', '[3]0')], ''),
    ('evdivwsf', [(' 0) & & (', ' = 0) & ('),
                  ('else if ((dividendh', 'else if (((dividendh')], ''),
    ('evdivwuf', [('÷ [uf]divisorh[uf]', '÷[uf]divisorh')], ''),
    ('evsl evsru', [('d ← 0', 'd ← [64]0'), ('else  [64]', 'else')],
     'the count of a superscript, set on the line above it'),
    ('evsrs', [('d ← s', 'd ← [64]s'), ('else  [64]', 'else')],
     'the same'),
    ('circinc', [('elseif (Offset[0] = 1) & ((EXTS',
                  'elseif ((Offset[0] = 1) & ((EXTS')], ''),
    ('evperm',
     [('a[a*8:(a*8)+7]', 'a[sa*8:(sa*8)+7]'),
      ('a[b*8:(b*8)+7]', 'a[sb*8:(sb*8)+7]'),
      ('a[c*8:(c*8)+7]', 'a[sc*8:(sc*8)+7]'),
      ('a[d*8:(d*8)+7]', 'a[sd*8:(sd*8)+7]'),
      ('a[e*8:(e*8)+7]', 'a[se*8:(se*8)+7]'),
      ('a[f*8:(f*8)+7]', 'a[sf*8:(sf*8)+7]'),
      ('a[g*8:(g*8)+7]', 'a[sg*8:(sg*8)+7]'),
      ('a[h*8:(h*8)+7]', 'a[sh*8:(sh*8)+7]'),
      ('d[48:23]', 'd[48:55]'), ('d[16:23]←0xFF else d[56:63]',
                                 'd[56:63]←0xFF else d[56:63]')],
     'the selectors named above'),
]
# pages whose mnemonic is another's, or that name none: by the intrinsic
MNEMONIC = {'__ev_dotp4hgssmfaa': ['evdotp4hgssmfaa d,a,b'],
            '__ev_mwlssiaaw3': ['evmwlssiaaw3 d,b,c'],
            '__ev_subfwogsi': ['evsubfwogsi d,a,b'],
            '__ev_subfaddwxss': ['evsubfaddwxss d,a,b'],
            '__ev_pkswgshefrs': ['evpkswgshefrs d,a,b'],
            '__ev_mwlsmianw': ['evmwlsmianw d,a,b']}
# instructions with a page and no RTL on it, or none of either: from the
# prose, and from the core manual's tables 6-3 and 6-6
BY_HAND = {}


# --------------------------------------------------------------------
# The RTL's language
# --------------------------------------------------------------------

class PimError(Exception):
    pass


class B:
    """So many bits, with no sign of their own."""
    __slots__ = ('v', 'w')

    def __init__(self, v, w):
        self.w = w
        self.v = v & ((1 << w) - 1) if w > 0 else 0

    def __repr__(self):
        return f'{self.v:#x}:{self.w}'


class Sign(B):
    """A field shifted out to nothing: its sign, to who asks for one."""
    __slots__ = ()


def uv(x):
    return x.v if isinstance(x, B) else int(x)


def sv(x):
    if not isinstance(x, B):
        return int(x)
    return x.v - (1 << x.w) if x.w > 0 and x.v >> (x.w - 1) else x.v


class Var:
    """A register or a temporary: bit i at 255-i, and which are written."""
    __slots__ = ('v', 'm')

    def __init__(self, whole=None):
        self.v = self.m = 0
        if whole is not None:
            self.set(0, 63, whole)

    def set(self, i, j, x):
        w = j - i + 1
        if w < 0 or i < 0 or j > 255:
            raise PimError(f'range {i}:{j}')
        k = ((1 << w) - 1) << (255 - j)
        self.v = self.v & ~k | (uv(x) & ((1 << w) - 1)) << (255 - j)
        self.m |= k

    def get(self, i, j):
        w = j - i + 1
        if w < 0 or i < 0 or j > 255:
            raise PimError(f'range {i}:{j}')
        k = (1 << w) - 1
        if (self.m >> (255 - j)) & k != k:
            raise PimError(f'reads {i}:{j}, not all written')
        return B(self.v >> (255 - j), w)

    def whole(self):
        if not self.m:
            raise PimError('never written')
        return self.get(256 - self.m.bit_length(),
                        256 - (self.m & -self.m).bit_length())


TOK = re.compile(r'\s*(0x[0-9A-Fa-f_]+|\d+|[A-Za-z_]\w*|←|\|\||<=|>=|!=|==|'
                 r'<<|>>|[^\s\w])')
SAME = {'≤': '<=', '≥': '>=', '≠': '!=', '–': '-', '−': '-', '∗': '*',
        'If': 'if'}
KINDS = ('si', 'ui', 'sf', 'sui', 'su', 'uf', 'unsigned', 'signed')
FLAGS = ('OVH', 'OV', 'SOVH', 'SOV')
KEYWORDS = {'if', 'then', 'else', 'elseif', 'endif', 'do', 'end', 'to', 'by'}


def tokens(t):
    t = re.sub(r'\| \|', '||', t)
    t = re.sub(r'(- ?){4,}', '0', t)            # "-----": what it is, is moot
    return [SAME.get(k, k) for k in TOK.findall(t)]


class Parser:
    """One page's lines to a tree. A line's place says what it is under."""

    def __init__(self, lines):
        self.t = []
        self.at = []                           # (x, first of its line)
        for x, l in lines:
            for i, z in enumerate(tokens(re.sub(r'//.*', '', l))):
                self.t.append(z)
                self.at.append((x, i == 0))
        self.p = 0

    def here(self):
        return ' '.join(self.t[max(0, self.p - 8):self.p + 6])

    def pk(self, n=0):
        return self.t[self.p + n] if self.p + n < len(self.t) else None

    def nx(self):
        self.p += 1
        return self.t[self.p - 1]

    def need(self, k):
        if self.pk() != k:
            raise PimError(f'wants {k} at {self.here()}')
        self.p += 1

    def first(self):
        return self.p < len(self.t) and self.at[self.p][1]

    def x(self):
        return self.at[self.p][0]

    def block(self, x0):
        """After then and else: the rest of the line, and what is deeper."""
        r = []
        if self.pk() == '{':
            self.nx()
            while self.pk() != '}':
                r += self.stmt()
            self.nx()
            return r
        while self.pk() is not None:
            if self.first() and self.x() <= x0 + 3:
                break
            if self.pk() in ('else', 'elseif', 'endif', 'end'):
                break
            r += self.stmt()
        return r

    def stmt(self):
        k = self.pk()
        if k in (';', '.', 'endif'):
            self.nx()
            return []
        if k in ('if', 'elseif'):
            j = self.p
            while not self.at[j][1]:
                j -= 1
            x0 = self.at[j][0]
            self.nx()
            c = self.expr()
            if self.pk() == ',':
                self.nx()
            if self.pk() == 'then':
                self.nx()
            a = self.block(x0)
            b = []
            while self.pk() == ';':
                self.nx()
            ours = not self.first() or (self.pk() and self.x() >= x0 - 3)
            if self.pk() == 'elseif' and ours:
                b = self.stmt()
            elif self.pk() == 'else' and ours:
                self.nx()
                if self.pk() == 'if' and not self.first():
                    b = self.stmt()
                else:
                    b = self.block(x0)
            if self.pk() == 'endif' and self.x() >= x0 - 3:
                self.nx()
            return [('if', c, a, b)]
        if k == 'do':
            self.nx()
            v = self.nx()
            self.need('=')
            a = self.expr()
            self.need('to')
            b = self.expr()
            st = ('n', 1)
            if self.pk() == 'by':
                self.nx()
                st = self.expr()
            body = []
            while self.pk() not in ('end', None):
                body += self.stmt()
            self.need('end')
            return [('do', v, a, b, st, body)]
        if k == 'take_illegal_exception':
            self.nx()
            return [('ill',)]
        if not re.match(r'[A-Za-z_]', k):
            raise PimError(f'statement at {self.here()}')
        l = self.prim()
        if self.pk() not in ('←', '='):
            raise PimError(f'no ← at {self.here()}')
        self.nx()
        return [('=', l, self.expr())]

    def bin(self, ops, sub):
        a = sub()
        while self.pk() in ops:
            o = self.nx()
            kind = None
            if self.pk() == '[' and self.pk(2) == ']' and self.pk(1) in KINDS:
                kind = self.pk(1)
                self.p += 3
            a = ('b', o, kind, a, sub())
        return a

    # table 3-6's precedence, and "=" looser than "||" as the pages use it
    def expr(self):
        return self.bin(('|',), self.e_and)

    def e_and(self):
        return self.bin(('&', '⊕', '≡', '^'), self.e_cmp)

    def e_cmp(self):
        return self.bin(('=', '==', '!=', '<', '>', '<=', '>='), self.e_cat)

    def e_cat(self):
        return self.bin(('||',), self.e_add)

    def e_add(self):
        return self.bin(('+', '-'), self.e_mul)

    def e_mul(self):
        return self.bin(('×', '÷', '*'), self.e_un)

    def e_un(self):
        if self.pk() in ('-', '¬', '~'):
            o = self.nx()
            return ('u', o, self.e_un())
        if self.pk() == '[':                   # so many copies of what follows
            self.nx()
            n = self.expr()
            self.need(']')
            return ('rep', n, self.e_un())
        return self.prim()

    def prim(self):
        k = self.nx()
        if k == '|':
            e = self.e_cat()
            self.need('|')
            return ('f', 'ABS', None, [e])
        if k == '(':
            e = self.expr()
            self.need(')')
            return e
        if k.startswith('0x'):
            h = k[2:].replace('_', '')
            return ('h', int(h, 16), 4 * len(h))
        if k.isdigit():
            return ('n', int(k))
        if not re.match(r'[A-Za-z_]', k) or k in KEYWORDS:
            raise PimError(f'{k} at {self.here()}')
        kind = idx = None
        if self.pk() == '[':
            if self.pk(1) in ('si', 'ui') + FLAGS and self.pk(2) == ']':
                kind = self.pk(1)
                self.p += 3
            else:
                self.nx()
                a = b = self.expr()
                if self.pk() == ':':
                    self.nx()
                    b = self.expr()
                self.need(']')
                idx = (a, b)
        if self.pk() == '(' and (k.isupper() or k in ('chk_ovf', 'calc_a_update',
                                                     'calc_b_update')):
            self.nx()
            a = [self.expr()]
            while self.pk() == ',':
                self.nx()
                a.append(self.expr())
            self.need(')')
            if k in ('EXTS', 'EXTZ') and idx and kind is None:
                kind = idx[0]                  # their width, as a subscript
            return ('f', k, kind, a)
        return ('v', k, kind or idx)

    def program(self):
        r = []
        while self.pk() is not None:
            r += self.stmt()
        return r


class Illegal(Exception):
    """The page says take_illegal_exception, or its text does."""


class Undefined(Exception):
    """The manual leaves the result open."""


class Run:
    """One page run on one state."""

    def __init__(self, signed, rm, mem):
        self.V = {}
        self.S = signed                        # an unmarked < or - is signed
        self.rm = rm                           # SPEFSCR[RM]
        self.mem = mem
        self.K = {}                            # SPEFSCR's four flags
        self.access = []                       # (ea, bytes, value or None)
        self.legal = False                     # who calls has asked already

    def num(self, x):
        return sv(x) if self.S else uv(x)

    def go(self, prog):
        for q in prog:
            o = q[0]
            if o == '=':
                self.assign(q[1], self.ev(q[2]))
            elif o == 'if':
                self.go(q[2] if uv(self.ev(q[1])) else q[3])
            elif o == 'do':
                for i in range(uv(self.ev(q[2])), uv(self.ev(q[3])) + 1,
                               uv(self.ev(q[4]))):
                    self.V[q[1]] = i
                    self.go(q[5])
            elif not self.legal:
                raise Illegal

    def assign(self, l, x):
        if l[0] == 'f' and l[1] == 'MEM':
            ea, n = uv(self.ev(l[3][0])) & 0xFFFFFFFF, uv(self.ev(l[3][1]))
            self.access.append((ea, n, uv(x) & ((1 << 8 * n) - 1)))
            return
        if l[0] != 'v':
            raise PimError('assigns to ' + l[0])
        n, idx = l[1], l[2]
        if isinstance(idx, str):
            self.K[idx] = uv(x) & 1
            return
        if idx is None:
            if n in ('a', 'b') and isinstance(self.V.get(n), Var):
                # "a ← EA": the update forms write the low word
                self.V[n].set(32, 63, uv(x))
            elif n in ('d', 'ACC'):
                if not isinstance(self.V.get(n), Var):
                    self.V[n] = Var()
                self.V[n].set(0, 63, x)
            else:
                self.V[n] = x
            return
        v = self.V.get(n)
        if not isinstance(v, Var):
            v = self.V[n] = Var()
        v.set(*self.range(idx), x)

    def range(self, idx):
        """A field's two ends, where nothing is signed."""
        signed, self.S = self.S, False
        r = [int(uv(self.ev(k))) if not isinstance(k, tuple) else
             self.count(k) for k in idx]
        self.S = signed
        return r

    def count(self, e):
        x = self.ev(e)
        return x.v if isinstance(x, B) else x

    def ev(self, e):
        o = e[0]
        if o == 'n':
            return e[1]
        if o == 'h':
            return B(e[1], e[2])
        if o == 'v':
            return self.value(e[1], e[2])
        if o == 'rep':
            n = uv(self.ev(e[1]))
            x = self.ev(e[2])
            if not isinstance(x, B):
                x = B(x, 1)
            r = 0
            for _ in range(n):
                r = r << x.w | x.v
            return B(r, n * x.w)
        if o == 'u':
            x = self.ev(e[2])
            if e[1] == '-':
                return -self.num(x)
            return B(~x.v, x.w) if isinstance(x, B) else int(not x)
        if o == 'f':
            return self.fn(e[1], e[2], [self.ev(a) for a in e[3]])
        if e[1] == '||':
            return self.binary(e[1], e[2], self.piece(e[3]), self.piece(e[4]))
        return self.binary(e[1], e[2], self.ev(e[3]), self.ev(e[4]))

    def piece(self, e):
        """What is joined to something has a width."""
        x = self.ev(e)
        if isinstance(x, B):
            return x
        if e[0] == 'f' and e[1] in ('EXTS', 'EXTZ') and e[2]:
            return B(x, uv(self.ev(e[2])))
        if x not in (0, 1):
            raise PimError(f'{x} joined, of no width')
        return B(x, 1)

    def value(self, n, idx):
        if isinstance(idx, str):
            return self.K[idx]
        if n == 'r0':
            return 0
        if n not in self.V:
            raise PimError(f'{n} is not known')
        v = self.V[n]
        if idx is None:
            return v.whole() if isinstance(v, Var) else v
        i, j = self.range(idx)
        if isinstance(v, Var):
            if j < i:                          # shifted out to nothing
                return Sign(v.get(i, i).v, 1) if i % 8 == 0 else B(0, 0)
            return v.get(i, j)
        if isinstance(v, B) and 0 <= i <= j < v.w:
            return B(v.v >> (v.w - 1 - j), j - i + 1)
        raise PimError(f'{n}[{i}:{j}] of {v}')

    def binary(self, op, kind, a, b):
        num = self.num
        if op == '||':
            return B(a.v << b.w | b.v, a.w + b.w)
        if op == '+':
            return num(a) + num(b)
        if op == '-':
            return num(a) - num(b)
        if op == '*':
            return uv(a) * uv(b)
        if op == '×':
            if kind == 'si':
                return sv(a) * sv(b)
            if kind == 'sf':                   # table 6-1: a nought behind it
                return sv(a) * sv(b) * 2
            if kind == 'ui':
                return uv(a) * uv(b)
            if kind in ('sui', 'su'):
                return sv(a) * uv(b)
            raise PimError('× of no kind')
        if op == '÷':
            x, y = num(a), num(b)
            if y == 0:
                return 0
            if kind in ('sf', 'uf'):           # a quotient of 1.31 or 0.32
                x <<= 31 if kind == 'sf' else 32
            q = abs(x) // abs(y)
            return -q if (x < 0) != (y < 0) else q
        if op in ('&', '|', '⊕', '^', '≡'):
            f = {'&': lambda x, y: x & y, '|': lambda x, y: x | y,
                 '⊕': lambda x, y: x ^ y, '^': lambda x, y: x ^ y,
                 '≡': lambda x, y: ~(x ^ y)}[op]
            if isinstance(a, B) and isinstance(b, B):
                if a.w != b.w:
                    raise PimError(f'{op} of {a.w} and {b.w} bits')
                return B(f(a.v, b.v), a.w)
            return f(uv(a), uv(b))
        if op in ('=', '==', '!='):
            if isinstance(a, B) and isinstance(b, B):
                if a.w != b.w:
                    raise PimError(f'= of {a.w} and {b.w} bits')
                r = a.v == b.v
            else:
                r = uv(a) == uv(b)
            return int(r == (op != '!='))
        if kind in ('ui', 'unsigned'):
            x, y = uv(a), uv(b)
        elif kind in ('si', 'signed'):
            x, y = sv(a), sv(b)
        else:
            x, y = num(a), num(b)
        return int({'<': x < y, '>': x > y, '<=': x <= y, '>=': x >= y}[op])

    def fn(self, n, kind, a):
        if n == 'EXTS':
            return sv(a[0])
        if n == 'EXTZ':
            return 0 if isinstance(a[0], Sign) else uv(a[0])
        if n == 'ABS':
            return abs(self.num(a[0]))
        if n == 'NEG':
            return -sv(a[0])
        if n in ('MAX', 'MIN'):
            f = max if n == 'MAX' else min
            return f((uv if kind == 'ui' else sv)(x) for x in a)
        if n == 'SL':
            return B(a[0].v << uv(a[1]), a[0].w)
        if n == 'ROTL':
            c = uv(a[1]) % a[0].w
            return B(a[0].v << c | a[0].v >> (a[0].w - c), a[0].w)
        if n == 'SATURATE':
            return a[4] if not uv(a[0]) else a[2] if uv(a[1]) else a[3]
        if n == 'POPCNT':
            return bin(uv(a[0])).count('1')
        if n == 'chk_ovf':                     # not all the sign's copies
            return int(a[0].v not in (0, (1 << a[0].w) - 1))
        if n == 'ROUND':                       # 3.4, by SPEFSCR[RM]
            x, k = sv(a[0]), uv(a[1])
            h = 1 << (k - 1)
            r = (x + h) >> k
            if self.rm and x & ((1 << k) - 1) == h:
                r &= ~1
            return B(r << k, a[0].w) if isinstance(a[0], B) else r << k
        if n == 'MEM':
            ea, k = uv(a[0]) & 0xFFFFFFFF, uv(a[1])
            self.access.append((ea, k, None))
            return B(self.mem(ea, k), 8 * k)
        if n in ('calc_a_update', 'calc_b_update'):
            return modify(self.V[n[5]].get(0, 63).v,
                          self.V['b' if n[5] == 'a' else 'c'].get(32, 63).v)
        raise PimError('function ' + n)


def modify(ra, base):
    """What a modify form leaves in rA's low word: the core manual's
    6.2.9.3, which this book calls not finalised."""
    mode, idx = ra >> 60, ra & 0xFFFFFFFF
    if mode == 0:
        return (idx + base) & 0xFFFFFFFF
    if mode == 8:
        off = (ra >> 48) & 0xFF
        off -= 256 if off & 0x80 else 0
        length = (ra >> 32) & 0xFFFF
        if idx > length or abs(off) > length + 1:
            raise Undefined
        if off >= 0 and idx + off > length:
            return idx + off - length - 1
        if idx + off < 0:
            return idx + off + length + 1
        return idx + off
    if mode == 10:
        mask = (ra >> 32) & 0xFFFF
        def rev(x):
            return int(f'{x & 0xFFFF:016b}'[::-1], 2)
        a = idx & 0xFFFF
        d = rev(1 + rev(a | ~mask))
        return idx & 0xFFFF0000 | a & ~mask & 0xFFFF | d & mask
    raise Undefined


# --------------------------------------------------------------------
# The book
# --------------------------------------------------------------------

# which of an instruction's operands are numbers and not registers
IMMEDIATE = [
    (r'evsplat(f?i)', 'a'), (r'evsplat[bh]$', 'b'), (r'evclr', 'b'),
    (r'evaddi[bhw]$', 'b'), (r'evsubif[bhw]$', 'a'),
    (r'ev(sl|rl)[bhw]?i$|evsr[bhw]?i[us]$|ev(sloi|sroi[us])$', 'b'),
    (r'evins[bh]$', 'sc'), (r'evxtr[bh]$', 'bc'), (r'evxtrd$', 'c')]
# an unmarked comparison or difference, on the pages where nothing is signed
UNSIGNED = re.compile(r'ev(absdifu|sad4ub|sad2uh|saduw|div(w?u|wuf)$|mhusi$|'
                      r'mwusiw$|avg\w+u)')
FLAG = {'OVH': 1 << 30, 'OV': 1 << 14, 'SOVH': 1 << 31, 'SOV': 1 << 15}
RM = 1 << 22


def _cntl(w, sign):
    def f(run):
        d = Var()
        a = run.V['a']
        for i in range(0, 64, w):
            x = f'{a.get(i, i + w - 1).v:0{w}b}'
            d.set(i, i + w - 1,
                  len(x) - len(x.lstrip(x[0] if sign else '0')))
        run.V['d'] = d
    return f


def _cmpd(op, signed):
    """Table 6-6 of the core manual names them and no page gives the field:
    one comparison, so its four bits -- high, low, either, both -- are one."""
    def f(run):
        a, b = (run.V[n].get(0, 63) for n in 'ab')
        k = sv if signed else uv
        run.K['field'] = 15 * {'eq': k(a) == k(b), 'gt': k(a) > k(b),
                               'lt': k(a) < k(b)}[op]
    return f


BY_HAND = {
    'evcntlsh': ('d,a', _cntl(16, True)), 'evcntlzh': ('d,a', _cntl(16, False)),
    'evcntlsw': ('d,a', _cntl(32, True)), 'evcntlzw': ('d,a', _cntl(32, False)),
    'evcmpeqd': ('x,a,b', _cmpd('eq', False)),
    'evcmpgtdu': ('x,a,b', _cmpd('gt', False)),
    'evcmpgtds': ('x,a,b', _cmpd('gt', True)),
    'evcmpltdu': ('x,a,b', _cmpd('lt', False)),
    'evcmpltds': ('x,a,b', _cmpd('lt', True))}


class Insn:
    """One mnemonic: how its operands are written, and what it does."""

    def __init__(self, name, shape, prog, second=0, page=0):
        self.name = name
        self.ops = re.findall(r'[a-z]', shape)          # in assembler order
        self.mem = '(' in shape
        self.prog = prog
        self.second = second           # the page's other form: a, u or m
        self.page = page
        self.imm = next((k for r, k in IMMEDIATE if re.match(r, name)), '')
        if self.mem:
            self.imm = self.ops[1]
        self.signed = not UNSIGNED.match(name)

    def run(self, args, regs, acc, spefscr, mem=None, rc=0):
        """args: a register's number or an immediate each, as written.
        mem(ea, n) is the n bytes there, as a number.
        Returns (registers written, ACC, SPEFSCR, CR field or None,
        accesses)."""
        r = Run(self.signed, 1 if spefscr & RM else 0, mem)
        where = dict(zip(self.ops, args))
        for n, x in where.items():
            if n in 'dx':
                continue
            if n in self.imm:
                w = 5
                if re.match(r'evclr', self.name):
                    w = 4
                r.V[n] = B(x, w)
            else:
                r.V[n] = Var(regs[x])
        if 'd' in where and 'a' not in where:
            r.V['a'] = Var(regs[where['d']])            # the three-operand forms
        if self.name == 'circinc':
            r.V['d'] = Var(regs[where['d']])            # the low word alone
        for n in 'AUM':
            r.V[n] = self.second
        r.V['Rc'] = rc
        r.V['CR'] = Var()
        r.V['ACC'] = Var(acc)
        for n in 'mask', 'SIMM', 'UIMM':
            if self.imm in ('a', 'b') and not self.mem:
                r.V[n] = r.V[self.imm]
        if (self.mem or self.name == 'evlvsl' or self.name == 'evlvsr' or
                self.indexed()):
            base = self.base()
            # "if a=0": the register's number, and not what is in it
            r.legal = where[base] != 0
            if where[base] == 0:
                if self.second:
                    raise Illegal
                r.V[base] = Var(0)              # "(a = r0)": the number
            if self.mem and self.second and not where[self.imm]:
                raise Illegal                   # 6.2.9.2, the core manual
        for n, b in FLAG.items():
            r.K[n] = 1 if spefscr & b else 0
        if callable(self.prog):
            self.prog(r)
        else:
            r.go(self.prog)
        out = {}
        if 'd' in where:
            out[where['d']] = r.V['d'].get(0, 63).v
        if self.second and (self.mem or self.indexed()):
            b = self.base()
            if where[b] in out:                 # rD's upper word stays
                r.V[b].set(0, 31, out[where[b]] >> 32)
            out[where[b]] = r.V[b].get(0, 63).v
        for n, b in FLAG.items():
            spefscr = spefscr | b if r.K[n] else spefscr & ~b
        field = r.K.get('field')
        if r.V['CR'].m:
            field = r.V['CR'].get(0, 3).v
        return out, r.V['ACC'].get(0, 63).v, spefscr, field, r.access

    def indexed(self):
        return bool(re.match(r'ev(l(dd|dw|dh|db|hh|w[bhw]|bb)|st)\w*x$',
                             self.name)) and not self.mem

    def base(self):
        # the register that may be the number 0: rA, whatever its letter
        return self.ops[2] if self.mem else \
            'b' if self.name.startswith('evst') else 'a'


class Book:
    def __init__(self, pages):
        self.insn = {}
        self.bad = []
        self.used = set()
        fix = {}
        for i, (names, subs, _) in enumerate(ERRATA):
            for n in names.split():
                fix.setdefault(n, []).append((i, subs))
        for e in pages:
            maps = MNEMONIC.get(e['name'], e['maps'])
            if e['name'] == '__ev_circinc':
                maps = ['circinc d,a,b']
            if not maps or not e['rtl'] or ' ' not in maps[0] or \
                    re.match(r'brinc|evcmp|evsel |evf|ef', maps[0]):
                continue
            first = maps[0].split()[0]
            rtl = e['rtl']
            for i, subs in fix.get(first, []):
                for old, new in subs:
                    if not any(old in t for _, t in rtl):
                        self.bad.append((first, f'"{old}" is not on its page'))
                    rtl = [(x, u) for x, t in rtl
                           for u in t.replace(old, new).split('\n')]
                self.used.add((i, first))
            try:
                prog = Parser(rtl).program()
            except PimError as x:
                self.bad.append((first, str(x)))
                continue
            for k, m in enumerate(maps):
                n, shape = m.split(None, 1)
                self.insn[n] = Insn(n, shape, prog, k, e['page'])
        for n, (shape, f) in BY_HAND.items():
            self.insn[n] = Insn(n, shape, f)
        for n, l in fix.items():
            for i, _ in l:
                if (i, n) not in self.used:
                    raise SystemExit(f'erratum {i} is for {n}, which no page is')


def pages_of(cache=None):
    """The pages, kept in `cache` once they have been read."""
    pages = None
    key = [os.path.getsize(PDF), FORM]
    if cache and os.path.exists(cache):
        with open(cache, encoding='utf8') as f:
            k = json.load(f)
        if k['key'] == key:
            pages = k['pages']
    if pages is None:
        pages = extract()
        if cache:
            t = f'{cache}.{os.getpid()}'
            with open(t, 'w', encoding='utf8') as f:
                json.dump({'key': key, 'pages': pages}, f)
            os.replace(t, cache)
    return pages


def load(cache=None):
    return Book(pages_of(cache))


def main():
    import argparse
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--show', metavar='REGEX')
    ap.add_argument('--errata', action='store_true')
    ap.add_argument('--cache', metavar='FILE')
    a = ap.parse_args()
    if a.show:
        for e in pages_of(a.cache):
            if any(re.match(a.show, m) for m in e['maps'] + [e['name']]):
                print(f"-- {e['name']}, page {e['page']}: "
                      f"{', '.join(e['maps'])}")
                for x, t in e['rtl']:
                    print(' ' * max(0, (x - 100) // 8) + t)
    if a.errata:
        for names, subs, why in ERRATA:
            print(f'-- {names}: {why or "as only one reading parses"}')
            for old, new in subs:
                print(f'     {old}\n  -> {new}')
    b = load(a.cache)
    print(f'{len(b.insn)} instructions, {len(b.bad)} pages unread, '
          f'{len(b.used)} pages corrected')
    for n, x in b.bad:
        print('  ', n, x)
    return 1 if b.bad else 0


if __name__ == '__main__':
    sys.exit(main())
