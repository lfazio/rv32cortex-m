/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rv_trace.c - E-Trace instruction trace for the RV32 hart: the Trace
 * Control Interface's encoder and RAM sink, and the reference algorithm
 * (docs/trace.md, stage 1).
 *
 * **What it follows.** Efficient Trace for RISC-V 2.1
 * (docs/riscv/riscv-trace-spec-v2.1.pdf) for the packets and the
 * algorithm, the Trace Control Interface 1.0 for the registers, the
 * encapsulation 1.0 for the framing. The algorithm's flowchart (chapter
 * 9, figure 1) is a picture; its decisions are those of the spec's own
 * reference encoder (referenceFlow/scripts/encoder_model.py, BSD-2,
 * fetched by scripts/fetch-etrace-ref.sh), which is also the oracle:
 * fed this hart's rows it must write the same packets, and its decoder
 * must turn these packets back into the instructions the hart ran.
 *
 * **The packet layouts are the reference flow's**: format 1 and 2 with
 * irdepth -- zero bits wide here, so the same as chapter 14's irets --
 * and chapter 7's support packet, which chapter 13 deprecates; the
 * reference decoder reads these and no other. With
 * RV32_ETRACE_STD_SUPPORT the support packet is chapter 13's Standard
 * Support Packet instead, and trTeImpl says protocol 2.1, which the
 * chapter ties to it both ways (std_support). Framed by one header byte,
 * the payload's length in bytes, flow 0 and no extension (no timestamp),
 * no source ID (one encoder, trTeSrcBits 0); the payload sign-compressed
 * and sent least significant byte first.
 *
 * **Parameters, fixed**: iaddress_width_p 32, iaddress_lsb_p 1 (the C
 * extension), privilege_width_p 2, ecause_width_p 5, notime_p and
 * nocontext_p 1, itype_width_p 3; no branch predictor, jump target cache
 * or implicit return. Resync by packet count, every 2^(SyncMax + 4).
 *
 * **Under the JIT** (stage 2) a block built while tracing reports its
 * control transfers -- a conditional branch's outcome, a jump's target
 * -- through rv_trace_jit, and the encoder walks the image from where
 * the hart was to the report, opening each instruction as the
 * interpreter's fetch would have: the same rows, so the same packets.
 * Between reports the hart went straight on, since every transfer
 * reports; a trap or an interpreted instruction ends a walk where it
 * happened, and a trap's entry and the interpreter's return
 * (rv_trace_resume) say where the next begins.
 *
 * **Data trace** (stage 3, RV_ETRACE_DATA_CODE) is chapter 15's: chapter
 * 8's packets, which it deprecates, "do not support data trace for harts
 * that support the Zcmp, Vector or Zacas extensions", and this one has
 * Zacas. It requires chapter 13's Standard Support Packet, and with it the
 * encapsulation puts a type bit in front of every packet's payload, the
 * instruction trace's too. Every access is reported as it is made, by the
 * slow path data_guard sends it through; translated code stands aside.
 */

#include "rv32/rv_trace.h"

#include "rv32/rv_decode.h"
#include "rv32/rv_hart.h"
#include "rv32/rv_jit.h"

#include <string.h>

#if EMU_ETRACE_LOG
#include <stdio.h>
#include <stdlib.h>
#endif

/* RHTI itype, itype_width_p 3 */
enum {
    IT_NONE = 0,
    IT_EXC = 1,
    IT_INT = 2,
    IT_XRET = 3,
    IT_NT = 4,
    IT_TK = 5,
    IT_UJ = 6,
};

/* E-Trace packet formats and format 3's subformats */
enum { F_BRANCH = 1, F_ADDR = 2, F_SYNC = 3 };
enum { S_START = 0, S_TRAP = 1, S_SUPPORT = 3 };

/* A support packet's qual_status (E-Trace 2.1, 7.5.1), and what the last
 * encode did about its row (rv_trace_t::reported): the same two codes. */
enum { Q_NO_CHANGE = 0, Q_ENDED_REP = 1, Q_ENDED_NTR = 3 };

#define ADDR_W 32u
#define ADDR_LSB 1u
#define PRIV_W 2u
#define ECAUSE_W 5u
#define OPT_BITS 5u /* implicit return, implicit exception, full address,
                       jump target cache, branch prediction: all off */
#define MAX_BRANCHES 31u

/* trTeControl */
#define TE_ACTIVE (1u << 0)
#define TE_ENABLE (1u << 1)
#define TE_INST_TRACING (1u << 2)
#define TE_EMPTY (1u << 3)
#define TE_INST_MODE (6u << 4) /* hardcoded, E-Trace table 2 */
#define TE_INST_TRIG_ENABLE (1u << 11)
#define TE_OVERFLOW (1u << 12)
#define TE_SYNC_MODE (1u << 16) /* count packets */
#define TE_SYNC_MAX_SHIFT 20u
#define TE_SYNC_MAX (15u << TE_SYNC_MAX_SHIFT)
#define TE_WRITABLE \
    (TE_ACTIVE | TE_ENABLE | TE_INST_TRACING | TE_INST_TRIG_ENABLE | TE_SYNC_MAX)
/* trTeImpl: version 1.0, a trace encoder, E-Trace protocol 0.0 */
#define TE_IMPL 0x00000101u
#define TE_PROTOCOL_MINOR_SHIFT 20u

#if RV_ETRACE_DATA_CODE
/* trTeDataControl. No stall and no drop: the sink takes a packet at once,
 * or not at all, which is the overflow. */
#define TD_IMPLEMENTED (1u << 0)
#define TD_TRACING (1u << 1)
#define TD_TRIG_ENABLE (1u << 2)
#define TD_OVERFLOW (1u << 3)
#define TD_NO_VALUE (1u << 16)
#define TD_NO_ADDR (1u << 17)
#define TD_COMPRESS (3u << 18)
#define TD_COMPRESS_DIFF (2u << 18)
#define TD_OPTIONS (TD_NO_VALUE | TD_NO_ADDR | TD_COMPRESS)

#define PEND_INST 1u /* rv_trace_t::pend */
#define PEND_DATA 2u

/* data_width_p: what one access moves at most, fld's or amocas.d's. */
#define DATA_W ((RV_EXT_D || RV_EXT_ZACAS || RV_EXT_ZVE64X) ? 64u : 32u)

/* The build's choice, or in a host build EMU_ETRACE_DATA's, 0 or 1. */
static bool data_support(void)
{
#if EMU_ETRACE_LOG
    static int set = -1;

    if (set < 0) {
        const char *const e = getenv("EMU_ETRACE_DATA");

        set = (e != NULL) ? (e[0] == '1') : RV_ETRACE_DATA;
    }
    return set != 0;
#else
    return RV_ETRACE_DATA != 0;
#endif
}
#endif

#ifndef RV_ETRACE_STD_SUPPORT
#define RV_ETRACE_STD_SUPPORT 0
#endif

/*
 * Chapter 13's Standard Support Packet, or chapter 7's support packet.
 * Chapter 13: "if this extension is implemented, the protocol version
 * must be 2.1 or higher; if the protocol version is 2.1 or higher, this
 * extension must be implemented". How 2.1 reads in trTeImpl neither
 * document says -- chapter 2 still has trTeProtocolMajor 0 and Minor 0
 * for "this version (2.0.x)" -- so 2.1 is read as Minor 1, the 2.0.x
 * numbering carried on. A host build takes EMU_ETRACE_STD_SUPPORT=0 or 1
 * from the environment over the build's choice, so one runner tests both.
 * Data trace is chapter 15's, "if this extension is implemented, the
 * Standard Support Packet [...] must also be implemented".
 */
static bool std_support(void)
{
#if RV_ETRACE_DATA_CODE
    if (data_support()) {
        return true;
    }
#endif
#if EMU_ETRACE_LOG
    static int set = -1;

    if (set < 0) {
        const char *const e = getenv("EMU_ETRACE_STD_SUPPORT");

        set = (e != NULL) ? (e[0] == '1') : RV_ETRACE_STD_SUPPORT;
    }
    return set != 0;
#else
    return RV_ETRACE_STD_SUPPORT != 0;
#endif
}

/* trRamControl */
#define RAM_ACTIVE (1u << 0)
#define RAM_ENABLE (1u << 1)
#define RAM_EMPTY (1u << 3)
#define RAM_MODE_SMEM (1u << 4)
#define RAM_STOP_ON_WRAP (1u << 8)
#define RAM_WRITABLE (RAM_ACTIVE | RAM_ENABLE | RAM_STOP_ON_WRAP)
/* trRamImpl: version 1.0, a RAM sink, SMEM only */
#define RAM_IMPL (0x00000901u | (1u << 13))

/* ------------------------------------------------------------------ */
/* The RAM sink                                                        */
/* ------------------------------------------------------------------ */

static bool ram_on(const rv_trace_t *t)
{
    return (t->ram_control & (RAM_ACTIVE | RAM_ENABLE)) == (RAM_ACTIVE | RAM_ENABLE);
}

/* The bytes so far as one word at trRamWP, the pointer moved and wrapped. */
static void ram_word(rv_trace_t *t)
{
    const uint32_t at = t->ram_wp & ~3u;

    (void)emu_bus_write(t->bus, at, 4u, t->word);
    t->word = 0u;
    t->nbytes = 0u;
    if (at == t->ram_limit) {
        t->ram_wp = t->ram_start | 1u; /* trRamWrap */
        if ((t->ram_control & RAM_STOP_ON_WRAP) != 0u) {
            t->ram_control &= ~RAM_ENABLE;
            t->te_control |= TE_OVERFLOW;
        }
    } else {
        t->ram_wp = (at + 4u) | (t->ram_wp & 1u);
    }
}

static void ram_byte(rv_trace_t *t, uint8_t b)
{
    if (!ram_on(t)) {
        t->te_control |= TE_OVERFLOW; /* lost */
        return;
    }
    t->word |= (uint32_t)b << (8u * t->nbytes);
    if (++t->nbytes == 4u) {
        ram_word(t);
    }
}

/* What is queued goes out, padded with null packets (a zero header). */
static void ram_flush(rv_trace_t *t)
{
    if (t->nbytes != 0u && ram_on(t)) {
        ram_word(t);
    }
    t->word = 0u;
    t->nbytes = 0u;
}

/* ------------------------------------------------------------------ */
/* Packets                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    uint64_t w[2];
    uint32_t n;
} bits_t;

/*
 * Append the low `n` bits of v (n at most 32): fields go least
 * significant first. The longest packet, a trap's sync, is 77 bits.
 */
static void put(bits_t *b, uint64_t v, uint32_t n)
{
    const uint32_t at = b->n & 63u;
    const uint32_t w = b->n >> 6;

    v &= (1ull << n) - 1u;
    b->w[w] |= v << at;
    if (at + n > 64u) {
        b->w[w + 1u] |= v >> (64u - at);
    }
    b->n += n;
}

/*
 * Sign-based compression (chapter 7): the run of bits equal to the most
 * significant is cut to one, and the payload sign-extended to whole
 * bytes. Then the header byte and the payload, least significant first.
 *
 * With the payload sign-extended from its last bit, what is kept is
 * every bit up to the highest that differs from the sign, and one sign
 * bit above it; the bytes sent are the extended value's.
 */
static void emit(rv_trace_t *t, const bits_t *b)
{
#if RV_ETRACE_DATA_CODE
    bits_t typed;

    if (data_support()) {
        /* The encapsulation's type, 0 for instruction trace (its 3.3). */
        typed.w[1] = (b->w[1] << 1) | (b->w[0] >> 63);
        typed.w[0] = b->w[0] << 1;
        typed.n = b->n + 1u;
        b = &typed;
    }
#endif
    const uint32_t n = b->n;
    uint64_t lo = b->w[0];
    uint64_t hi = b->w[1];
    const uint64_t msb = (n <= 64u) ? (lo >> (n - 1u)) & 1u : (hi >> (n - 65u)) & 1u;
    const uint64_t s = 0u - msb;

    if (n < 64u) {
        lo |= s << n;
        hi = s;
    } else if (n == 64u) {
        hi = s;
    } else {
        hi |= s << (n - 64u);
    }
    const uint64_t dlo = lo ^ s;
    const uint64_t dhi = hi ^ s;
    const uint32_t keep = (dhi != 0u)   ? 64u + 65u - (uint32_t)__builtin_clzll(dhi)
                          : (dlo != 0u) ? 65u - (uint32_t)__builtin_clzll(dlo)
                                        : 1u;
    const uint32_t bytes = (keep + 7u) / 8u;

    ram_byte(t, (uint8_t)bytes); /* flow 0, extend 0 */
    for (uint32_t i = 0u; i < bytes; i++) {
        ram_byte(t, (uint8_t)((i < 8u) ? lo >> (8u * i) : hi >> (8u * (i - 8u))));
    }
    t->packets++;
}

/* A packet went out: the branch map is empty, the resync count moves. */
static void sent(rv_trace_t *t)
{
    t->branches = 0u;
    t->branch_map = 0u;
    t->resync_count++;
}

static uint32_t full(uint32_t a)
{
    return a >> ADDR_LSB;
}

static uint32_t diff(const rv_trace_t *t, uint32_t a)
{
    return (a - t->last_addr) >> ADDR_LSB; /* its top bit the difference's sign */
}

static uint32_t diff_msb(const rv_trace_t *t, uint32_t a)
{
    return (a - t->last_addr) >> (ADDR_W - 1u);
}

/*
 * A synchronisation packet went out, after which "the first data trace
 * packet for a given access size must include the full (unencoded) data
 * access address", and value (8.1.3).
 */
static void data_sync(rv_trace_t *t)
{
#if RV_ETRACE_DATA_CODE
    t->dvalid_addr = 0u;
    t->dvalid_value = 0u;
#else
    (void)t;
#endif
}

static void support_packet(rv_trace_t *t, bool ienable, uint32_t qual)
{
    bits_t b = {{0u, 0u}, 0u};
    uint32_t denable = 0u, dloss = 0u, mmacas = 0u;
    uint32_t noaddr = 0u, nodata = 0u, full_data = 0u;

#if RV_ETRACE_DATA_CODE
    if (data_support()) {
        denable = t->dtracing ? 1u : 0u;
        dloss = t->dlost ? 1u : 0u;
        mmacas = 1u;
        noaddr = ((t->te_data & TD_NO_ADDR) != 0u) ? 1u : 0u;
        nodata = ((t->te_data & TD_NO_VALUE) != 0u) ? 1u : 0u;
        /* A full address has no code with a compressed value (tables 42
         * and 47), so one is the other. */
        full_data = ((t->te_data & TD_COMPRESS) == 0u) ? 1u : 0u;
        t->dopts = t->te_data & TD_OPTIONS;
        t->dlost = t->dlost && !ram_on(t);
    }
#endif

    put(&b, F_SYNC, 2u);
    put(&b, S_SUPPORT, 2u);
    put(&b, ienable ? 1u : 0u, 1u);
    if (!std_support()) {
        put(&b, 0u, 1u);   /* encoder_mode: branch trace */
        put(&b, qual, 2u); /* qual_status */
        put(&b, 0u, OPT_BITS);
        put(&b, 0u, 1u); /* denable */
        put(&b, 0u, 1u); /* dloss */
        put(&b, 0u, 4u); /* doptions */
    } else {
        /* Chapter 13's table, field by field: no optional mode, no
         * timestamp, no return stack, predictor or cache; data trace
         * where the build has it. */
        put(&b, 0u, 2u);   /* encoder_mode: branch trace */
        put(&b, qual, 2u); /* qual_status */
        put(&b, 0u, 1u);   /* sijump */
        put(&b, 0u, 1u);   /* implicit_return */
        put(&b, 0u, 1u);   /* branch_predictor */
        put(&b, 0u, 1u);   /* jump_target_cache */
        put(&b, 0u, 1u);   /* implicit_except */
        put(&b, 0u, 1u);   /* full_iaddress */
        put(&b, 0u, 1u);   /* resync_disabled: trTeInstSyncMode is 1 */
        put(&b, 0u, 1u);   /* iret_ext: irdepth, zero bits wide */
        put(&b, 0u, 3u);   /* time_width */
        put(&b, 0u, 2u);   /* f0s_width */
        put(&b, 0u, 3u);   /* return_stack_size */
        put(&b, 0u, 4u);   /* call_counter_size */
        put(&b, 0u, 3u);   /* bpred_size */
        put(&b, 0u, 3u);   /* cache_size */
        put(&b, denable, 1u);
        put(&b, dloss, 1u);
        put(&b, mmacas, 1u); /* mmacas_ext: chapter 15's packets */
        put(&b, noaddr, 1u);
        put(&b, nodata, 1u);
        put(&b, full_data, 1u); /* full_daddress */
        put(&b, full_data, 1u);
    }
    emit(t, &b);
    data_sync(t);
}

/* One that begins or ends instruction trace: the branch map is empty. */
static void support(rv_trace_t *t, bool ienable, uint32_t qual)
{
    support_packet(t, ienable, qual);
    sent(t);
}

/* Format 3 subformat 0 or 1: a full address, and for a trap its cause. */
static void sync_packet(rv_trace_t *t, uint32_t sub, const rv_trace_row_t *cur,
                        uint32_t thaddr, const rv_trace_row_t *exc, bool prev_updiscon,
                        bool next_exception)
{
    bits_t b = {{0u, 0u}, 0u};

    put(&b, F_SYNC, 2u);
    put(&b, sub, 2u);
    put(&b, (cur->itype == IT_TK) ? 0u : 1u, 1u); /* branch */
    put(&b, cur->priv, PRIV_W);
    t->trap_reported = false;
    if (sub == S_START) {
        put(&b, full(cur->iaddr), ADDR_W - ADDR_LSB);
    } else {
        t->trap_reported = thaddr == 0u && (prev_updiscon || next_exception);
        put(&b, exc->cause, ECAUSE_W);
        put(&b, (exc->itype == IT_INT) ? 1u : 0u, 1u);
        put(&b, thaddr, 1u);
        put(&b, full(cur->iaddr), ADDR_W - ADDR_LSB);
        if (exc->itype != IT_INT) {
            put(&b, exc->tval, ADDR_W);
        }
    }
    t->last_addr = cur->iaddr;
    emit(t, &b);
    sent(t);
    data_sync(t);
    t->resync_count = 0u;
}

#if RV_ETRACE_DATA_CODE
/* ------------------------------------------------------------------ */
/* Data trace packets (E-Trace chapter 15)                             */
/* ------------------------------------------------------------------ */

/* The longest: type 1, format 2, subformat 4, size 2, diff 2, both
 * lengths 3, both values 64 and the address 32 -- 177 bits. */
typedef struct {
    uint32_t w[6];
    uint32_t n;
} dbits_t;

/* Append the low n bits of v, n at most 32 and maybe 0. */
static void dput(dbits_t *b, uint32_t v, uint32_t n)
{
    const uint32_t at = b->n & 31u;
    const uint32_t w = b->n >> 5;

    if (n == 0u) {
        return;
    }
    v &= 0xFFFFFFFFu >> (32u - n);
    b->w[w] |= v << at;
    if (at + n > 32u) {
        b->w[w + 1u] |= v >> (32u - at);
    }
    b->n += n;
}

static void dput64(dbits_t *b, uint64_t v, uint32_t n)
{
    dput(b, (uint32_t)v, (n < 32u) ? n : 32u);
    dput(b, (uint32_t)(v >> 32), (n > 32u) ? n - 32u : 0u);
}

static uint32_t dbyte(const dbits_t *b, uint32_t i)
{
    return (b->w[i >> 2] >> (8u * (i & 3u))) & 0xFFu;
}

/* Sign-based compression, as emit's: the bytes left of the payload once it
 * is extended to the end of the words and cut where only the sign is left. */
static uint32_t dseal(dbits_t *b)
{
    const uint32_t top = b->n - 1u;
    const uint32_t s = 0u - ((b->w[top >> 5] >> (top & 31u)) & 1u);
    uint32_t bytes = (b->n + 7u) / 8u;

    if ((b->n & 31u) != 0u) {
        b->w[b->n >> 5] |= s << (b->n & 31u);
    }
    while (bytes > 1u && dbyte(b, bytes - 1u) == (s & 0xFFu) &&
           ((dbyte(b, bytes - 2u) >> 7) & 1u) == (s & 1u)) {
        bytes--;
    }
    return bytes;
}

static uint64_t sext64(uint64_t v, uint32_t bits)
{
    const uint32_t sh = 64u - bits;

    return (uint64_t)((int64_t)(v << sh) >> sh);
}

/* What `diff` says of an address and of the values beside it. */
enum {
    DIFF_FULL = 0u,     /* both as they are */
    DIFF_XOR = 1u,      /* the address's difference, the value XORed */
    DIFF_ADDR = 2u,     /* the address's difference, the value as it is */
    DIFF_BOTH = 3u,     /* both differences */
};

/*
 * A value of the access's size as `diff` has it, against the last sent of
 * that size, and now the last. An atomic's operand and data are taken in
 * the order the packet lists them, so the second is against the first: the
 * specification says "the previous data access of the same size", and this
 * is how its reference encoder reads that for two values in one.
 */
static uint64_t dvalue(uint64_t v, uint32_t code, uint32_t bits, uint64_t *last)
{
    const uint64_t e = (code == DIFF_XOR) ? v ^ *last : (code == DIFF_BOTH) ? v - *last : v;

    *last = v;
    return sext64(e, bits);
}

/* `len` and the value: its bytes from the lowest up to the last that the
 * sign does not say. The count less one takes log2(bytes) bits. */
static void dput_len(dbits_t *b, uint64_t e, uint32_t size)
{
    uint32_t n = 1u;

    while (sext64(e, 8u * n) != e) {
        n++; /* e is extended from the size's, so no further than that */
    }
    dput(b, n - 1u, size);
    dput64(b, e, 8u * n);
}

/* The size a CSR's value counts as: a word. */
#define CSR_SIZE 2u

/* The packet for `a` with that diff; the state it leaves in `t`'s copies. */
static void data_build(dbits_t *b, const rv_trace_t *t, const rv_trace_access_t *a,
                       uint32_t code, uint32_t x, uint64_t *last)
{
    const uint32_t size = a->size;
    const uint32_t bits = 8u << size;
    const bool noaddr = (t->te_data & TD_NO_ADDR) != 0u;
    const bool novalue = (t->te_data & TD_NO_VALUE) != 0u;
    const uint32_t addr = (code == DIFF_FULL) ? x : x - t->dlast_addr[size];

    memset(b, 0, sizeof(*b));
    dput(b, 1u, 1u); /* the encapsulation's type: data trace */

    if (a->dtype <= RV_DT_MMA_STORE) {
        /* Tables 42 to 44. */
        dput(b, a->dtype >> 1, 2u);
        dput(b, ((a->dtype & 1u) << 1) | ((a->addr & ((1u << size) - 1u)) != 0u ? 1u : 0u), 2u);
        dput(b, size, 2u);
        if (novalue) {
            dput(b, (code != DIFF_FULL) ? 1u : 0u, 1u);
        } else {
            const uint64_t e = dvalue(a->data, code, bits, last);

            dput(b, code, 2u);
            if (noaddr) {
                dput64(b, e, DATA_W);
                return;
            }
            dput_len(b, e, size);
        }
        dput(b, addr, 32u);
        return;
    }

    dput(b, 2u, 2u);
    dput(b, a->dtype, 4u); /* dtype's codes are the subformat's */

    if (a->dtype <= RV_DT_CSR_RC) {
        /*
         * Tables 53 to 55. The address is there whatever trTeDataNoAddr
         * says, no table being without it, and always whole.
         */
        if (novalue) {
            dput(b, 0u, 1u);
        } else {
            dput(b, code, 2u);
            dput_len(b, dvalue(a->data, code, bits, last), CSR_SIZE);
        }
        dput(b, a->addr >> 6, 6u);
        if (!novalue && ((a->addr >> 10) & 3u) != 3u) {
            dput_len(b, dvalue(a->operand, code, bits, last), CSR_SIZE);
        }
        dput(b, a->addr, 6u);
        return;
    }

    /*
     * Tables 47 to 50. A store-conditional that failed is in the table
     * without values alone, and carries none: that layout whatever the
     * options, and with trTeDataNoAddr nothing after the size.
     */
    dput(b, size, 2u);
    if (novalue || a->dtype == RV_DT_SC_FAIL) {
        if (!noaddr) {
            dput(b, (code != DIFF_FULL) ? 1u : 0u, 1u);
            dput(b, addr, 32u);
        }
        return;
    }
    dput(b, code, 2u);
    dput_len(b, dvalue(a->operand, code, bits, last), size);
    if (a->dtype != RV_DT_CAS_FAIL) {
        const uint64_t e = dvalue(a->data, code, bits, last);

        if (noaddr) {
            dput64(b, e, DATA_W);
        } else {
            dput_len(b, e, size);
        }
    }
    if (!noaddr) {
        dput(b, addr, 32u);
    }
}

static void data_bytes(rv_trace_t *t, const dbits_t *b, uint32_t bytes)
{
    const uint32_t inst = t->te_control & TE_OVERFLOW;

    ram_byte(t, (uint8_t)bytes); /* flow 0, extend 0 */
    for (uint32_t i = 0u; i < bytes; i++) {
        ram_byte(t, (uint8_t)dbyte(b, i));
    }
    if (!ram_on(t)) {
        /* Lost, or the last the sink takes: the data trace's overflow. */
        t->te_control = (t->te_control & ~TE_OVERFLOW) | inst;
        t->te_data |= TD_OVERFLOW;
        t->dlost = true;
    }
}

/*
 * One access. Its values and its address go whole, or against the last of
 * the same size, "depending on whichever results in the most efficient
 * representation" (8.1.3): each that is allowed is made, and the shortest
 * sent, the least compressed of two as short.
 */
static void data_packet(rv_trace_t *t, const rv_trace_access_t *a)
{
    static const uint8_t k_codes[4] = {DIFF_FULL, DIFF_ADDR, DIFF_XOR, DIFF_BOTH};
    const uint32_t size = a->size;
    const uint32_t bit = 1u << size;
    const bool csr = a->dtype >= RV_DT_CSR_RW && a->dtype <= RV_DT_CSR_RC;
    const bool noaddr = (t->te_data & TD_NO_ADDR) != 0u;
    const bool novalue =
        (t->te_data & TD_NO_VALUE) != 0u || a->dtype == RV_DT_SC_FAIL;
    const bool aligned = (a->addr & (bit - 1u)) == 0u;
    const uint32_t x = aligned ? a->addr >> size : a->addr;
    dbits_t best = {{0u}, 0u};
    uint32_t bytes = 0u;
    uint64_t last = 0u;

    for (uint32_t i = 0u; i < 4u; i++) {
        const uint32_t code = k_codes[i];
        dbits_t b;

        if (code != DIFF_FULL) {
            const bool value = code != DIFF_ADDR;

            if ((t->te_data & TD_COMPRESS) == 0u ||
                (value && (novalue || (t->dvalid_value & bit) == 0u)) ||
                (!csr && !noaddr && (t->dvalid_addr & bit) == 0u) ||
                (!value && (csr || noaddr))) {
                continue; /* nothing to compress, or against */
            }
        }
        uint64_t l = t->dlast_value[size];

        data_build(&b, t, a, code, x, &l);
        const uint32_t n = dseal(&b);

        if (bytes == 0u || n < bytes) {
            best = b;
            bytes = n;
        }
        last = l; /* the same whichever is sent */
    }
    if (!csr && !noaddr) {
        t->dlast_addr[size] = x;
        t->dvalid_addr |= (uint8_t)bit;
    }
    if (!novalue) {
        t->dlast_value[size] = last;
        t->dvalid_value |= (uint8_t)bit;
    }
    data_bytes(t, &best, bytes);
}
#endif /* RV_ETRACE_DATA_CODE */

static uint32_t map_bits(uint32_t branches)
{
    return (branches == 0u) ? 31u : (branches == 1u) ? 1u : (branches <= 3u) ? 3u
         : (branches <= 7u) ? 7u : (branches <= 15u) ? 15u : 31u;
}

/* Format 1 or 2: the branch map, and the address as a difference. */
static void branch_packet(rv_trace_t *t, const rv_trace_row_t *cur, bool with_address,
                          bool updiscon, bool notification)
{
    bits_t b = {{0u, 0u}, 0u};
    uint32_t branches = t->branches;

    if (!with_address) {
        put(&b, F_BRANCH, 2u);
        put(&b, (branches == MAX_BRANCHES) ? 0u : branches, 5u);
        put(&b, t->branch_map, map_bits((branches == MAX_BRANCHES) ? 0u : branches));
    } else {
        const uint32_t msb = diff_msb(t, cur->iaddr);
        const uint32_t notify = (notification ? 1u : 0u) ^ msb;
        const uint32_t upd = (updiscon ? 1u : 0u) ^ notify;
        const uint32_t irreport = upd;          /* no implicit return */

        if (branches != 0u) {
            put(&b, F_BRANCH, 2u);
            put(&b, branches, 5u);
            put(&b, t->branch_map, map_bits(branches));
        } else {
            put(&b, F_ADDR, 2u);
        }
        put(&b, diff(t, cur->iaddr), ADDR_W - ADDR_LSB);
        put(&b, notify, 1u);
        put(&b, upd, 1u);
        put(&b, irreport, 1u);
        t->last_addr = cur->iaddr;
    }
    emit(t, &b);
    sent(t);
}

/* ------------------------------------------------------------------ */
/* The reference algorithm, one current instruction at a time          */
/* ------------------------------------------------------------------ */

static bool is_exc(const rv_trace_row_t *r)
{
    return r->itype == IT_EXC || r->itype == IT_INT;
}

static bool is_updiscon(const rv_trace_row_t *r)
{
    return r->itype == IT_UJ; /* with itype_width_p 3, the one there is */
}

/*
 * A row's class, a byte: its privilege, and what its itype is to the
 * tests below -- an exception or interrupt, an uninferable jump, a
 * branch taken or not -- and whether it is qualified. The classes of the
 * previous, current and next rows are kept together in `win`, a byte
 * each, the next lowest, shifted in as each row is pushed.
 */
#define CLS_PRIV 0x03u
#define CLS_EXC 0x04u
#define CLS_UJ 0x08u
#define CLS_Q 0x10u
#define CLS_NT 0x20u
#define CLS_TK 0x40u
/*
 * A notification asked for (trigger[2]): put in the window by
 * rv_trace_trigger, which retires the row it marks to do it, never by
 * push -- the one row in a session that has it, against a load and an
 * OR in every row's push: 1.1% of a traced run's host instructions
 * interpreted, 1.8% under the JIT.
 */
#define CLS_NTF 0x80u
#define CLS_BR (CLS_NT | CLS_TK)

static const uint8_t k_cls[8] = {
    [IT_EXC] = CLS_EXC, [IT_INT] = CLS_EXC, [IT_NT] = CLS_NT,
    [IT_TK] = CLS_TK,   [IT_UJ] = CLS_UJ,
};

/*
 * What `win` must hold for a row to send nothing, but the privilege: the
 * previous row qualified, no exception, no uninferable jump; the current
 * and the next qualified, no exception; no notification for the current
 * or the previous. Branches anywhere, jumps in the current and next and
 * the next's notification are masked out.
 */
#define WIN_QUIET_MASK                                                     \
    (0xFFFFFFu & ~((CLS_BR << 16) | ((CLS_UJ | CLS_BR) << 8) |             \
                   (CLS_UJ | CLS_BR | CLS_NTF)))

static void encode_slow(rv_trace_t *t);

/*
 * The row just pushed is the next; the one before it is encoded.
 *
 * Nearly every row sends nothing: the window holds one privilege and none
 * of the classes encode_slow acts on, resync is not due, the branch map
 * is not full. Each is one of encode_slow's tests negated -- the count
 * cannot stand at MAX_BRANCHES here, since reaching it sends, but is
 * asked anyway -- and such a row changes nothing but the branch map.
 * `trap_reported` is read only after an exception's row, which is never
 * quiet. `updiscon` is read only by stop, after its last encode, and is
 * false whenever a row is quiet: the row after one that set it is an
 * exception, at another privilege, or follows the packet that made
 * resync overdue, and so is never quiet itself. `notify` the same: the
 * row after one that set it has a previous with CLS_NTF, never quiet.
 */
static inline void encode(rv_trace_t *t)
{
    const uint32_t w = t->win;
    const uint32_t cur = (w >> 8) & 0xFFu;

    if ((cur & CLS_BR) != 0u) {
        if ((cur & CLS_NT) != 0u) {
            t->branch_map |= 1u << t->branches;
        }
        t->branches++;
    }
    if (EMU_LIKELY((w & WIN_QUIET_MASK) == (CLS_Q | (cur & CLS_PRIV)) * 0x010101u &&
                   t->resync_count < t->resync_max && t->branches != MAX_BRANCHES)) {
        return;
    }
    encode_slow(t);
}

/* The reference encoder's decisions, for a row that may send. */
static EMU_NOINLINE void encode_slow(rv_trace_t *t)
{
    const uint32_t k = t->rows - 1u;
    const rv_trace_row_t *const prev = &t->pipe[(k - 2u) & 3u];
    const rv_trace_row_t *const cur = &t->pipe[(k - 1u) & 3u];
    const rv_trace_row_t *const next = &t->pipe[k & 3u];

    if (!cur->qualified) {
        return;
    }

    const bool prev_updiscon = is_updiscon(prev);
    const bool cur_updiscon = is_updiscon(cur);
    const bool updiscon = prev_updiscon && (is_exc(next) || next->priv != cur->priv ||
                                            t->resync_count == t->resync_max);
    const bool prev_exception = is_exc(prev);
    const bool cur_exc_only = cur->iretire == 0u && is_exc(cur);
    const bool cur_exception = is_exc(cur);
    const bool next_exc_only = next->iretire == 0u && is_exc(next);
    const bool next_exception = is_exc(next);
    const bool prev_reported = prev_exception && t->trap_reported;
    const bool first_qualified = !prev->qualified && cur->qualified;
    const bool ppccd = cur->priv != prev->priv;
    const bool ppccd_br = t->branches != 0u && next->priv != cur->priv;
    /*
     * A notification (trigger[2]) reports the instruction's address, in
     * a format 1 or 2 whose notify bit differs from the address's top --
     * unless it follows an uninferable discontinuity, which reports it
     * anyway, and then the bit is the top's: E-Trace 2.1, 7.6.2, case 4,
     * "subsequent executions with notify == address[MSB] (because they
     * would have been reported anyway as a result of the JALR)". The
     * reference encoder has the flag, never set; its harness sets it
     * this way (tests/trace/etrace_ref.py).
     */
    const bool notify = (cur->trigger & RV_TRIG_NOTIFY) != 0u && !prev_updiscon;
    const bool er_n = (cur->iretire > 0u && cur_exception) || notify;
    const bool resync_br = t->resync_count == t->resync_max && t->branches != 0u;
    const bool rpt_br = t->branches == MAX_BRANCHES;
    const bool resync_exceeded = t->resync_count > t->resync_max;

    (void)cur_updiscon;
    t->updiscon = updiscon; /* for stop's final packet, as the reference's flags */
    t->notify = notify;
    t->trap_reported = false;

    if (prev_exception) {
        t->reported = Q_ENDED_REP;
        if (cur_exc_only) {
            sync_packet(t, S_TRAP, cur, 0u, prev, prev_updiscon, next_exception);
        } else if (prev_reported) {
            sync_packet(t, S_START, cur, 0u, NULL, false, false);
        } else {
            sync_packet(t, S_TRAP, cur, 1u, prev, prev_updiscon, next_exception);
        }
        return;
    }
    if (first_qualified || ppccd || resync_exceeded) {
        t->reported = Q_ENDED_REP;
        sync_packet(t, S_START, cur, 0u, NULL, false, false);
        return;
    }
    if (prev_updiscon) {
        if (cur_exc_only) {
            t->reported = Q_ENDED_REP;
            sync_packet(t, S_TRAP, cur, 0u, cur, prev_updiscon, next_exception);
        } else {
            t->reported = Q_ENDED_NTR; /* reported anyway, for the discontinuity */
            branch_packet(t, cur, true, updiscon, notify);
        }
        return;
    }
    if (resync_br || er_n) {
        t->reported = Q_ENDED_REP;
        branch_packet(t, cur, true, updiscon, notify);
        return;
    }
    if (next_exc_only || ppccd_br) {
        t->reported = Q_ENDED_REP;
        branch_packet(t, cur, true, updiscon, notify);
        return;
    }
    if (rpt_br) {
        branch_packet(t, cur, false, false, false);
    }
}

#if EMU_ETRACE_LOG
/*
 * The rows, as the reference encoder reads them (its encoder input CSV),
 * for the tests: EMU_ETRACE_RHTI names the file of the first session of
 * tracing, and the n-th goes to that name and ".n" -- the reference
 * encoder takes one session a file. Host builds only.
 */
static FILE *g_rhti;
static unsigned g_rhti_session;

static void rhti_open(void)
{
    const char *const path = getenv("EMU_ETRACE_RHTI");
    char name[512];

    if (g_rhti != NULL) {
        fclose(g_rhti);
        g_rhti = NULL;
    }
    if (path == NULL) {
        return;
    }
    if (++g_rhti_session == 1u) {
        (void)snprintf(name, sizeof(name), "%s", path);
    } else {
        (void)snprintf(name, sizeof(name), "%s.%u", path, g_rhti_session);
    }
    g_rhti = fopen(name, "w");
    if (g_rhti != NULL) {
        fprintf(g_rhti, "itype_0,cause,tval,priv,iaddr_0,context,ctype,"
                        "iretire_0,ilastsize_0,trigger\n");
    }
}

static void rhti_log(const rv_trace_row_t *r)
{
    if (g_rhti != NULL) {
        fprintf(g_rhti, "%u,%u,%x,%u,%x,0,0,%u,%u,%u\n", r->itype, r->cause, r->tval,
                r->priv, r->iaddr, r->iretire, r->ilastsize, r->trigger);
        fflush(g_rhti);
    }
}
#endif

/* The row being written: the next in the ring, which no encode reads. */
static inline rv_trace_row_t *row_open(rv_trace_t *t)
{
    return &t->pipe[t->rows & 3u];
}

static inline rv_trace_row_t *row_new(rv_trace_t *t, uint32_t iaddr)
{
    rv_trace_row_t *const r = row_open(t);

    memset(r, 0, sizeof(*r));
    r->iaddr = iaddr;
    r->priv = t->hart->priv;
    return r;
}

/* The open row goes into the pipeline, and the one before it is encoded. */
static inline void push(rv_trace_t *t)
{
    rv_trace_row_t *const r = row_open(t);

#if EMU_ETRACE_LOG
    rhti_log(r);
#endif
    r->qualified = true;
    t->win = (t->win << 8) | CLS_Q | (r->priv & CLS_PRIV) | k_cls[r->itype & 7u];
    if (++t->rows != 1u) {
        encode(t);
    }
}

static void start(rv_trace_t *t)
{
#if EMU_ETRACE_LOG
    rhti_open();
#endif
    t->walk = false;
    t->reports = 0u;
    t->walked = 0u;
    t->lost = 0u;
    t->walk_exc = 0u;
    t->walk_irq = 0u;
    t->walk_stop = 0u;
    memset(t->pipe, 0, sizeof(t->pipe)); /* unqualified */
    t->rows = 0u;
    t->win = 0u; /* the rows before the first: unqualified */
    t->branches = 0u;
    t->branch_map = 0u;
    t->resync_count = 0u;
    t->resync_max = 1u << (((t->te_control & TE_SYNC_MAX) >> TE_SYNC_MAX_SHIFT) + 4u);
    t->last_addr = 0u;
    t->trap_reported = false;
    t->open = false;
    t->tracing = true;
    support(t, true, 0u);
}

/*
 * The last instruction reported, and the support packet that ends it.
 *
 * The last row pushed once more, as the next, and encoded, as the
 * reference encoder's close() does; then the row's address sent -- unless
 * that encode has just sent it. E-Trace 2.1, 7.5.1: "the encoder reports
 * the address of the final traced instruction, and follows this with a
 * format 3, subformat 3" packet, whose qual_status is ended_ntr when "the
 * preceding packet would have been issued anyway because of an
 * uninferable PC discontinuity", ended_rep otherwise. close() sends the
 * address again whatever the encode sent, with ended_rep: a second report
 * of one address, which the decoder takes for a second arrival there and
 * follows the program to find -- from a session's only instruction, its
 * sync's, it ran on through a return (tests/guest/etrace.c, trig_f); and
 * a loop's label reached the second time by a jalr, the end ended_rep,
 * stops the decoder at its first (trig_j). tests/trace/etrace_ref.py
 * holds the reference encoder to this end.
 */
static void stop(rv_trace_t *t)
{
    uint32_t qual = Q_ENDED_REP;

    if (t->rows != 0u) {
        t->pipe[t->rows & 3u] = t->pipe[(t->rows - 1u) & 3u];
        t->win = (t->win << 8) | (t->win & 0xFFu);
        t->rows++;
        t->reported = Q_NO_CHANGE; /* encode_slow sets it if it reports */
        encode(t);
        if (t->reported == Q_NO_CHANGE) {
            branch_packet(t, &t->pipe[(t->rows - 2u) & 3u], true, t->updiscon,
                          t->notify);
        } else {
            qual = t->reported;
        }
    }
    t->tracing = false;
    t->open = false;
    t->walk = false;
    support(t, false, qual);
    ram_flush(t);
#if EMU_ETRACE_LOG
    if (g_rhti != NULL) {
        fprintf(stderr,
                "etrace: rows %u, walked %u, reports %u, lost %u; walks ended by "
                "%u exceptions, %u interrupts, %u stop\n",
                t->rows, t->walked, t->reports, t->lost, t->walk_exc, t->walk_irq,
                t->walk_stop);
    }
#endif
}

/* ------------------------------------------------------------------ */
/* The hart side                                                       */
/* ------------------------------------------------------------------ */

/* The one hart's encoder: RV32 here is single-hart (rv32_frontend.c). */
static rv_trace_t *g_trace;

/*
 * EMU_ETRACE_STAND_ASIDE keeps translated code off while tracing, as
 * stage 1 did, so the tests can hold the two stages' rows and packets
 * equal for one run. Host builds only.
 */
static bool stand_aside(void)
{
#if EMU_ETRACE_LOG
    static int set = -1;

    if (set < 0) {
        set = (getenv("EMU_ETRACE_STAND_ASIDE") != NULL) ? 1 : 0;
    }
    return set != 0;
#else
    return false;
#endif
}

static inline bool is_32(uint16_t lo)
{
    return (lo & 3u) == 3u;
}

/* The instruction's own type, before its outcome is known. */
enum { K_PLAIN, K_BRANCH, K_UJ, K_ECALL };

static inline uint32_t kind(uint16_t lo, uint16_t hi)
{
    if (is_32(lo)) {
        const uint32_t w = (uint32_t)lo | ((uint32_t)hi << 16);

        switch (w & 0x7Fu) {
        case 0x63u:
            return K_BRANCH;
        case 0x67u:
            return (((w >> 15) & 31u) != 0u) ? K_UJ : K_PLAIN; /* jalr: rs1 */
        case 0x73u:
            if (w == 0x30200073u || w == 0x10200073u) {
                return K_UJ; /* mret, sret: an uninferable discontinuity */
            }
            return (w == 0x00000073u || w == 0x00100073u) ? K_ECALL : K_PLAIN;
        default:
            return K_PLAIN;
        }
    }
    const uint32_t q = lo & 3u;
    const uint32_t f3 = (uint32_t)lo >> 13;

    if (q == 1u && (f3 == 6u || f3 == 7u)) {
        return K_BRANCH; /* c.beqz, c.bnez */
    }
    if (q == 2u && f3 == 4u && ((lo >> 2) & 31u) == 0u) {
        if (((lo >> 7) & 31u) != 0u) {
            return K_UJ; /* c.jr, c.jalr */
        }
        return ((lo & 0x1000u) != 0u) ? K_ECALL : K_PLAIN; /* c.ebreak */
    }
    return K_PLAIN;
}

/* The open instruction retired, and the next one is at `next`. */
static inline void retire(rv_trace_t *t, uint32_t next)
{
    rv_trace_row_t *const r = row_open(t);
    const uint32_t k = t->kind;
    const uint32_t len = (r->ilastsize != 0u) ? 4u : 2u;

    r->iretire = 1u;
    r->itype = (k == K_BRANCH) ? ((next != r->iaddr + len) ? IT_TK : IT_NT)
               : (k == K_UJ)   ? IT_UJ
                               : IT_NONE;
    t->open = false;
    push(t);
}

/*
 * The instruction at `pc`, of halfwords `lo` and `hi`, fetched: the one
 * open before it retires with this as its successor.
 *
 * Inlined into every caller by force, and walk_one placed by host
 * (WALK_ONE): GCC chose otherwise once rv_trace_trigger became a third
 * caller (01d9402). On the F746 it then called this from the walk once a
 * row, and etrace-long traced under the JIT went from 221.40 host cycles
 * an instruction to 241.91, interpreted from 304.66 to 320.24; x86-64's
 * GCC still inlined both.
 */
static EMU_ALWAYS_INLINE void open_insn(rv_trace_t *t, uint32_t pc, uint16_t lo, uint16_t hi)
{
    if (t->open) {
        retire(t, pc);
    }
    const bool w = is_32(lo);

    t->insn_lo = lo;
    t->insn_hi = w ? hi : 0u;
    t->kind = (uint8_t)kind(lo, t->insn_hi);
    row_new(t, pc)->ilastsize = w ? 1u : 0u;
    t->open = true;
}

/*
 * A halfword of the image at `va`, through the translation the hart
 * fetched it with -- the current one: a walk is made before a trap moves
 * the privilege, and a satp write is an instruction the translator
 * declines, so the interpreter's fetch has ended the walk before it. 0
 * where nothing answers, as the interpreter's fetch leaves it.
 */
static inline uint16_t walk_fetch16(rv_trace_t *t, uint32_t va)
{
    uint32_t pa = va;
    uint16_t v = 0u;

#if RV_EXT_SV32
    if (t->hart->vm_active &&
        rv_mmu_translate(t->hart, va, EMU_ACC_FETCH, &pa) != RV_EXC_NONE) {
        return 0u;
    }
#endif
    if (emu_bus_fetch16(t->bus, pa, &v) != EMU_FAULT_NONE) {
        return 0u;
    }
    return v;
}

/*
 * walk_one by host: on the M7 a function of its own, called once a
 * walked row, as it was before 01d9402 -- inlined into catch_up and
 * trace_report as well, etrace-long under the JIT read 230.79 host
 * cycles an instruction on the F746 against 225.00; on x86-64 inlined --
 * out of line, 5.8% more host instructions under the JIT.
 */
#if defined(__arm__)
#define WALK_ONE static EMU_HOT_TEXT_LATE
#else
#define WALK_ONE static EMU_ALWAYS_INLINE
#endif

/* One instruction the hart ran in translated code, opened; its length. */
WALK_ONE uint32_t walk_one(rv_trace_t *t, uint32_t pc)
{
    const uint16_t lo = walk_fetch16(t, pc);
    const uint16_t hi = is_32(lo) ? walk_fetch16(t, pc + 2u) : 0u;

    open_insn(t, pc, lo, hi);
    t->walked++;
    return is_32(lo) ? 4u : 2u;
}

/* The longest straight line a walk believes, in bytes. */
#define WALK_MAX_BYTES 0x40000u

/*
 * Every instruction from where the hart was up to `until`, not that one:
 * a straight line, since every transfer in translated code reports, so
 * forwards. A walk that would go backwards or further than that, or
 * that steps over `until`, has lost its place: it says so (`lost`) and
 * makes no rows it cannot vouch for, and the next report starts afresh.
 */
static EMU_HOT_TEXT_LATE void catch_up(rv_trace_t *t, uint32_t until)
{
    if (!t->walk) {
        return;
    }
    uint32_t pc = t->walk_pc;

    if (until - pc > WALK_MAX_BYTES) {
        t->lost++;
        return;
    }
    while ((int32_t)(until - pc) > 0) {
        pc += walk_one(t, pc);
    }
    if (pc != until) {
        t->lost++;
    }
}

/*
 * A conditional branch's offset: B-type, or c.beqz's and c.bnez's CB
 * form, offset[8|4:3] in bits 12|11:10 and offset[7:6|2:1|5] in bits
 * 6:5|4:3|2. Decoded here, not by rv_decode_expand_c: a second caller
 * of the expansion the interpreter's loop inlines made LTO put part of
 * it out of the loop, in flash -- RV32 CoreMark interpreted 14.8% slower
 * on the F746.
 */
static uint32_t branch_offset(uint16_t lo, uint16_t hi)
{
    if (is_32(lo)) {
        return (uint32_t)rv_imm_b((uint32_t)lo | ((uint32_t)hi << 16));
    }
    const uint32_t c = lo;
    const uint32_t off = (((c >> 12) & 1u) << 8) | (((c >> 10) & 3u) << 3) |
                         (((c >> 5) & 3u) << 6) | (((c >> 3) & 3u) << 1) |
                         (((c >> 2) & 1u) << 5);

    return (uint32_t)((int32_t)(off << 23) >> 23);
}

/*
 * The entry points are cold, for their callers: the interpreter's loop is
 * in ITCM, and LTO had inlined this one into it -- the F746's default
 * build 88 bytes past. The work behind each is hot and its own: GCC
 * optimises what only cold code reaches for size, and had inlined
 * nothing of the row path -- every row a chain of calls, `encode` 72
 * host instructions of it.
 *
 * Where they run from (EMU_HOT_TEXT_LATE): on the F746 the walk and the
 * row path ran from flash behind the 4 KB I-cache, a third of a traced
 * run's samples interpreted and half under the JIT. In ITCM, after
 * everything an untraced run fetches there, etrace-long read 205.31
 * host cycles an instruction under the JIT against 218.98, and 292.60
 * interpreted against 309.04 -- the entry points too, cold for their
 * callers and placed with what they call (EMU_IN_HOT_TEXT_LATE). With
 * those left in flash the JIT's run was 211.06, and the interpreter's
 * 311.02, slower than with nothing moved: the 16-byte rv_trace_fetch,
 * between the loop and the walk, two veneers a traced instruction, had
 * been 3.1% of the samples by itself. The N6: docs/trace.md.
 */
static EMU_HOT_TEXT_LATE void trace_fetch(rv_trace_t *t, uint32_t pc, uint32_t fpc)
{
    uint16_t lo = 0u;
    uint16_t hi = 0u;

    if (t->walk) {
        catch_up(t, pc); /* what translated code ran before it */
        t->walk = false; /* the interpreter has the hart */
    }
    (void)emu_bus_fetch16(t->bus, fpc, &lo);
    if (is_32(lo)) {
        (void)emu_bus_fetch16(t->bus, fpc + 2u, &hi);
    }
    open_insn(t, pc, lo, hi);
}

#if RV_ETRACE_DATA_CODE
/*
 * An instruction that makes several accesses: every vector load and store,
 * by its encoding, whatever vl is, and cbo.zero, a store of each word of
 * the block. Zcmp is not here (D's compressed loads have its encodings).
 */
static bool is_mma(uint16_t lo, uint16_t hi)
{
    const uint32_t w = (uint32_t)lo | ((uint32_t)hi << 16);
    const uint32_t f3 = (w >> 12) & 7u;

    switch (w & 0x7Fu) {
    case 0x07u: /* the vector widths; 1 to 4 are flh, flw, fld and flq */
    case 0x27u:
        return f3 == 0u || f3 >= 5u;
    case 0x0Fu:
        return f3 == 2u && (w >> 20) == 4u;
    default:
        return false;
    }
}

/* An instruction fetched while its accesses are wanted. */
static EMU_NOINLINE void data_fetch(rv_trace_t *t, uint32_t fpc)
{
    uint16_t lo = 0u;
    uint16_t hi = 0u;

    (void)emu_bus_fetch16(t->bus, fpc, &lo);
    if (is_32(lo)) {
        (void)emu_bus_fetch16(t->bus, fpc + 2u, &hi);
    }
    t->mma = is_mma(lo, hi);
    t->nheld = 0u;
}

EMU_COLD_NOINLINE void rv_trace_data(struct rv_hart *h, uint32_t dtype, uint32_t size,
                                     uint32_t addr, uint64_t data, uint64_t operand)
{
    rv_trace_t *const t = g_trace;
    const rv_trace_access_t a = {
        .data = data,
        .operand = operand,
        .addr = addr,
        .dtype = (uint8_t)((dtype <= RV_DT_STORE && t->mma) ? dtype + 2u : dtype),
        .size = (uint8_t)size,
    };

    (void)h; /* without triggers */
    if (t->dtracing && (t->pend & PEND_DATA) == 0u) {
        data_packet(t, &a);
    } else if ((t->dtracing
#if RV_EXT_SDTRIG
                || h->trig_active
#endif
                ) &&
               t->nheld < RV_TRACE_HELD_MAX) {
        t->held[t->nheld++] = a;
    }
}
#endif

EMU_COLD_NOINLINE EMU_IN_HOT_TEXT_LATE void rv_trace_fetch(struct rv_hart *h, uint32_t pc,
                                                         uint32_t fpc)
{
#if RV_ETRACE_DATA_CODE
    if (EMU_UNLIKELY((h->etrace & RV_ETRACE_DATA_WATCH) != 0u)) {
        data_fetch(g_trace, fpc);
        if (!g_trace->tracing) {
            return;
        }
    }
#else
    (void)h;
#endif
    trace_fetch(g_trace, pc, fpc);
}

static EMU_HOT_TEXT_LATE void trace_report(rv_trace_t *t, uint32_t pc, uint32_t v)
{
    if (!t->tracing) {
        return; /* stopped by a store earlier in the block reporting */
    }
    if (!t->walk) {
        t->lost++; /* cannot happen: the hold */
        t->walk = true;
        t->walk_pc = pc;
    }
    catch_up(t, pc);

    const uint32_t len = walk_one(t, pc);

    t->reports++;
    if (t->kind == K_BRANCH) {
        t->walk_pc = pc + ((v != 0u) ? branch_offset(t->insn_lo, t->insn_hi) : len);
    } else {
        t->walk_pc = v; /* jal's target, or jalr's */
    }
}

EMU_COLD_NOINLINE EMU_IN_HOT_TEXT_LATE void rv_trace_jit(struct rv_hart *h, uint32_t pc,
                                                       uint32_t v)
{
    (void)h;
    trace_report(g_trace, pc, v);
}

EMU_COLD_NOINLINE void rv_trace_resume(struct rv_hart *h)
{
    rv_trace_t *const t = g_trace;

    if (!t->tracing) {
        return;
    }
    t->walk = true;
    t->walk_pc = h->pc;
    if ((h->etrace & RV_ETRACE_HOLD) != 0u && !stand_aside()) {
        h->etrace = (uint8_t)(h->etrace & ~RV_ETRACE_HOLD);
        rv_hart_refresh_fetch_guard(h);
    }
}

EMU_COLD_NOINLINE void rv_trace_trap(struct rv_hart *h, uint32_t cause, uint32_t tval,
                                     uint32_t epc)
{
    rv_trace_t *const t = g_trace;

    (void)h;
#if RV_ETRACE_DATA_CODE
    if (!t->tracing) {
        return; /* data trace alone, which a trap is nothing to */
    }
#endif
    const bool interrupt = (cause & RV_CAUSE_INTERRUPT) != 0u;
    rv_trace_row_t *r;

    if (t->walk) {
        /*
         * From translated code, or between blocks: the instructions up
         * to it, and an exception's own, opened as the interpreter's
         * fetch would have -- where the fetch is what failed, the
         * halfwords read 0, as they do there.
         */
        catch_up(t, epc);
        if (!interrupt) {
            (void)walk_one(t, epc);
            t->walk_exc++;
        } else {
            t->walk_irq++;
        }
        t->walk = false;
    }
    if (!interrupt && t->open && row_open(t)->iaddr == epc) {
        /* The instruction raised it: ecall and ebreak count as retired,
         * as the reference flow has them. */
        r = row_open(t);
        r->itype = IT_EXC;
        r->cause = (uint8_t)(cause & 31u);
        r->tval = tval;
        r->iretire = (t->kind == K_ECALL) ? 1u : 0u;
        t->open = false;
        push(t);
        return;
    }
    if (t->open) {
        retire(t, epc);
    }
    r = row_new(t, epc);
    r->itype = interrupt ? IT_INT : IT_EXC;
    r->cause = (uint8_t)(cause & 31u);
    r->tval = interrupt ? 0u : tval;
    push(t);
}

/* ------------------------------------------------------------------ */
/* The registers                                                       */
/* ------------------------------------------------------------------ */

static bool te_tracing(const rv_trace_t *t)
{
    return (t->te_control & (TE_ACTIVE | TE_ENABLE | TE_INST_TRACING)) ==
           (TE_ACTIVE | TE_ENABLE | TE_INST_TRACING);
}

#if RV_ETRACE_DATA_CODE
static bool data_tracing(const rv_trace_t *t)
{
    return data_support() && (t->te_data & TD_TRACING) != 0u &&
           (t->te_control & (TE_ACTIVE | TE_ENABLE)) == (TE_ACTIVE | TE_ENABLE);
}

/*
 * Data trace as trTeDataControl now says. Where instruction trace starts
 * or stops with it, the support packet that says so says both; otherwise
 * one of its own, which is owed "if [...] doptions or denable change" (7.5)
 * -- and in the stream where the interpreter would have it: after what
 * translated code ran up to the store that asked, its row open.
 */
static void data_apply(rv_trace_t *t)
{
    const bool now = data_tracing(t);
    const bool change =
        t->dtracing != now || (now && (t->te_data & TD_OPTIONS) != t->dopts);

    t->dtracing = now;
    if (change && t->tracing == te_tracing(t)) {
        if (t->tracing && t->walk) {
            catch_up(t, t->hart->pc);
            t->walk_pc = t->hart->pc;
            t->walk_pc += walk_one(t, t->hart->pc);
        }
        support_packet(t, t->tracing, Q_NO_CHANGE);
        if (!now && !t->tracing) {
            ram_flush(t);
        }
    }
}
#endif

/* Tracing started or stopped as trTeControl now says, and the hart told. */
static void te_apply(rv_trace_t *t)
{
    const bool was = t->tracing;

#if RV_ETRACE_DATA_CODE
    data_apply(t);
#endif
    if (!was && te_tracing(t)) {
        start(t);
    } else if (was && !te_tracing(t)) {
        if (t->walk) {
            /* Stopped from translated code: up to the store that stopped
             * it, opened -- and, as from the interpreter, never retired. */
            catch_up(t, t->hart->pc);
            (void)walk_one(t, t->hart->pc);
            t->walk_stop++;
        }
        stop(t);
    }

    uint8_t e = 0u;

    if (t->tracing) {
        /* Held from the start, until the interpreter has said where the
         * hart is (rv_trace_resume). */
        e = (uint8_t)(RV_ETRACE_ON |
                      (was ? (t->hart->etrace & RV_ETRACE_HOLD) : RV_ETRACE_HOLD));
    }
#if RV_ETRACE_DATA_CODE
    if (t->dtracing) {
        e |= RV_ETRACE_DATA_ON;
    }
    if (data_support() && (t->te_data & TD_TRIG_ENABLE) != 0u &&
        (t->te_control & (TE_ACTIVE | TE_ENABLE)) == (TE_ACTIVE | TE_ENABLE)) {
        e |= RV_ETRACE_DATA_ARMED;
    }
#endif
    t->hart->etrace = e;
    rv_hart_refresh_fetch_guard(t->hart);
#if EMU_HAVE_JIT
    t->hart->jit_ctx = rv_jit_ctx_key(t->hart);
#endif
}

/* Both traces' flags clear "at TE reset or when the trace is enabled
 * (trTeEnable set to 1)" (TCI tables 9 and 13), not as tracing starts. */
static void overflow_clear(rv_trace_t *t)
{
    t->te_control &= ~TE_OVERFLOW;
#if RV_ETRACE_DATA_CODE
    t->te_data &= ~TD_OVERFLOW;
#endif
}

static void te_set(rv_trace_t *t, uint32_t v)
{
    const uint32_t clear = v & TE_OVERFLOW; /* RW1C */
    const bool enabled = (v & ~t->te_control & TE_ENABLE) != 0u;

    if (enabled) {
        overflow_clear(t);
    }
    t->te_control = (t->te_control & ~(TE_WRITABLE | clear)) | (v & TE_WRITABLE);
    te_apply(t);
    if ((v & TE_ACTIVE) == 0u) {
        overflow_clear(t); /* what the stop itself lost, too */
    }
}

#if RV_ETRACE_DATA_CODE
/* trTeDataControl: what is not here reads 0, and of what cannot be both,
 * no value and no address, the first is kept; compression is differential
 * or none. */
static void td_set(rv_trace_t *t, uint32_t v)
{
    uint32_t d = v & (TD_TRACING | TD_TRIG_ENABLE | TD_NO_VALUE | TD_NO_ADDR);

    if ((d & TD_NO_VALUE) != 0u) {
        d &= ~TD_NO_ADDR;
    }
    if ((v & TD_COMPRESS) != 0u) {
        d |= TD_COMPRESS_DIFF;
    }
    t->te_data = d | (t->te_data & TD_OVERFLOW & ~v); /* RW1C */
    te_apply(t);
}

#define DATA_SEND 1u
#define DATA_STOP 2u

/*
 * What a trigger's signals do to data trace, by the rules of instruction
 * trace below and trTeDataTrigEnable. trTeDataTracing is moved here and
 * applied after, with instruction trace's own change, so one support packet
 * says both; the answer is what becomes of the accesses held of this
 * instruction (DATA_SEND), and whether it is the last (DATA_STOP).
 *
 * One that makes several accesses does not start it: "if an MMA
 * instruction is in progress [...] tracing must not be enabled until after
 * the MMA retires" (RHTI 1.0, 2.4.1), so it starts with the next.
 */
static uint32_t data_trigger(rv_trace_t *t, uint32_t sig)
{
    const bool trig = data_support() && (t->te_data & TD_TRIG_ENABLE) != 0u &&
                      (t->te_control & (TE_ACTIVE | TE_ENABLE)) == (TE_ACTIVE | TE_ENABLE);
    const bool on = trig && (sig & RV_TRIG_ON) != 0u;
    const bool off = trig && (sig & RV_TRIG_OFF) != 0u;
    const bool held = (t->pend & PEND_DATA) != 0u;
    uint32_t r = 0u;

    if (t->dtracing) {
        if (held) {
            if (!on) {
                t->te_data &= ~TD_TRACING; /* it ended at the one before */
                return 0u;
            }
            r = DATA_SEND;
        }
    } else if (on && !(t->mma && off)) {
        t->te_data |= TD_TRACING;
        r = t->mma ? 0u : DATA_SEND;
    } else {
        return 0u;
    }
    return off ? (r | DATA_STOP) : r;
}
#endif

/*
 * Sdtrig's trace actions (TCI 1.0, 6.2.1), with the instruction that fired
 * them, as it retires (rv_trig.c). Trace-on and trace-off move
 * trTeInstTracing while trTeInstTrigEnable is set and the encoder enabled;
 * notify needs only tracing. RHTI 1.0, 2.2.4: tracing "starts from the
 * oldest instruction retired in the cycle that Trace-on is asserted, and
 * stops following the newest instruction retired in the cycle that
 * Trace-off is asserted" -- one instruction a cycle here, so it starts with
 * the one that fired trace-on and ends with the one that fired trace-off --
 * and so "if tracing is enabled and trace-off occurs on the cycle before
 * trace-on, then tracing will continue unimpeded". A trace-off therefore
 * retires its instruction and holds the stop for the next one, which
 * either turns tracing back on, and nothing happened, or does not, and
 * tracing stops with that one's row opened and never retired, as a store
 * to trTeControl stops it. Fired together while tracing is off, the two
 * trace that instruction alone.
 *
 * `late`: data trace is on, or starts here, and this instruction makes
 * several accesses, so neither starts before the next (data_trigger).
 */
static bool inst_trigger(rv_trace_t *t, uint32_t sig, uint32_t pc, uint32_t priv,
                         uint32_t next, bool held, bool late)
{
    const uint32_t need = TE_ACTIVE | TE_ENABLE | TE_INST_TRIG_ENABLE;
    const bool trig = (t->te_control & need) == need;

    if (t->walk) {
        /*
         * Resumed (rv_trace_resume) where the interpreter is about to
         * fetch: nothing to walk, and the interpreter has the hart, as
         * trace_fetch finds it. A stop walking from here would retire the
         * row it must leave open.
         */
        catch_up(t, next);
        t->walk = false;
    }
    if (held && t->tracing && !(trig && (sig & RV_TRIG_ON) != 0u)) {
        t->te_control &= ~TE_INST_TRACING;
        te_apply(t);
        return false;
    }
    if (!t->tracing) {
        if (!trig || (sig & RV_TRIG_ON) == 0u ||
            (late && (sig & RV_TRIG_OFF) != 0u)) {
            return false;
        }
        t->te_control |= TE_INST_TRACING;
        te_apply(t);
        if (late) {
            return false;
        }
        /* The first traced, opened as its fetch would have opened it. */
        const uint16_t lo = walk_fetch16(t, pc);

        open_insn(t, pc, lo, is_32(lo) ? walk_fetch16(t, pc + 2u) : 0u);
        row_open(t)->priv = (uint8_t)priv;
    } else if (!t->open || row_open(t)->iaddr != pc) {
        /* Not in the trace: a store of its own started it. */
        if (trig && (sig & RV_TRIG_OFF) != 0u) {
            t->te_control &= ~TE_INST_TRACING;
            te_apply(t);
        }
        return false;
    }
    rv_trace_row_t *const r = row_open(t);
    const bool off = trig && (sig & RV_TRIG_OFF) != 0u;

    r->trigger = (uint8_t)(r->trigger | (sig & (trig ? RV_TRIG_SIGNALS : RV_TRIG_NOTIFY)));
    if (!off && (r->trigger & RV_TRIG_NOTIFY) == 0u) {
        return false;
    }
    /*
     * Retired here, with the successor the next fetch would have given
     * it -- or the trap: rv_trace_trap retires an open row with the same
     * pc -- so that a notification's class goes into the window now, as
     * the newest row's, where encode masks it until the next push makes
     * the row the current one. A trace-off's is the last traced, unless
     * the next turns tracing back on.
     */
    retire(t, next);
    if ((r->trigger & RV_TRIG_NOTIFY) != 0u) {
        t->win |= CLS_NTF;
    }
    return off;
}

bool rv_trace_trigger(struct rv_hart *h, uint32_t sig, uint32_t pc, uint32_t priv,
                      uint32_t next, bool held)
{
    rv_trace_t *const t = g_trace;

    (void)h;
#if RV_ETRACE_DATA_CODE
    /* A stop may be held for one of the two traces and not the other. */
    const bool held_inst = held && (t->pend & PEND_INST) != 0u;
    const uint32_t d = data_trigger(t, sig);

    t->pend = inst_trigger(t, sig, pc, priv, next, held_inst, t->mma && data_tracing(t))
                  ? PEND_INST
                  : 0u;
    if (t->dtracing != data_tracing(t)) {
        te_apply(t);
    }
    if ((d & DATA_SEND) != 0u && t->dtracing) {
        for (uint32_t i = 0u; i < t->nheld; i++) {
            data_packet(t, &t->held[i]);
        }
    }
    if ((d & DATA_STOP) != 0u) {
        t->pend |= PEND_DATA;
    }
    return t->pend != 0u;
#else
    return inst_trigger(t, sig, pc, priv, next, held, false);
#endif
}

static emu_fault_t te_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    const rv_trace_t *const t = (const rv_trace_t *)ctx;

    if (size != 4u || (off & 3u) != 0u) {
        return EMU_FAULT_LOAD;
    }
    switch (off) {
    case 0x000u:
        *out = t->te_control | TE_EMPTY | TE_INST_MODE | TE_SYNC_MODE;
        return EMU_FAULT_NONE;
    case 0x004u:
        *out = TE_IMPL | (std_support() ? 1u << TE_PROTOCOL_MINOR_SHIFT : 0u);
        return EMU_FAULT_NONE;
#if RV_ETRACE_DATA_CODE
    case 0x010u:
        *out = data_support() ? (t->te_data | TD_IMPLEMENTED) : 0u;
        return EMU_FAULT_NONE;
#endif
    default:
        *out = 0u; /* trTeInstFeatures and the rest: nothing optional */
        return EMU_FAULT_NONE;
    }
}

static emu_fault_t te_write(void *ctx, uint32_t off, uint32_t size, uint32_t val)
{
    rv_trace_t *const t = (rv_trace_t *)ctx;

    if (size != 4u || (off & 3u) != 0u) {
        return EMU_FAULT_STORE;
    }
    if (off == 0x000u) {
        te_set(t, val);
    }
#if RV_ETRACE_DATA_CODE
    if (off == 0x010u && data_support()) {
        td_set(t, val);
    }
#endif
    return EMU_FAULT_NONE;
}

static emu_fault_t ram_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    const rv_trace_t *const t = (const rv_trace_t *)ctx;

    if (size != 4u || (off & 3u) != 0u) {
        return EMU_FAULT_LOAD;
    }
    switch (off) {
    case 0x000u:
        *out = t->ram_control | RAM_EMPTY | RAM_MODE_SMEM;
        return EMU_FAULT_NONE;
    case 0x004u:
        *out = RAM_IMPL;
        return EMU_FAULT_NONE;
    case 0x010u:
        *out = t->ram_start;
        return EMU_FAULT_NONE;
    case 0x018u:
        *out = t->ram_limit;
        return EMU_FAULT_NONE;
    case 0x020u:
        *out = t->ram_wp;
        return EMU_FAULT_NONE;
    default:
        *out = 0u;
        return EMU_FAULT_NONE;
    }
}

static emu_fault_t ram_write(void *ctx, uint32_t off, uint32_t size, uint32_t val)
{
    rv_trace_t *const t = (rv_trace_t *)ctx;

    if (size != 4u || (off & 3u) != 0u) {
        return EMU_FAULT_STORE;
    }
    switch (off) {
    case 0x000u: {
        const bool was = ram_on(t);

        t->ram_control = val & RAM_WRITABLE;
        if (was && !ram_on(t)) {
            /* disabled: what is queued is flushed first (TCI 7) */
            t->ram_control |= RAM_ENABLE | RAM_ACTIVE;
            ram_flush(t);
            t->ram_control = val & RAM_WRITABLE;
        }
        break;
    }
    case 0x010u:
        t->ram_start = val & ~3u;
        break;
    case 0x018u:
        t->ram_limit = val & ~3u;
        break;
    case 0x020u:
        t->ram_wp = val & ~2u; /* bit 0 trRamWrap, written as given */
        t->word = 0u;
        t->nbytes = 0u;
        break;
    default:
        break;
    }
    return EMU_FAULT_NONE;
}

const emu_dev_ops_t rv_trace_encoder_ops = {
    .read = te_read,
    .write = te_write,
    .tick = NULL,
};

const emu_dev_ops_t rv_trace_ram_ops = {
    .read = ram_read,
    .write = ram_write,
    .tick = NULL,
};

void rv_trace_init(rv_trace_t *t, struct rv_hart *h, emu_bus_t *bus)
{
    memset(t, 0, sizeof(*t));
    t->hart = h;
    t->bus = bus;
    g_trace = t;
}
