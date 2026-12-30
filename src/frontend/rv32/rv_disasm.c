/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rv_disasm.c - RV32 disassembler.
 *
 * Formatting is done with a small hand-rolled emitter rather than snprintf
 * so the firmware does not have to pull in the printf machinery; on a part
 * with 512 KiB of flash that would otherwise be the single largest thing
 * the debug path drags in.
 */

#include "rv32/rv_disasm.h"
#include "rv32/rv_decode.h"
#include "rv32/rv_config.h"
#include "rv32/rv_csr.h"

#include <string.h>

#if RV_ENABLE_DISASM

/* ------------------------------------------------------------------ */
/* Output buffer                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    char *buf;
    size_t cap; /* usable characters, excluding the NUL */
    size_t len;
} out_t;

static void emit_ch(out_t *o, char c)
{
    if (o->len < o->cap) {
        o->buf[o->len++] = c;
    }
}

static void emit_str(out_t *o, const char *s)
{
    while (*s != '\0') {
        emit_ch(o, *s++);
    }
}

static void emit_uint(out_t *o, uint32_t v)
{
    char tmp[10];
    unsigned n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u);
    while (n != 0u) {
        emit_ch(o, tmp[--n]);
    }
}

static void emit_int(out_t *o, int32_t v)
{
    if (v < 0) {
        emit_ch(o, '-');
        /* Negating INT32_MIN overflows; go through unsigned. */
        emit_uint(o, (uint32_t)0 - (uint32_t)v);
    } else {
        emit_uint(o, (uint32_t)v);
    }
}

static void emit_hex(out_t *o, uint32_t v)
{
    static const char hex[] = "0123456789abcdef";
    emit_str(o, "0x");
    bool started = false;
    for (int i = 28; i >= 0; i -= 4) {
        const unsigned d = (v >> i) & 0xFu;
        if (d != 0u || started || i == 0) {
            emit_ch(o, hex[d]);
            started = true;
        }
    }
}

/* ------------------------------------------------------------------ */

static const char *const reg_abi[32] = {
    "zero", "ra", "sp", "gp", "tp",  "t0",  "t1", "t2", "s0", "s1", "a0",
    "a1",   "a2", "a3", "a4", "a5",  "a6",  "a7", "s2", "s3", "s4", "s5",
    "s6",   "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6",
};

const char *rv_reg_name(unsigned r)
{
    return (r < 32u) ? reg_abi[r] : "?";
}

static void emit_reg(out_t *o, unsigned r)
{
    emit_str(o, rv_reg_name(r));
}

/* mnemonic, padded so the operands line up in a trace. */
static void emit_mn(out_t *o, const char *m)
{
    /*
     * Padded to a column of eight, **and always followed by at least one
     * space.** The padding alone was the separator, so a mnemonic of
     * eight characters or more ran straight into its first operand:
     * `amoadd.wa0, a2, (a1)`, for every AMO this file has ever printed,
     * and `amoswap.w`, `amominu.w` and `amomaxu.w` the same. A trace is
     * read by people and split on whitespace by scripts, and to both of
     * those that is a different instruction.
     */
    emit_str(o, m);
    emit_ch(o, ' ');
    for (size_t i = strlen(m) + 1u; i < 8u; i++) {
        emit_ch(o, ' ');
    }
}

/* "rd, rs1, rs2" */
static void emit_rrr(out_t *o, const char *m, uint32_t i)
{
    emit_mn(o, m);
    emit_reg(o, rv_rd(i));
    emit_str(o, ", ");
    emit_reg(o, rv_rs1(i));
    emit_str(o, ", ");
    emit_reg(o, rv_rs2(i));
}

/* "rd, rs1, imm" */
static void emit_rri(out_t *o, const char *m, uint32_t i, int32_t imm)
{
    emit_mn(o, m);
    emit_reg(o, rv_rd(i));
    emit_str(o, ", ");
    emit_reg(o, rv_rs1(i));
    emit_str(o, ", ");
    emit_int(o, imm);
}

/* "rd, imm(rs1)" */
static void emit_mem(out_t *o, const char *m, uint32_t rd, int32_t imm,
                     uint32_t rs1)
{
    emit_mn(o, m);
    emit_reg(o, rd);
    emit_str(o, ", ");
    emit_int(o, imm);
    emit_ch(o, '(');
    emit_reg(o, rs1);
    emit_ch(o, ')');
}

/* ------------------------------------------------------------------ */

static const char *const branch_mn[8] = {"beq", "bne", NULL,   NULL,
                                         "blt", "bge", "bltu", "bgeu"};
static const char *const load_mn[8] = {"lb",  "lh",  "lw", NULL,
                                       "lbu", "lhu", NULL, NULL};
static const char *const store_mn[8] = {"sb", "sh", "sw", NULL,
                                        NULL, NULL, NULL, NULL};
static const char *const opimm_mn[8] = {"addi", "slli", "slti", "sltiu",
                                        "xori", NULL,   "ori",  "andi"};
static const char *const op_mn[8] = {"add", "sll", "slt", "sltu",
                                     "xor", "srl", "or",  "and"};
static const char *const mul_mn[8] = {"mul", "mulh", "mulhsu", "mulhu",
                                      "div", "divu", "rem",    "remu"};
static const char *const amo_mn[32] = {
    "amoadd.w",  "amoswap.w", "lr.w", "sc.w", "amoxor.w",  NULL, NULL, NULL,
    "amoor.w",   NULL,        NULL,   NULL,   "amoand.w",  NULL, NULL, NULL,
    "amomin.w",  NULL,        NULL,   NULL,   "amomax.w",  NULL, NULL, NULL,
    "amominu.w", NULL,        NULL,   NULL,   "amomaxu.w", NULL, NULL, NULL,
};
static const char *const csr_mn[8] = {NULL, "csrrw",  "csrrs",  "csrrc",
                                      NULL, "csrrwi", "csrrsi", "csrrci"};

size_t rv_disasm(char *buf, size_t buflen, uint32_t pc, uint64_t insn64,
                 unsigned len)
{
    out_t o = {buf, (buflen == 0u) ? 0u : buflen - 1u, 0u};
    /* RV32 is 2 or 4 bytes and the caller has already expanded RVC, so
     * the length says nothing the encoding does not. */
    const uint32_t insn = (uint32_t)insn64;

    (void)len;
    if (buflen == 0u) {
        return 0u;
    }

    const uint32_t f3 = rv_funct3(insn);
    const uint32_t f7 = rv_funct7(insn);
    const uint32_t op = rv_opcode(insn);

    switch (op) {
    case OP_LUI:
        emit_mn(&o, "lui");
        emit_reg(&o, rv_rd(insn));
        emit_str(&o, ", ");
        emit_hex(&o, rv_imm_u(insn) >> 12);
        break;

    case OP_AUIPC:
        emit_mn(&o, "auipc");
        emit_reg(&o, rv_rd(insn));
        emit_str(&o, ", ");
        emit_hex(&o, rv_imm_u(insn) >> 12);
        break;

    case OP_JAL: {
        const uint32_t target = pc + (uint32_t)rv_imm_j(insn);
        /* jal x0, target is the canonical unconditional jump. */
        emit_mn(&o, rv_rd(insn) == 0u ? "j" : "jal");
        if (rv_rd(insn) != 0u && rv_rd(insn) != 1u) {
            emit_reg(&o, rv_rd(insn));
            emit_str(&o, ", ");
        }
        emit_hex(&o, target);
        break;
    }

    case OP_JALR:
        if (rv_rd(insn) == 0u && rv_rs1(insn) == 1u && rv_imm_i(insn) == 0) {
            emit_str(&o, "ret");
            break;
        }
        emit_mem(&o, rv_rd(insn) == 0u ? "jr" : "jalr", rv_rd(insn),
                 rv_imm_i(insn), rv_rs1(insn));
        break;

    case OP_BRANCH: {
        if (branch_mn[f3] == NULL) {
            emit_str(&o, "illegal");
            break;
        }
        emit_mn(&o, branch_mn[f3]);
        emit_reg(&o, rv_rs1(insn));
        emit_str(&o, ", ");
        emit_reg(&o, rv_rs2(insn));
        emit_str(&o, ", ");
        emit_hex(&o, pc + (uint32_t)rv_imm_b(insn));
        break;
    }

    case OP_LOAD:
        if (load_mn[f3] == NULL) {
            emit_str(&o, "illegal");
            break;
        }
        emit_mem(&o, load_mn[f3], rv_rd(insn), rv_imm_i(insn), rv_rs1(insn));
        break;

    case OP_STORE:
        if (store_mn[f3] == NULL) {
            emit_str(&o, "illegal");
            break;
        }
        emit_mem(&o, store_mn[f3], rv_rs2(insn), rv_imm_s(insn), rv_rs1(insn));
        break;

    case OP_IMM:
        /*
         * **funct7 selects between five instructions here, not two.**
         * This tested only for 0x20 and called everything else `srli`,
         * so Zbb's rori -- funct7 0x30 -- printed as a plain shift.
         * Asked how many rotations the crypto guest executes, a trace
         * answered "none" while 25,933 of them ran inside SHA-256's
         * compress function.
         *
         * Same defect the pair histogram had for the M extension, in a
         * second instrument: this file already records the disassembler
         * printing confident nonsense for G4MH and reporting zero FP in
         * a hard-float build. Enumerate the slot.
         */
        /*
         * **And it was still wrong for three of them, in the other
         * slot.** Under srli, funct7 0x34 is rev8 and 0x24 is bexti;
         * this printed them as `bexti` and `bclri` -- the names of the
         * same funct7 under *slli* -- so a trace of the crypto guest put
         * every byte swap in SHA-256 in the single-bit bucket. orc.b and
         * the five counts and extensions printed as placeholders. Where
         * rs2 is part of the opcode (the one-source forms) any other
         * value is reserved, and the interpreter traps on it.
         */
        if (f3 == 5u || f3 == 1u) {
            static const char *const unary[8] = {
                "clz", "ctz", "cpop", NULL, "sext.b", "sext.h", NULL, NULL};
            const uint32_t rs2 = rv_rs2(insn);
            const char *mn = NULL;
            const char *one = NULL;

            if (f3 == 5u) {
                mn = (f7 == 0x00u)   ? "srli"
                     : (f7 == 0x20u) ? "srai"
                     : (f7 == 0x30u) ? "rori"
                     : (f7 == 0x24u) ? "bexti"
                                     : NULL;
                one = (f7 == 0x14u && rs2 == 7u)    ? "orc.b"
                      : (f7 == 0x34u && rs2 == 24u) ? "rev8"
#if RV_EXT_ZK
                      : (f7 == 0x34u && rs2 == 7u)  ? "brev8"
                      : (f7 == 0x04u && rs2 == 15u) ? "unzip"
#endif
                                                    : NULL;
            } else {
                mn = (f7 == 0x00u)   ? "slli"
                     : (f7 == 0x14u) ? "bseti"
                     : (f7 == 0x24u) ? "bclri"
                     : (f7 == 0x34u) ? "binvi"
                                     : NULL;
                one = (f7 == 0x30u && rs2 < 8u) ? unary[rs2] : NULL;
#if RV_EXT_ZK
                {
                    static const char *const sha_sm3[10] = {
                        "sha256sum0", "sha256sum1", "sha256sig0",
                        "sha256sig1", NULL, NULL, NULL, NULL,
                        "sm3p0", "sm3p1"};

                    if (f7 == 0x04u && rs2 == 15u) {
                        one = "zip";
                    } else if (f7 == 0x08u && rs2 < 10u) {
                        one = sha_sm3[rs2];
                    }
                }
#endif
            }
            if (mn != NULL) {
                emit_rri(&o, mn, insn, (int32_t)rs2);
            } else if (one != NULL) {
                emit_mn(&o, one);
                emit_reg(&o, rv_rd(insn));
                emit_str(&o, ", ");
                emit_reg(&o, rv_rs1(insn));
            } else {
                emit_str(&o, "illegal");
            }
            break;
        }
        /* addi rd, zero, imm is the canonical load-immediate. */
        if (f3 == 6u && rv_rd(insn) == 0u &&
            ((insn >> 20) & 0x1Fu) <= 3u && ((insn >> 20) & 0x1Fu) != 2u) {
            /*
             * Zicbop: `ori x0, rs1, imm` with the low five bits of the
             * immediate naming the kind of prefetch -- 0, 1 and 3 -- and
             * the rest the offset, which is why it is always a multiple
             * of 32. Any other value there is an ORI into x0 that means
             * nothing yet, and prints as one.
             */
            static const char *const pf[4] = {"prefetch.i", "prefetch.r",
                                              NULL, "prefetch.w"};

            emit_mn(&o, pf[(insn >> 20) & 0x1Fu]);
            emit_int(&o, (int32_t)((uint32_t)rv_imm_i(insn) & ~0x1Fu));
            emit_ch(&o, '(');
            emit_reg(&o, rv_rs1(insn));
            emit_ch(&o, ')');
            break;
        }
        if (f3 == 0u && rv_rs1(insn) == 0u) {
            emit_mn(&o, "li");
            emit_reg(&o, rv_rd(insn));
            emit_str(&o, ", ");
            emit_int(&o, rv_imm_i(insn));
            break;
        }
        if (f3 == 0u && rv_imm_i(insn) == 0) {
            emit_mn(&o, "mv");
            emit_reg(&o, rv_rd(insn));
            emit_str(&o, ", ");
            emit_reg(&o, rv_rs1(insn));
            break;
        }
        emit_rri(&o, opimm_mn[f3], insn, rv_imm_i(insn));
        break;

    case OP_OP: {
        /*
         * **Enumerated, and what is not listed is `illegal`.** This
         * ended in an `else` that printed the base operation for any
         * funct7 it did not recognise, so `bclr` read as `sll`, `bext`
         * as `srl`, `zext.h` as `xor` -- and an encoding the interpreter
         * traps on read as a perfectly good shift. It also had `clmul`
         * at funct3 0, which is reserved; the instruction is at 1, and
         * printed as `?zbb`.
         *
         * OP-IMM above records the same defect one case up. The rule is
         * the interpreter's: the table here is its switch, read off it,
         * and the unit test checks the names against what the assembler
         * calls the same words.
         */
        static const char *const zbc_zbb[8] = {NULL,   "clmul", "clmulr",
                                               "clmulh", "min",  "minu",
                                               "max",    "maxu"};
        const char *m = NULL;

        if (f7 == 0x00u) {
            m = op_mn[f3];
        } else if (f7 == 0x01u) {
            m = mul_mn[f3];
        } else if (f7 == 0x20u) {
            /* sub, sra, and Zbb's andn/orn/xnor share this funct7. */
            m = (f3 == 0u)   ? "sub"
                : (f3 == 5u) ? "sra"
                : (f3 == 7u) ? "andn"
                : (f3 == 6u) ? "orn"
                : (f3 == 4u) ? "xnor"
                             : NULL;
        } else if (f7 == 0x30u) {
            m = (f3 == 1u) ? "rol" : (f3 == 5u) ? "ror" : NULL;
        } else if (f7 == 0x05u) {
            m = zbc_zbb[f3];
        } else if (f7 == 0x10u) {
            m = (f3 == 2u)   ? "sh1add"
                : (f3 == 4u) ? "sh2add"
                : (f3 == 6u) ? "sh3add"
                             : NULL;
        } else if (f7 == 0x14u) {
            m = (f3 == 1u) ? "bset" : NULL;
#if RV_EXT_ZK
            m = (f3 == 2u) ? "xperm4" : (f3 == 4u) ? "xperm8" : m;
        } else if (f7 == 0x04u && (f3 == 4u || f3 == 7u)) {
            m = (f3 == 4u) ? "pack" : "packh"; /* zext.h below, rs2 0 */
        } else if (f3 == 0u && f7 >= 0x28u && f7 <= 0x2Fu) {
            static const char *const sha512[8] = {
                "sha512sum0r", "sha512sum1r", "sha512sig0l", "sha512sig1l",
                NULL,          NULL,          "sha512sig0h", "sha512sig1h"};

            m = sha512[f7 - 0x28u];
        } else if (f3 == 0u && ((f7 & 0x1Fu) == 0x11u || (f7 & 0x1Fu) == 0x13u ||
                                (f7 & 0x1Fu) == 0x15u || (f7 & 0x1Fu) == 0x17u ||
                                (f7 & 0x1Fu) == 0x18u || (f7 & 0x1Fu) == 0x1Au)) {
            /* The byte-select forms: rd, rs1, rs2, bs. */
            static const char *const bsel[10] = {
                "aes32esi", NULL, "aes32esmi", NULL, "aes32dsi",
                NULL,       "aes32dsmi", "sm4ed", NULL, "sm4ks"};

            emit_rrr(&o, bsel[(f7 & 0x1Fu) - 0x11u], insn);
            emit_str(&o, ", ");
            emit_int(&o, (int32_t)(f7 >> 5));
            break;
#endif
        } else if (f7 == 0x24u) {
            m = (f3 == 1u) ? "bclr" : (f3 == 5u) ? "bext" : NULL;
        } else if (f7 == 0x34u) {
            m = (f3 == 1u) ? "binv" : NULL;
        } else if (f7 == 0x07u) {
            /* Zicond, and the whole of this funct7. */
            m = (f3 == 5u) ? "czero.eqz" : (f3 == 7u) ? "czero.nez" : NULL;
        }

        if (f7 == 0x04u && f3 == 4u && rv_rs2(insn) == 0u) {
            /* zext.h: one source, and rs2 is part of the opcode. */
            emit_mn(&o, "zext.h");
            emit_reg(&o, rv_rd(insn));
            emit_str(&o, ", ");
            emit_reg(&o, rv_rs1(insn));
        } else if (f7 == 0u && f3 == 0u && rv_rd(insn) == 0u &&
                   rv_rs1(insn) == 0u && rv_rs2(insn) >= 2u &&
                   rv_rs2(insn) <= 5u) {
            /*
             * Zihintntl: `add x0, x0, x2..x5`. Named, because a trace
             * that prints a non-temporal-locality hint as an add into
             * the zero register reads as a compiler having emitted
             * nonsense. The compressed forms arrive here already
             * expanded to these.
             */
            static const char *const ntl[4] = {"ntl.p1", "ntl.pall",
                                               "ntl.s1", "ntl.all"};

            emit_str(&o, ntl[rv_rs2(insn) - 2u]);
        } else if (m == NULL) {
            emit_str(&o, "illegal");
        } else {
            emit_rrr(&o, m, insn);
        }
        break;
    }

    case OP_MISC_MEM:
        /* Zihintpause: a FENCE with pred = W, succ = 0 and nothing else. */
        if (f3 == 2u && rv_rd(insn) == 0u && (insn >> 20) <= 4u &&
            (insn >> 20) != 3u) {
            static const char *const k_cbo[5] = {"cbo.inval", "cbo.clean",
                                                 "cbo.flush", "", "cbo.zero"};

            emit_mn(&o, k_cbo[insn >> 20]);
            emit_ch(&o, '(');
            emit_reg(&o, rv_rs1(insn));
            emit_ch(&o, ')');
            break;
        }
        emit_str(&o, (insn == 0x0100000Fu) ? "pause"
                     : (f3 == 0u)         ? "fence"
                     : (f3 == 1u)         ? "fence.i"
                                          : "illegal");
        break;

#if RV_EXT_F
    /*
     * Floating point, which this file did not decode at all.
     *
     * That was not merely a gap in a listing. A trace histogrammed by
     * mnemonic to ask "how much FP does this guest execute" answered
     * *zero*, because every FP instruction printed as `illegal` -- and
     * in the hard-float Whetstone that bucket was 60% of the window.
     * A category the instrument cannot represent reads exactly like a
     * category that is empty, and the conclusion drawn from it was
     * "there is no floating point here to accelerate".
     *
     * The register names are f0..f31 rather than the ABI's ft0/fa0
     * spellings for the same reason rv_reg_name gives the integer file
     * theirs: those are a calling convention, and the disassembler
     * should not assert one the core does not have. Here that matters
     * more than there, because the FP ABI is a build choice -- this
     * tree has guests at both ilp32 and ilp32f.
     */
    case OP_LOAD_FP:
    case OP_STORE_FP: {
        static const char *const w[8] = {NULL, "h",  "w",  "d",
                                         NULL, NULL, NULL, NULL};
        char mn[8];

        if (w[f3] == NULL) {
            emit_str(&o, "illegal");
            break;
        }
        mn[0] = 'f';
        mn[1] = (op == OP_LOAD_FP) ? 'l' : 's';
        mn[2] = w[f3][0];
        mn[3] = '\0';
        emit_mn(&o, mn);
        emit_ch(&o, 'f');
        emit_uint(&o, (op == OP_LOAD_FP) ? rv_rd(insn) : rv_rs2(insn));
        emit_str(&o, ", ");
        emit_int(&o, (op == OP_LOAD_FP) ? rv_imm_i(insn) : rv_imm_s(insn));
        emit_ch(&o, '(');
        emit_reg(&o, rv_rs1(insn));
        emit_ch(&o, ')');
        break;
    }

    case OP_MADD:
    case OP_MSUB:
    case OP_NMSUB:
    case OP_NMADD: {
        static const char *const fma[4] = {"fmadd", "fmsub", "fnmsub",
                                           "fnmadd"};
        const uint32_t fmt = rv_funct7(insn) & 3u;

        emit_str(&o, fma[(op >> 2) & 3u]);
        emit_ch(&o, '.');
        emit_ch(&o, (fmt == 1u) ? 'd' : 's');
        emit_ch(&o, ' ');
        emit_ch(&o, 'f');
        emit_uint(&o, rv_rd(insn));
        emit_str(&o, ", ");
        emit_ch(&o, 'f');
        emit_uint(&o, rv_rs1(insn));
        emit_str(&o, ", ");
        emit_ch(&o, 'f');
        emit_uint(&o, rv_rs2(insn));
        emit_str(&o, ", ");
        emit_ch(&o, 'f');
        emit_uint(&o, insn >> 27);
        break;
    }

    case OP_FP: {
        /*
         * funct5 names the operation and the two low bits of funct7 the
         * format. Getting the funct5 *values* right is the whole of
         * this case: fsgnj is 4 and fmin 5, not 0x10 and 0x11 -- those
         * are the funct7 values, and using them put both families where
         * nothing decodes and printed `illegal` for every sign
         * injection.
         *
         * Which register file each operand comes from is the other
         * half. The comparisons, fcvt.w.s and fclass write an *integer*
         * rd; fcvt.s.w and fmv.w.x read an integer rs1. Printing them
         * all as f registers reads plausibly and is wrong in exactly
         * the places a reader is trying to follow a value between the
         * two files.
         */
        const uint32_t f5v = f7 >> 2;
        const uint32_t fmt = f7 & 3u;
        const char sfx = (fmt == 1u) ? 'd' : (fmt == 2u) ? 'h' : 's';
        const char *m = NULL;
        bool rd_is_fp = true, rs1_is_fp = true, two_src = true, sfxd = true;

        switch (f5v) {
        case 0x00u:
            m = "fadd";
            break;
        case 0x01u:
            m = "fsub";
            break;
        case 0x02u:
            m = "fmul";
            break;
        case 0x03u:
            m = "fdiv";
            break;
        case 0x0Bu:
            m = "fsqrt";
            two_src = false;
            break;
        case 0x04u: {
            static const char *const sg[3] = {"fsgnj", "fsgnjn", "fsgnjx"};
            m = (f3 < 3u) ? sg[f3] : NULL;
            break;
        }
        case 0x05u:
            m = (f3 == 0u) ? "fmin" : "fmax";
            break;
        case 0x14u: {
            static const char *const cm[3] = {"fle", "flt", "feq"};
            m = (f3 < 3u) ? cm[f3] : NULL;
            rd_is_fp = false;
            break;
        }
        case 0x08u: {
            /*
             * Precision conversion: the *destination* format is in fmt
             * and rs2 names the source, so the name is a table of both.
             * It was "fcvt.d.s if fmt is D, else fcvt.s.d", whatever rs2
             * said -- which was right while there were two formats.
             */
            static const char *const cv[3][3] = {
                {NULL, "fcvt.s.d", "fcvt.s.h"},
                {"fcvt.d.s", NULL, "fcvt.d.h"},
                {"fcvt.h.s", "fcvt.h.d", NULL},
            };
            const uint32_t src = rv_rs2(insn);

            m = (fmt < 3u && src < 3u) ? cv[fmt][src] : NULL;
            two_src = false;
            sfxd = false;
            break;
        }
        /*
         * The integer conversions name *both* formats, and in opposite
         * orders: fcvt.w.s goes FP to integer and fcvt.s.w the other
         * way. Built whole rather than by appending a suffix, because
         * appending gave "fcvt.w.x" for what is fcvt.s.w -- the suffix
         * belongs in the middle for one of them.
         */
        case 0x18u:
            m = (rv_rs2(insn) == 0u)
                    ? ((fmt == 1u) ? "fcvt.w.d" : "fcvt.w.s")
                    : ((fmt == 1u) ? "fcvt.wu.d" : "fcvt.wu.s");
            rd_is_fp = false;
            two_src = false;
            sfxd = false;
            break;
        case 0x1Au:
            m = (rv_rs2(insn) == 0u)
                    ? ((fmt == 1u) ? "fcvt.d.w" : "fcvt.s.w")
                    : ((fmt == 1u) ? "fcvt.d.wu" : "fcvt.s.wu");
            rs1_is_fp = false;
            two_src = false;
            sfxd = false;
            break;
        case 0x1Cu:
            m = (f3 != 0u) ? "fclass" : (fmt == 2u) ? "fmv.x.h" : "fmv.x.w";
            rd_is_fp = false;
            two_src = false;
            sfxd = (f3 != 0u);
            break;
        case 0x1Eu:
            m = (fmt == 2u) ? "fmv.h.x" : "fmv.w.x";
            rs1_is_fp = false;
            two_src = false;
            sfxd = false;
            break;
        default:
            break;
        }

        if (m == NULL) {
            emit_str(&o, "illegal");
            break;
        }
        emit_str(&o, m);
        if (sfxd) {
            emit_ch(&o, '.');
            emit_ch(&o, sfx);
        }
        emit_ch(&o, ' ');
        if (rd_is_fp) {
            emit_ch(&o, 'f');
            emit_uint(&o, rv_rd(insn));
        } else {
            emit_reg(&o, rv_rd(insn));
        }
        emit_str(&o, ", ");
        if (rs1_is_fp) {
            emit_ch(&o, 'f');
            emit_uint(&o, rv_rs1(insn));
        } else {
            emit_reg(&o, rv_rs1(insn));
        }
        if (two_src) {
            emit_str(&o, ", ");
            emit_ch(&o, 'f');
            emit_uint(&o, rv_rs2(insn));
        }
        break;
    }
#endif /* RV_EXT_F */

    case OP_AMO: {
        const uint32_t f5 = rv_funct7(insn) >> 2;

        if (f5 == 0x05u && (f3 == 2u || f3 == 3u)) {
            /* Zacas. rd is the comparand as well as the destination. */
            emit_mn(&o, (f3 == 2u) ? "amocas.w" : "amocas.d");
            emit_reg(&o, rv_rd(insn));
            emit_str(&o, ", ");
            emit_reg(&o, rv_rs2(insn));
            emit_str(&o, ", (");
            emit_reg(&o, rv_rs1(insn));
            emit_ch(&o, ')');
            break;
        }
        if ((f5 == 0x06u || f5 == 0x07u) && f3 <= 2u) {
            /*
             * Zalasr. The ordering suffix is part of the mnemonic and
             * the mandatory half of it part of the opcode: a load with
             * aq clear or a store with rl clear is reserved, and is
             * printed as what it is rather than as the instruction it
             * resembles.
             */
            const bool st = (f5 == 0x07u);
            const bool aq = (insn & (1u << 26)) != 0u;
            const bool rl = (insn & (1u << 25)) != 0u;

            if ((st && (!rl || rv_rd(insn) != 0u)) ||
                (!st && (!aq || rv_rs2(insn) != 0u))) {
                emit_str(&o, "illegal");
                break;
            }
            emit_ch(&o, st ? 's' : 'l');
            emit_ch(&o, "bhw"[f3]);
            emit_str(&o, (aq && rl) ? ".aqrl" : aq ? ".aq" : ".rl");
            emit_ch(&o, ' ');
            emit_reg(&o, st ? rv_rs2(insn) : rv_rd(insn));
            emit_str(&o, ", (");
            emit_reg(&o, rv_rs1(insn));
            emit_ch(&o, ')');
            break;
        }

        const char *m = (f3 == 2u) ? amo_mn[f5] : NULL;
        if (m == NULL) {
            emit_str(&o, "illegal");
            break;
        }
        emit_mn(&o, m);
        emit_reg(&o, rv_rd(insn));
        emit_str(&o, ", ");
        if ((rv_funct7(insn) >> 2) != 0x02u) { /* lr.w has no source */
            emit_reg(&o, rv_rs2(insn));
            emit_str(&o, ", ");
        }
        emit_ch(&o, '(');
        emit_reg(&o, rv_rs1(insn));
        emit_ch(&o, ')');
        break;
    }

    case OP_SYSTEM: {
        if (f3 == 0u) {
            /*
             * **SFENCE.VMA carries two register operands, so it cannot
             * be matched on `insn >> 20` like the others.** Every form
             * above is a constant 12-bit field with rs1 and rs2 zero;
             * this one varies both, and testing the constant made every
             * `sfence.vma` print as `illegal`.
             *
             * That is not cosmetic. This disassembler is the instrument
             * a trace is read with, and an instruction that retires
             * while printing "illegal" reads as the *decoder* being
             * broken -- which is exactly the wrong place to look. It
             * cost a detour while bringing up a Linux guest, whose first
             * act after enabling paging is an sfence.vma. Same shape as
             * this file printing every OP-FP as illegal and turning a
             * hard-float profile into "there is no floating point here".
             */
            if (((insn >> 25) & 0x7Fu) == 0x09u && rv_rd(insn) == 0u) {
                emit_str(&o, "sfence.vma");
                if (rv_rs1(insn) != 0u || rv_rs2(insn) != 0u) {
                    emit_str(&o, " ");
                    emit_reg(&o, rv_rs1(insn));
                    emit_str(&o, ", ");
                    emit_reg(&o, rv_rs2(insn));
                }
                break;
            }
            /* Svinval's, which binutils prints with both operands always. */
            if (((insn >> 25) & 0x7Fu) == 0x0Bu && rv_rd(insn) == 0u) {
                emit_str(&o, "sinval.vma ");
                emit_reg(&o, rv_rs1(insn));
                emit_str(&o, ", ");
                emit_reg(&o, rv_rs2(insn));
                break;
            }
            switch (insn >> 20) {
            case 0x000u:
                emit_str(&o, "ecall");
                break;
            case 0x180u:
                emit_str(&o, "sfence.w.inval");
                break;
            case 0x181u:
                emit_str(&o, "sfence.inval.ir");
                break;
            case 0x001u:
                emit_str(&o, "ebreak");
                break;
            case 0x102u:
                /*
                 * SRET, which was simply absent -- and is the one a
                 * supervisor returns through on every trap, so a trace
                 * of any S-mode guest was full of "illegal".
                 */
                emit_str(&o, "sret");
                break;
            case 0x302u:
                emit_str(&o, "mret");
                break;
            case 0x105u:
                emit_str(&o, "wfi");
                break;
            case 0x00Du:
                emit_str(&o, "wrs.nto");
                break;
            case 0x01Du:
                emit_str(&o, "wrs.sto");
                break;
            default:
                emit_str(&o, "illegal");
                break;
            }
            break;
        }
        if (csr_mn[f3] == NULL) {
            emit_str(&o, "illegal");
            break;
        }

        const uint32_t csr = insn >> 20;
        emit_mn(&o, csr_mn[f3]);
        emit_reg(&o, rv_rd(insn));
        emit_str(&o, ", ");

        const char *cn = rv_csr_name(csr);
        if (cn != NULL) {
            emit_str(&o, cn);
        } else {
            emit_hex(&o, csr);
        }
        emit_str(&o, ", ");

        if (f3 & 4u) {
            emit_uint(&o, rv_rs1(insn)); /* immediate form */
        } else {
            emit_reg(&o, rv_rs1(insn));
        }
        break;
    }

    default:
        emit_str(&o, "illegal");
        break;
    }

    o.buf[o.len] = '\0';
    return o.len;
}

#else /* !RV_ENABLE_DISASM */

size_t rv_disasm(char *buf, size_t buflen, uint32_t pc, uint64_t insn,
                 unsigned len)
{
    (void)pc;
    (void)insn;
    (void)len;
    if (buflen != 0u) {
        buf[0] = '\0';
    }
    return 0u;
}

const char *rv_reg_name(unsigned r)
{
    (void)r;
    return "?";
}

#endif /* RV_ENABLE_DISASM */
