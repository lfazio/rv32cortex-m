#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""etrace_ref.py - the reference encoder, with the notify input and the
end of a session as E-Trace 2.1 7.5.1 has it.

    tests/trace/etrace_ref.py REFERENCE_SCRIPTS -c STATIC.scf -u USER.ucf

The specification's reference encoder (encoder_model.py, BSD-2, fetched by
scripts/fetch-etrace-ref.sh) computes everything a notification changes
-- er_n sends a format 1 or 2, set_status_fields sets its notify bit --
from one flag, flags["notify"], which it sets to False for every row: its
input has no trigger column. This runs it unchanged but for that: the rows
file's optional `trigger` column (RHTI 1.0, trigger[2:0]: on, off,
notify) is accepted, and the flag is bit 2 of the current row's -- except
after an uninferable discontinuity, which reports the row anyway, where
E-Trace 2.1 7.6.2 (case 4) has the notify bit equal to the address's top
("subsequent executions with notify == address[MSB] (because they would
have been reported anyway as a result of the JALR)").

Bits 0 and 1 are not read: tracing's start and end are where the rows
file begins and ends, as for a store to trTeControl.

And close(), which ends a session: it encodes the last row with itself as
the next, then always sends that row's address again in a format 2, and
a support packet with qual_status ended_rep. 7.5.1 has the encoder report
the final traced instruction's address once, then the support packet --
ended_ntr if that report "would have been issued anyway because of an
uninferable PC discontinuity". The second report of one address is a
second arrival there to the reference decoder, which follows the program
to find it: from a session's only instruction it ran on through a return
(tests/guest/etrace.c, trig_f). So here the address is sent only if the
last encode did not send it, and the support packet says ended_ntr when
that encode sent it for the discontinuity (prev_updiscon). Every session
whose last row the last encode did not report -- each one before the
triggers -- is encoded as before.
"""

import argparse
import configparser
import copy
import os
import sys


def main():
    scripts = os.path.abspath(sys.argv[1])
    sys.path.insert(0, scripts)
    import encoder_model as em  # noqa: E402

    ap = argparse.ArgumentParser()
    ap.add_argument("-c", "--static_cfg", required=True)
    ap.add_argument("-u", "--user_cfg", required=True)
    ap.add_argument("--debug", action="store_true")
    ap.add_argument("--annotate", action="store_true")
    args = ap.parse_args(sys.argv[2:])
    em.args = args
    em.init_debug(args.debug)

    inst_init = em.Instruction.__init__

    def instruction(self, in_idx, row, qualified=True):
        inst_init(self, in_idx, row, qualified)
        self.trigger = int(row[in_idx["trigger"]]) if "trigger" in in_idx else 0

    em.Instruction.__init__ = instruction

    elements = em.Pipeline.init_instruction_elements

    def init_instruction_elements(self):
        # the reference's own, on a header without the column it does not know
        header = self.in_header
        self.in_header = [f for f in header if f != "trigger"]
        elements(self)
        self.in_header = header
        for f in header:
            if f in self.in_idx:
                self.in_idx[f] = header.index(f)
        if "trigger" in header:
            self.in_idx["trigger"] = header.index("trigger")

    em.Pipeline.init_instruction_elements = init_instruction_elements

    init_flags = em.Encoder.init_flags

    def flags(self, iprev, icurr, inext):
        init_flags(self, iprev, icurr, inext)
        self.flags["notify"] = (bool(getattr(icurr, "trigger", 0) & 4)
                                and not self.flags["prev_updiscon"])
        self.flags["er_n"] = self.flags["er_n"] or self.flags["notify"]

    em.Encoder.init_flags = flags

    def close(self):
        nxt = em.Pipeline.NEXT
        self.pipeline.add_instruction(self.pipeline.inst[nxt])
        self.encode()
        reasons = self.reasons or []
        sent = self.has_sent_te_inst and reasons != ["rpt_br"]
        self.reasons = reasons
        if not sent:
            self.create_branch_packet(self.pipeline.inst[em.Pipeline.CURRENT],
                                      with_address=True)
        self.trace_enabled = False
        self.reasons = []
        # the support packet's qual_status is int(that row's .qualified)
        last = copy.copy(self.pipeline.inst[nxt])
        last.qualified = 3 if sent and reasons == ["prev_updiscon"] else 1
        self.create_sync_packet(em.sync_t.SUPPORT, last)

    em.Encoder.close = close

    scf = configparser.ConfigParser()
    scf.read(args.static_cfg)
    ucf = configparser.ConfigParser()
    ucf.read(args.user_cfg)
    encoder_input = "%s_input" % ucf["required"]["file-stem"]
    if not os.path.exists(encoder_input):
        print("Unable to find the input file %s" % encoder_input)
        return 1
    em.EncoderHarness(scf, ucf, encoder_input)
    return 0


if __name__ == "__main__":
    sys.exit(main())
