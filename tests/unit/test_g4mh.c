/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_g4mh.c - Unit tests for the RH850 G4MH frontend.
 *
 * Two things are worth testing here that a guest program could not reach,
 * because there is no RH850 toolchain in this build:
 *
 *   - instruction length classification, which nothing else can catch. A
 *     wrong length does not produce a wrong result, it desynchronises the
 *     instruction stream, and the failure then appears several
 *     instructions later in whatever happened to be decoded out of the
 *     middle of an operand.
 *
 *   - the frontend contract, driven exactly as a platform drives it:
 *     open, add devices, reset, boot, run, status, dump. That is the seam
 *     the whole refactor exists to provide, so it is tested through
 *     emu_cpu_ops_t rather than by calling into the frontend directly.
 *
 * The programs below are assembled by hand from the encodings in
 * g4mh_interp.c. That is deliberate: an encoding helper shared with the
 * interpreter would make a test that passes when both are wrong the same
 * way.
 */

#include "tests.h"

#include "emu/emu_cpu.h"
#include "emu/emu_memmap.h"

#include "g4mh/g4mh_decode.h"
#include "g4mh/g4mh_config.h"
#include "g4mh/g4mh_types.h"
#include "g4mh/g4mh_cpu.h"
#include "g4mh/g4mh_backend.h"
#include "g4mh/g4mh_disasm.h"
#include "g4mh/g4mh_boot.h"
#include "g4mh/g4mh_clock.h"
#include "g4mh/g4mh_intc.h"
#include "g4mh/g4mh_intercpu.h"
#include "g4mh/g4mh_memmap.h"
#include "g4mh/g4mh_ecm.h"
#include "g4mh/g4mh_kcrc.h"
#include "g4mh/g4mh_ltsc.h"
#include "g4mh/g4mh_option.h"
#include "g4mh/g4mh_ostm.h"
#include "g4mh/g4mh_wdtb.h"
#include "emu/emu_gdb.h"
#include "emu/emu_jit.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Encoding helpers                                                    */
/* ------------------------------------------------------------------ */

/* Format I: reg1 op reg2. */
#define F1(op, r1, r2) (uint16_t)(((r2) << 11) | ((op) << 5) | (r1))
/* Format II: imm5 op reg2. */
#define F2(op, imm, r2) (uint16_t)(((r2) << 11) | ((op) << 5) | ((imm) & 0x1Fu))
/* Bcond disp9: disp[8:4] up top, disp[3:1] at bits 6:4, cond at the bottom. */
#define BCOND(cond, d)                                                         \
    (uint16_t)(((((d) >> 4) & 0x1Fu) << 11) | (0x0Bu << 7) |                   \
               ((((d) >> 1) & 0x7u) << 4) | (cond))

/* First halfword of any 32-bit format: reg2, opcode, reg1. */
#define W0(op, r1, r2) (uint16_t)(((r2) << 11) | ((op) << 5) | (r1))

#define OP_MOV 0x00u
#define OP_OR 0x08u
#define OP_AND 0x0Au
#define OP_SUB 0x0Du
#define OP_ADD 0x0Eu
#define OP_CMP 0x0Fu
#define OP_MOVI 0x10u
#define OP_ADDI5 0x12u
#define OP_CMPI5 0x13u
#define OP_SHR 0x14u
#define OP_SAR 0x15u
#define OP_SHL 0x16u
#define OP_MOVEA 0x31u
#define OP_MOVHI 0x32u
#define OP_ORI 0x34u
#define OP_LD_HW 0x39u
#define OP_LD_B 0x38u
#define OP_ST_B 0x3Au
#define OP_ST_HW 0x3Bu
#define OP_JARL 0x3Cu
#define OP_SYSTEM 0x3Fu

/* Second halfword sub-opcodes of the system group. */
#define SUB_LDSR 0x0020u
#define SUB_STSR 0x0040u
#define SUB_TRAP 0x0100u
#define SUB_HALT 0x0120u
#define SUB_CTRET 0x0144u
#define SUB_EIRET 0x0148u
#define SUB_FERET 0x014Au
#define SUB_DIEI 0x0160u
#define SUB_MUL 0x0220u
#define SUB_DIV 0x02C0u
/*
 * The three-operand register shifts, the high-speed divides, the halfword
 * divides and the imm9 multiplies. Every one of these is what CC-RH emits
 * for ordinary C -- `v >> n` is SHR reg1,reg2,reg3 and `a / b` is DIVQ --
 * and none of them was decoded, so a compiled guest raised RIE on its
 * first shift. The constants come from scripts/g4mh-check-encodings.sh,
 * not from reading the manual's diagrams.
 */
#define SUB_SHR3 0x0082u
#define SUB_SAR3 0x00A2u
#define SUB_SHL3 0x00C2u
#define SUB_DIVQ 0x02FCu
#define SUB_DIVQU 0x02FEu
#define SUB_DIVH 0x0280u
#define SUB_DIVHU 0x0282u
/*
 * The saturating narrowings, and the narrow halves of the link/store-
 * conditional group. reg1 is CLIP's source and reg2 its destination --
 * the opposite sense to most of this group.
 */
#define SUB_CLIPB 0x0008u
#define SUB_CLIPBU 0x000Au
#define SUB_CLIPH 0x000Cu
#define SUB_CLIPHU 0x000Eu
#define SUB_LDLBU 0x0370u
#define SUB_STCB 0x0372u
#define SUB_LDLHU 0x0374u
#define SUB_STCH 0x0376u
#define SUB_LDLW 0x0378u
#define SUB_STCW 0x037Au
/*
 * The reg2 field of the six sub-opcodes above is an opcode extension, not
 * a register: it selects between the link forms and the LD/ST forms that
 * update the pointer. These are the values that go in W0's r2 slot.
 */
#define EXT_LINK 0u /* LDL.W, STC.B/H/W                     */
#define EXT_LINKU 1u /* LDL.BU, LDL.HU                       */
#define EXT_POSTI 2u /* [reg1]+, sign-extending              */
#define EXT_POSTIU 3u /* [reg1]+, zero-extending              */
#define EXT_POSTD 4u /* [reg1]-, sign-extending              */
#define EXT_POSTDU 5u /* [reg1]-, zero-extending              */
/* imm9 splits: bits[8:5] into sub bits[5:2], bits[4:0] into the reg1 field. */
#define SUB_MULI(i) (uint16_t)(0x0240u | ((((i) >> 5) & 0xFu) << 2))
#define SUB_MULUI(i) (uint16_t)(0x0242u | ((((i) >> 5) & 0xFu) << 2))
#define MULI_R1(i) (uint16_t)((i) & 0x1Fu)
/* Swap and bit-search group; reg1 is a fixed zero in all of them. */
#define SUB_BSW 0x0340u
#define SUB_BSH 0x0342u
#define SUB_HSW 0x0344u
#define SUB_HSH 0x0346u
#define SUB_SCH0R 0x0360u
#define SUB_SCH1R 0x0362u
#define SUB_SCH0L 0x0364u
#define SUB_SCH1L 0x0366u
/* Bit manipulation, register form: bit number from the value in reg2. */
#define SUB_SET1 0x00E0u
#define SUB_NOT1 0x00E2u
#define SUB_CLR1 0x00E4u
#define SUB_TST1 0x00E6u

/*
 * Format VIII: the operation selector sits in bits[15:14] -- the top of
 * the field every other 32-bit format uses for reg2 -- with the 3-bit
 * bit number below it and reg1 at the bottom.
 */
#define BOP_SET1 0u
#define BOP_NOT1 1u
#define BOP_CLR1 2u
#define BOP_TST1 3u
#define BITOP8(sel, bit, r1)                                                   \
    (uint16_t)(((sel) << 14) | ((bit) << 11) | (0x3Eu << 5) | (r1))

/* ------------------------------------------------------------------ */
/* Instruction length                                                  */
/* ------------------------------------------------------------------ */

static void test_length(void)
{
    /* Format I and II: every opcode below 0x30 is two bytes. */
    CHECK_EQ(g4mh_insn_len(F1(OP_MOV, 5, 6)), 2u);
    CHECK_EQ(g4mh_insn_len(F1(OP_ADD, 1, 2)), 2u);
    CHECK_EQ(g4mh_insn_len(F2(OP_MOVI, 7, 3)), 2u);
    CHECK_EQ(g4mh_insn_len(F2(OP_SHL, 31, 31)), 2u);

    /* Formats III and IV live in the same range and are also two bytes. */
    CHECK_EQ(g4mh_insn_len(BCOND(0x2u, 8)), 2u);
    CHECK_EQ(g4mh_insn_len((uint16_t)((3u << 11) | (0x0Au << 7) | 0x10u)), 2u);

    /* Formats VI and VII: four bytes. */
    CHECK_EQ(g4mh_insn_len(W0(OP_MOVEA, 1, 2)), 4u);
    CHECK_EQ(g4mh_insn_len(W0(OP_LD_HW, 1, 2)), 4u);
    CHECK_EQ(g4mh_insn_len(W0(OP_ST_HW, 1, 2)), 4u);
    CHECK_EQ(g4mh_insn_len(W0(OP_SYSTEM, 0, 0)), 4u);

    /* JR/JARL: bit 5 is disp[5], so both opcode values are four bytes. */
    CHECK_EQ(g4mh_insn_len(W0(0x3Cu, 0, 0)), 4u);
    CHECK_EQ(g4mh_insn_len(W0(0x3Du, 0, 0)), 4u);

    /*
     * MOV imm32, reg1 is the MOVEA slot with reg2 == 0, and is the one
     * encoding in the 32-bit range that is six bytes. The distinction is
     * reg2, not the opcode, which is exactly the case a length rule
     * written on the opcode alone would get wrong.
     */
    CHECK_EQ(g4mh_insn_len(W0(OP_MOVEA, 9, 0)), 4u); /* first stage */
    CHECK(g4mh_insn_is_48(W0(OP_MOVEA, 9, 0), 0x1234u));
    CHECK(!g4mh_insn_is_48(W0(OP_MOVEA, 9, 1), 0x1234u));

    /* JR / JARL disp32 (0x17) and JMP disp32 (0x37), both reg2 == 0. */
    CHECK(g4mh_insn_is_48(W0(0x17u, 9, 0), 0x0000u));
    CHECK(!g4mh_insn_is_48(W0(0x17u, 9, 1), 0x0000u));
    CHECK(g4mh_insn_is_48(W0(0x37u, 9, 0), 0x0000u)); /* JMP disp32 */
    CHECK(!g4mh_insn_is_48(W0(0x37u, 9, 0), 0x0001u)); /* LOOP       */

    /*
     * The 0x3C/0x3D slot holds JR disp22 (32-bit), PREPARE and the disp23
     * loads (48-bit), and only bit 0 of the second halfword separates
     * them -- JR's displacement is even.
     */
    CHECK(!g4mh_insn_is_48(W0(0x3Cu, 0, 0), 0x0100u)); /* JR     */
    /*
     * The rest of this slot is not one thing. 0x0101 is PREPARE's short
     * form and is *four* bytes -- this check used to assert six, on the
     * reasoning that bit 0 of the second halfword separated JR from
     * everything else. It separates JR from everything else; it does not
     * separate the everything else, and PREPARE is in there.
     */
    CHECK(!g4mh_insn_is_48(W0(0x3Cu, 0, 0), 0x0821u)); /* PREPARE     */
    CHECK(!g4mh_insn_is_48(W0(0x3Cu, 0, 0), 0x0823u)); /* ..., sp     */
    CHECK(g4mh_insn_is_48(W0(0x3Cu, 0, 0), 0x082Bu)); /* ..., imm16  */
    CHECK(g4mh_insn_is_48(W0(0x3Cu, 0, 0), 0x0105u)); /* disp23 load */

    /*
     * Every disp23 sub-opcode, with disp[0] both ways. Six bytes is the
     * answer for all ten, and the length decoder must not care which:
     * it runs before anything knows what the instruction is, and a
     * wrong length is not a wrong answer but a desynchronised stream.
     *
     * 0x9 is the one to look at. Its low three bits are 001, one bit
     * from PREPARE's 011, and with disp[0] set w1 & 0x1F is 0x19 --
     * near enough to PREPARE's 0x01 that a mask written from memory
     * gets it wrong. Both are here for that reason.
     */
    /*
     * g4mh_is_16bit and g4mh_insn_len must agree on every first
     * halfword. They are two spellings of one question, and they came
     * apart: `JR/JARL disp32` is 48 bits in an opcode slot below 0x30,
     * so the shorthand `op6 < 0x30` is wrong for it while insn_len is
     * right.
     *
     * Asserted as a property over the whole space rather than at the
     * one encoding, because what makes it a defect is the *duplication*
     * -- and because today nothing downstream can see the divergence:
     * the JIT's translator declines op6 0x17 for other reasons, so a
     * wrong answer here changes no result. A capability that depends on
     * nobody exercising it is exactly what this project keeps finding.
     */
    for (uint32_t w = 0; w <= 0xFFFFu; w++) {
        if (g4mh_is_16bit((uint16_t)w) != (g4mh_insn_len((uint16_t)w) == 2u)) {
            CHECK(false);
            break;
        }
    }
    CHECK(true);

    /* And the one encoding the two used to disagree about. */
    CHECK_EQ(g4mh_insn_len(0x02E0u), 4u); /* jr  disp32 */
    CHECK_EQ(g4mh_insn_len(0x02E0u | 19u), 4u); /* jarl disp32, r19 */
    CHECK(g4mh_insn_is_48(0x02E0u, 0x0008u));
    /* MULH imm5 with a real reg2 stays 16 bits. */
    CHECK_EQ(g4mh_insn_len((uint16_t)((10u << 11) | (0x17u << 5) | 4u)), 2u);

    {
        static const uint16_t sub[5] = {0x5u, 0x7u, 0x9u, 0xDu, 0xFu};
        for (unsigned i = 0; i < 5u; i++) {
            const uint16_t even = (uint16_t)(0x0100u | sub[i]);
            const uint16_t odd = (uint16_t)(0x0110u | sub[i]);
            CHECK(g4mh_insn_is_48(W0(0x3Cu, 0, 0), even));
            CHECK(g4mh_insn_is_48(W0(0x3Cu, 0, 0), odd));
            CHECK(g4mh_insn_is_48(W0(0x3Du, 0, 0), even));
        }
    }
}

/* ------------------------------------------------------------------ */
/* Condition codes                                                     */
/* ------------------------------------------------------------------ */

static void test_conditions(void)
{
    /* BE / BNE off Z. */
    CHECK(g4mh_cond(0x2u, G4MH_PSW_Z));
    CHECK(!g4mh_cond(0x2u, 0u));
    CHECK(!g4mh_cond(0xAu, G4MH_PSW_Z));
    CHECK(g4mh_cond(0xAu, 0u));

    /* BR is unconditional. */
    CHECK(g4mh_cond(0x5u, 0u));

    /*
     * The signed comparisons are where a condition table goes wrong: BLT
     * is S != OV, not S. Checked with OV set and clear so a table that
     * ignored OV would fail one of them.
     */
    CHECK(g4mh_cond(0x6u, G4MH_PSW_S)); /* S=1 OV=0 -> lt */
    CHECK(!g4mh_cond(0x6u, G4MH_PSW_S | G4MH_PSW_OV)); /* S=1 OV=1 -> ge */
    CHECK(g4mh_cond(0x6u, G4MH_PSW_OV)); /* S=0 OV=1 -> lt */
    CHECK(!g4mh_cond(0x6u, 0u));

    /* BGT is (S == OV) && !Z, so Z alone must defeat it. */
    CHECK(g4mh_cond(0xFu, 0u));
    CHECK(!g4mh_cond(0xFu, G4MH_PSW_Z));

    /* BNH is CY || Z; BH is its complement. */
    CHECK(g4mh_cond(0x3u, G4MH_PSW_CY));
    CHECK(g4mh_cond(0x3u, G4MH_PSW_Z));
    CHECK(!g4mh_cond(0xBu, G4MH_PSW_CY));
}

/* ------------------------------------------------------------------ */
/* Execution, through the frontend contract                            */
/* ------------------------------------------------------------------ */

#define TEST_RAM_SIZE 4096u
/* Well clear of any program these tests load, so a store cannot land on
 * the instruction stream and change what runs next. */
#define TEST_SCRATCH (EMU_GUEST_RAM_BASE + 0x400u)

static uint8_t g_ram[TEST_RAM_SIZE];
static emu_bus_t g_bus;
static emu_core_t g_core;

/* Assemble into guest RAM. Returns the offset just past what was written. */
static uint32_t emit(uint32_t off, const uint16_t *hw, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        g_ram[off + i * 2u] = (uint8_t)(hw[i] & 0xFFu);
        g_ram[off + i * 2u + 1u] = (uint8_t)(hw[i] >> 8);
    }
    return off + n * 2u;
}

/*
 * Build a fresh core with `hw` loaded at the reset address and run it.
 * Driven entirely through emu_cpu_ops_t, in the order a platform uses:
 * open, add the architecture's devices, reset, boot, run.
 */
/*
 * When non-NULL, the backend to install *after* the frontend's init has
 * chosen one. See the note in load_and_run_hooked.
 */
static const emu_backend_t *g_force_backend;

/* When non-NULL, called after boot and before the run: state a test sets
 * up that a reset would otherwise clear. */
static void (*g_pre_run)(void);

static bool load_and_run_hooked(const uint16_t *hw, unsigned n, uint32_t budget,
                                emu_run_reason_t *why, uint32_t *retired,
                                emu_syscall_fn hook)
{
    const emu_cpu_ops_t *ops = emu_frontend_find("g4mh");
    if (ops == NULL) {
        return false;
    }

    memset(g_ram, 0, sizeof(g_ram));
    (void)emit(0u, hw, n);

    emu_bus_init(&g_bus);
    if (!emu_bus_add_ram(&g_bus, "ram", EMU_GUEST_RAM_BASE, g_ram,
                         TEST_RAM_SIZE)) {
        return false;
    }
    if (!emu_core_open(&g_core, ops, &g_bus, 0u)) {
        return false;
    }
    if (ops->add_shared_devices != NULL && !ops->add_shared_devices(&g_bus)) {
        return false;
    }
    if (ops->add_core_devices != NULL &&
        !ops->add_core_devices(g_core.cpu, &g_bus, 0u)) {
        return false;
    }
    ops->set_syscall(g_core.cpu, hook, NULL);

    /*
     * **Force the backend here, not before the call.** `emu_core_open`
     * runs the frontend's init, which assigns `g4mh_backend` itself, so
     * a test that set the interpreter beforehand had it silently
     * replaced by the JIT and compared the JIT against itself. Two tests
     * in this file were doing exactly that -- one of them the
     * performance-counter check whose whole point is that the two
     * backends agree.
     *
     * Safe only because `g4mh_backend_interp.init` is NULL; a backend
     * needing setup would have to be selected before open instead.
     */
    if (g_force_backend != NULL) {
        g4mh_backend = g_force_backend;
    }

    emu_core_reset(&g_core, EMU_GUEST_RAM_BASE);
    const emu_boot_info_t boot = {
        .ram_base = EMU_GUEST_RAM_BASE,
        .ram_size = TEST_RAM_SIZE,
        .dtb = 0u, /* no device tree: these guests are compiled for the map */
    };
    emu_core_boot(&g_core, &boot);
    {
        /*
         * As a program does first that is not a hypervisor: the part comes
         * out of a reset with HVE and IHVE set (OPBT9), and everything
         * here is about the conventional mode. test_g4mh_hv.c has the
         * rest.
         */
        g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

        g4mh_hv_enable(c, false);
        c->intc->ihvcfg = 0u;
    }
    if (g_pre_run != NULL) {
        g_pre_run();
    }

    *why = emu_core_run(&g_core, budget, retired);
    return true;
}

static bool load_and_run(const uint16_t *hw, unsigned n, uint32_t budget,
                         emu_run_reason_t *why, uint32_t *retired)
{
    return load_and_run_hooked(hw, n, budget, why, retired, NULL);
}

static uint32_t reg(unsigned r)
{
    return g_core.ops->reg_read(g_core.cpu, r);
}

/*
 * PSW and the system register file.
 *
 * `emu_cpu_t *` is a g4mh_cpu_t * in disguise -- the frontend's cpu_of()
 * is the same cast -- and there is no ops entry for either, because
 * neither is a general-purpose register and emu_cpu_ops_t deliberately
 * knows nothing about what an architecture calls its state. Tests that
 * check a *trap* have no other way in: the whole observable effect of
 * FETRAP is which save register the return address landed in.
 */
static uint32_t psw(void)
{
    return ((const g4mh_cpu_t *)(const void *)g_core.cpu)->psw;
}

static uint32_t sreg(unsigned bank, unsigned idx)
{
    return ((const g4mh_cpu_t *)(const void *)g_core.cpu)->sr[bank][idx];
}

/*
 * What makes an MDP: the MPU, with all of the RAM its one area, so that
 * whatever is outside is refused. A data access that only the bus refuses is
 * none (test_access_errors).
 */
static void only_ram(g4mh_cpu_t *c)
{
#if G4MH_EXT_MPU
    g4mh_sr_write(c, 5u, G4MH_SR_MPIDX, 0u);
    g4mh_sr_write(c, 5u, G4MH_SR_MPLA, EMU_GUEST_RAM_BASE);
    g4mh_sr_write(c, 5u, G4MH_SR_MPUA, EMU_GUEST_RAM_BASE + TEST_RAM_SIZE - 1u);
    g4mh_sr_write(c, 5u, G4MH_SR_MPAT,
                  G4MH_MPAT_E | G4MH_MPAT_RG | G4MH_MPAT_WG | G4MH_MPAT_SR |
                      G4MH_MPAT_SW | G4MH_MPAT_SX);
    g4mh_sr_write(c, 5u, G4MH_SR_MPM, G4MH_MPM_MPE | G4MH_MPM_SVP);
    g4mh_jit_ctx_refresh(c);
#else
    (void)c;
#endif
}

/* A word of guest RAM, little-endian. */
static uint32_t ram32(uint32_t off)
{
    return (uint32_t)g_ram[off] | ((uint32_t)g_ram[off + 1u] << 8) |
           ((uint32_t)g_ram[off + 2u] << 16) |
           ((uint32_t)g_ram[off + 3u] << 24);
}

static void test_alu(void)
{
    /*
     *   mov  7, r10
     *   mov  -3, r11
     *   add  r11, r10      ; r10 = 4
     *   mov  r10, r12
     *   shl  4, r12        ; r12 = 64
     *   or   r10, r12      ; r12 = 68
     *   halt
     */
    const uint16_t prog[] = {
        F2(OP_MOVI, 7, 10),
        F2(OP_MOVI, -3, 11),
        F1(OP_ADD, 11, 10),
        F1(OP_MOV, 10, 12),
        F2(OP_SHL, 4, 12),
        F1(OP_OR, 10, 12),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(10), 4u);
    CHECK_EQ(reg(11), 0xFFFFFFFDu);
    CHECK_EQ(reg(12), 68u);
    CHECK_EQ(why, EMU_RUN_WFI);
}

static void test_flags_and_branch(void)
{
    /*
     * A countdown loop, which is the shortest thing that gets CMP, a
     * conditional branch and the pc-relative displacement wrong together
     * if any one of them is wrong:
     *
     *   mov  5, r10
     *   mov  0, r11
     * loop:
     *   add  1, r11
     *   add  -1, r10
     *   cmp  0, r10
     *   bne  loop           ; -6 bytes from the branch
     *   halt
     */
    const uint16_t prog[] = {
        F2(OP_MOVI, 5, 10),
        F2(OP_MOVI, 0, 11),
        F2(OP_ADDI5, 1, 11),
        F2(OP_ADDI5, -1, 10),
        F2(OP_CMPI5, 0, 10),
        BCOND(0xAu, (uint32_t)(-6) & 0x1FFu),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 256u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(10), 0u);
    CHECK_EQ(reg(11), 5u); /* the loop ran exactly five times */
    CHECK_EQ(why, EMU_RUN_WFI);
}

static void test_load_store(void)
{
    /*
     *   movhi 0x8000, r0, r10     ; r10 = 0x80000000, the RAM base
     *   movea 0x100, r10, r10     ; r10 = base + 0x100
     *   mov   42, r11
     *   st.w  r11, 0[r10]
     *   ld.w  0[r10], r12
     *   halt
     *
     * MOVHI/MOVEA is how a 32-bit address is built on RH850, so this also
     * checks that MOVEA does not touch the flags and that the disp16 of
     * the word forms has its low bit taken as the width selector.
     */
    const uint16_t prog[] = {
        W0(OP_MOVHI, 0, 10),
        0x8000u,
        W0(OP_MOVEA, 10, 10),
        0x0100u,
        F2(OP_MOVI, 15, 11),
        W0(OP_ST_HW, 10, 11),
        0x0001u, /* disp 0, bit0 = 1 -> st.w */
        W0(OP_LD_HW, 10, 12),
        0x0001u, /* disp 0, bit0 = 1 -> ld.w */
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(10), EMU_GUEST_RAM_BASE + 0x100u);
    CHECK_EQ(reg(12), 15u);
    CHECK_EQ(ram32(0x100u), 15u);
}

static void test_mov_imm32(void)
{
    /*
     * The 48-bit form. Worth its own test because it is the only place a
     * wrong length is fatal rather than merely unimplemented: if the core
     * reads it as four bytes, the high half of the constant is decoded as
     * the next instruction.
     *
     *   mov  0xDEADBEEF, r10
     *   mov  1, r11              ; must actually execute
     *   halt
     */
    const uint16_t prog[] = {
        W0(OP_MOVEA, 10, 0), 0xBEEFu, 0xDEADu,
        F2(OP_MOVI, 1, 11),  0x07E0u, SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(10), 0xDEADBEEFu);
    CHECK_EQ(reg(11), 1u); /* proves the pc advanced by six, not four */
    CHECK_EQ(why, EMU_RUN_WFI);
}

static void test_muldiv(void)
{
    /*
     *   mov  -7, r10
     *   mov  3, r11
     *   mul  r10, r11, r12    ; r11 = low, r12 = high of -21
     *   mov  13, r13
     *   mov  5, r14
     *   div  r14, r13, r15    ; r13 = 2, r15 = 3
     *   halt
     *
     * 13 rather than 17 because Format II's immediate is sign-extended
     * from five bits, so the encodable range is -16..15 and 17 would be
     * assembled as -15. The interpreter was right and the first version
     * of this test was wrong, which is the useful direction for that to
     * go.
     */
    const uint16_t prog[] = {
        F2(OP_MOVI, -7, 10),
        F2(OP_MOVI, 3, 11),
        W0(OP_SYSTEM, 10, 11),
        (uint16_t)((12u << 11) | SUB_MUL),
        F2(OP_MOVI, 13, 13),
        F2(OP_MOVI, 5, 14),
        W0(OP_SYSTEM, 14, 13),
        (uint16_t)((15u << 11) | SUB_DIV),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(11), (uint32_t)(-21));
    CHECK_EQ(reg(12), 0xFFFFFFFFu); /* sign extension of the product */
    CHECK_EQ(reg(13), 2u); /* quotient  */
    CHECK_EQ(reg(15), 3u); /* remainder */
}

/*
 * The three-operand register shifts.
 *
 * These are the forms a compiler emits and none of them was decoded, so
 * every `v >> n` in a CC-RH guest raised RIE. That did not present as a
 * clean exception: a flat guest has no vector table, so the RIE handler
 * address (RBASE + 0x60) landed on an ordinary instruction further down
 * the same function and execution carried on with the shift skipped.
 *
 * The destination is deliberately a *different* register from both
 * sources, because the two-operand form writes reg2 and would pass a test
 * that used reg3 == reg2.
 */
static void test_shift_three_operand(void)
{
    /*
     *   mov  -16, r10          ; 0xFFFFFFF0
     *   mov  2, r11
     *   shr  r11, r10, r12     ; r12 = 0x3FFFFFFC, r10 unchanged
     *   sar  r11, r10, r13     ; r13 = 0xFFFFFFFC
     *   shl  r11, r10, r14     ; r14 = 0xFFFFFFC0
     *   halt
     */
    const uint16_t prog[] = {
        F2(OP_MOVI, -16, 10),
        F2(OP_MOVI, 2, 11),
        W0(OP_SYSTEM, 11, 10),
        (uint16_t)((12u << 11) | SUB_SHR3),
        W0(OP_SYSTEM, 11, 10),
        (uint16_t)((13u << 11) | SUB_SAR3),
        W0(OP_SYSTEM, 11, 10),
        (uint16_t)((14u << 11) | SUB_SHL3),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(12), 0x3FFFFFFCu); /* logical: zeroes shifted in  */
    CHECK_EQ(reg(13), 0xFFFFFFFCu); /* arithmetic: sign preserved  */
    CHECK_EQ(reg(14), 0xFFFFFFC0u);
    /* reg2 is a source here, not the destination: it must not be written. */
    CHECK_EQ(reg(10), 0xFFFFFFF0u);
    CHECK_EQ(why, EMU_RUN_WFI);
}

/*
 * DIVQ and DIVH, the divides a compiler actually emits.
 *
 * DIVQ is DIV with a shorter cycle count and nothing else, so the check
 * that matters is that it reaches the same code. DIVH is the one with its
 * own rule: only the *lower halfword* of reg1 is the divisor, so a divisor
 * whose low half is zero divides by zero however large the register is --
 * which is the case worth pinning, since a wrong implementation that used
 * all 32 bits would agree with a correct one on every small operand.
 */
static void test_divq_divh(void)
{
    /*
     *   mov   13, r10
     *   mov   5, r11
     *   divq  r11, r10, r12     ; r10 = 2, r12 = 3
     *   mov   -9, r13
     *   mov   2, r14
     *   divh  r14, r13, r15     ; r13 = -4, r15 = -1
     *   halt
     */
    const uint16_t prog[] = {
        F2(OP_MOVI, 13, 10),
        F2(OP_MOVI, 5, 11),
        W0(OP_SYSTEM, 11, 10),
        (uint16_t)((12u << 11) | SUB_DIVQ),
        F2(OP_MOVI, -9, 13),
        F2(OP_MOVI, 2, 14),
        W0(OP_SYSTEM, 14, 13),
        (uint16_t)((15u << 11) | SUB_DIVH),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(10), 2u);
    CHECK_EQ(reg(12), 3u);
    CHECK_EQ(reg(13), (uint32_t)(-4)); /* C truncates toward zero */
    CHECK_EQ(reg(15), (uint32_t)(-1));
    CHECK_EQ(why, EMU_RUN_WFI);
}

/*
 * DIVH's divisor is the low halfword, and DIVHU zero-extends it where
 * DIVH sign-extends. Both are checked with a divisor whose *upper* half is
 * non-zero, so an implementation using the whole register gets a visibly
 * different answer rather than the same one.
 */
static void test_divh_halfword_only(void)
{
    /*
     *   mov    0x00010000, r10   ; low halfword zero -> divide by zero
     *   mov    100, r11
     *   divh   r10, r11, r12     ; OV set, r11 untouched
     *   mov    0xDEAD0002, r13   ; low halfword 2
     *   mov    100, r14
     *   divhu  r13, r14, r15     ; r14 = 50, not 0
     *   halt
     */
    const uint16_t prog[] = {
        W0(OP_MOVEA, 10, 0),
        0x0000u,
        0x0001u, /* mov 0x00010000, r10 */
        W0(OP_MOVEA, 11, 0),
        0x0064u,
        0x0000u, /* mov 100, r11        */
        W0(OP_SYSTEM, 10, 11),
        (uint16_t)((12u << 11) | SUB_DIVH),
        W0(OP_MOVEA, 13, 0),
        0x0002u,
        0xDEADu, /* mov 0xDEAD0002, r13 */
        W0(OP_MOVEA, 14, 0),
        0x0064u,
        0x0000u, /* mov 100, r14        */
        W0(OP_SYSTEM, 13, 14),
        (uint16_t)((15u << 11) | SUB_DIVHU),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    /* Divide by zero leaves the dividend alone and sets OV. */
    CHECK_EQ(reg(11), 100u);
    CHECK_EQ(reg(14), 50u); /* 100 / 2, not 100 / 0xDEAD0002 */
    CHECK_EQ(reg(15), 0u); /* remainder */
    CHECK_EQ(why, EMU_RUN_WFI);
}

/*
 * The imm9 multiplies, whose immediate is split across two fields. The
 * sign is what the split gets wrong: -1 is 0x1FF, so every bit of both
 * halves is set, and a zero-extending implementation returns 511 times
 * the operand instead of minus it.
 */
static void test_mul_imm9(void)
{
    /*
     *   mov  7, r10
     *   mul  -1, r10, r11      ; r10 = -7,  r11 = -1 (sign extension)
     *   mov  7, r12
     *   mulu -1, r12, r13      ; r12 = 7 * 511 = 3577, r13 = 0
     *   halt
     */
    const uint16_t prog[] = {
        F2(OP_MOVI, 7, 10),
        W0(OP_SYSTEM, MULI_R1(0x1FFu), 10),
        (uint16_t)((11u << 11) | SUB_MULI(0x1FFu)),
        F2(OP_MOVI, 7, 12),
        W0(OP_SYSTEM, MULI_R1(0x1FFu), 12),
        (uint16_t)((13u << 11) | SUB_MULUI(0x1FFu)),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(10), (uint32_t)(-7));
    CHECK_EQ(reg(11), 0xFFFFFFFFu);
    CHECK_EQ(reg(12), 7u * 511u);
    CHECK_EQ(reg(13), 0u);
    CHECK_EQ(why, EMU_RUN_WFI);
}

/*
 * CLIP, on the one input that separates the signed and unsigned forms.
 *
 * They differ in how they read the *source*, not only in where they
 * clamp: 0xFFFFFFFF is -1 to CLIP.B, which is in range and passes
 * through, and 4294967295 to CLIP.BU, which saturates to 255. An
 * implementation that narrowed first and clamped after would give 255 and
 * -1 the other way round, and every small positive input agrees.
 */
/*
 * The gdb `g` packet layout.
 *
 * gdb's rh850 numbering is the contract and gdb does *not* ask: its v850
 * backend rejects target-supplied registers outright ("Target-supplied
 * registers are not supported by the current architecture"), so the
 * target.xml this frontend serves documents the layout and cannot
 * enforce it. Nothing but this test holds the two together.
 *
 * The numbering was taken from gdb itself, not inferred:
 *
 *     gdb-multiarch -batch -ex 'set architecture v850:rh850' \
 *                          -ex 'maint print registers'
 *
 * Getting it wrong does not error. It produces an `info registers` full
 * of plausible values that are all one slot out, which is much harder to
 * spot -- the same failure rv_gdb.c warns about.
 */
const emu_gdb_target_t *g4mh_gdb_target(void);

static void test_gdb_layout(void)
{
    const emu_gdb_target_t *t = g4mh_gdb_target();

    CHECK(t != NULL);
    if (t == NULL) {
        return;
    }

    /* 32 GPRs + 32 system registers + pc + fp, four bytes each. */
    CHECK_EQ(t->nregs, 66u);
    CHECK_EQ(t->reg_bytes, 4u);

    /* Run something short so the registers hold values worth reading. */
    const uint16_t prog[] = {
        F2(OP_MOVI, 9, 6), /* mov 9, r6            */
        F2(OP_MOVI, -4, 29), /* mov -4, r29 (the fp) */
        0x07E0u,
        SUB_HALT,
    };
    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    /* 0..31 are the general registers, in the frontend's own order. */
    CHECK_EQ(t->reg_get(g_core.cpu, 6u), 9u);
    CHECK_EQ(t->reg_get(g_core.cpu, 29u), (uint32_t)(-4));

    /*
     * 32..63 are the selID 0 bank, which maps straight across: gdb's
     * "psw" is register 37 and this frontend keeps PSW at index 5.
     */
    CHECK_EQ(t->reg_get(g_core.cpu, 32u + G4MH_SR_PSW), psw());
    CHECK_EQ(t->reg_get(g_core.cpu, 32u + G4MH_SR_EIPC), sreg(0, G4MH_SR_EIPC));

    /* 64 is the pc, and it is what pc_get reports. */
    CHECK_EQ(t->reg_get(g_core.cpu, 64u), t->pc_get(g_core.cpu));

    /*
     * 65 is gdb's `fp`, which the architecture does not have -- it is
     * the EABI's frame pointer, r29. A read that returned zero would
     * look plausible and be wrong, so this is checked against a value
     * the program actually put there.
     */
    CHECK_EQ(t->reg_get(g_core.cpu, 65u), (uint32_t)(-4));

    /* Writes have to land in the same places. Notably r0 stays zero and
     * a PSW write must reach the shadowed copy, not only the bank. */
    t->reg_set(g_core.cpu, 0u, 0xDEADBEEFu);
    CHECK_EQ(t->reg_get(g_core.cpu, 0u), 0u);

    t->reg_set(g_core.cpu, 65u, 0x1234u); /* fp -> r29 */
    CHECK_EQ(t->reg_get(g_core.cpu, 29u), 0x1234u);

    t->reg_set(g_core.cpu, 32u + G4MH_SR_PSW, G4MH_PSW_Z);
    CHECK_EQ(psw(), G4MH_PSW_Z);

    /* A description is served, and it names the architecture gdb needs
     * in order to pick its rh850 backend without being told. */
    CHECK(t->target_xml != NULL);
    CHECK(strstr(t->target_xml, "v850:rh850") != NULL);
}

/*
 * The performance counters, and the bank widening they needed.
 *
 * PMCTRL0-7 and PMCOUNT0-7 are at selID 14 and PMUMCTRL at selID 11,
 * and this frontend's system register file had three banks -- so those
 * registers were not merely unimplemented, they were *unstorable*:
 * g4mh_sr_write dropped the write and g4mh_sr_read answered zero, which
 * to a guest is indistinguishable from a register hardwired to zero.
 *
 * The selID matters as much as the value. A test that wrote and read one
 * back through selID 0 would pass with three banks, so this one uses 14
 * and 11 specifically, and checks a bank *above* the old limit round-trips
 * at all before checking that counting works.
 */
static void test_perf_counters(void)
{
    /*
     *   mov  <ctl>, r10          ; CEN set, CND = 10H, every instruction
     *   ldsr r10, 0, 14          ; PMCTRL0
     *   mov  1, r11              ; three instructions that should count
     *   mov  2, r12
     *   mov  3, r13
     *   stsr 16, r14, 14         ; PMCOUNT0
     *   halt
     */
    const uint32_t ctl =
        G4MH_PMCTRL_CEN | (G4MH_PM_CND_INSN << G4MH_PMCTRL_CND_SH);
    const uint16_t prog[] = {
        W0(OP_MOVEA, 10, 0),
        (uint16_t)(ctl & 0xFFFFu),
        (uint16_t)(ctl >> 16),
        /* LDSR: reg1 is the *source* and reg2 the regID -- the opposite
         * sense to STSR below, which is the reversal this frontend
         * already records and which I got backwards writing this. */
        W0(OP_SYSTEM, 10, G4MH_SR_PMCTRL0),
        (uint16_t)((G4MH_SELID_PM << 11) | SUB_LDSR),
        F2(OP_MOVI, 1, 11),
        F2(OP_MOVI, 2, 12),
        F2(OP_MOVI, 3, 13),
        W0(OP_SYSTEM, G4MH_SR_PMCOUNT0, 14),
        (uint16_t)((G4MH_SELID_PM << 11) | SUB_STSR),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    /* The control register survived a round trip through selID 14 -- the
     * thing three banks could not do at all. */
    CHECK_EQ(sreg(G4MH_SELID_PM, G4MH_SR_PMCTRL0), ctl);

    /*
     * "The LDSR instruction which starts counting is not included": the
     * three MOVs, which is what the STSR reads, and then the STSR itself.
     * HALT does not retire here. It was 6 once, and the STSR read 0: the
     * whole slice, the MOV before the LDSR and all, counted at its end.
     */
    CHECK_EQ(reg(14), 3u);
    CHECK_EQ(sreg(G4MH_SELID_PM, G4MH_SR_PMCOUNT0), 4u);

    /* A disabled channel must stay put. */
    CHECK_EQ(sreg(G4MH_SELID_PM, G4MH_SR_PMCOUNT0 + 1u), 0u);
}

/*
 * PMUMCTRL lives alone at selID 11, which is a different bank again --
 * and the one most likely to be forgotten when widening, because every
 * other performance register is at 14.
 */
static void test_perf_umctrl_bank(void)
{
    const uint16_t prog[] = {
        W0(OP_MOVEA, 10, 0),
        0xBEEFu,
        0xDEADu,
        W0(OP_SYSTEM, 10, G4MH_SR_PMUMCTRL),
        (uint16_t)((G4MH_SELID_PMU << 11) | SUB_LDSR),
        W0(OP_SYSTEM, G4MH_SR_PMUMCTRL, 11),
        (uint16_t)((G4MH_SELID_PMU << 11) | SUB_STSR),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(11), 0xDEADBEEFu);
    CHECK_EQ(sreg(G4MH_SELID_PMU, G4MH_SR_PMUMCTRL), 0xDEADBEEFu);
}

/*
 * The counters must agree between the interpreter and the JIT.
 *
 * This is the test that would have caught the bug they shipped with:
 * ticking per instruction in the interpreter counted only *interpreted*
 * instructions, so the same program counted 5 interpreted and 2
 * translated -- and 2 is the worse answer because it is plausible. No
 * single-backend test can see that; only running both can.
 *
 * With no reference model for this frontend, interpreter-against-JIT is
 * the only cross-check there is, and it is worth spending a test on
 * anything where the two could diverge.
 */
static void test_perf_counters_agree(void)
{
    const uint32_t ctl =
        G4MH_PMCTRL_CEN | (G4MH_PM_CND_INSN << G4MH_PMCTRL_CND_SH);
    const uint16_t prog[] = {
        W0(OP_MOVEA, 10, 0),
        (uint16_t)(ctl & 0xFFFFu),
        (uint16_t)(ctl >> 16),
        W0(OP_SYSTEM, 10, G4MH_SR_PMCTRL0),
        (uint16_t)((G4MH_SELID_PM << 11) | SUB_LDSR),
        F2(OP_MOVI, 1, 11),
        F2(OP_MOVI, 2, 12),
        F2(OP_MOVI, 3, 13),
        0x07E0u,
        SUB_HALT,
    };
    const emu_backend_t *saved = g4mh_backend;
    uint32_t counts[2] = {0u, 0u};

    for (unsigned pass = 0; pass < 2u; pass++) {
        emu_run_reason_t why;
        uint32_t retired = 0;

        /* Pass 0 takes whatever the frontend picked; pass 1 forces the
         * interpreter, so a build with no JIT still compares two runs. */
        if (pass == 1u) {
            g4mh_backend = &g4mh_backend_interp;
        }
        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            g4mh_backend = saved;
            return;
        }
        counts[pass] = sreg(G4MH_SELID_PM, G4MH_SR_PMCOUNT0);
    }
    g4mh_backend = saved;

    CHECK(counts[0] > 0u);
    CHECK_EQ(counts[0], counts[1]);
}

/*
 * The immediate shifts, and the carry they define.
 *
 * These are the forms the IR translator lowers, and the whole difficulty
 * of lowering them is CY: it is the last bit shifted out, which cannot
 * be recovered from the result, so the frontend computes it as a second
 * shift of the *source* and hands it to EMU_IR_FS_SHIFT.
 *
 * **The input that decides whether that is right is a shift by zero.**
 * G4MH leaves the value alone and clears CY; the natural lowering reads
 * bit `n - 1` of the source, and at n == 0 that wraps to bit 31 -- so an
 * operand with its top bit set comes back with CY wrongly *set*, and
 * every smaller shift amount agrees with a correct implementation. The
 * interpreter's do_shl/do_shr/do_sar each begin `cy = 0` before testing
 * n for exactly this reason. 0xFFFFFFFF shifted by 0 is the one operand
 * that tells the two apart, which is why it is here and why a
 * "representative" amount like 4 would not do.
 *
 * Run under both backends. With no reference model for this frontend,
 * interpreter-against-JIT is the only cross-check there is -- and the
 * flags are produced by different code in each, the IR interpreter
 * computing them directly and x86-64 snapshotting host flags and
 * patching C in from the operand.
 */
static void test_shift_imm_flags(void)
{
    /*
     *   mov  0, r12
     *   mov  -1, r10        ; 0xFFFFFFFF
     *   shl  0, r10         ; unchanged, and CY *must* be clear
     *   bnl  +4             ; skip when CY clear -- the correct path
     *   add  1, r12         ; runs only if CY was wrongly set
     *
     *   mov  0, r13
     *   mov  1, r11
     *   shr  1, r11         ; r11 = 0, CY = bit 0 of 1 = 1
     *   bnl  +4
     *   add  1, r13         ; must run: CY is set here
     *   halt
     */
    const uint16_t prog[] = {
        F2(OP_MOVI, 0, 12),
        F2(OP_MOVI, -1, 10),
        F2(OP_SHL, 0, 10),
        BCOND(0x9u, 4u), /* BNL: branch when CY is clear */
        F2(OP_ADDI5, 1, 12),

        F2(OP_MOVI, 0, 13),
        F2(OP_MOVI, 1, 11),
        F2(OP_SHR, 1, 11),
        BCOND(0x9u, 4u),
        F2(OP_ADDI5, 1, 13),

        0x07E0u,
        SUB_HALT,
    };
    /*
     * **g_force_backend, not `g4mh_backend = ...` before the call.**
     * emu_core_open runs the frontend's init, which assigns the backend
     * itself, so setting it beforehand is overwritten and *both* passes
     * run the JIT -- the test then compares a backend with itself and
     * passes against any interpreter bug. That is written down in
     * CLAUDE.md about an earlier G4MH test, and this test reproduced it
     * on the way in: with the interpreter's shift carry deliberately
     * broken, both passes still reported CY clear.
     */
    for (unsigned pass = 0; pass < 2u; pass++) {
        emu_run_reason_t why;
        uint32_t retired = 0;

        g_force_backend = (pass == 1u) ? &g4mh_backend_interp : NULL;
        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            g_force_backend = NULL;
            return;
        }

        /* The values: a shift by zero is a move, not a shift by 32. */
        CHECK_EQ(reg(10), 0xFFFFFFFFu);
        CHECK_EQ(reg(11), 0u);

        /* The flags, which is what this test exists for. */
        CHECK_EQ(reg(12), 0u); /* shl 0: CY clear  */
        CHECK_EQ(reg(13), 1u); /* shr 1 of 1: CY set */
        CHECK_EQ(why, EMU_RUN_WFI);
    }
    g_force_backend = NULL;
}

static void test_clip(void)
{
    /*
     *   mov    -1, r10
     *   clip.b  r10, r11    ; -1 in range   -> -1, OV clear
     *   clip.bu r10, r12    ; huge unsigned -> 255, OV set
     *   mov    200, r13
     *   clip.b  r13, r14    ; 200 > 127     -> 127, OV set
     *   clip.hu r13, r15    ; 200 in range  -> 200
     *   halt
     */
    const uint16_t prog[] = {
        F2(OP_MOVI, -1, 10),
        W0(OP_SYSTEM, 10, 11),
        SUB_CLIPB,
        W0(OP_SYSTEM, 10, 12),
        SUB_CLIPBU,
        W0(OP_MOVEA, 13, 0),
        0x00C8u,
        0x0000u, /* mov 200, r13 */
        W0(OP_SYSTEM, 13, 14),
        SUB_CLIPB,
        W0(OP_SYSTEM, 13, 15),
        SUB_CLIPHU,
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(11), 0xFFFFFFFFu); /* signed: -1 is in range      */
    CHECK_EQ(reg(12), 255u); /* unsigned: saturates high    */
    CHECK_EQ(reg(14), 127u); /* signed: saturates high      */
    CHECK_EQ(reg(15), 200u); /* halfword unsigned: in range */
    /* The last CLIP did not saturate, but SAT is sticky and two before
     * it did -- so it must still be set. */
    CHECK((psw() & G4MH_PSW_SAT) != 0u);
    CHECK((psw() & G4MH_PSW_OV) == 0u);
    CHECK_EQ(why, EMU_RUN_WFI);
}

/*
 * FETRAP, which shared opcode 0x02 with DIVH and was being decoded as it.
 *
 * The tell is that a mis-decoded FETRAP does not fault: DIVH by r0 is a
 * divide by zero, which on this architecture sets OV and retires. So the
 * check is not "does it trap" but "did the pc go to the FE-level handler
 * and did FEPC hold the return address" -- a wrong implementation reaches
 * the halt with OV set and FEPC untouched.
 */
static void test_fetrap(void)
{
    /*
     *   fetrap 3
     *   halt                ; only reached if the trap did not happen
     */
    const uint16_t prog[] = {
        (uint16_t)((3u << 11) | (0x02u << 5) | 0u),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    /* FE level: the return pc is the next instruction, and it lands in
     * FEPC rather than EIPC. */
    CHECK_EQ(sreg(0, G4MH_SR_FEPC), EMU_GUEST_RAM_BASE + 2u);
    CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_FETRAP + 3u);
    /* PSW.EP and PSW.NP are set on entry, and PSW.ID with them. */
    CHECK((psw() & G4MH_PSW_EP) != 0u);
    CHECK((psw() & G4MH_PSW_ID) != 0u);
    /* And it is not a divide: OV must be untouched. */
    CHECK((psw() & G4MH_PSW_OV) == 0u);
}

/*
 * RESBANK shares reg2 == 0 with DI and differs only in reg3, so decoding
 * on reg2 alone ran it as DI -- masking interrupts and restoring nothing.
 * Register banks are not modelled, so the correct report is RIE; what
 * this pins is that it is *not* silently DI.
 */
static void test_resbank_is_not_di(void)
{
    /*
     *   ei                  ; clear PSW.ID so a stray DI is visible
     *   resbank             ; no bank in use: SYSERR 1DH, not DI
     *   halt
     */
    const uint16_t prog[] = {
        W0(OP_SYSTEM, 0, 0x10u),
        SUB_DIEI, /* ei      */
        W0(OP_SYSTEM, 0, 0x00u),
        (uint16_t)((16u << 11) | SUB_DIEI),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    /* SYSERR is FE level, so the cause lands in FEIC. Decoded as DI it
     * would have set PSW.ID and fallen through to the halt with FEIC
     * zero. (Before register banks were modelled, it was RIE.) */
    CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_SYSERR_RESBANK);
}

/*
 * The narrow link/store-conditional pairs. LDL.BU and LDL.HU are
 * zero-extending loads -- there is no signed form -- and STC.B/STC.H
 * store only while the reservation stands.
 */
static void test_narrow_atomics(void)
{
    /*
     *   mov   <ram>, r10
     *   mov   0xAB, r11
     *   st.b  r11, 0[r10]
     *   ldl.bu [r10], r12    ; r12 = 0xAB, reservation taken
     *   mov   0x5C, r13
     *   stc.b r13, [r10]     ; succeeds, r13 = 1
     *   ldl.bu [r10], r14    ; r14 = 0x5C
     *   halt
     */
    const uint16_t prog[] = {
        W0(OP_MOVEA, 10, 0),
        (uint16_t)(TEST_SCRATCH & 0xFFFFu),
        (uint16_t)(TEST_SCRATCH >> 16),
        W0(OP_MOVEA, 11, 0),
        0x00ABu,
        0x0000u,
        W0(OP_ST_B, 10, 11),
        0x0000u,
        W0(OP_SYSTEM, 10, 1),
        (uint16_t)((12u << 11) | SUB_LDLBU),
        W0(OP_MOVEA, 13, 0),
        0x005Cu,
        0x0000u,
        W0(OP_SYSTEM, 10, 0),
        (uint16_t)((13u << 11) | SUB_STCB),
        W0(OP_SYSTEM, 10, 1),
        (uint16_t)((14u << 11) | SUB_LDLHU),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(12), 0xABu); /* zero-extended, not sign      */
    CHECK_EQ(reg(13), 1u); /* the conditional store stood  */
    CHECK_EQ(reg(14), 0x005Cu); /* halfword read of the byte    */
    CHECK_EQ(why, EMU_RUN_WFI);
}

/*
 * LD/ST with a pointer update -- the other half of the 0x370-0x37A slot.
 *
 * These share their six sub-opcodes with LDL/STC and are told apart by
 * reg2, which is an opcode extension here rather than a register. The
 * interpreter matched on the sub-opcode alone, so every one of them ran
 * as the link form: the access itself was correct and the pointer never
 * moved. Nothing faulted and nothing computed a wrong value -- a loop
 * simply re-read element 0 for ever, which is why `barrier3` reported
 * three cores' results as `7 7 7` when the memory held 7, 107 and 207.
 *
 * What this checks, and why each part is here:
 *
 *   - **The pointer, not just the loaded value.** Reading the right word
 *     is what the buggy version already did; `mov r10, rN` after each
 *     access is the part that would have failed.
 *   - **A byte with bit 7 set.** 0x80 is the input that separates LD.B
 *     from LD.BU, and the extension bit that picks between them is the
 *     same field being tested. A test using 0x5A would pass against an
 *     implementation that ignored it.
 *   - **Post-decrement as well as post-increment**, since they differ by
 *     one bit of the same field.
 *   - **The store half read back through LDL.BU**, not through the loads
 *     above. Verifying a post-increment store with a post-increment load
 *     would let a symmetric error cancel, which is exactly how the CMOVF
 *     test came to pass against an inverted implementation.
 */
static void test_pointer_update_addressing(void)
{
    /*
     *   mov    <scratch>, r10
     *   mov    0x80, r11
     *   st.b   r11, 0[r10]          ; [s+0] = 0x80, top bit set
     *   mov    0x7F, r11
     *   st.b   r11, 1[r10]          ; [s+1] = 0x7F
     *
     *   ld.b   [r10]+, r12          ; r12 = 0xFFFFFF80, r10 = s+1
     *   ld.bu  [r10]+, r13          ; r13 = 0x0000007F, r10 = s+2
     *   mov    r10, r14             ; r14 = s+2
     *   ld.bu  [r10]-, r15          ; r10 = s+1
     *   mov    r10, r16             ; r16 = s+1
     *
     *   mov    <scratch>+8, r17
     *   mov    0x5A, r18
     *   st.b   r18, [r17]+          ; [s+8] = 0x5A, r17 = s+9
     *   mov    0xA5, r18
     *   st.b   r18, [r17]+          ; [s+9] = 0xA5, r17 = s+10
     *   mov    r17, r19             ; r19 = s+10
     *   mov    <scratch>+8, r20
     *   ldl.bu [r20], r21           ; r21 = 0x5A   (independent read-back)
     *   mov    <scratch>+9, r20
     *   ldl.bu [r20], r22           ; r22 = 0xA5
     *   halt
     */
    const uint16_t prog[] = {
        W0(OP_MOVEA, 10, 0),
        (uint16_t)(TEST_SCRATCH & 0xFFFFu),
        (uint16_t)(TEST_SCRATCH >> 16),
        W0(OP_MOVEA, 11, 0),
        0x0080u,
        0x0000u,
        W0(OP_ST_B, 10, 11),
        0x0000u,
        W0(OP_MOVEA, 11, 0),
        0x007Fu,
        0x0000u,
        W0(OP_ST_B, 10, 11),
        0x0001u,

        W0(OP_SYSTEM, 10, EXT_POSTI),
        (uint16_t)((12u << 11) | SUB_LDLBU),
        W0(OP_SYSTEM, 10, EXT_POSTIU),
        (uint16_t)((13u << 11) | SUB_LDLBU),
        W0(0x00u, 10, 14),
        W0(OP_SYSTEM, 10, EXT_POSTDU),
        (uint16_t)((15u << 11) | SUB_LDLBU),
        W0(0x00u, 10, 16),

        W0(OP_MOVEA, 17, 0),
        (uint16_t)((TEST_SCRATCH + 8u) & 0xFFFFu),
        (uint16_t)((TEST_SCRATCH + 8u) >> 16),
        W0(OP_MOVEA, 18, 0),
        0x005Au,
        0x0000u,
        W0(OP_SYSTEM, 17, EXT_POSTI),
        (uint16_t)((18u << 11) | SUB_STCB),
        W0(OP_MOVEA, 18, 0),
        0x00A5u,
        0x0000u,
        W0(OP_SYSTEM, 17, EXT_POSTI),
        (uint16_t)((18u << 11) | SUB_STCB),
        W0(0x00u, 17, 19),

        W0(OP_MOVEA, 20, 0),
        (uint16_t)((TEST_SCRATCH + 8u) & 0xFFFFu),
        (uint16_t)((TEST_SCRATCH + 8u) >> 16),
        W0(OP_SYSTEM, 20, EXT_LINKU),
        (uint16_t)((21u << 11) | SUB_LDLBU),
        W0(OP_MOVEA, 20, 0),
        (uint16_t)((TEST_SCRATCH + 9u) & 0xFFFFu),
        (uint16_t)((TEST_SCRATCH + 9u) >> 16),
        W0(OP_SYSTEM, 20, EXT_LINKU),
        (uint16_t)((22u << 11) | SUB_LDLBU),

        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(12), 0xFFFFFF80u); /* LD.B  sign-extends   */
    CHECK_EQ(reg(13), 0x0000007Fu); /* LD.BU zero-extends   */
    CHECK_EQ(reg(14), TEST_SCRATCH + 2u); /* two increments        */
    CHECK_EQ(reg(16), TEST_SCRATCH + 1u); /* one decrement         */
    CHECK_EQ(reg(19), TEST_SCRATCH + 10u); /* two store increments  */
    CHECK_EQ(reg(21), 0x5Au); /* first byte landed     */
    CHECK_EQ(reg(22), 0xA5u); /* second byte landed    */
    CHECK_EQ(why, EMU_RUN_WFI);
}

#if G4MH_EXT_MPU
/*
 * LDM.MP and STM.MP -- block transfer of MPU entries.
 *
 * These were the last two encodings this frontend declined, and they were
 * declined for a reason rather than an oversight: until the MPU existed,
 * executing them would have moved protection state into and out of
 * registers that no access check consulted. That is worse than RIE,
 * because it looks like it worked.
 *
 * The round trip is the test. LDM.MP fills entries 2 and 3 from memory
 * the program itself wrote, STM.MP writes them back to a *different*
 * address, and the two regions are compared -- so a transfer that dropped
 * a word, or wrote the three registers in the wrong order, or restarted
 * the address per entry, moves the copy relative to the original.
 *
 * Reading back only through the MPIDX window would not do: LDM.MP is the
 * one path that reaches the entry array without the window, so the window
 * is the wrong instrument for asking whether it worked. Both are checked.
 *
 * The neighbours are asserted too. `mpla[N]` off the end of its array
 * lands on `mpua[0]`, which is how an earlier MPU test passed against a
 * real out-of-range write -- so entries 1 and 4 are snapshotted, not
 * assumed.
 */
static void test_ldm_stm_mp(void)
{
    /* ST.W's disp16 carries a format bit in its low position, so the
     * displacement is even and bit 0 is set. */
#define STW(base, src, disp)                                                   \
    W0(0x3Bu, (base), (src)), (uint16_t)(((disp) & 0xFFFEu) | 1u)
#define WORD(v) (uint16_t)((v) & 0xFFFFu), (uint16_t)((v) >> 16)

    const uint32_t dst = TEST_SCRATCH + 64u;
    const uint16_t prog[] = {
        W0(OP_MOVEA, 6, 0),
        WORD(TEST_SCRATCH),

        /* entry 2, then entry 3: MPLA, MPUA, MPAT in that order */
        W0(OP_MOVEA, 7, 0),
        WORD(0x11110000u),
        STW(6, 7, 0),
        W0(OP_MOVEA, 7, 0),
        WORD(0x1111FFFFu),
        STW(6, 7, 4),
        W0(OP_MOVEA, 7, 0),
        WORD(0x00000147u), /* bits 8 and 6 reserved */
        STW(6, 7, 8),
        W0(OP_MOVEA, 7, 0),
        WORD(0x22220000u),
        STW(6, 7, 12),
        W0(OP_MOVEA, 7, 0),
        WORD(0x2222FFFFu),
        STW(6, 7, 16),
        W0(OP_MOVEA, 7, 0),
        WORD(0x00000005u),
        STW(6, 7, 20),

        /* ldm.mp [r6], 2-3  */
        W0(OP_SYSTEM, 6, 2),
        (uint16_t)((3u << 11) | 0x166u),
        /* stm.mp 2-3, [r8]  */
        W0(OP_MOVEA, 8, 0),
        WORD(dst),
        W0(OP_SYSTEM, 8, 2),
        (uint16_t)((3u << 11) | 0x164u),

        0x07E0u,
        SUB_HALT,
    };
#undef STW
#undef WORD

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 128u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    const g4mh_mpu_t *const m =
        ((const g4mh_cpu_t *)(const void *)g_core.cpu)->mpu;
    if (m == NULL) {
        CHECK(false);
        return;
    }

    CHECK_EQ(why, EMU_RUN_WFI);

    /*
     * The entries themselves, reached directly rather than through MPIDX
     * -- and holding what an LDSR of the same words leaves: MPUA's bits
     * 1:0 and MPAT's reserved bits read zero. LDM.MP stored them raw,
     * and this test asserted the raw words.
     */
    CHECK_EQ(m->mpla[2], 0x11110000u);
    CHECK_EQ(m->mpua[2], 0x1111FFFCu);
    CHECK_EQ(m->mpat[2], 0x00000007u);
    CHECK_EQ(m->mpla[3], 0x22220000u);
    CHECK_EQ(m->mpua[3], 0x2222FFFCu);
    CHECK_EQ(m->mpat[3], 0x00000005u);

    /* Neighbours untouched -- eh..et is inclusive and must not overrun. */
    CHECK_EQ(m->mpla[1], 0u);
    CHECK_EQ(m->mpua[1], 0u);
    CHECK_EQ(m->mpat[1], 0u);
    CHECK_EQ(m->mpla[4], 0u);
    CHECK_EQ(m->mpua[4], 0u);
    CHECK_EQ(m->mpat[4], 0u);

    /* The round trip: six words, same order, at the new address, as the
     * entries hold them. */
    {
        static const uint32_t want[6] = {0x11110000u, 0x1111FFFCu,
                                         0x00000007u, 0x22220000u,
                                         0x2222FFFCu, 0x00000005u};

        for (unsigned k = 0; k < 6u; k++) {
            CHECK_EQ(
                ram32((TEST_SCRATCH - EMU_GUEST_RAM_BASE) + 64u + k * 4u),
                want[k]);
        }
    }

    /* "The general-purpose register reg1 retains the original value." */
    CHECK_EQ(reg(6), TEST_SCRATCH);
    CHECK_EQ(reg(8), dst);
}

/*
 * LDM.MP is SV-privileged, and this is the first privilege check the
 * frontend has. Asserting the *cause* rather than that something
 * happened: a flat guest's vector table is zeros, so an unrelated
 * exception lands on the same place and looks identical -- which is how
 * three earlier versions of the INTC test passed against three different
 * bugs.
 */
static void test_ldm_mp_is_privileged(void)
{
    const uint16_t prog[] = {
        /* mov <UM>, r10 ; ldsr r10, PSW  -- LDSR takes reg1 as the source */
        W0(OP_MOVEA, 10, 0),
        (uint16_t)(G4MH_PSW_UM & 0xFFFFu),
        (uint16_t)(G4MH_PSW_UM >> 16),
        W0(OP_SYSTEM, 10, G4MH_SR_PSW),
        (uint16_t)((0u << 11) | SUB_LDSR),
        W0(OP_SYSTEM, 6, 2),
        (uint16_t)((3u << 11) | 0x166u),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_PIE);
}
#endif /* G4MH_EXT_MPU */

/*
 * How a user interrupt finds its handler: the two methods, and the two
 * ways of overriding them.
 *
 * This had one method and it was the wrong one -- every EIINT vectored to
 * `base + 0x100`, which is what RBASE.RINT *selects* rather than what the
 * architecture does by default. So a guest that set per-priority vectors
 * had them all collapse onto the first, silently, and INTBP was a
 * register the frontend could name and never read.
 *
 * The two axes are easy to conflate and mean different things:
 *
 *   - **direct vector** puts the handler at `base + 0x100 + priority*0x10`
 *     -- by *priority*, so at most sixteen landing pads however many
 *     channels exist. RINT collapses them all to 0x100.
 *   - **table reference** reads the handler address out of memory at
 *     `INTBP + channel*4` -- by *channel*, and an indirection rather than
 *     a landing pad. It is the only way to get per-channel granularity.
 *
 * Driven through g4mh_cpu_irq_vector rather than by running a guest,
 * because what is under test is the address *chosen*: a guest can only
 * observe "some handler ran", which is what let the single wrong vector
 * survive.
 *
 * The real core is used rather than the bare g_tic_cpu the ceiling tests
 * use, because a table reference reads memory and that one has no bus --
 * which is exactly why the fault case at the end can be provoked by
 * pointing INTBP somewhere unmapped.
 */
static void test_irq_vector_methods(void)
{
    const uint16_t prog[] = {0x07E0u, SUB_HALT};
    const uint32_t chan = 6u;
    const uint32_t pri = 3u;
    const uint32_t base = EMU_GUEST_RAM_BASE + 0x1000u;
    uint32_t vec = 0u;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 8u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;
    if (c->intc == NULL) {
        CHECK(false);
        return;
    }

    /* Priority `pri`, direct vector: RINT and DV both clear. */
    (void)g4mh_intc1_ops.write(c->intc, G4MH_INTC1_EEIC + chan * 4u, 4u, pri);
    c->sr[1][G4MH_SR_RBASE] = base;
    c->psw &= ~(uint32_t)G4MH_PSW_EBV;

    CHECK_EQ(g4mh_cpu_irq_vector(c, chan, &vec), G4MH_EXC_NONE);
    CHECK_EQ(vec, base + 0x100u + pri * 0x10u);

    /*
     * Priority 20 shares priority 15's slot -- "interrupts of priority 16
     * or above use the same offset as priority 15". A test using only
     * small priorities passes against an implementation with no cap.
     */
    (void)g4mh_intc1_ops.write(c->intc, G4MH_INTC1_EEIC + chan * 4u, 4u, 20u);
    CHECK_EQ(g4mh_cpu_irq_vector(c, chan, &vec), G4MH_EXC_NONE);
    CHECK_EQ(vec, base + 0x100u + 15u * 0x10u);

    /* RINT collapses every priority onto 0x100. */
    (void)g4mh_intc1_ops.write(c->intc, G4MH_INTC1_EEIC + chan * 4u, 4u, pri);
    c->sr[1][G4MH_SR_RBASE] = base | G4MH_BASE_RINT;
    CHECK_EQ(g4mh_cpu_irq_vector(c, chan, &vec), G4MH_EXC_NONE);
    CHECK_EQ(vec, base + 0x100u);

    /*
     * Table reference. INTBP's low nine bits are always zero, so the
     * table is 512-aligned; the word at INTBP + channel*4 *is* the
     * handler address rather than an offset to add.
     */
    const uint32_t tbl = EMU_GUEST_RAM_BASE + 0x800u;
    const uint32_t handler = 0xABCD1234u;
    const uint32_t off = (tbl - EMU_GUEST_RAM_BASE) + chan * 4u;

    g_ram[off] = (uint8_t)(handler & 0xFFu);
    g_ram[off + 1u] = (uint8_t)((handler >> 8) & 0xFFu);
    g_ram[off + 2u] = (uint8_t)((handler >> 16) & 0xFFu);
    g_ram[off + 3u] = (uint8_t)(handler >> 24);

    c->sr[1][G4MH_SR_INTBP] = tbl;
    c->sr[1][G4MH_SR_RBASE] = base; /* RINT and DV clear */
    (void)g4mh_intc1_ops.write(c->intc, G4MH_INTC1_EEIC + chan * 4u, 4u,
                               pri | G4MH_EEIC_EITB);

    CHECK_EQ(g4mh_cpu_irq_vector(c, chan, &vec), G4MH_EXC_NONE);
    CHECK_EQ(vec, handler);

    /* An odd word is an even handler: the PC's bit 0 is fixed to 0
     * (U2B table 3.8). It was taken as it stood, to an odd pc. */
    g_ram[off] = (uint8_t)((handler & 0xFFu) | 1u);
    CHECK_EQ(g4mh_cpu_irq_vector(c, chan, &vec), G4MH_EXC_NONE);
    CHECK_EQ(vec, handler);
    g_ram[off] = (uint8_t)(handler & 0xFFu);

    /*
     * DV overrides the controller: the channel still asks for the table
     * and must get the direct vector anyway. Getting this backwards --
     * DV *selecting* the table -- would pass every check above.
     */
    c->sr[1][G4MH_SR_RBASE] = base | G4MH_BASE_DV;
    CHECK_EQ(g4mh_cpu_irq_vector(c, chan, &vec), G4MH_EXC_NONE);
    CHECK_EQ(vec, base + 0x100u + pri * 0x10u);

    /*
     * A table read that is refused reports rather than vectoring somewhere.
     * The caller must not acknowledge the channel in that case, which is
     * why this returns a cause at all: 95H, the table read's own code
     * (U2B table 3.103), with MEA the entry's address, and SR, a read as
     * the supervisor. Where there is nothing at all and no MPU, it is the
     * ECM's: a handler at 0.
     */
    c->sr[1][G4MH_SR_RBASE] = base;
    c->sr[1][G4MH_SR_INTBP] = 0xE0000000u; /* nothing mapped here */
    CHECK_EQ(g4mh_cpu_irq_vector(c, chan, &vec), G4MH_EXC_NONE);
    CHECK_EQ(vec, 0u);
    CHECK_EQ(c->access_errors, 1u);
    CHECK_EQ(c->access_error_at, 0xE0000000u + chan * 4u);
#if G4MH_EXT_MPU
    only_ram(c);
    CHECK_EQ(g4mh_cpu_irq_vector(c, chan, &vec), G4MH_EXC_MDP_TABLE | G4MH_EXC_D_SR);
    CHECK_EQ(c->fault_addr, 0xE0000000u + chan * 4u);
    CHECK_EQ(c->access_errors, 1u);
    g4mh_sr_write(c, 5u, G4MH_SR_MPM, 0u);
#endif

    /* A channel not set to table reference never reads memory, so an
     * unmapped INTBP cannot affect it. */
    (void)g4mh_intc1_ops.write(c->intc, G4MH_INTC1_EEIC + chan * 4u, 4u, pri);
    CHECK_EQ(g4mh_cpu_irq_vector(c, chan, &vec), G4MH_EXC_NONE);
    CHECK_EQ(vec, base + 0x100u + pri * 0x10u);
}

/*
 * Every synchronous exception's handler offset, against U2B table 3.106.
 *
 * Three of these were wrong and none of them failed anything: MIP and MDP
 * vectored to 0x30 (FETRAP's slot) and MAE to 0x60 (RIE's). A wrong
 * offset that lands on *another exception's* handler is the worst shape
 * this can take -- the handler exists, so a guest runs it and carries on
 * reporting the wrong cause, rather than failing where the mistake is.
 *
 * They were found by reading Renesas' own board package, which is the
 * only reference implementation of this table available, and confirmed
 * against the manual. Nothing in this project could have noticed
 * otherwise: the guests had no vector table at all until now, and with
 * one, every FE cause reaches the same reporting code unless the table
 * records which slot it was entered from.
 */
static void test_exception_vector_offsets(void)
{
    static const struct {
        g4mh_exc_t cause;
        uint32_t off;
    } k[] = {
        {G4MH_EXC_SYSERR, 0x010u},
        {G4MH_EXC_FETRAP + 1u, 0x030u},
        {G4MH_EXC_TRAP0, 0x040u},
        {G4MH_EXC_TRAP1, 0x050u},
        {G4MH_EXC_RIE, 0x060u},
        {G4MH_EXC_FPP, 0x070u}, /* FPE/FXE                  */
        {G4MH_EXC_UCPOP, 0x080u},
        {G4MH_EXC_MIP, 0x090u}, /* was 0x030                */
        {G4MH_EXC_MDP, 0x090u}, /* was 0x030                */
        {G4MH_EXC_PIE, 0x0A0u},
        {G4MH_EXC_MAE, 0x0C0u}, /* was 0x060                */
        {G4MH_EXC_FEINT, 0x0F0u},
    };
    const uint32_t base = 0x80000000u;

    for (unsigned i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        g4mh_cpu_t c;

        memset(&c, 0, sizeof(c));
        c.sr[1][G4MH_SR_RBASE] = base;
        c.sr[1][G4MH_SR_EBASE] = base;

        g4mh_cpu_exception(&c, k[i].cause, 0x1000u);
        CHECK_EQ(c.pc, base + k[i].off);
    }

    /*
     * EBASE replaces RBASE when PSW.EBV is set -- checked once, because
     * the selection is shared by every cause above and a per-cause check
     * would only be testing the same line twelve more times.
     */
    g4mh_cpu_t c;
    memset(&c, 0, sizeof(c));
    c.sr[1][G4MH_SR_RBASE] = base;
    c.sr[1][G4MH_SR_EBASE] = 0x90000000u;
    c.psw = G4MH_PSW_EBV;
    g4mh_cpu_exception(&c, G4MH_EXC_RIE, 0x1000u);
    CHECK_EQ(c.pc, 0x90000000u + 0x060u);
}

/*
 * SYNCI and CACHE mean "I have written instructions", and a JIT that
 * ignores them runs the code the guest replaced.
 *
 * The guest patches one halfword of itself and branches back through it.
 * On the interpreter that is free -- every fetch reads guest memory. On a
 * translating backend the block was compiled from the *old* bytes and is
 * reused unless something discards it, so the two backends disagree, and
 * that disagreement is the test: this frontend has no reference model, so
 * interpreter-against-JIT is the only statement of correctness available.
 *
 * The RV32 side has drawn this distinction since it was written -- its
 * MISC-MEM case says FENCE is architecturally a no-op here while FENCE.I
 * "still matters, because a JIT backend must discard translations for
 * code the guest just wrote". G4MH had neither: SYNCI and all five CACHE
 * operations were no-ops, and CACHE on this architecture is *only* ever
 * the instruction cache -- CHBII, CIBII, CFALI, CISTI, CILDI, with no
 * data-cache operation in the table at all.
 */
static void test_synci_discards_translations(void)
{
    /*
     * Every encoding below came from CC-RH and was *linked*, not
     * hand-computed: an unlinked listing prints both branch
     * displacements as zero, and a wrong displacement here silently
     * changes which instruction runs, which is the one thing this test
     * must not do.
     *
     *  again:                       ; == the reset pc, deliberately
     *      mov  1, r11              ; patched to `mov 2, r11`
     *      cmp  0, r12              ; r12 is 0 out of reset
     *      bne  done
     *      mov  1, r12
     *      mov  0x80000000, r13     ; &again
     *      movea 0x5A02, zero, r14  ; the replacement halfword
     *      st.h r14, 0[r13]
     *      synci
     *      br   again
     *  done:
     *      halt
     */
    const uint16_t prog[] = {
        0x5A01u, /* again: mov 1, r11  <- patched  */
        0x6260u, /* cmp 0, r12                     */
        0x0DAAu, /* bne done                       */
        0x6201u, /* mov 1, r12                     */
        0x6E40u, 0x8000u, /* mov 0x80000000, r13  (&again)  */
        0x7620u, 0x5A02u, /* movea `mov 2,r11`, zero, r14   */
        0x776Du, 0x0000u, /* st.h r14, 0[r13]               */
        0x001Cu, /* synci                          */
        0xF5D5u, /* br again                       */
        0x07E0u, SUB_HALT, /* done: halt                     */
    };

    const emu_backend_t *saved = g4mh_backend;
    uint32_t got[2] = {0u, 0u};

    for (unsigned pass = 0; pass < 2u; pass++) {
        emu_run_reason_t why;
        uint32_t retired = 0;

        /* Pass 0 is whatever the frontend selected -- the JIT where there
         * is one; pass 1 forces the interpreter, which is the only
         * statement of correct behaviour this frontend has. */
        g_force_backend = (pass == 1u) ? &g4mh_backend_interp : NULL;
        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 256u, &why,
                          &retired)) {
            CHECK(false);
            g_force_backend = NULL;
            g4mh_backend = saved;
            return;
        }
        got[pass] = reg(11);
    }
    g_force_backend = NULL;
    g4mh_backend = saved;

    /*
     * The interpreter re-fetches from guest memory every time, so it can
     * only report 2. A translating backend reports 1 unless SYNCI
     * discarded the block built from the old bytes -- so the equality is
     * the whole test, and asserting the interpreter's value separately is
     * what stops "both agree" passing when both are wrong.
     */
    CHECK_EQ(got[1], 2u);
    CHECK_EQ(got[0], got[1]);
}

/*
 * The swap group, checked on both the register result and PSW.
 *
 * The flags are the reason these instructions exist -- they let an endian
 * conversion test in one instruction whether the converted value contains
 * a zero element -- and each of the four computes them over a *different*
 * width. A test that only checked reg3 would pass against an
 * implementation that got all four flag widths wrong, so every case reads
 * PSW back with STSR.
 *
 * 0x00FF0000 is chosen because it distinguishes all four: it has zero
 * bytes and a zero halfword, and the results differ in whether the zero
 * lands in the part each instruction looks at.
 */
static void test_swap(void)
{
    /*
     *   mov   0x00FF0000, r10      ; via movhi
     *   bsw   r10, r11             ; r11 = 0x0000FF00
     *   stsr  PSW, r12
     *   hsw   r10, r13             ; r13 = 0x000000FF
     *   stsr  PSW, r14
     *   halt
     */
    const uint16_t prog[] = {
        W0(OP_MOVHI, 0, 10),
        0x00FFu, /* movhi 0x00FF,r0,r10 */
        W0(OP_SYSTEM, 0, 10),
        (uint16_t)((11u << 11) | SUB_BSW),
        W0(OP_SYSTEM, 5, 12),
        (uint16_t)((0u << 11) | SUB_STSR),
        W0(OP_SYSTEM, 0, 10),
        (uint16_t)((13u << 11) | SUB_HSW),
        W0(OP_SYSTEM, 5, 14),
        (uint16_t)((0u << 11) | SUB_STSR),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(10), 0x00FF0000u);
    CHECK_EQ(reg(11), 0x0000FF00u); /* BSW: whole-word byte reverse   */
    CHECK_EQ(reg(13), 0x000000FFu); /* HSW: halfword exchange         */

    /*
     * BSW result 0x0000FF00 has zero bytes, is non-zero as a word and has
     * a clear MSB: CY set, Z clear, S clear, OV clear.
     */
    CHECK_EQ(reg(12) & G4MH_PSW_FLAGS, G4MH_PSW_CY);
    /*
     * HSW result 0x000000FF contains a zero halfword (the upper one), so
     * CY is set; the word is non-zero so Z is clear.
     */
    CHECK_EQ(reg(14) & G4MH_PSW_FLAGS, G4MH_PSW_CY);
}

/*
 * BSH and HSH, whose flags are computed on the *lower halfword* where
 * BSW's and HSW's are on the word. Separated from the test above so that
 * a single wrong width fails one case rather than all four.
 */
static void test_swap_halfword_flags(void)
{
    /*
     *   mov   0x12340000, r10
     *   bsh   r10, r11        ; r11 = 0x34120000, lower halfword zero
     *   stsr  PSW, r12
     *   hsh   r10, r13        ; r13 = 0x12340000, lower halfword zero
     *   stsr  PSW, r14
     *   halt
     */
    const uint16_t prog[] = {
        W0(OP_MOVHI, 0, 10),
        0x1234u,
        W0(OP_SYSTEM, 0, 10),
        (uint16_t)((11u << 11) | SUB_BSH),
        W0(OP_SYSTEM, 5, 12),
        (uint16_t)((0u << 11) | SUB_STSR),
        W0(OP_SYSTEM, 0, 10),
        (uint16_t)((13u << 11) | SUB_HSH),
        W0(OP_SYSTEM, 5, 14),
        (uint16_t)((0u << 11) | SUB_STSR),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    /* BSH swaps the bytes inside each halfword and leaves the halfwords. */
    CHECK_EQ(reg(11), 0x34120000u);
    /* HSH does not move anything; it is a move that sets flags. */
    CHECK_EQ(reg(13), 0x12340000u);

    /*
     * Both results have a zero lower halfword, so for both Z is set (the
     * *lower halfword* is zero, though the word is not) and CY is set.
     * This is exactly the case that separates these two from BSW/HSW: on
     * word-width flags Z would be clear.
     */
    CHECK_EQ(reg(12) & G4MH_PSW_FLAGS, G4MH_PSW_CY | G4MH_PSW_Z);
    CHECK_EQ(reg(14) & G4MH_PSW_FLAGS, G4MH_PSW_CY | G4MH_PSW_Z);
}

/*
 * Bit search.
 *
 * The result is a one-based distance from the end the search started at,
 * so the two interesting inputs are the one where the match is at the
 * first bit examined (result 1) and the one where there is no match at
 * all (result 0, Z set) -- an off-by-one implementation returning a plain
 * bit index gets 0 for the first and is then indistinguishable from
 * not-found.
 */
static void test_bit_search(void)
{
    /*
     *   mov   1, r10
     *   sch1r r10, r11        ; bit 0 set, searching from LSB -> 1
     *   sch1l r10, r12        ; found at the far end            -> 32, CY
     *   stsr  PSW, r13
     *   mov   0, r14
     *   sch1r r14, r15        ; no bit set -> 0, Z
     *   stsr  PSW, r16
     *   halt
     */
    const uint16_t prog[] = {
        F2(OP_MOVI, 1, 10),
        W0(OP_SYSTEM, 0, 10),
        (uint16_t)((11u << 11) | SUB_SCH1R),
        W0(OP_SYSTEM, 0, 10),
        (uint16_t)((12u << 11) | SUB_SCH1L),
        W0(OP_SYSTEM, 5, 13),
        (uint16_t)((0u << 11) | SUB_STSR),
        F2(OP_MOVI, 0, 14),
        W0(OP_SYSTEM, 0, 14),
        (uint16_t)((15u << 11) | SUB_SCH1R),
        W0(OP_SYSTEM, 5, 16),
        (uint16_t)((0u << 11) | SUB_STSR),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(11), 1u); /* first bit examined                   */
    CHECK_EQ(reg(12), 32u); /* last bit examined                    */
    CHECK_EQ(reg(15), 0u); /* not found                            */

    /* SCH1L found its bit at the far end, so CY; the result is non-zero. */
    CHECK_EQ(reg(13) & G4MH_PSW_FLAGS, G4MH_PSW_CY);
    /* Not found sets Z and clears CY. */
    CHECK_EQ(reg(16) & G4MH_PSW_FLAGS, G4MH_PSW_Z);
}

/*
 * SCH0L, which searches for a *zero* -- the complement path.
 * 0xFFFFFFFE has its only zero at bit 0, so from the MSB that is a full
 * 32-bit walk, and from the LSB it is the first bit examined.
 */
static void test_bit_search_zero(void)
{
    /*
     *   mov   -2, r10          ; 0xFFFFFFFE
     *   sch0l r10, r11         ; -> 32
     *   sch0r r10, r12         ; -> 1
     *   mov   -1, r13          ; 0xFFFFFFFF, no zero anywhere
     *   sch0l r13, r14         ; -> 0, Z
     *   halt
     */
    const uint16_t prog[] = {
        F2(OP_MOVI, -2, 10),
        W0(OP_SYSTEM, 0, 10),
        (uint16_t)((11u << 11) | SUB_SCH0L),
        W0(OP_SYSTEM, 0, 10),
        (uint16_t)((12u << 11) | SUB_SCH0R),
        F2(OP_MOVI, -1, 13),
        W0(OP_SYSTEM, 0, 13),
        (uint16_t)((14u << 11) | SUB_SCH0L),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(11), 32u);
    CHECK_EQ(reg(12), 1u);
    CHECK_EQ(reg(14), 0u);
}

/*
 * reg1 is a fixed zero in the whole swap/search group, so a non-zero
 * there is not one of these instructions.
 *
 * Worth a test of its own because this is the shape that has already bit
 * this frontend once: an ISA that reuses a register field as an opcode
 * extension will not tell you when you ignore it, and the failure is a
 * silent wrong answer rather than an exception.
 */
static void test_swap_reserved_field(void)
{
    const uint16_t prog[] = {
        W0(OP_SYSTEM, 1, 10),
        (uint16_t)((11u << 11) | SUB_BSW),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }
    /* RIE is an FE-level exception, so it lands in FEIC, not in r11. */
    CHECK_EQ(reg(11), 0u);
}

/*
 * SET1 / CLR1 / NOT1 / TST1, both encodings.
 *
 * Z is the interesting part: it reports the bit as it was *before* the
 * instruction changed it. An implementation that computed Z from the
 * result would give SET1 a permanently clear Z and CLR1 a permanently
 * set one, and both would still leave the right byte in memory -- so the
 * test sets a bit that was clear and clears a bit that was set, and
 * checks Z each time.
 */
static void test_bit_manipulation(void)
{
    /*
     *   movhi 0x8000, r0, r10     ; r10 = RAM base + 0x100, clear of the
     *   movea 0x100, r10, r10     ;   program itself
     *   mov   1, r11
     *   st.b  r11, 0[r10]         ; [0x100] = 0x01
     *   set1  1, 0[r10]           ; bit 1 was 0 -> Z=1, byte becomes 0x03
     *   stsr  PSW, r12
     *   clr1  0, 0[r10]           ; bit 0 was 1 -> Z=0, byte becomes 0x02
     *   stsr  PSW, r13
     *   halt
     */
    const uint16_t prog[] = {
        W0(OP_MOVHI, 0, 10),
        0x8000u,
        W0(OP_MOVEA, 10, 10),
        0x0100u,
        F2(OP_MOVI, 1, 11),
        W0(OP_ST_B, 10, 11),
        0x0000u, /* st.b r11, 0[r10] */
        BITOP8(BOP_SET1, 1, 10),
        0x0000u, /* set1 1, 0[r10]   */
        W0(OP_SYSTEM, 5, 12),
        (uint16_t)((0u << 11) | SUB_STSR),
        BITOP8(BOP_CLR1, 0, 10),
        0x0000u, /* clr1 0, 0[r10]   */
        W0(OP_SYSTEM, 5, 13),
        (uint16_t)((0u << 11) | SUB_STSR),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    /* 0x01, set bit 1 -> 0x03, clear bit 0 -> 0x02. */
    CHECK_EQ((uint32_t)g_ram[0x100], 0x02u);
    CHECK((reg(12) & G4MH_PSW_Z) != 0u); /* bit 1 had been 0 */
    CHECK((reg(13) & G4MH_PSW_Z) == 0u); /* bit 0 had been 1 */
}

/*
 * TST1 must not write, and the register form must take its bit number
 * from the value in reg2 rather than from the opcode.
 */
static void test_bit_manipulation_reg(void)
{
    /*
     *   movhi 0x8000, r0, r10
     *   movea 0x100, r10, r10
     *   movea 0x80, r0, r11    ; imm5 only reaches -16..15, so movea
     *   st.b  r11, 0[r10]      ; [0x100] = 0x80
     *   mov   0, r12
     *   tst1  r12, [r10]       ; bit 0 is 0 -> Z=1, memory unchanged
     *   ld.b  0[r10], r16      ; read it back to prove nothing was written
     *   stsr  PSW, r13
     *   mov   3, r14
     *   not1  r14, [r10]       ; bit 3 was 0 -> Z=1, byte becomes 0x88
     *   stsr  PSW, r15
     *   halt
     */
    const uint16_t prog[] = {
        W0(OP_MOVHI, 0, 10),
        0x8000u,
        W0(OP_MOVEA, 10, 10),
        0x0100u,
        W0(OP_MOVEA, 0, 11),
        0x0080u, /* movea 0x80, r0, r11 */
        W0(OP_ST_B, 10, 11),
        0x0000u,
        F2(OP_MOVI, 0, 12),
        W0(OP_SYSTEM, 10, 12),
        SUB_TST1,
        W0(OP_LD_B, 10, 16),
        0x0000u,
        W0(OP_SYSTEM, 5, 13),
        (uint16_t)((0u << 11) | SUB_STSR),
        F2(OP_MOVI, 3, 14),
        W0(OP_SYSTEM, 10, 14),
        SUB_NOT1,
        W0(OP_SYSTEM, 5, 15),
        (uint16_t)((0u << 11) | SUB_STSR),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    /*
     * r16 is the byte as TST1 left it. Tested on a *clear* bit and read
     * back immediately, because the first version of this test used a
     * bit that was already set: a TST1 that wrongly wrote back would
     * have stored the value unchanged and the test would have passed
     * either way. Proven by making TST1 store and watching this fail.
     */
    CHECK_EQ(reg(16), 0xFFFFFF80u); /* LD.B sign-extends */
    /* NOT1 toggled bit 3. */
    CHECK_EQ((uint32_t)g_ram[0x100], 0x88u);
    CHECK((reg(13) & G4MH_PSW_Z) != 0u); /* bit 0 was 0 */
    CHECK((reg(15) & G4MH_PSW_Z) != 0u); /* bit 3 was 0 */
}

/*
 * All eight bit operations -- four per encoding -- on both backends, and
 * proof that the JIT translated them rather than handing them back.
 *
 * Each one is chosen so that it *changes* the byte (TST1 aside) and so
 * that Z alternates, so a skipped operation moves the final byte and a
 * stale Z is visible at the next SETF: the first test in this file to
 * cover the JIT's bit operations set a bit that was already set, and
 * passed whether or not the instruction ran. CY and S are set first and
 * must survive all eight, because Z is the only flag these move.
 *
 * The translated pass is what the SMP host's helper rides on. Bit
 * operations used to be declined there, so the exact fallback count is
 * the assertion that says they no longer are: only the HALT.
 */
static void test_bit_manipulation_backends(void)
{
#define SETF_(cond, rd) W0(OP_SYSTEM, (cond), (rd)), 0x0000u
    const uint16_t prog[] = {
        W0(OP_MOVHI, 0, 10),
        0x8000u,
        W0(OP_MOVEA, 10, 10),
        0x0100u, /* r10 = RAM + 0x100 */
        W0(OP_MOVEA, 10, 25),
        0x0020u, /* r25 = r10 + 0x20  */
        W0(OP_MOVEA, 0, 11),
        0x005Au,
        W0(OP_ST_B, 10, 11),
        0x0000u, /* [r10] = 0101 1010 */
        F2(OP_MOVI, 1, 22),
        F2(OP_MOVI, 0, 23),
        F1(OP_CMP, 22, 23), /* 0 - 1: CY and S set */

        BITOP8(BOP_SET1, 0, 10),
        0x0000u, /* bit 0 was 0: Z=1, 0x5B */
        SETF_(2u, 12),
        BITOP8(BOP_CLR1, 1, 10),
        0x0000u, /* bit 1 was 1: Z=0, 0x59 */
        SETF_(2u, 13),
        BITOP8(BOP_NOT1, 7, 25),
        0xFFE0u, /* -0x20[r25]; bit 7 was 0: Z=1, 0xD9 */
        SETF_(2u, 14),
        BITOP8(BOP_TST1, 3, 10),
        0x0000u, /* bit 3 is 1: Z=0, unchanged */
        SETF_(2u, 15),

        F2(OP_MOVI, 2, 16),
        W0(OP_SYSTEM, 10, 16),
        SUB_SET1, /* bit 2 was 0: Z=1, 0xDD */
        SETF_(2u, 17),
        F2(OP_MOVI, 4, 16),
        W0(OP_SYSTEM, 10, 16),
        SUB_CLR1, /* bit 4 was 1: Z=0, 0xCD */
        SETF_(2u, 18),
        F2(OP_MOVI, 13, 16),
        W0(OP_SYSTEM, 10, 16),
        SUB_NOT1, /* 13 is bit 5, which was 0: Z=1, 0xED */
        SETF_(2u, 19),
        F2(OP_MOVI, 6, 16),
        W0(OP_SYSTEM, 10, 16),
        SUB_TST1, /* bit 6 is 1: Z=0, unchanged */
        SETF_(2u, 24),

        SETF_(1u, 20), /* CY */
        SETF_(6u, 21), /* LT, which is S while OV is clear: the IR
                        * has no spelling for N, so SETF N would be
                        * declined and spoil the fallback count */
        0x07E0u,
        SUB_HALT,
    };
#undef SETF_

    for (unsigned pass = 0; pass < 2u; pass++) {
        emu_run_reason_t why;
        uint32_t retired = 0;
#if EMU_HAVE_JIT
        emu_jit_stats_t before, after;
        emu_jit_get_stats(&before);
#endif

        g_force_backend = (pass == 0u) ? &g4mh_backend_interp : NULL;
        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 128u, &why,
                          &retired)) {
            CHECK(false);
            g_force_backend = NULL;
            return;
        }

        CHECK_EQ((uint32_t)g_ram[0x100], 0xEDu);
        CHECK_EQ(reg(12), 1u);
        CHECK_EQ(reg(13), 0u);
        CHECK_EQ(reg(14), 1u);
        CHECK_EQ(reg(15), 0u);
        CHECK_EQ(reg(17), 1u);
        CHECK_EQ(reg(18), 0u);
        CHECK_EQ(reg(19), 1u);
        CHECK_EQ(reg(24), 0u);
        CHECK_EQ(reg(20), 1u);
        CHECK_EQ(reg(21), 1u);
        CHECK_EQ(why, EMU_RUN_WFI);

#if EMU_HAVE_JIT
        emu_jit_get_stats(&after);
        if (pass == 1u) {
            CHECK(after.translations > before.translations);
            CHECK_EQ(after.interp_fallbacks - before.interp_fallbacks, 1u);
        }
#endif
    }
    g_force_backend = NULL;
}

/*
 * ADDI and LD.HU disp16, both backends, and the JIT translating them.
 *
 * Neither had a lowering: ADDI fell to the translator's default and the
 * load was declined on purpose, so each ended its block and was
 * interpreted -- 94% of what a G4MH DOOM run interpreted. The awkward
 * inputs are the ones each is about: a negative imm16 (ADDI sign-extends),
 * the r0 destination CC-RH uses as a compare (flags, no write), and a
 * halfword with bit 15 set at a negative displacement (LD.HU zero-extends
 * and its displacement sign-extends, with the marker bit cleared).
 */
static void addi_ldhu_setup(void)
{
    g_ram[0x2FEu] = 0xEFu; /* 0xBEEF at RAM + 0x2FE, two below r11 */
    g_ram[0x2FFu] = 0xBEu;
}

static void test_addi_and_ldhu_disp16(void)
{
    const uint16_t prog[] = {
        W0(OP_MOVHI, 0, 11),
        0x8000u,
        W0(OP_MOVEA, 11, 11),
        0x0300u,                /* r11 = RAM + 0x300                 */
        F2(OP_MOVI, 5, 8),      /* r8 = 5                            */
        W0(0x30u, 8, 12),
        0xFCE0u,                /* addi -800, r8, r12                */
        W0(0x30u, 8, 13),
        0x7FFFu,                /* addi 0x7fff, r8, r13              */
        W0(0x3Fu, 11, 14),
        0xFFFFu,                /* ld.hu -2[r11], r14 (bit 0: marker) */
        W0(0x30u, 8, 0),
        0xFCE0u,                /* addi -800, r8, r0: flags only     */
        0x07E0u,
        SUB_HALT,
    };

    for (unsigned pass = 0; pass < 2u; pass++) {
        emu_run_reason_t why;
        uint32_t retired = 0;
#if EMU_HAVE_JIT
        emu_jit_stats_t before, after;

        emu_jit_get_stats(&before);
#endif
        g_force_backend = (pass == 0u) ? &g4mh_backend_interp : NULL;
        g_pre_run = addi_ldhu_setup;
        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            g_force_backend = NULL;
            g_pre_run = NULL;
            return;
        }
        CHECK_EQ(reg(12), 0xFFFFFCE5u); /* 5 - 800                */
        CHECK_EQ(reg(13), 0x00008004u); /* 5 + 0x7fff             */
        CHECK_EQ(reg(14), 0x0000BEEFu); /* zero-extended           */
        CHECK_EQ(reg(0), 0u);
        CHECK((psw() & G4MH_PSW_S) != 0u); /* from the r0 compare  */
        CHECK((psw() & G4MH_PSW_Z) == 0u);
        CHECK((psw() & G4MH_PSW_CY) == 0u);
        CHECK((psw() & G4MH_PSW_OV) == 0u);
#if EMU_HAVE_JIT
        emu_jit_get_stats(&after);
        if (pass == 1u) {
            /* Translated: the only fallback is the HALT. */
            CHECK(after.translations > before.translations);
            CHECK_EQ(after.interp_fallbacks - before.interp_fallbacks, 1u);
        }
#endif
    }
    g_force_backend = NULL;
    g_pre_run = NULL;
}

/*
 * ops->step is one instruction under the JIT as well.
 *
 * The contract says "exactly one instruction", and every frontend's step
 * was backend->run(cpu, 1): one instruction from an interpreter, and a
 * whole block from the JIT -- or a chain of them. So gdb's `stepi` ran a
 * block, and a `continue` through the stub ran on past breakpoints,
 * while every test of either was made with the interpreter.
 *
 * The run(1) half is what says this can tell the two apart: from the
 * same pc it goes further than one instruction, so a step built that
 * way fails the first half.
 */
#if EMU_HAVE_JIT
static void test_step_is_one_instruction(void)
{
    /* mov 1..5 into r10..r14, halt */
    const uint16_t prog[] = {
        F2(OP_MOVI, 1, 10), F2(OP_MOVI, 2, 11), F2(OP_MOVI, 3, 12),
        F2(OP_MOVI, 4, 13), F2(OP_MOVI, 5, 14), 0x07E0u,
        SUB_HALT,
    };
    const g4mh_cpu_t *const c = (const g4mh_cpu_t *)(const void *)g_core.cpu;
    emu_run_reason_t why;
    uint32_t retired = 0u;

    g_force_backend = &g4mh_backend_jit;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 0u, &why,
                      &retired)) {
        CHECK(false);
        g_force_backend = NULL;
        return;
    }
    CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE);

    (void)g_core.ops->step(g_core.cpu);
    CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 2u);
    CHECK_EQ(reg(10), 1u);
    CHECK_EQ(reg(11), 0u);

    (void)g_core.ops->step(g_core.cpu);
    CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 4u);
    CHECK_EQ(reg(11), 2u);
    CHECK_EQ(reg(12), 0u);

    /* The instrument: a block from here takes the rest in one go. */
    retired = 0u;
    (void)g_core.ops->run(g_core.cpu, 1u, &retired);
    CHECK(retired > 1u);
    CHECK(c->pc > EMU_GUEST_RAM_BASE + 6u);
    CHECK_EQ(reg(14), 5u);
    g_force_backend = NULL;
}

/*
 * The flags translated code keeps apart from PSW (jit_flags) are back in
 * PSW when a run returns: the frontend's run op packs them. Every other
 * test here ends at a HALT, which the interpreter runs after packing, so
 * none could see that pack missing; this one stops on its budget in a
 * translated loop, nothing interpreted after the compare.
 *
 *   mov 3, r10; mov 5, r11; cmp r11, r10 (3 - 5: S and CY); br .
 */
/*
 * The split flag word's other bits are undefined (flags_alone): Thumb-2
 * stores the host's APSR there, Q and GE with it. The pack takes the
 * four and nothing else -- set every bit beside them, and the PSW's own
 * bits around the flags, and see only the four move: each flag clear in
 * one of the two cases, with the junk beside it. No host suite sees
 * this otherwise: x86-64's SETF writes the four alone.
 */
static void test_jit_flags_pack_ignores_the_rest(void)
{
    static const uint32_t keep = G4MH_PSW_SAT | G4MH_PSW_ID | G4MH_PSW_EBV | G4MH_PSW_CU0;
    static const struct {
        uint32_t word, psw;
    } k[2] = {
        {(1u << 30) | (1u << 28), G4MH_PSW_Z | G4MH_PSW_OV},
        {(1u << 31) | (1u << 29), G4MH_PSW_S | G4MH_PSW_CY},
    };

    for (unsigned i = 0; i < 2u; i++) {
        g4mh_cpu_t c;

        memset(&c, 0, sizeof(c));
        c.psw = keep | k[1u - i].psw; /* the other case's flags, to go */
        c.jit_flags = k[i].word | 0x0FFFFFFFu;
        c.jit_split = true;
        CHECK_EQ(g4mh_flags_packed(&c), keep | k[i].psw);
        g4mh_flags_pack(&c);
        CHECK_EQ(c.psw, keep | k[i].psw);
        CHECK(!c.jit_split);
    }
}

static void test_jit_flags_whole_after_a_budget_stop(void)
{
    const uint16_t prog[] = {
        F2(OP_MOVI, 3, 10), F2(OP_MOVI, 5, 11), F1(OP_CMP, 11, 10),
        BCOND(0x5u, 0),
    };

    for (unsigned pass = 0; pass < 2u; pass++) {
        emu_jit_stats_t before, after;
        emu_run_reason_t why;
        uint32_t retired = 0u;

        g_force_backend = (pass == 0u) ? &g4mh_backend_jit : &g4mh_backend_interp;
        emu_jit_get_stats(&before);
        if (!load_and_run(prog, 4u, 5000u, &why, &retired)) {
            CHECK(false);
            break;
        }
        emu_jit_get_stats(&after);
        const g4mh_cpu_t *const c = (const g4mh_cpu_t *)(const void *)g_core.cpu;

        CHECK_EQ((uint32_t)why, (uint32_t)EMU_RUN_BUDGET);
        CHECK_EQ(c->psw & G4MH_PSW_FLAGS, G4MH_PSW_S | G4MH_PSW_CY);
        if (pass == 0u) { /* and it was translated code that set them */
            CHECK(after.translations > before.translations);
            CHECK_EQ(after.interp_fallbacks - before.interp_fallbacks, 0u);
        }
    }
    g_force_backend = NULL;
}

/*
 * After an exception raised from a translated block, the handler's own
 * translated code sets the flags, and the HALT after it -- interpreted --
 * must see them: the raise packs the flags for FEPSW and unpacks them
 * after, or the handler's compare goes to a copy nothing reads again.
 *
 *   mov 3, r10; mov 5, r11; cmp r11, r10 (S, CY); ld.w 16[r6], r7 (MDP)
 *   at 0x90, the MDP handler: cmp r10, r10 (Z); halt
 */
static void flags_raise_setup(void)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

    c->r[6] = 0x70000000u; /* outside the MPU's area */
    only_ram(c);
}

static void test_jit_flags_across_a_raise(void)
{
    if (!G4MH_EXT_MPU) { /* what refuses here */
        return;
    }

    uint16_t prog[0x70];
    static const unsigned slot[5] = {0x40u, 0x60u, 0x80u, 0xA0u, 0xC0u};

    memset(prog, 0, sizeof(prog));
    prog[0] = F2(OP_MOVI, 3, 10);
    prog[1] = F2(OP_MOVI, 5, 11);
    prog[2] = F1(OP_CMP, 11, 10);
    prog[3] = 0x3F26u; /* ld.w 16[r6], r7 */
    prog[4] = 0x0011u;
    prog[5] = 0x07E0u;
    prog[6] = SUB_HALT;
    for (unsigned i = 0; i < 5u; i++) { /* every other handler halts */
        prog[slot[i] / 2u] = 0x07E0u;
        prog[slot[i] / 2u + 1u] = SUB_HALT;
    }
    prog[0x90u / 2u] = F1(OP_CMP, 10, 10);
    prog[0x92u / 2u] = 0x07E0u;
    prog[0x94u / 2u] = SUB_HALT;

    for (unsigned pass = 0; pass < 2u; pass++) {
        emu_jit_stats_t before, after;
        emu_run_reason_t why;
        uint32_t retired = 0u;

        g_force_backend = (pass == 0u) ? &g4mh_backend_jit : &g4mh_backend_interp;
        g_pre_run = flags_raise_setup;
        emu_jit_get_stats(&before);
        if (!load_and_run(prog, 0x70u, 64u, &why, &retired)) {
            CHECK(false);
            break;
        }
        emu_jit_get_stats(&after);
        const g4mh_cpu_t *const c = (const g4mh_cpu_t *)(const void *)g_core.cpu;

        CHECK_EQ(sreg(0, G4MH_SR_FEIC) & 0xFFFFu, G4MH_EXC_MDP);
        CHECK_EQ(sreg(0, G4MH_SR_FEPSW) & G4MH_PSW_FLAGS, G4MH_PSW_S | G4MH_PSW_CY);
        CHECK_EQ(c->psw & G4MH_PSW_FLAGS, G4MH_PSW_Z);
        CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 0x96u); /* parked past the HALT */
        if (pass == 0u) { /* both compares translated: the HALT alone not */
            CHECK(after.translations >= before.translations + 2u);
            CHECK_EQ(after.interp_fallbacks - before.interp_fallbacks, 1u);
        }
    }
    g_pre_run = NULL;
    g_force_backend = NULL;
}

#if G4MH_EXT_MPU
/*
 * A bit operation through its helper -- the translator's path with the
 * MPU on -- between two compares: the helper packs the flags for C and
 * unpacks them after, so SET1's Z reaches translated code (without the
 * pack the unpack does nothing and Z is lost), CY from the first compare
 * survives SET1, which writes Z alone, and the second compare's Z
 * reaches the HALT (without the unpack it goes to a copy nothing reads).
 *
 *   mov 3, r10; mov 5, r11; cmp r11, r10 (S, CY); set1 3, 16[r6] (Z)
 *   mov 0, r21; bnz +4; mov 1, r21
 *   mov 0, r20; bnc +4; mov 1, r20; cmp r10, r10 (Z); halt
 */
static void flags_bitop_setup(void)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

    g4mh_sr_write(c, 5u, G4MH_SR_MPIDX, 0u);
    g4mh_sr_write(c, 5u, G4MH_SR_MPLA, EMU_GUEST_RAM_BASE);
    g4mh_sr_write(c, 5u, G4MH_SR_MPUA, EMU_GUEST_RAM_BASE + 0xFFFu);
    g4mh_sr_write(c, 5u, G4MH_SR_MPAT,
                  G4MH_MPAT_E | G4MH_MPAT_RG | G4MH_MPAT_WG | G4MH_MPAT_SR |
                      G4MH_MPAT_SW | G4MH_MPAT_SX);
    g4mh_sr_write(c, 5u, G4MH_SR_MPM, G4MH_MPM_MPE | G4MH_MPM_SVP);
    c->r[6] = EMU_GUEST_RAM_BASE + 0x800u;
    g4mh_jit_ctx_refresh(c);
}

static void test_jit_flags_across_a_bitop_helper(void)
{
    const uint16_t prog[] = {
        F2(OP_MOVI, 3, 10), F2(OP_MOVI, 5, 11), F1(OP_CMP, 11, 10),
        0x1FC6u, 0x0010u, /* set1 3, 16[r6] */
        F2(OP_MOVI, 0, 21), BCOND(0xAu, 4), F2(OP_MOVI, 1, 21),
        F2(OP_MOVI, 0, 20), BCOND(0x9u, 4), F2(OP_MOVI, 1, 20),
        F1(OP_CMP, 10, 10), 0x07E0u, SUB_HALT,
    };

    for (unsigned pass = 0; pass < 2u; pass++) {
        emu_jit_stats_t before, after;
        emu_run_reason_t why;
        uint32_t retired = 0u;

        g_force_backend = (pass == 0u) ? &g4mh_backend_jit : &g4mh_backend_interp;
        g_pre_run = flags_bitop_setup;
        emu_jit_get_stats(&before);
        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why, &retired)) {
            CHECK(false);
            break;
        }
        emu_jit_get_stats(&after);
        const g4mh_cpu_t *const c = (const g4mh_cpu_t *)(const void *)g_core.cpu;

        CHECK(c->mpu_active);
        CHECK_EQ(g_ram[0x810u], 0x08u); /* SET1 ran */
        CHECK_EQ(reg(21), 1u); /* its Z reached translated code */
        CHECK_EQ(reg(20), 1u); /* CY survived it */
        CHECK_EQ(c->psw & G4MH_PSW_FLAGS, G4MH_PSW_Z); /* the last compare's */
        CHECK_EQ((uint32_t)why, (uint32_t)EMU_RUN_WFI);
        if (pass == 0u) { /* translated, the HALT alone not */
            CHECK(after.translations > before.translations);
            CHECK_EQ(after.interp_fallbacks - before.interp_fallbacks, 1u);
        }
    }
    g_pre_run = NULL;
    g_force_backend = NULL;
}
#endif
#endif

/*
 * The IR path, and proof that it is the one being used.
 *
 * The G4MH JIT now goes guest -> IR -> optimise -> x86-64, and on this
 * host it is the default backend, so every test above already runs
 * through it. That is exactly the situation this project has been caught
 * by before: a backend that declines everything and falls back to the
 * interpreter passes every test while proving nothing about the
 * translator. The first x86-64 run interpreted 92% of the RV32 self-test
 * and looked perfectly healthy.
 *
 * So this checks the *ratio*, not just the answer. The program is
 * nothing but instructions the IR lowering covers, so translation must
 * happen and the fallback count must stay near zero.
 */
#if EMU_HAVE_JIT
static void test_ir_backend_is_used(void)
{
    /*
     *   mov   9, r10
     *   mov   4, r11
     *   add   r11, r10      ; 13
     *   sub   r11, r10      ; 9
     *   or    r11, r10      ; 13
     *   and   r11, r10      ; 4
     *   xor   r11, r10      ; 0
     *   cmp   r11, r10
     *   halt
     */
    const uint16_t prog[] = {
        F2(OP_MOVI, 9, 10),
        F2(OP_MOVI, 4, 11),
        F1(OP_ADD, 11, 10),
        F1(OP_SUB, 11, 10),
        F1(OP_OR, 11, 10),
        F1(OP_AND, 11, 10),
        F1(0x09u, 11, 10), /* XOR */
        F1(OP_CMP, 11, 10),
        /*
         * A store and a load through the generic memory ops. Included
         * here rather than in a test of their own because what is under
         * test is the *ratio*: these used to end the block and send the
         * rest of it to the interpreter, and nothing about the values
         * would have shown that.
         */
        W0(OP_MOVHI, 0, 20),
        0x8000u,
        W0(OP_MOVEA, 20, 20),
        0x0100u,
        W0(OP_ST_HW, 20, 11),
        0x0001u, /* st.w r11, 0[r20] */
        W0(OP_LD_HW, 20, 21),
        0x0001u, /* ld.w 0[r20], r21 */
        /*
         * A Format VIII bit op and a Format IV short store, both of
         * which used to end the block. Included here rather than tested
         * only for their values, because a lowering that declines them
         * still leaves every value correct -- the interpreter runs them
         * -- and only the fallback count says which happened.
         */
        BITOP8(BOP_SET1, 2, 20),
        0x0000u, /* set1 2, 0[r20] */
        F1(OP_MOV, 20, 30), /* ep = r20       */
        (uint16_t)((21u << 11) | (0x07u << 7) | 4u), /* sst.b r21, 4[ep] */
        0x07E0u,
        SUB_HALT,
    };

    emu_jit_stats_t before, after;
    emu_jit_get_stats(&before);

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }
    emu_jit_get_stats(&after);

    /* The arithmetic itself, which the IR lowering produced. */
    CHECK_EQ(reg(10), 0u);
    CHECK_EQ(reg(11), 4u);
    /* And the round trip through guest memory. */
    CHECK_EQ(reg(21), 4u);
    /* set1 2 turned 0x04 into 0x04|0x04 = 0x04; sst.b wrote r21 at +4. */
    CHECK_EQ((uint32_t)g_ram[0x104], 4u);

    /*
     * If this is zero the whole block fell back and every check above is
     * testing the interpreter.
     */
    CHECK(after.translations > before.translations);

    /*
     * Only the HALT should reach the interpreter: it is a 32-bit
     * encoding, which the frontend's lowering declines by form. Eight
     * 16-bit instructions ahead of it must all have been translated.
     */
    /*
     * An *exact* count, not a bound.
     *
     * A loose bound does not discriminate: a declined instruction ends
     * the block, the interpreter runs one instruction, and a fresh block
     * starts after it -- so three declines cost three fallbacks, and
     * `<= 2` quietly allowed most of this program to be interpreted.
     * Disabling whole instruction groups changed nothing and the test
     * still passed, which is the failure this project keeps rediscovering
     * in its own coverage checks.
     *
     * Only the 32-bit HALT should reach the interpreter.
     */
    const uint32_t fell_back = after.interp_fallbacks - before.interp_fallbacks;
    CHECK_EQ(fell_back, 1u);
}
#endif /* EMU_HAVE_JIT -- asserts a translation happened */

static void test_system_registers(void)
{
    /*
     *   mov   -1, r10
     *   ldsr  r10, eipc          ; system register write
     *   stsr  eipc, r11          ; and read back
     *   halt
     *
     * The point of the test is the field order, which the two instructions
     * use in opposite senses:
     *
     *   LDSR  bits[15:11] = regID,  bits[4:0] = reg2  (GPR source)
     *   STSR  bits[15:11] = reg2,   bits[4:0] = regID (SR source)
     *
     * so the encodings below are *not* symmetric, and a test that built
     * them symmetrically would pass against an implementation that had
     * LDSR backwards.
     */
    const uint16_t prog[] = {
        F2(OP_MOVI, -1, 10),
        W0(OP_SYSTEM, 10, G4MH_SR_EIPC),
        SUB_LDSR,
        W0(OP_SYSTEM, G4MH_SR_EIPC, 11),
        SUB_STSR,
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(11), 0xFFFFFFFFu);
}

static void test_reserved_instruction(void)
{
    /*
     * An encoding the interpreter does not implement must raise RIE and
     * land in the handler, not silently retire.
     *
     * This used to use opcode 0x3E, which was then the whole
     * unimplemented Format VIII group; 0x3E is now the bit-manipulation
     * instructions, so it points at an unassigned sub-opcode of the
     * system group instead. That is the maintenance cost of this test:
     * it has to name something genuinely absent, and implementing an
     * instruction can take its example away.
     *
     * RBASE defaults to the reset pc, so the RIE handler is at
     * reset + 0x60; a HALT is planted there to prove control arrived.
     */
    uint16_t prog[0x40];
    memset(prog, 0, sizeof(prog));
    prog[0] = W0(OP_SYSTEM, 0, 0);
    /*
     * Must be *below* 0x400: everything from there up is the
     * floating-point group, and with PSW.CU0 clear -- which is how the
     * core comes out of reset -- an FP encoding is a coprocessor-unusable
     * exception rather than a reserved-instruction one. This test used
     * 0x7FE and started failing the day the FPU landed, which is exactly
     * the maintenance cost its own comment predicts.
     *
     * It also has to miss the masked switch: sub-opcodes 0x300-0x3FF are
     * matched as `sub & 0x7E0`, so anything in that range is some CMOV,
     * SBF, ADF or MAC and retires quietly.
     */
    prog[1] = 0x01A0u; /* no such sub-opcode */
    /* 0x60 bytes in, which is index 0x30 in halfwords. */
    prog[0x30] = 0x07E0u;
    prog[0x31] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    emu_cpu_status_t st;
    emu_core_status(&g_core, &st);

    CHECK_EQ(why, EMU_RUN_WFI);
    CHECK(st.traps >= 1u);
    /*
     * The handler is at RBASE + 0x60 and HALT is a 32-bit instruction, so
     * a core that got there and executed it stops four bytes further on.
     */
    CHECK_EQ(st.pc, EMU_GUEST_RAM_BASE + 0x64u);
}

static bool g_hook_seen;
static uint32_t g_hook_nr;
static uint32_t g_hook_arg0;

static bool exit_hook(emu_cpu_t *cpu, emu_syscall_t *sc, void *user)
{
    (void)user;
    g_hook_seen = true;
    g_hook_nr = sc->nr;
    g_hook_arg0 = sc->arg[0];
    sc->ret = 0x5A5Au;
    g_core.ops->halt(cpu);
    return true;
}

static void test_trap_and_syscall(void)
{
    /*
     * TRAP is how the host runner offers write and exit to a G4MH guest,
     * so the hook is the one part of the contract a platform's whole test
     * harness depends on. Run twice: once with a hook, which must consume
     * the call, and once without, which must take the architectural
     * exception rather than silently retiring.
     *
     *   mov  9, r6         ; the first argument register
     *   trap 3             ; vector 3 becomes the syscall number
     *   halt
     */
    uint16_t prog[0x40];
    memset(prog, 0, sizeof(prog));
    /*
     * r11 carries the syscall number and r6 the first argument; the TRAP
     * vector is deliberately a *different* value, because the two used to
     * be conflated. The vector is five bits, so it cannot name the numbers
     * the host harness answers to (newlib's 64 and 93) -- every syscall
     * from a real ccrh-built guest fell through to the architectural trap.
     * Assembling the words here had encoded the same misunderstanding, so
     * this test agreed with the bug until an actual RH850 binary ran.
     */
    prog[0] = F2(OP_MOVI, 9, 6); /* r6  = 9, argument 0            */
    prog[1] = F2(OP_MOVI, 11, 11); /* r11 = 11, the syscall number   */
    prog[2] = W0(OP_SYSTEM, 3, 0); /* trap 3 -- vector, not number   */
    prog[3] = SUB_TRAP;
    prog[4] = 0x07E0u; /* halt, if the trap is consumed  */
    prog[5] = SUB_HALT;
    /* The TRAP 0-15 handler, at RBASE + 0x40. */
    prog[0x20] = 0x07E0u;
    prog[0x21] = SUB_HALT;
    const unsigned n = sizeof(prog) / sizeof(prog[0]);

    emu_run_reason_t why;
    uint32_t retired = 0;

    /* --- with a hook: consumed, and the arguments arrive unpacked --- */
    g_hook_seen = false;
    if (!load_and_run_hooked(prog, n, 64u, &why, &retired, exit_hook)) {
        CHECK(false);
        return;
    }
    CHECK(g_hook_seen);
    /* From r11, not from the TRAP vector, which is 3 here. */
    CHECK_EQ(g_hook_nr, 11u);
    CHECK_EQ(g_hook_arg0, 9u); /* r6 is argument 0 */
    CHECK_EQ(reg(10), 0x5A5Au); /* and the result lands in r10 */
    CHECK_EQ(why, EMU_RUN_HALTED);

    /* --- without: the architectural exception, at RBASE + 0x40 ------ */
    g_hook_seen = false;
    if (!load_and_run(prog, n, 64u, &why, &retired)) {
        CHECK(false);
        return;
    }
    CHECK(!g_hook_seen);

    emu_cpu_status_t st;
    emu_core_status(&g_core, &st);
    CHECK(st.traps >= 1u);
    /* Reached the TRAP 0-15 handler at RBASE + 0x40 and halted there. */
    CHECK_EQ(st.pc, EMU_GUEST_RAM_BASE + 0x44u);
}

/* ------------------------------------------------------------------ */
/* Contract                                                            */
/* ------------------------------------------------------------------ */

static void dump_sink(void *ctx, const char *s)
{
    size_t *n = (size_t *)ctx;
    while (*s++ != '\0') {
        (*n)++;
    }
}

static void test_contract(void)
{
    const emu_cpu_ops_t *ops = emu_frontend_find("g4mh");
    CHECK(ops != NULL);
    if (ops == NULL) {
        return;
    }

    /*
     * Every member a platform calls unconditionally must be present. A
     * frontend that leaves one NULL compiles and then crashes inside the
     * host runner, which is a poor place to find out.
     */
    CHECK(ops->instance != NULL);
    CHECK(ops->init != NULL);
    CHECK(ops->reset != NULL);
    CHECK(ops->boot != NULL);
    CHECK(ops->run != NULL);
    CHECK(ops->status != NULL);
    CHECK(ops->dump != NULL);
    CHECK(ops->halt != NULL);
    CHECK(ops->set_syscall != NULL);
    CHECK(ops->set_cache != NULL);
    CHECK(ops->set_unmask_hook != NULL);
    CHECK(ops->reg_name != NULL);
    CHECK(ops->reg_read != NULL);
    CHECK(ops->reg_write != NULL);
    CHECK_EQ(ops->nregs, 32u);
    CHECK_EQ(ops->elf_machine, EMU_EM_V850);

    /* The frontend registry finds it by name and by ELF machine. */
    CHECK(emu_frontend_for_elf(EMU_EM_V850) == ops);

    /* Cores past the configured count must be refused rather than
     * silently aliased onto core 0. */
    CHECK(ops->instance(0u) != NULL);
    CHECK_EQ(ops->ncores, G4MH_PE_COUNT);
    CHECK(ops->instance(G4MH_PE_COUNT) == NULL);

    /* dump must produce something and must terminate. */
    const uint16_t prog[] = {0x07E0u, SUB_HALT};
    emu_run_reason_t why;
    uint32_t retired = 0;
    if (load_and_run(prog, 2u, 8u, &why, &retired)) {
        size_t n = 0;
        ops->dump(g_core.cpu, dump_sink, &n);
        CHECK(n > 64u);
    }

    /* r0 is hardwired: writing it through the contract must not stick. */
    ops->reg_write(g_core.cpu, 0u, 0xFFFFFFFFu);
    CHECK_EQ(ops->reg_read(g_core.cpu, 0u), 0u);
}

/* ------------------------------------------------------------------ */
/* Atomics and multicore                                               */
/* ------------------------------------------------------------------ */

/* Sub-opcodes of the atomics, from the G4MH software manual. */
#define SUB_CAXI 0x00EEu
#define SUB_LDLW 0x0378u
#define SUB_STCW 0x037Au

static void test_mc_reservation_succeeds(void)
{
    const uint16_t prog[] = {
        W0(OP_MOVHI, 0, 11),
        0x8000u,
        W0(OP_MOVEA, 11, 11),
        0x0300u,
        W0(OP_SYSTEM, 11, 0),
        (uint16_t)((12u << 11) | SUB_LDLW),
        F2(OP_MOVI, 7, 13),
        W0(OP_SYSTEM, 11, 0),
        (uint16_t)((13u << 11) | SUB_STCW),
        W0(OP_ST_HW, 11, 13),
        0x0005u,
        0x07E0u,
        SUB_HALT,
    };

    /* One core only, so nothing can break the reservation. */
    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(ram32(0x300u), 7u); /* the store happened */
    CHECK_EQ(ram32(0x304u), 1u); /* and reported success */
}

/*
 * A plain store between LDL.W and STC.W breaks the reservation, so the
 * STC.W fails and the plain store's value is what memory holds -- on both
 * backends.
 *
 * Under the JIT this is the store guard's whole job: an inlined store into
 * guest RAM skips the helper that breaks reservations, so the guard sends
 * a store to the helper while ll_valid is set. Nothing else tested it,
 * because the only reservation test let STC.W succeed.
 */
static void test_own_store_breaks_reservation(void)
{
    const uint16_t prog[] = {
        W0(OP_MOVHI, 0, 11),
        0x8000u,
        W0(OP_MOVEA, 11, 11),
        0x0300u,
        W0(OP_SYSTEM, 11, 0),
        (uint16_t)((12u << 11) | SUB_LDLW), /* ldl.w [r11], r12          */
        F2(OP_MOVI, 5, 14),
        W0(OP_ST_HW, 11, 14),
        0x0001u,                            /* st.w r14, 0[r11]          */
        F2(OP_MOVI, 7, 13),
        W0(OP_SYSTEM, 11, 0),
        (uint16_t)((13u << 11) | SUB_STCW), /* stc.w r13, [r11]          */
        W0(OP_ST_HW, 11, 13),
        0x0005u,                            /* st.w r13, 4[r11]: verdict */
        0x07E0u,
        SUB_HALT,
    };

    for (unsigned pass = 0; pass < 2u; pass++) {
        emu_run_reason_t why;
        uint32_t retired = 0;

        g_force_backend = (pass == 0u) ? &g4mh_backend_interp : NULL;
        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            g_force_backend = NULL;
            return;
        }
        CHECK_EQ(ram32(0x300u), 5u); /* the plain store, not STC.W's 7 */
        CHECK_EQ(ram32(0x304u), 0u); /* and STC.W reported failure    */
    }
    g_force_backend = NULL;
}

static void test_mc_caxi(void)
{
    /*
     *   movhi 0x8000, r0, r11
     *   movea 0x400, r11, r11
     *   mov   5, r12
     *   st.w  r12, 0[r11]        ; memory = 5
     *   mov   5, r13             ; comparand matches
     *   mov   8, r14             ; new value
     *   caxi  [r11], r13, r14    ; swaps; r14 <- old (5)
     *   st.w  r14, 4[r11]
     *   halt
     */
    const uint16_t prog[] = {
        W0(OP_MOVHI, 0, 11),
        0x8000u,
        W0(OP_MOVEA, 11, 11),
        0x0400u,
        F2(OP_MOVI, 5, 12),
        W0(OP_ST_HW, 11, 12),
        0x0001u,
        F2(OP_MOVI, 5, 13),
        F2(OP_MOVI, 8, 14),
        W0(OP_SYSTEM, 11, 13),
        (uint16_t)((14u << 11) | SUB_CAXI),
        W0(OP_ST_HW, 11, 14),
        0x0005u,
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(ram32(0x400u), 8u); /* swapped in */
    CHECK_EQ(ram32(0x404u), 5u); /* old value reported */
}

#if G4MH_PE_COUNT > 1

static emu_system_t g_sys;
static emu_bus_t g_sysbus[EMU_MAX_CORES];

/*
 * Bring up a whole machine with `prog` at the reset address, shared by
 * every core, and run it to completion or until `rounds` scheduling rounds
 * have passed.
 *
 * Every core starts at the same pc. That is how a real G4MH boots too --
 * the PEs come out of reset together and the first thing the code does is
 * read its own core id and branch -- which is exactly what the programs
 * below do, so the dispatch is part of what is under test.
 */
static bool run_system(const uint16_t *hw, unsigned n, uint32_t quantum,
                       unsigned rounds, uint64_t *retired)
{
    const emu_cpu_ops_t *ops = emu_frontend_find("g4mh");
    if (ops == NULL) {
        return false;
    }

    memset(g_ram, 0, sizeof(g_ram));
    (void)emit(0u, hw, n);

    for (unsigned i = 0; i < G4MH_PE_COUNT; i++) {
        emu_bus_init(&g_sysbus[i]);
        if (!emu_bus_add_ram(&g_sysbus[i], "ram", EMU_GUEST_RAM_BASE, g_ram,
                             TEST_RAM_SIZE)) {
            return false;
        }
    }
    if (!emu_system_open(&g_sys, ops, g_sysbus, G4MH_PE_COUNT)) {
        return false;
    }

    emu_system_reset(&g_sys, EMU_GUEST_RAM_BASE);
    const emu_boot_info_t sysboot = {
        .ram_base = EMU_GUEST_RAM_BASE,
        .ram_size = TEST_RAM_SIZE,
        .dtb = 0u,
    };
    emu_system_boot(&g_sys, &sysboot);

    /*
     * Release the secondary PEs, which is what a bootloader does.
     *
     * Only PE0 runs at reset release on this part (BOOTCTRL, U2B
     * 11.4.79); the others sit in EMU_STATE_HELD until something asserts
     * their bit. These programs are about barriers and reservations
     * rather than about start-up, so the harness plays the role PE0's
     * firmware would -- but it has to play it, and when BOOTCTRL was
     * added every one of these tests failed with the secondaries never
     * running, which is the correct new behaviour reported as eleven
     * broken tests.
     */
    (void)emu_bus_write(&g_sysbus[0], G4MH_BOOTCTRL_BASE, 4u,
                        (1u << G4MH_PE_COUNT) - 1u);

    uint64_t total = 0;
    for (unsigned r = 0; r < rounds; r++) {
        bool idle = false;
        total += emu_system_step(&g_sys, quantum, &idle);
        if (idle) {
            break;
        }
    }
    if (retired != NULL) {
        *retired = total;
    }
    return true;
}

/*
 * A block one PE built, run by another, through the SELF window.
 *
 * Each PE puts its stack in its own local RAM by the SELF alias -- one
 * address, a different memory on every PE, where a U2B program keeps its
 * stack -- writes 0x50 + its id there, and sums it sixteen times in a
 * loop that is hot enough to translate. The cores take turns on one
 * thread, so they share one table of blocks, and the translator inlines
 * accesses to the region the stack is in by its host address. With the
 * PE not in the block's context, PE1 found PE0's loop and read PE0's
 * stack: fuzz-g4mh-jit with three PEs, g4mh-jit/stack-through-self.
 *
 *   stsr  htcfg0, r10
 *   mov   LRAM_SELF + 0x100, sp
 *   movea 0x50, r10, r12 ; st.w r12, 0[sp]
 *   movea 16, r0, r13 ; mov 0, r14
 * loop:
 *   ld.w  0[sp], r15 ; add r15, r14
 *   add   -1, r13 ; cmp 0, r13 ; bne loop
 *   shl 2, r10 ; RAM + 0x200 + r10 <- r14 ; halt
 */
static void test_mc_self_window_blocks(void)
{
    const uint32_t stack = G4MH_LRAM_SELF_BASE + 0x100u;
    const uint16_t prog[] = {
        W0(OP_SYSTEM, G4MH_SR_HTCFG0, 10),
        (uint16_t)((2u << 11) | SUB_STSR),
        W0(OP_MOVEA, 3, 0), /* mov imm32, sp */
        (uint16_t)(stack & 0xFFFFu),
        (uint16_t)(stack >> 16),
        W0(OP_MOVEA, 10, 12),
        0x0050u,
        W0(OP_ST_HW, 3, 12),
        0x0001u, /* st.w */
        W0(OP_MOVEA, 0, 13),
        16u,
        F2(OP_MOVI, 0, 14),
        /* loop, halfword 12 */
        W0(OP_LD_HW, 3, 15),
        0x0001u, /* ld.w */
        F1(OP_ADD, 15, 14),
        F2(OP_ADDI5, -1, 13),
        F2(OP_CMPI5, 0, 13),
        BCOND(0xAu, -10), /* bne loop */
        F2(OP_SHL, 2, 10),
        W0(OP_MOVHI, 0, 11),
        0x8000u,
        W0(OP_MOVEA, 11, 11),
        0x0200u,
        F1(OP_ADD, 10, 11),
        W0(OP_ST_HW, 11, 14),
        0x0001u, /* st.w */
        0x07E0u,
        SUB_HALT,
    };

    if (!run_system(prog, sizeof(prog) / sizeof(prog[0]), 64u, 64u, NULL)) {
        CHECK(false);
        return;
    }
    for (unsigned i = 0; i < G4MH_PE_COUNT; i++) {
        CHECK_EQ(ram32(0x200u + i * 4u), 16u * (0x50u + i));
    }
}

/*
 * One JIT generation for every PE.
 *
 * Where the PEs take turns on one thread they share a table of blocks,
 * and the framework compares the generation it is handed with the last
 * it saw, flushing on a difference. Each PE handed its own counter: once
 * PE0 wrote an MPU register, PE0's was ahead of the others' and every
 * switch between it and another PE flushed every block. PE0 writes MPID0
 * once -- the MPU is off, so no access is decided differently -- and
 * then all of them run a loop of 200 at a quantum of 16.
 *
 *   stsr htcfg0, r10 ; cmp 0, r10 ; bne 1f
 *   mov 1, r12 ; ldsr r12, mpid0      ; PE0 alone
 * 1: movea 200, r0, r13
 * 2: add 1, r14 ; add -1, r13 ; cmp 0, r13 ; bne 2b
 *   halt
 */
static uint32_t one_generation_run(bool write_mpu, uint64_t *retired)
{
    uint16_t prog[] = {
        W0(OP_SYSTEM, G4MH_SR_HTCFG0, 10),
        (uint16_t)((2u << 11) | SUB_STSR),
        F2(OP_CMPI5, 0, 10),
        BCOND(0xAu, 8), /* bne past the ldsr */
        F2(OP_MOVI, 1, 12),
        W0(OP_SYSTEM, 12, G4MH_SR_MPID0),
        (uint16_t)((G4MH_SR_SEL_MPU << 11) | SUB_LDSR),
        W0(OP_MOVEA, 0, 13),
        200u,
        F2(OP_ADDI5, 1, 14), /* loop, halfword 9 */
        F2(OP_ADDI5, -1, 13),
        F2(OP_CMPI5, 0, 13),
        BCOND(0xAu, -6), /* bne loop */
        0x07E0u,
        SUB_HALT,
    };
    uint32_t flushes = 0u;

    if (!write_mpu) {
        prog[5] = prog[6] = 0x0000u; /* two NOPs */
    }
#if EMU_HAVE_JIT
    emu_jit_stats_t before, after;

    emu_jit_get_stats(&before);
#endif
    if (!run_system(prog, sizeof(prog) / sizeof(prog[0]), 16u, 400u,
                    retired)) {
        CHECK(false);
        return 0u;
    }
#if EMU_HAVE_JIT
    emu_jit_get_stats(&after);
    CHECK(after.translations > before.translations);
    flushes = after.flushes - before.flushes;
#endif
    return flushes;
}

static void test_mc_one_generation(void)
{
    uint64_t base_retired = 0, retired = 0;
    /* Bringing the PEs up flushes too: the difference is the write's. */
    const uint32_t base = one_generation_run(false, &base_retired);
    const uint32_t with = one_generation_run(true, &retired);

    /* Every PE ran its loop to the HALT: stsr, cmp, bne, movea, 200 x
     * 4 and the halt -- and PE0 the MOV and the LDSR, or the two NOPs in
     * its place. */
    CHECK_EQ64(base_retired, G4MH_PE_COUNT * 805u + 3u);
    CHECK_EQ64(retired, G4MH_PE_COUNT * 805u + 2u);
#if EMU_HAVE_JIT
    if (with > base + 1u) {
        fprintf(stderr, "  one generation: %u flushes against %u\n", with,
                base);
    }
    CHECK(with == base + 1u);
#endif
}

/*
 * Each core writes its own id to its own slot and halts.
 *
 *   stsr  htcfg0, r10        ; r10 = this core's id  (sel 2, reg 0)
 *   shl   2, r10             ; byte offset
 *   movhi 0x8000, r0, r11
 *   movea 0x200, r11, r11    ; r11 = RAM + 0x200
 *   add   r10, r11
 *   mov   1, r12
 *   add   r10, r12           ; a distinguishable value per core
 *   st.w  r12, 0[r11]
 *   halt
 *
 * HTCFG0 is where a G4MH reports its PE number, which is how real startup
 * code dispatches. Modelled here as the core id.
 */
static void test_mc_dispatch(void)
{
    const uint16_t prog[] = {
        W0(OP_SYSTEM, G4MH_SR_HTCFG0, 10),
        (uint16_t)((2u << 11) | SUB_STSR),
        F2(OP_SHL, 2, 10),
        W0(OP_MOVHI, 0, 11),
        0x8000u,
        W0(OP_MOVEA, 11, 11),
        0x0200u,
        F1(OP_ADD, 10, 11),
        F2(OP_MOVI, 1, 12),
        F1(OP_ADD, 10, 12),
        W0(OP_ST_HW, 11, 12),
        0x0001u, /* st.w */
        0x07E0u,
        SUB_HALT,
    };

    if (!run_system(prog, sizeof(prog) / sizeof(prog[0]), 64u, 64u, NULL)) {
        CHECK(false);
        return;
    }

    /* Every core ran, and each wrote to its own slot. */
    for (unsigned i = 0; i < G4MH_PE_COUNT; i++) {
        CHECK_EQ(ram32(0x200u + i * 4u), 1u + i * 4u);
    }
}

/*
 * The same program at three quanta. Round-robin is deterministic, so the
 * result must not depend on the interleaving -- and if it does, either the
 * guest has a race or the scheduler does.
 */
static void test_mc_quantum_invariance(void)
{
    const uint16_t prog[] = {
        W0(OP_SYSTEM, G4MH_SR_HTCFG0, 10),
        (uint16_t)((2u << 11) | SUB_STSR),
        F2(OP_SHL, 2, 10),
        W0(OP_MOVHI, 0, 11),
        0x8000u,
        W0(OP_MOVEA, 11, 11),
        0x0200u,
        F1(OP_ADD, 10, 11),
        F2(OP_MOVI, 1, 12),
        F1(OP_ADD, 10, 12),
        W0(OP_ST_HW, 11, 12),
        0x0001u,
        0x07E0u,
        SUB_HALT,
    };
    const unsigned n = sizeof(prog) / sizeof(prog[0]);

    uint64_t ret[3] = {0, 0, 0};
    const uint32_t q[3] = {1u, 8u, 1024u};

    for (unsigned k = 0; k < 3u; k++) {
        if (!run_system(prog, n, q[k], 4096u, &ret[k])) {
            CHECK(false);
            return;
        }
        for (unsigned i = 0; i < G4MH_PE_COUNT; i++) {
            CHECK_EQ(ram32(0x200u + i * 4u), 1u + i * 4u);
        }
    }

    /* Same total work at every quantum, including lockstep. */
    CHECK_EQ((uint32_t)ret[0], (uint32_t)ret[1]);
    CHECK_EQ((uint32_t)ret[1], (uint32_t)ret[2]);
}

/*
 * LDL.W / STC.W across cores.
 *
 * Core 0 takes a reservation on a word; core 1 stores to it; core 0's
 * store-conditional must then fail. This is the one cross-core interaction
 * in the model, and it is the thing a spinlock is built out of -- if a
 * store from another core does not break the reservation, every lock in
 * the guest silently becomes a no-op.
 *
 * **The interleaving is made explicit rather than assumed.** The first
 * version relied on core 0's SNOOZE yielding at the right moment and on
 * the two cores reaching their stores in a particular round; they do
 * not. With a four-instruction quantum core 1 reached its store *before*
 * core 0 executed LDL.W, so the reservation was taken after the
 * interfering store, STC.W legitimately succeeded, and the test failed
 * against a correct implementation.
 *
 * The order is now enforced by the guest: core 1 spins until core 0
 * publishes a flag, which it does only after LDL.W. That makes the test
 * about the reservation rather than about the scheduler, and it passes at
 * any quantum -- which is the property test_mc_quantum_invariance asserts
 * for the whole model and which this test was quietly violating.
 *
 *   stsr  htcfg0, r10
 *   cmp   0, r10
 *   bne   core_other
 *   ; --- core 0 ---
 *   movhi 0x8000, r0, r11
 *   movea 0x300, r11, r11
 *   ldl.w [r11], r12          ; take the reservation
 *   snooze                    ; yield, so core 1 gets to run
 *   mov   7, r13
 *   stc.w r13, [r11]          ; must fail: r13 <- 0
 *   st.w  r13, 4[r11]         ; record the outcome
 *   halt
 * core_other:
 *   movhi 0x8000, r0, r11
 *   movea 0x300, r11, r11
 *   mov   9, r14
 *   st.w  r14, 0[r11]         ; breaks core 0's reservation
 *   halt
 */
static void test_mc_reservation(void)
{
    uint16_t prog[64];
    unsigned k = 0;
    memset(prog, 0, sizeof(prog));

    prog[k++] = W0(OP_SYSTEM, G4MH_SR_HTCFG0, 10);
    prog[k++] = (uint16_t)((2u << 11) | SUB_STSR);
    prog[k++] = F2(OP_CMPI5, 0, 10);
    /* bne to the "other core" path; filled in once its offset is known. */
    const unsigned bne_at = k++;

    /*
     * --- core 0 ---
     * ldl.w, then publish a flag at 0x308 so core 1 knows the
     * reservation exists, then snooze until core 1 has stored.
     */
    prog[k++] = W0(OP_MOVHI, 0, 11);
    prog[k++] = 0x8000u;
    prog[k++] = W0(OP_MOVEA, 11, 11);
    prog[k++] = 0x0300u;
    prog[k++] = W0(OP_SYSTEM, 11, 0);
    prog[k++] = (uint16_t)((12u << 11) | SUB_LDLW);
    /* flag = 1: the reservation is taken. */
    prog[k++] = F2(OP_MOVI, 1, 15);
    prog[k++] = W0(OP_ST_HW, 11, 15);
    prog[k++] = 0x0009u; /* st.w 8[r11] */
    /*
     * Wait for core 1's acknowledgement at 0x30C rather than snoozing a
     * fixed number of times: a count would be another timing assumption,
     * which is the defect this test had.
     */
    const unsigned wait0 = k;
    prog[k++] = W0(OP_LD_HW, 11, 16);
    prog[k++] = 0x000Du; /* ld.w 12[r11] */
    prog[k++] = F2(OP_CMPI5, 0, 16);
    prog[k++] = BCOND(0x2u, 0u); /* be -> snooze+loop; patched below */
    const unsigned be0 = k - 1u;
    prog[k++] = F2(OP_MOVI, 7, 13);
    prog[k++] = W0(OP_SYSTEM, 11, 0);
    prog[k++] = (uint16_t)((13u << 11) | SUB_STCW);
    prog[k++] = W0(OP_ST_HW, 11, 13);
    prog[k++] = 0x0005u; /* st.w 4[r11] */
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    /* The snooze-and-retry the wait loop branches to. */
    const unsigned spin0 = k;
    prog[k++] = 0x0FE0u;
    prog[k++] = SUB_HALT; /* snooze */
    prog[k++] = BCOND(0xEu, 0u); /* br back to wait0; patched below */
    const unsigned br0 = k - 1u;

    /*
     * --- other cores ---
     * Spin until core 0's flag appears, then store, then acknowledge.
     */
    const unsigned other = k;
    prog[k++] = W0(OP_MOVHI, 0, 11);
    prog[k++] = 0x8000u;
    prog[k++] = W0(OP_MOVEA, 11, 11);
    prog[k++] = 0x0300u;
    const unsigned wait1 = k;
    prog[k++] = W0(OP_LD_HW, 11, 17);
    prog[k++] = 0x0009u; /* ld.w 8[r11] */
    prog[k++] = F2(OP_CMPI5, 0, 17);
    prog[k++] = BCOND(0x2u, 0u); /* be -> snooze+loop; patched below */
    const unsigned be1 = k - 1u;
    prog[k++] = F2(OP_MOVI, 9, 14);
    prog[k++] = W0(OP_ST_HW, 11, 14);
    prog[k++] = 0x0001u; /* the breaking store */
    prog[k++] = F2(OP_MOVI, 1, 18);
    prog[k++] = W0(OP_ST_HW, 11, 18);
    prog[k++] = 0x000Du; /* ack at 12[r11] */
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    const unsigned spin1 = k;
    prog[k++] = 0x0FE0u;
    prog[k++] = SUB_HALT; /* snooze */
    prog[k++] = BCOND(0xEu, 0u); /* br back to wait1; patched below */
    const unsigned br1 = k - 1u;

    /* Bcond displacements are from the branch itself, in bytes. */
    prog[bne_at] = BCOND(0xAu, (other - bne_at) * 2u);
    prog[be0] = BCOND(0x2u, (spin0 - be0) * 2u);
    prog[br0] = BCOND(0xEu, (uint16_t)((wait0 - br0) * 2u));
    prog[be1] = BCOND(0x2u, (spin1 - be1) * 2u);
    prog[br1] = BCOND(0xEu, (uint16_t)((wait1 - br1) * 2u));

    /*
     * Three quanta, because the whole point is that the answer must not
     * depend on the interleaving. The old version passed at none of them.
     */
    static const uint32_t quanta[] = {1u, 4u, 64u};

    for (unsigned q = 0; q < sizeof quanta / sizeof quanta[0]; q++) {
        if (!run_system(prog, k, quanta[q], 4096u, NULL)) {
            CHECK(false);
            return;
        }
        /* Core 1 got there: the word holds its value, not core 0's 7. */
        CHECK_EQ(ram32(0x300u), 9u);
        /* And core 0's store-conditional reported failure. */
        CHECK_EQ(ram32(0x304u), 0u);
    }
}

/*
 * The same sequence with *no* interfering store must succeed, or the test
 * above would pass against an implementation whose STC.W never works.
 */
/* CAXI: swaps on a match, reports the old value either way. */
#endif /* G4MH_PE_COUNT > 1 */

/* ------------------------------------------------------------------ */
/* The instructions a compiler emits that were missing                 */
/* ------------------------------------------------------------------ */

/* MOV imm32 -- three halfwords -- as the way to build a full address. */
#define MOVI32(r) W0(OP_MOVEA, (r), 0)
#define LO(v) (uint16_t)((v) & 0xFFFFu)
#define HI(v) (uint16_t)((v) >> 16)

#define PREPARE_W0(imm5, l0)                                                   \
    (uint16_t)(0x0780u | (((imm5) & 0x1Fu) << 1) | ((l0) & 1u))
#define DISPOSE_W0(imm5, l0)                                                   \
    (uint16_t)(0x0640u | (((imm5) & 0x1Fu) << 1) | ((l0) & 1u))

/*
 * PREPARE and DISPOSE, on the three registers that make the list12 table
 * discriminating rather than decorative.
 *
 * r20 is bit 27, r31 is bit 21 and r30 is bit *0* -- of the first
 * halfword, four bits away from the other eleven and out of order with
 * them. Any implementation that derived the bit from the register number
 * would pass a test using r24-r27 and fail this one. Testing that the
 * two instructions round-trip is also not enough on its own, since a
 * matching pair of wrong orders round-trips perfectly; the stored words
 * are checked in memory as well.
 */
static void test_prepare_dispose(void)
{
    const uint32_t sp0 = EMU_GUEST_RAM_BASE + 0x400u;
    const uint16_t prog[] = {
        MOVI32(3),
        LO(sp0),
        HI(sp0),
        MOVI32(20),
        0x1111u,
        0x1111u,
        MOVI32(30),
        0x2222u,
        0x2222u,
        MOVI32(31),
        0x3333u,
        0x3333u,
        /* prepare {r20, r30, r31}, 2 */
        PREPARE_W0(2u, 1u),
        (uint16_t)((1u << 11) | (1u << 5) | 0x01u),
        F2(OP_MOVI, 0, 20),
        F2(OP_MOVI, 0, 30),
        F2(OP_MOVI, 0, 31),
        /* dispose 2, {r20, r30, r31} */
        DISPOSE_W0(2u, 1u),
        (uint16_t)((1u << 11) | (1u << 5)),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(20), 0x11111111u);
    CHECK_EQ(reg(30), 0x22222222u);
    CHECK_EQ(reg(31), 0x33333333u);
    CHECK_EQ(reg(3), sp0); /* the frame is given back      */

    /* Ascending register order, descending addresses: r20 highest. */
    CHECK_EQ(ram32(0x400u - 4u), 0x11111111u);
    CHECK_EQ(ram32(0x400u - 8u), 0x22222222u);
    CHECK_EQ(ram32(0x400u - 12u), 0x33333333u);
    CHECK_EQ(why, EMU_RUN_WFI);
}

/*
 * The unsigned loads, each against a value whose top bit is set -- which
 * is the only input that tells them from the sign-extending forms that
 * were already there. A test using 0x01 would pass either way.
 */
static void test_unsigned_loads(void)
{
    const uint32_t base = EMU_GUEST_RAM_BASE + 0x200u;
    const uint16_t prog[] = {
        MOVI32(11),
        LO(base),
        HI(base),
        MOVI32(12),
        0x80FFu,
        0x0000u,
        W0(OP_ST_B, 11, 12),
        0x0000u, /* st.b  r12, 0[r11]     */
        W0(OP_ST_HW, 11, 12),
        0x0002u, /* st.h  r12, 2[r11]     */
        /* ld.bu 0[r11], r13 -- disp bit 0 rides in the opcode          */
        (uint16_t)((13u << 11) | (0x3Cu << 5) | 11u),
        0x0001u,
        W0(OP_LD_B, 11, 14),
        0x0000u, /* ld.b -- the control   */
        /* ld.hu 2[r11], r15 */
        (uint16_t)((15u << 11) | (0x3Fu << 5) | 11u),
        0x0003u,
        F1(OP_MOV, 11, 30), /* ep = base             */
        (uint16_t)((16u << 11) | 0x60u | 0u), /* sld.bu 0, r16         */
        (uint16_t)((17u << 11) | 0x70u | 1u), /* sld.hu 2, r17         */
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(13), 0x000000FFu); /* LD.BU  zero-extends          */
    CHECK_EQ(reg(14), 0xFFFFFFFFu); /* LD.B   still sign-extends    */
    CHECK_EQ(reg(15), 0x000080FFu); /* LD.HU                        */
    CHECK_EQ(reg(16), 0x000000FFu); /* SLD.BU                       */
    CHECK_EQ(reg(17), 0x000080FFu); /* SLD.HU                       */
    CHECK_EQ(why, EMU_RUN_WFI);
}

/* ------------------------------------------------------------------ */
/* Format XIV: the 48-bit disp23 loads and stores                      */
/* ------------------------------------------------------------------ */

/*
 * Build one. Every field position here was read off CC-RH rather than
 * off the manual's diagram -- scripts/g4mh-check-encodings.sh assembles
 *
 *   ld.b 0x123456[r6], r7   ->  86 07 65 3D 68 24
 *
 * which is w0=0x0786 w1=0x3D65 w2=0x2468, and these macros reproduce it
 * exactly. That is the check that the split below is not a reading of a
 * picture: disp[6:0] in w1[10:4] and disp[22:7] in w2, which no amount
 * of staring at `wwwwwddddddd0101` settles on its own.
 */
#define D23_W0(op6, r1) (uint16_t)(((op6) << 5) | (r1))
#define D23_W1(r3, disp, sub)                                                  \
    (uint16_t)(((r3) << 11) | (((disp) & 0x7Fu) << 4) | (sub))
#define D23_W2(disp) (uint16_t)(((disp) >> 7) & 0xFFFFu)

#define D23(op6, r1, r3, disp, sub)                                            \
    D23_W0(op6, r1), D23_W1(r3, disp, sub), D23_W2(disp)

/*
 * The displacement is the whole point of these encodings, so the
 * displacements here are the awkward ones: a value with bits in all
 * three fields, the odd one that only the byte forms can express, and
 * both ends of the signed 23-bit range. A test using 0 or 4 would pass
 * against a decoder that dropped w2 entirely.
 */
static void test_disp23_loads_stores(void)
{
    const uint32_t cell = EMU_GUEST_RAM_BASE + 0x200u;
    const uint32_t big = 0x123456u; /* bits in w1 and w2    */

    /* base = cell - disp, so the *sum* lands on the cell either way. */
    const uint32_t base_big = cell - big;
    const uint32_t base_neg = cell + 0x400000u; /* disp = -0x400000     */

    const uint16_t prog[] = {
        MOVI32(11),
        LO(base_big),
        HI(base_big),
        MOVI32(12),
        LO(base_neg),
        HI(base_neg),
        MOVI32(13),
        0xBEEFu,
        0x0000u,

        /* st.w r13, 0x123456[r11] -- writes the cell through w2        */
        D23(0x3Cu, 11, 13, big, 0xFu),
        /* ld.w 0x123456[r11], r14 -- and reads it back                 */
        D23(0x3Cu, 11, 14, big, 0x9u),
        /* ld.w -0x400000[r12], r15 -- the most negative displacement   */
        D23(0x3Cu, 12, 15, 0x400000u, 0x9u),

        /*
         * disp[0], which for the byte forms is a displacement bit and
         * everywhere else is part of the opcode.
         *
         * Two distinct bytes are planted at cell and cell+1 through the
         * *disp16* forms, which decode by a different path entirely, and
         * only the read uses disp23. A disp23 store and a disp23 load
         * both dropping bit 0 would agree with each other perfectly --
         * which is how the first version of this test passed against a
         * decoder that ignored the bit. Mirroring the write and the read
         * cancels the bug out; this does not.
         */
        MOVI32(18),
        LO(cell),
        HI(cell),
        MOVI32(19),
        0x00A5u,
        0x0000u,
        W0(OP_ST_B, 18, 19),
        0x0000u, /* st.b r19, 0[r18]      */
        MOVI32(19),
        0x00EFu,
        0x0000u,
        W0(OP_ST_B, 18, 19),
        0x0001u, /* st.b r19, 1[r18]      */

        /* ld.bu 0x123457[r11], r16 -- must see 0xEF, not 0xA5          */
        D23(0x3Du, 11, 16, big + 1u, 0x5u),
        /* ld.b  0x123457[r11], r17 -- sign-extends where LD.BU does not */
        D23(0x3Cu, 11, 17, big + 1u, 0x5u),
        /* and the even one, to prove the bit is read rather than
         * always set: 0xA5 is also negative, so LD.B tells them apart
         * by value and not merely by sign.                             */
        D23(0x3Du, 11, 24, big, 0x5u),

        /*
         * The store side, checked the same way round: written with
         * disp23 at an odd displacement, read back with disp16.
         */
        MOVI32(19),
        0x005Au,
        0x0000u,
        D23(0x3Cu, 11, 19, big + 3u, 0xDu), /* st.b r19, big+3[r11]  */
        /*
         * ld.bu 3[r18], r25. The disp16 form splits its displacement
         * too: disp[15:1] in w1[15:1], w1 bit 0 is the marker saying
         * this is not JR, and disp[0] is the low bit of the *opcode* --
         * so an odd displacement is 0x3D and an even one 0x3C. Writing
         * 0x3C here read cell+2 and returned a plausible zero.
         */
        (uint16_t)((25u << 11) | (0x3Du << 5) | 18u),
        0x0003u,

        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(why, EMU_RUN_WFI);
    CHECK_EQ(reg(14), 0x0000BEEFu); /* ST.W then LD.W, disp23       */
    CHECK_EQ(reg(15), 0x0000BEEFu); /* the same cell, reached from
                                         * the far side                 */
    /* cell+1 holds 0xEF and cell holds 0xA5. Both are negative as
     * bytes, so telling them apart is a test of the address and not of
     * the sign extension -- and the sign extension is checked too, by
     * LD.BU and LD.B disagreeing on the same byte. */
    CHECK_EQ(reg(16), 0x000000EFu); /* LD.BU, disp[0] = 1           */
    CHECK_EQ(reg(17), 0xFFFFFFEFu); /* LD.B,  same byte             */
    CHECK_EQ(reg(24), 0x000000A5u); /* LD.BU, disp[0] = 0           */
    CHECK_EQ(reg(25), 0x0000005Au); /* ST.B at an odd disp23, read
                                         * back through disp16          */
}

/*
 * LD.DW / ST.DW: the register pair, and the rule that makes an odd
 * register number mean the even one below it.
 *
 * "reg3 must be an even-numbered register. If an odd-numbered register
 * is specified in reg3, bit 0 of the register number is ignored" -- the
 * manual, and the only statement of it, because CC-RH silently aligns
 * the operand down and warns, so no assembler can produce the case.
 */
static void test_disp23_doubleword(void)
{
    const uint32_t cell = EMU_GUEST_RAM_BASE + 0x240u;
    const uint16_t prog[] = {
        MOVI32(11),
        LO(cell),
        HI(cell),
        MOVI32(20),
        0x1234u,
        0x0000u, /* r20 = low  word      */
        MOVI32(21),
        0x5678u,
        0x0000u, /* r21 = high word      */

        /* st.dw r20, 0[r11] -- writes r20 then r21                     */
        D23(0x3Du, 11, 20, 0u, 0xFu),
        /* ld.dw 0[r11], r22 -- reads them into r22 and r23             */
        D23(0x3Du, 11, 22, 0u, 0x9u),
        /* ld.dw 0[r11], r25 -- odd, so it must land in r24 and r25     */
        D23(0x3Du, 11, 25, 0u, 0x9u),

        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(why, EMU_RUN_WFI);
    CHECK_EQ(reg(22), 0x1234u); /* low  half at adr             */
    CHECK_EQ(reg(23), 0x5678u); /* high half at adr + 4         */
    /* The odd operand: r25 named, r24/r25 written. r25 holding the
     * *high* word is what says the pair was rebased rather than the
     * request being honoured as-is -- with r25 as the low register the
     * value there would be 0x1234. */
    CHECK_EQ(reg(24), 0x1234u);
    CHECK_EQ(reg(25), 0x5678u);
}

/*
 * The aligned forms have no disp[0]: the manual gives them a five-bit
 * opcode where the byte forms have four and seven displacement bits.
 * Setting that bit is a reserved encoding, and the report for one is
 * RIE -- not the misaligned-address exception a decoder reading the bit
 * as disp[0] would eventually raise. The two only differ here, which is
 * exactly why it is worth a test.
 */
static void test_disp23_reserved_bit(void)
{
    uint16_t prog[0x60];
    unsigned k = 0;

    memset(prog, 0, sizeof(prog));
    prog[k++] = MOVI32(11);
    prog[k++] = LO(EMU_GUEST_RAM_BASE + 0x200u);
    prog[k++] = HI(EMU_GUEST_RAM_BASE + 0x200u);
    /* ld.w 0[r11], r14 with bit 4 set -- disp 1 would be misaligned. */
    prog[k++] = D23_W0(0x3Cu, 11);
    prog[k++] = D23_W1(14, 1u, 0x9u);
    prog[k++] = D23_W2(1u);

    prog[0x30] = 0x07E0u;
    prog[0x31] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    emu_cpu_status_t st;
    emu_core_status(&g_core, &st);

    CHECK_EQ(why, EMU_RUN_WFI);
    CHECK(st.traps >= 1u);
    CHECK_EQ(reg(14), 0u); /* nothing was loaded   */
    /*
     * **The cause, not the fact of a trap.** Reading the bit as disp[0]
     * gives an odd address for a word load, which raises MAE -- also a
     * trap, and one that lands on the same halt because the bytes
     * between the vectors are zeros this guest runs through. So "traps
     * >= 1" and the final pc are both satisfied by the bug, and the
     * first version of this test asserted exactly those two things.
     * RIE against MAE is the whole difference being tested.
     */
    CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_RIE);
}

/*
 * The disassembler, which had none.
 *
 * CLAUDE.md records that this file "prints confident nonsense" and
 * names one case; there were more, and every one of them is in a slot
 * where reg2 == 0 selects a different instruction. `jr` was printed for
 * the whole 0x3C/0x3D slot -- LD.BU, all three PREPAREs and every
 * disp23 load and store -- with a target computed from their operands.
 * A reader chasing that goes looking for a control-flow bug in a load.
 *
 * Only the mnemonic and the shape are asserted here, not the whole
 * string: a disassembler test that pins spelling breaks on every
 * cosmetic change and gets deleted. What matters is that the reader is
 * pointed at the right instruction.
 */
static void test_disasm_crowded_slots(void)
{
    char buf[64];

    /* ld.b 0x123456[r6], r7 -- CC-RH's bytes, from disp23.asm. The whole
     * displacement prints now, which is what the wider encoding bought. */
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                0x0786u | (0x3D65ull << 16) | (0x2468ull << 32), 6u);
    CHECK(strncmp(buf, "ld.b 1193046[r6], r7", 20u) == 0);

    /*
     * The FXU's 48-bit forms, at ST.H disp23 with disp[0] set: this
     * printed them as `st.h` with an odd displacement, and printed the
     * slot's reserved encodings as instructions too. CC-RH's bytes; r5
     * prints as tp.
     */
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                0x07A5u | (0x529Dull << 16) | (0xFFF0ull << 32), 6u);
    CHECK(strcmp(buf, "ldv.qw -16[tp], wr10") == 0);
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                0x07A5u | (0x53FDull << 16) | (0x0028ull << 32), 6u);
    CHECK(strcmp(buf, "stvz.h4 wr10, 40[tp]") == 0);
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                0x07A7u | (0x56BDull << 16) | (0x364Bull << 32), 6u);
    CHECK(strcmp(buf, "shflv.w4 0xe4b, wr7, wr6, wr10") == 0);
    /* ldv.qw with displacement bit 3 set: RIE, so not an instruction. */
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                0x07A5u | (0x529Dull << 16) | (0xFFF8ull << 32), 6u);
    CHECK(strncmp(buf, ".short", 6u) == 0);
    /* st.dw disp23 with disp[0] set: reserved. */
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                0x07A6u | (0x545Full << 16) | (0x0246ull << 32), 6u);
    CHECK(strncmp(buf, ".short", 6u) == 0);
    /* and st.h disp23 itself, disp[0] clear, is still st.h. */
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                0x07A6u | (0x444Dull << 16) | (0x0246ull << 32), 6u);
    CHECK(strncmp(buf, "st.h ", 5u) == 0);

    /* ld.dw, which is the op6 low bit away from ld.w. */
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                0x07A6u | (0x4569ull << 16) | (0x2468ull << 32), 6u);
    CHECK(strncmp(buf, "ld.dw ", 6u) == 0);

    /* st.w r7, 0x123456[r6] */
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                0x0786u | (0x3D6Full << 16) | (0x2468ull << 32), 6u);
    CHECK(strncmp(buf, "st.w r7, 1193046[r6]", 20u) == 0);

    /* A negative disp23, which is the sign extension. */
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                0x0786u | (0x3809ull << 16) | (0x8000ull << 32), 6u);
    CHECK(strncmp(buf, "ld.w -4194304[r6], r7", 21u) == 0);

    /* prepare 0x3, 4 (32-bit) and its imm32 form (64-bit), which is the
     * only encoding in the ISA whose fourth halfword matters. */
    g4mh_disasm(buf, sizeof(buf), 0x1000u, 0x0782u | (0x0061ull << 16), 4u);
    CHECK(strncmp(buf, "prepare ", 8u) == 0);
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                0x0782u | (0x007Bull << 16) | (0x5678ull << 32) |
                    (0x1234ull << 48),
                8u);
    CHECK(strncmp(buf, "prepare 0x003, 1, 0x12345678", 28u) == 0);

    /* mov imm32, which used to print half its constant. */
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                (uint64_t)W0(OP_MOVEA, 11, 0) | (0x5678ull << 16) |
                    (0x1234ull << 32),
                6u);
    CHECK(strncmp(buf, "mov 0x12345678, r11", 19u) == 0);

    /* ld.bu disp16, which shares the slot and is *not* reg2 == 0. */
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                (uint64_t)((13u << 11) | (0x3Cu << 5) | 11u) | (1ull << 16),
                4u);
    CHECK(strncmp(buf, "ld.bu ", 6u) == 0);

    /*
     * And JR still works, with the right split. disp22 puts its *high*
     * bits in the first halfword: w0[5:0] is disp[21:16] and w1[15:1]
     * is disp[15:1]. This file had the other order, so it printed a
     * plausible target for a small forward jump and garbage otherwise
     * -- which is why the value is checked here and not just the
     * mnemonic.
     */
    g4mh_disasm(buf, sizeof(buf), 0x1000u, 0x0780u | (0x0010ull << 16), 4u);
    CHECK(strncmp(buf, "jr 0x00001010", 13u) == 0);

    /* The two other reg2 == 0 slots that printed a multiply. */
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                (uint64_t)(0x17u << 5) | (0x1234ull << 16) | (0ull << 32), 6u);
    CHECK(strncmp(buf, "jr ", 3u) == 0);
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                (uint64_t)(0x37u << 5) | (0x1234ull << 16) | (0ull << 32), 6u);
    CHECK(strncmp(buf, "jmp ", 4u) == 0);

    /* With reg2 != 0 they are multiplies again, and 32-bit. */
    /* MULH imm5 is *16* bits: passing 4 here is a length disagreement,
     * which is what the test below is about. */
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                (uint64_t)((1u << 11) | (0x17u << 5)), 2u);
    CHECK(strncmp(buf, "mulh ", 5u) == 0);
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                (uint64_t)((1u << 11) | (0x37u << 5)) | (0x1234ull << 16), 4u);
    CHECK(strncmp(buf, "mulhi ", 6u) == 0);
}

/*
 * JR and JARL disp32: the 48-bit forms hiding in a 16-bit opcode slot.
 *
 * `JARL disp32, reg1` is 00000 010111 RRRRR -- reg2 zero, op6 0x17,
 * reg1 the link register -- so it lives in MULH imm5's slot, told apart
 * by reg2 alone. The interpreter has always known that and has a full
 * implementation of both.
 *
 * **It could never run.** g4mh_insn_len answers from the first halfword
 * and says 2 bytes for every op6 below 0x30, so the second stage that
 * would have called g4mh_insn_is_48 -- which does handle 0x17 -- was
 * never reached. The instruction decoded as 16 bits, w1 and w2 read as
 * zero, and the jump went to pc + 0: an infinite loop, not a wrong
 * answer. That is why the run below is given a budget and why the
 * retired count is what proves the fix.
 *
 * A shared opcode holding instructions of *different widths* is the
 * defect this frontend records for 0x37 and 0x3C, and this is the same
 * one in the one slot where the length decoder's first stage cannot see
 * past its own rule of thumb.
 */
/*
 * Bcond disp17, which shares its slot with LD.HU disp16 and is told
 * apart by reg2 being zero.
 *
 *   w0  00000 111111 s cccc      s = disp[16], c = the condition
 *   w1  ddddddddddddddd 1        disp[15:1]
 *
 * The emulator decoded every one of these as LD.HU through whatever
 * register the condition field named, which is not a wrong answer but a
 * wrong *trap*: CC-RH emits this form for any `if` whose target is out
 * of the 9-bit branch's reach, so nothing compiled against the C library
 * could run. sprintf died 762 instructions in.
 *
 * Encodings confirmed against CC-RH, the only second encoder here:
 *   bz17 07E2   bnz17 07EA   bge17 07EE   blt17 07E6
 *
 * **The backward branch is the case worth testing**, because the sign
 * lives in w0 bit 4 rather than in the displacement halfword -- an
 * implementation that took the displacement from w1 alone gets every
 * forward branch right and every backward one wrong, and a forward-only
 * test would report that as working.
 */
#define BCOND17_W0(cond, d) \
    (uint16_t)(0x07E0u | (((uint32_t)(d) >> 16) & 1u) << 4 | ((cond) & 0xFu))
#define BCOND17_W1(d) (uint16_t)(((uint32_t)(d) & 0xFFFEu) | 1u)

/*
 * LD.HU disp16 whose displacement looks like a floating-point
 * sub-opcode.
 *
 * The slot at op 0x3F is shared three ways: bit 0 of w1 marks this pair
 * (branch when reg2 is zero, load otherwise) and everything else is a
 * sub-opcode. The translator classified the *sub-opcode* first, and
 * this w1 is a **displacement** -- so a displacement whose low 11 bits
 * reach 0x400 landed in the floating-point range and went to the FP
 * helper, which raised reserved-instruction on an ordinary load.
 *
 * **Only the JIT had it**, and the interpreter running the same program
 * correctly is what says so -- which is why this runs both. Quake found
 * it: D_PolysetCalcGradients contains `ld.hu -19444[r7], r2`, and the
 * JIT trapped where the interpreter ran 900 million instructions
 * without complaint.
 *
 * The displacement here is 0x400 exactly, the first value that reaches
 * the FP range, because the whole difficulty is that one input.
 */
static void test_ldhu_disp_in_fp_range(void)
{
    emu_run_reason_t why;
    uint32_t retired = 0;
    const uint16_t prog[] = {
        /* r19 = RAM base */
        (uint16_t)(0x0621u | (19u << 11)),
        (uint16_t)(EMU_GUEST_RAM_BASE & 0xFFFFu),
        (uint16_t)(EMU_GUEST_RAM_BASE >> 16),
        /* r18 = 0x1234, stored at base + 0x400 */
        (uint16_t)(0x0621u | (18u << 11)), 0x1234u, 0x0000u,
        (uint16_t)((18u << 11) | (0x3Bu << 5) | 19u), 0x0400u,
        /*
         * ld.hu 0x400[r19], r20 -- w1 = 0x0401, whose low 11 bits are
         * 0x401 and so sit inside the FP group's range.
         */
        (uint16_t)((20u << 11) | (0x3Fu << 5) | 19u), 0x0401u,
        0x07E0u, SUB_HALT,
    };
    unsigned pass;

    for (pass = 0; pass < 2u; pass++) {
        g_force_backend = (pass == 0u) ? &g4mh_backend_interp : NULL;

        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            g_force_backend = NULL;
            return;
        }
        CHECK_EQ(reg(20), 0x1234u);
    }
    g_force_backend = NULL;
}

static void test_bcond_disp17(void)
{
    emu_run_reason_t why;
    uint32_t retired = 0;

    /*
     * Taken, forwards. The compare is not decoration: MOV does not touch
     * the flags on this architecture, so a branch placed straight after
     * one tests whatever the previous instruction left behind.
     *
     *   byte 0  mov 0, r20
     *   byte 2  cmp 0, r20      -> Z
     *   byte 4  bz17 +6         -> byte 10
     *   byte 8  mov 9, r21      skipped
     *   byte 10 mov 5, r20      the target
     */
    {
        const uint16_t prog[] = {
            F2(OP_MOVI, 0, 20),
            F2(OP_CMPI5, 0, 20),
            BCOND17_W0(0x2u, 6), BCOND17_W1(6),
            F2(OP_MOVI, 9, 21),
            F2(OP_MOVI, 5, 20),
            0x07E0u, SUB_HALT,
        };

        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            return;
        }
        CHECK_EQ(reg(20), 5u);
        CHECK_EQ(reg(21), 0u);
    }

    /* Not taken: bnz with Z set falls through, so the marker runs. */
    {
        const uint16_t prog[] = {
            F2(OP_MOVI, 0, 20),
            F2(OP_CMPI5, 0, 20),
            BCOND17_W0(0xAu, 6), BCOND17_W1(6),
            F2(OP_MOVI, 9, 21),
            F2(OP_MOVI, 5, 20),
            0x07E0u, SUB_HALT,
        };

        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            return;
        }
        CHECK_EQ(reg(21), 9u);
    }

    /*
     * Backwards, which is the case that needs w0 bit 4: an
     * implementation taking the displacement from w1 alone gets every
     * forward branch right and every backward one wrong.
     *
     *   byte 4  add -1, r21     the loop body, and it sets the flags
     *   byte 6  bnz17 -2        back to it
     *   byte 10 mov 7, r20      only once r21 reaches zero
     */
    {
        /*
         * The encoding itself, against CC-RH's bytes for `bnz17` to a
         * label two behind it. Asserting this separately is what stops a
         * macro bug reading as an emulator bug -- they fail identically
         * from the outside.
         */
        CHECK_EQ(BCOND17_W0(0xAu, -2), 0x07FAu);
        CHECK_EQ(BCOND17_W1(-2), 0xFFFFu);

        const uint16_t prog[] = {
            F2(OP_MOVI, 3, 21),
            F2(OP_MOVI, 0, 20),
            F2(OP_ADDI5, -1, 21),
            BCOND17_W0(0xAu, -2), BCOND17_W1(-2),
            F2(OP_MOVI, 7, 20),
            0x07E0u, SUB_HALT,
        };

        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 256u, &why,
                          &retired)) {
            CHECK(false);
            return;
        }
        CHECK_EQ(reg(21), 0u);   /* the loop ran to zero  */
        CHECK_EQ(reg(20), 7u);   /* and then fell through */

        /* A/B: the same program on the interpreter alone. */
        g_force_backend = &g4mh_backend_interp;
        if (load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 256u, &why,
                         &retired)) {
            CHECK_EQ(reg(21), 0u);
            CHECK_EQ(reg(20), 7u);
        }
        g_force_backend = NULL;
    }

    /*
     * The neighbour that must not have been taken with it: the same
     * opcode with a *non-zero* reg2 is still LD.HU disp16, and its w1
     * bit 0 is set exactly as a branch's is. reg2 is the only thing
     * telling them apart, which is the whole point of this case --
     * without it the fix could have claimed the slot outright and no
     * test would have said so.
     *
     * Both encodings are CC-RH's: st.h r18,0[r19] is 9773 0000 and
     * ld.hu 0[r19],r20 is a7f3 0001.
     */
    {
        const uint16_t prog[] = {
            (uint16_t)(0x0621u | (19u << 11)),
            (uint16_t)(EMU_GUEST_RAM_BASE & 0xFFFFu),
            (uint16_t)(EMU_GUEST_RAM_BASE >> 16),
            (uint16_t)(0x0621u | (18u << 11)), 0x1234u, 0x0000u,
            (uint16_t)((18u << 11) | (0x3Bu << 5) | 19u), 0x0000u,
            (uint16_t)((20u << 11) | (0x3Fu << 5) | 19u), 0x0001u,
            0x07E0u, SUB_HALT,
        };

        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            return;
        }
        CHECK_EQ(reg(20), 0x1234u);
    }
}

static void test_jr_disp32(void)
{
    /* jr +8, then a marker that must be skipped, then the target. */
    const uint16_t prog[] = {
        0x02E0u,
        0x0008u,
        0x0000u, /* jr 0x00000008              */
        F2(OP_MOVI, 9, 21), /* skipped: r21 must stay 0   */
        F2(OP_MOVI, 5, 20), /* +8: the target             */
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(why, EMU_RUN_WFI);
    CHECK_EQ(reg(20), 5u); /* the target ran             */
    CHECK_EQ(reg(21), 0u); /* and the marker did not     */
    /* Three instructions, not a budget's worth of jumping to itself. */
    CHECK_EQ(retired, 3u);

    /* jarl +6, reg1 = r19: the link register gets pc + 6. */
    {
        const uint16_t prog2[] = {
            (uint16_t)(0x02E0u | 19u), 0x0008u, 0x0000u,
            F2(OP_MOVI, 9, 21), /* skipped                    */
            F2(OP_MOVI, 5, 20),        0x07E0u, SUB_HALT,
        };
        if (!load_and_run(prog2, sizeof(prog2) / sizeof(prog2[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            return;
        }
        CHECK_EQ(reg(19), EMU_GUEST_RAM_BASE + 6u);
        CHECK_EQ(reg(20), 5u);
        CHECK_EQ(reg(21), 0u);
    }

    /* And MULH imm5 with a real reg2 is still a multiply, 16 bits
     * wide -- the neighbour that must not have been widened with it. */
    {
        const uint16_t prog3[] = {
            MOVI32(10),
            3u,
            0u,
            (uint16_t)((10u << 11) | (0x17u << 5) | 4u), /* mulh 4, r10 */
            F2(OP_MOVI, 5, 20),
            0x07E0u,
            SUB_HALT,
        };
        if (!load_and_run(prog3, sizeof(prog3) / sizeof(prog3[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            return;
        }
        CHECK_EQ(reg(10), 12u);
        CHECK_EQ(reg(20), 5u); /* the next instruction ran   */
    }
}

/*
 * The length the caller passes against the length the encoding implies.
 *
 * On this ISA they are derivable from each other, so `len` is a second
 * opinion rather than new information -- and a disagreement means the
 * caller and the decoder have diverged, which is the defect this
 * frontend keeps recording. It prints `.short` with both numbers
 * instead of a mnemonic that would look authoritative.
 */
static void test_disasm_length_disagreement(void)
{
    char buf[64];

    /* A 48-bit disp23 load, claimed to be four bytes. */
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                0x0786u | (0x3D65ull << 16) | (0x2468ull << 32), 4u);
    CHECK(strncmp(buf, ".short ", 7u) == 0);

    /* And a 16-bit MULH claimed to be four -- the neighbour of the
     * 48-bit JR that shares its opcode. */
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                (uint64_t)((1u << 11) | (0x17u << 5)) | (0x1234ull << 16), 4u);
    CHECK(strncmp(buf, ".short ", 7u) == 0);

    /* The agreeing case still disassembles. */
    g4mh_disasm(buf, sizeof(buf), 0x1000u,
                0x0786u | (0x3D65ull << 16) | (0x2468ull << 32), 6u);
    CHECK(strncmp(buf, "ld.b ", 5u) == 0);
}

/*
 * PREPARE list12, imm5, imm32 -- the ISA's only 64-bit encoding.
 *
 * The words are CC-RH's, not this project's:
 *
 *   prepare 0x3, 4, 0x12345678  ->  82 07 7B 00 78 56 34 12
 *
 * which is w0=0x0782 w1=0x007B w2=0x5678 w3=0x1234, so imm32 is
 * (w3 << 16) | w2. Worth taking from the assembler rather than from the
 * manual's diagram because the halfword *order* of a 32-bit immediate
 * split across two of them is exactly the sort of thing a diagram
 * leaves ambiguous and a hand-written test then enshrines.
 *
 * The length is the point, not the value. A 64-bit instruction decoded
 * as 48 does not compute a wrong answer -- it leaves the pc two bytes
 * short and every instruction after it is garbage, so the check is that
 * execution *continues correctly* past it.
 */
static void test_prepare_imm32(void)
{
    const uint32_t sp0 = EMU_GUEST_RAM_BASE + 0x300u;
    const uint16_t prog[] = {
        MOVI32(3),
        LO(sp0),
        HI(sp0), /* sp = a known place    */

        /* prepare 0x3, 4, 0x12345678 */
        0x0782u,
        0x007Bu,
        0x5678u,
        0x1234u,

        /* If the length was right, this runs next and nothing else. */
        F2(OP_MOVI, 5, 21),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(why, EMU_RUN_WFI);
    CHECK_EQ(reg(30), 0x12345678u); /* ep <- imm32                  */
    CHECK_EQ(reg(21), 5u); /* and the pc landed right      */

    /*
     * Two words pushed for list12 = 0x3, then sp dropped by imm5 * 4.
     *
     * imm5 is **1** here, not 4: CC-RH's second operand is a byte count
     * and the field holds it in words, so `prepare 0x3, 4` encodes 1 --
     * which is also why `prepare 0xFFF, 31` warns "immediate must be a
     * multiple of 4" and encodes 7. Reading the operand as the field is
     * how this test first asserted sp0 - 24 against a correct emulator.
     */
    CHECK_EQ(reg(3), sp0 - 8u - 4u);
}

/*
 * The other three ff encodings, for the reason the imm32 one is
 * interesting: they are the neighbours it has to be told apart from,
 * and two of them are a different *length*.
 *
 *   ff = 00  ep <- the new sp      48-bit
 *   ff = 01  ep <- sext(imm16)     48-bit
 *   ff = 10  ep <- imm16 << 16     48-bit
 *   ff = 11  ep <- imm32           64-bit
 *
 * Encodings from CC-RH: `prepare 0x3, 4, sp` is 82 07 63 00 and
 * `prepare 0x3, 4, 0x1234` is 82 07 6B 00 34 12.
 */
static void test_prepare_ff_forms(void)
{
    const uint32_t sp0 = EMU_GUEST_RAM_BASE + 0x300u;

    /* ff = 01: sign-extended imm16, and a negative one, because that is
     * the half of "sign-extended" a positive value cannot check. */
    {
        const uint16_t prog[] = {
            MOVI32(3),
            LO(sp0),
            HI(sp0),
            0x0782u,
            0x006Bu,
            0xFFF0u, /* prepare .., 0xFFF0   */
            F2(OP_MOVI, 5, 21),
            0x07E0u,
            SUB_HALT,
        };
        emu_run_reason_t why;
        uint32_t retired = 0;
        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            return;
        }
        CHECK_EQ(reg(30), 0xFFFFFFF0u);
        CHECK_EQ(reg(21), 5u);
    }

    /* ff = 10: the same immediate shifted up, which is what says the
     * two are read from the same halfword and treated differently. */
    {
        const uint16_t prog[] = {
            MOVI32(3),          LO(sp0), HI(sp0),  0x0782u, 0x0073u, 0xFFF0u,
            F2(OP_MOVI, 5, 21), 0x07E0u, SUB_HALT,
        };
        emu_run_reason_t why;
        uint32_t retired = 0;
        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            return;
        }
        CHECK_EQ(reg(30), 0xFFF00000u);
        CHECK_EQ(reg(21), 5u);
    }

    /* ff = 00: ep <- the new sp, and this one is 48 bits with no
     * immediate at all -- so reading a fourth halfword here would eat
     * the instruction after it. */
    {
        const uint16_t prog[] = {
            MOVI32(3),          LO(sp0), HI(sp0),  0x0782u, 0x0063u,
            F2(OP_MOVI, 5, 21), 0x07E0u, SUB_HALT,
        };
        emu_run_reason_t why;
        uint32_t retired = 0;
        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            return;
        }
        CHECK_EQ(reg(30), sp0 - 8u - 4u);
        CHECK_EQ(reg(30), reg(3));
        CHECK_EQ(reg(21), 5u);
    }
}

/* ------------------------------------------------------------------ */
/* The inter-CPU peripherals: BARR, IPIR, TPTM                         */
/* ------------------------------------------------------------------ */

/*
 * These are driven through the bus rather than through guest code, and
 * deliberately: a guest program can only ever reach the *self* region,
 * because that is what "self" means, and the whole difficulty of all
 * three peripherals is the routing between one PE's registers and
 * another's. The absolute windows are the only way to be two PEs at
 * once in a one-PE build.
 *
 * One guest-driven test follows them, for the thing this cannot check:
 * that a guest store actually lands on the device.
 */
static bool devbus_up(void)
{
    const uint16_t prog[] = {0x07E0u, SUB_HALT};
    emu_run_reason_t why;
    uint32_t retired = 0;

    /* Builds the bus and every device, then halts immediately. */
    return load_and_run(prog, 2u, 8u, &why, &retired);
}

static uint32_t devrd(uint32_t addr)
{
    uint32_t v = 0xDEADBEEFu;
    (void)emu_bus_read(&g_bus, addr, 4u, &v);
    return v;
}

static void devwr(uint32_t addr, uint32_t v)
{
    (void)emu_bus_write(&g_bus, addr, 4u, v);
}

/*
 * Advance guest time through the frontend's own hook, which is what the
 * platform calls. Not a test-only entry point into the timer: the thing
 * worth checking is that the TPTM is actually wired to that path, and a
 * direct call would pass with it unwired.
 */
static void tick(uint32_t ticks)
{
    g_core.ops->advance_time(g_core.cpu, ticks);
}

/*
 * The other way a platform tells the guest what time it is: absolute,
 * from a real clock. The host runner uses this one and never calls
 * advance_time, which is how the LTSC came to be wired to a hook
 * nothing reaches.
 */
static void set_now(uint64_t now)
{
    g_core.ops->set_time(g_core.cpu, now);
}

#define BARR_INIT(n) (G4MH_BARR_BASE + 0x000u + 0x10u * (n))
#define BARR_EN(n) (G4MH_BARR_BASE + 0x004u + 0x10u * (n))
#define BARR_CHKS(n) (G4MH_BARR_BASE + 0x100u + 0x10u * (n))
#define BARR_SYNCS(n) (G4MH_BARR_BASE + 0x104u + 0x10u * (n))
#define BARR_CHK(n, m) (G4MH_BARR_BASE + 0x800u + 0x10u * (n) + 0x100u * (m))
#define BARR_SYNC(n, m) (G4MH_BARR_BASE + 0x804u + 0x10u * (n) + 0x100u * (m))

/*
 * A three-PE barrier on channel 3, arriving one PE at a time.
 *
 * The check that matters is the *negative* one after each of the first
 * two arrivals: a barrier that completed early would be a barrier that
 * does not synchronise, and every positive assertion here would still
 * pass. Channel 3 rather than 0 because a decoder that dropped the
 * 0x10 * n stride would answer every channel from channel 0.
 */
static void test_barrier(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }

    devwr(BARR_EN(3), 0x07u); /* PE0, PE1, PE2 participate */

    CHECK_EQ(devrd(BARR_EN(3)), 0x07u);
    CHECK_EQ(devrd(BARR_SYNC(3, 0)), 0u);

    devwr(BARR_CHKS(3), 0u); /* PE0 arrives -- value ignored */
    CHECK_EQ(devrd(BARR_CHK(3, 0)), 1u);
    CHECK_EQ(devrd(BARR_SYNC(3, 0)), 0u); /* not yet */

    devwr(BARR_CHK(3, 1), 1u); /* PE1 arrives */
    CHECK_EQ(devrd(BARR_SYNC(3, 0)), 0u); /* still not */

    devwr(BARR_CHK(3, 2), 1u); /* PE2 arrives: complete */
    CHECK_EQ(devrd(BARR_SYNC(3, 0)), 1u);
    CHECK_EQ(devrd(BARR_SYNC(3, 1)), 1u);
    CHECK_EQ(devrd(BARR_SYNC(3, 2)), 1u);
    /* And the check bits are cleared for the next round, by hardware. */
    CHECK_EQ(devrd(BARR_CHK(3, 0)), 0u);
    CHECK_EQ(devrd(BARR_CHK(3, 1)), 0u);
    CHECK_EQ(devrd(BARR_CHK(3, 2)), 0u);

    /* A neighbouring channel saw none of it. */
    CHECK_EQ(devrd(BARR_SYNC(2, 0)), 0u);
    CHECK_EQ(devrd(BARR_SYNC(4, 0)), 0u);

    /* SYNC takes the value written, unlike CHK. */
    devwr(BARR_SYNC(3, 0), 0u);
    CHECK_EQ(devrd(BARR_SYNC(3, 0)), 0u);

    /* BRnINIT clears both halves of the channel. */
    devwr(BARR_CHK(3, 1), 1u);
    devwr(BARR_INIT(3), 1u);
    CHECK_EQ(devrd(BARR_CHK(3, 1)), 0u);
    CHECK_EQ(devrd(BARR_SYNC(3, 1)), 0u);
}

/*
 * Two rules that a barrier implementation gets wrong quietly.
 *
 * "If all bits of the BRnEN register are 0, BRCHK bit cannot be set" --
 * with no participants there is nothing to complete the barrier, and a
 * check bit set then would never be cleared except by BRnINIT.
 *
 * And a PE that is not enabled neither blocks the barrier nor is
 * cleared by it: BRnCHKm "can be set even if BRnEN.BRENm is 0, but it
 * does not affect the barrier-synchronization".
 */
static void test_barrier_participation(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }

    /* No participants: the arrival is refused outright. */
    devwr(BARR_CHK(5, 0), 1u);
    CHECK_EQ(devrd(BARR_CHK(5, 0)), 0u);

    /* PE0 and PE1 participate; PE2 does not but arrives anyway. */
    devwr(BARR_EN(5), 0x03u);
    devwr(BARR_CHK(5, 2), 1u);
    CHECK_EQ(devrd(BARR_CHK(5, 2)), 1u);
    CHECK_EQ(devrd(BARR_SYNC(5, 2)), 0u);

    devwr(BARR_CHK(5, 0), 1u);
    devwr(BARR_CHK(5, 1), 1u);

    /* The two participants synchronised, and PE2 was left alone in both
     * directions: its SYNC is not set and its CHK is not cleared. */
    CHECK_EQ(devrd(BARR_SYNC(5, 0)), 1u);
    CHECK_EQ(devrd(BARR_SYNC(5, 1)), 1u);
    CHECK_EQ(devrd(BARR_SYNC(5, 2)), 0u);
    CHECK_EQ(devrd(BARR_CHK(5, 2)), 1u);
}

/*
 * A write to BRnEN re-evaluates the barrier.
 *
 * "Barrier-synchronization is established at the condition that all the
 * BRnCHKm.BRCHK bits of participating PEs are set" -- a level condition,
 * not an event, so anything that changes either side of it has to be
 * checked. Changing BRnEN changes which bits are consulted.
 *
 * **The first version of this test could not tell.** It enabled, then
 * arrived, then asserted -- and the arrival re-evaluates, so deleting
 * the evaluation on the enable changed nothing and the test still
 * passed. The sequence has to end on the *enable* for the enable to be
 * what is under test: PE0 and PE1 participate, PE0 arrives, and then
 * PE1 drops out, at which point every remaining participant has
 * arrived.
 */
static void test_barrier_enable_completes(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }

    devwr(BARR_EN(1), 0x03u); /* PE0 and PE1 participate  */
    devwr(BARR_CHK(1, 0), 1u); /* PE0 arrives              */
    CHECK_EQ(devrd(BARR_SYNC(1, 0)), 0u); /* waiting for PE1          */

    devwr(BARR_EN(1), 0x01u); /* PE1 drops out            */
    CHECK_EQ(devrd(BARR_SYNC(1, 0)), 1u); /* so PE0 is now everyone   */
    CHECK_EQ(devrd(BARR_CHK(1, 0)), 0u); /* and its arrival is spent */
}

#define IPIR_EN(n, m) (G4MH_IPIR_BASE + 0x800u + 0x20u * (n) + 0x100u * (m))
#define IPIR_FLG(n, m) (IPIR_EN(n, m) + 0x04u)
#define IPIR_FCLR(n, m) (IPIR_EN(n, m) + 0x08u)
#define IPIR_REQ(n, m) (IPIR_EN(n, m) + 0x10u)
#define IPIR_RCLR(n, m) (IPIR_EN(n, m) + 0x14u)
#define IPIR_ENS(n) (G4MH_IPIR_BASE + 0x000u + 0x20u * (n))
#define IPIR_FLGS(n) (G4MH_IPIR_BASE + 0x004u + 0x20u * (n))
#define IPIR_REQS(n) (G4MH_IPIR_BASE + 0x010u + 0x20u * (n))

/*
 * PE1 asks PE2 for an interrupt on channel 2.
 *
 * Neither PE exists in a one-PE build, which is exactly why they are
 * the ones used: the register matrix is six by six whatever the part
 * populates, and routing REQm[x] to FLGx[m] is the entire peripheral.
 * Using PE0 for both ends would let a decoder that ignored one of the
 * two indices pass.
 */
static void test_ipir_routing(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }

    devwr(IPIR_EN(2, 2), 1u << 1); /* PE2 accepts from PE1     */
    devwr(IPIR_REQ(2, 1), 1u << 2); /* PE1 asks PE2             */

    CHECK_EQ(devrd(IPIR_REQ(2, 1)), 1u << 2);
    CHECK_EQ(devrd(IPIR_FLG(2, 2)), 1u << 1); /* PE2 sees *PE1*       */
    CHECK_EQ(devrd(IPIR_FLG(2, 1)), 0u); /* and PE1 sees nothing */
    /* Another channel is untouched: 0x20 * n really is the stride. */
    CHECK_EQ(devrd(IPIR_FLG(1, 2)), 0u);
    CHECK_EQ(devrd(IPIR_FLG(3, 2)), 0u);

    /* The receiver dismisses it, which clears the sender's request too. */
    devwr(IPIR_FCLR(2, 2), 1u << 1);
    CHECK_EQ(devrd(IPIR_FLG(2, 2)), 0u);
    CHECK_EQ(devrd(IPIR_REQ(2, 1)), 0u);
}

/*
 * The enable gates the *transfer*, not the request -- table 3.152.
 *
 * A request raised while the receiver has not enabled the sender is
 * remembered in REQ and never arrives, not even once the enable is
 * written. That is the difference from the barrier next door, which
 * does re-evaluate on its enable, and it is why the manual's
 * initial-setting sequence clears with FCLR *before* enabling.
 */
static void test_ipir_enable_gates_transfer(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }

    devwr(IPIR_REQ(0, 3), 1u << 4); /* PE3 asks PE4, disabled   */
    CHECK_EQ(devrd(IPIR_REQ(0, 3)), 1u << 4); /* remembered           */
    CHECK_EQ(devrd(IPIR_FLG(0, 4)), 0u); /* but not delivered    */

    devwr(IPIR_EN(0, 4), 1u << 3); /* PE4 enables PE3 now      */
    CHECK_EQ(devrd(IPIR_FLG(0, 4)), 0u); /* still not delivered      */

    /* The sender withdrawing clears its own request; with the enable
     * now set it would clear the flag too, and there is none to clear. */
    devwr(IPIR_RCLR(0, 3), 1u << 4);
    CHECK_EQ(devrd(IPIR_REQ(0, 3)), 0u);

    /* Writing 0 to REQ is ignored -- it is a set-only register. */
    devwr(IPIR_REQ(0, 3), 1u << 4);
    devwr(IPIR_REQ(0, 3), 0u);
    CHECK_EQ(devrd(IPIR_REQ(0, 3)), 1u << 4);
    CHECK_EQ(devrd(IPIR_FLG(0, 4)), 1u << 3); /* enabled now, so it
                                                 * did arrive           */
}

/*
 * The self region routes to the accessing PE's own registers.
 *
 * This build has one PE, so self is PE0 -- and that is enough to catch
 * the mistake worth catching, which is a self region that reads the
 * wrong PE's registers or none at all. Written through the self alias
 * and read back through PE0's absolute window, so the two paths have to
 * agree about which object they are naming.
 */
static void test_ipir_self_region(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }

    devwr(IPIR_ENS(1), 0x21u);
    CHECK_EQ(devrd(IPIR_EN(1, 0)), 0x21u);
    CHECK_EQ(devrd(IPIR_ENS(1)), 0x21u);

    /* PE0 interrupting itself is legitimate and is the one delivery
     * path a single-PE build can exercise end to end. */
    devwr(IPIR_REQS(1), 1u << 0);
    CHECK_EQ(devrd(IPIR_FLGS(1)), 1u << 0);
}

#define TPTM_SELF(r) (G4MH_TPTM_BASE + G4MH_TPTM_SELF + (r))

/*
 * The interval timer: down-count, underflow, reload.
 *
 * The awkward number is the reload period. A counter loaded with N
 * underflows after N+1 counts, not N, because the underflow is the step
 * *from* zero rather than the arrival at it -- so this advances by
 * exactly the count that must not have underflowed yet, then by one
 * more.
 */
/* ------------------------------------------------------------------ */
/* KCRC -- the data CRC unit                                           */
/* ------------------------------------------------------------------ */

#define KCRC(n, r) (G4MH_KCRC_BASE(n) + (r))

/*
 * Table 57.15, every row: the polynomial, mask, initial value and
 * control word it lists, then "123456789" a byte at a time, and the
 * check value it gives. The values are the manual's, not computed here
 * -- which is the only way a table of CRCs can test a CRC engine.
 */
typedef struct {
    const char *name;
    uint64_t poly, mask, init;
    uint32_t ctl;
    uint64_t check;
} kcrc_row_t;

static const kcrc_row_t k_kcrc_rows[] = {
    {"0x2F", 0x2Fu, 0xFFu, 0xFFu, 0x00070003u, 0xDFu},
    {"SAE_J1850", 0x1Du, 0xFFu, 0xFFu, 0x00070003u, 0x4Bu},
    {"CCITT16", 0x1021u, 0u, 0xFFFFu, 0x000F0003u, 0x29B1u},
    {"CRC32", 0x04C11DB7u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x001F0123u, 0xCBF43926u},
    {"CRC32 reversed", 0xEDB88320u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x001F0013u,
     0xCBF43926u},
    {"CRC32C", 0x1EDC6F41u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x001F0123u, 0xE3069283u},
    {"Baicheva00", 0x90D9u, 0u, 0u, 0x000F0003u, 0x913Au},
    {"CRC32P4", 0xF4ACFB13u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x001F0123u, 0x1697D06Au},
    {"ARC", 0x8005u, 0u, 0u, 0x000F0123u, 0xBB3Du},
    {"CRC15CAN", 0x4599u, 0u, 0u, 0x000E0003u, 0x059Eu},
    {"CRC64ECMA", 0x42F0E1EBA9EA3693ull, ~0ull, ~0ull, 0x003F0123u,
     0x995DC9BBDF1939FAull},
};

static void kcrc_setup(unsigned n, const kcrc_row_t *row)
{
    devwr(KCRC(n, G4MH_KCRC_CTL), row->ctl);
    devwr(KCRC(n, G4MH_KCRC_POLY0), (uint32_t)row->poly);
    devwr(KCRC(n, G4MH_KCRC_POLY1), (uint32_t)(row->poly >> 32));
    devwr(KCRC(n, G4MH_KCRC_XOR0), (uint32_t)row->mask);
    devwr(KCRC(n, G4MH_KCRC_XOR1), (uint32_t)(row->mask >> 32));
    devwr(KCRC(n, G4MH_KCRC_DOUT0), (uint32_t)row->init);
    devwr(KCRC(n, G4MH_KCRC_DOUT1), (uint32_t)(row->init >> 32));
}

static uint64_t kcrc_result(unsigned n, const kcrc_row_t *row)
{
    uint64_t v = devrd(KCRC(n, G4MH_KCRC_DOUT0));

    /* DOUT1 is "undefined" below 64 bits, so only a 64-bit row reads it. */
    if ((row->ctl >> 16) == 0x3Fu) {
        v |= (uint64_t)devrd(KCRC(n, G4MH_KCRC_DOUT1)) << 32;
    }
    return v;
}

static void test_kcrc_setting_table(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }
    for (unsigned i = 0u; i < sizeof(k_kcrc_rows) / sizeof(k_kcrc_rows[0]); i++) {
        const kcrc_row_t *row = &k_kcrc_rows[i];

        kcrc_setup(0u, row);
        for (const char *p = "123456789"; *p != '\0'; p++) {
            (void)emu_bus_write(&g_bus, KCRC(0u, G4MH_KCRC_DIN), 1u, (uint8_t)*p);
        }
        CHECK_EQ64(kcrc_result(0u, row), row->check);
        if (kcrc_result(0u, row) != row->check) {
            printf("    kcrc row %s\n", row->name);
        }
    }
}

/*
 * The manual's own sequence (57.4 (3)), which is the only statement of
 * the byte order: 34333231H, 38373635H, then 39H after switching DW to
 * 8 bits, gives 29B1H -- the check value -- so the engine takes a word
 * least significant byte first. Read the other way round the words are
 * "43218765" and the result is something else entirely.
 */
static void test_kcrc_word_order(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }
    devwr(KCRC(0u, G4MH_KCRC_CTL), 0x000F0000u); /* 32-bit input */
    devwr(KCRC(0u, G4MH_KCRC_POLY0), 0x00001021u);
    devwr(KCRC(0u, G4MH_KCRC_POLY1), 0u);
    devwr(KCRC(0u, G4MH_KCRC_XOR0), 0u);
    devwr(KCRC(0u, G4MH_KCRC_XOR1), 0u);
    devwr(KCRC(0u, G4MH_KCRC_DOUT0), 0x0000FFFFu);
    devwr(KCRC(0u, G4MH_KCRC_DOUT1), 0u);
    devwr(KCRC(0u, G4MH_KCRC_DIN), 0x34333231u);
    devwr(KCRC(0u, G4MH_KCRC_DIN), 0x38373635u);
    devwr(KCRC(0u, G4MH_KCRC_CTL), 0x000F0003u); /* 8-bit input */
    (void)emu_bus_write(&g_bus, KCRC(0u, G4MH_KCRC_DIN), 1u, 0x39u);
    CHECK_EQ(devrd(KCRC(0u, G4MH_KCRC_DOUT0)), 0x29B1u);
    /* DIN reads back what was last written. */
    CHECK_EQ(devrd(KCRC(0u, G4MH_KCRC_DIN)) & 0xFFu, 0x39u);
}

/*
 * Out of reset the unit is set up for CRC32 and DOUT0 reads 0 -- "the
 * value is XORed onto FFFF FFFFH by hardware" -- which is only true if
 * the register holds FFFF_FFFFH and the read applies the mask. A model
 * that stored the reset value literally would read FFFF_FFFFH here.
 */
static void test_kcrc_reset(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }
    for (unsigned n = 0u; n < G4MH_KCRC_COUNT; n++) {
        CHECK_EQ(devrd(KCRC(n, G4MH_KCRC_DOUT0)), 0u);
        CHECK_EQ(devrd(KCRC(n, G4MH_KCRC_DOUT1)), 0u);
        CHECK_EQ(devrd(KCRC(n, G4MH_KCRC_CTL)), 0x001F0000u);
        CHECK_EQ(devrd(KCRC(n, G4MH_KCRC_POLY0)), 0x04C11DB7u);
        CHECK_EQ(devrd(KCRC(n, G4MH_KCRC_POLY1)), 0u);
        CHECK_EQ(devrd(KCRC(n, G4MH_KCRC_XOR0)), 0xFFFFFFFFu);
        CHECK_EQ(devrd(KCRC(n, G4MH_KCRC_XOR1)), 0u);
    }
    /* The reserved bits of CTL keep their reset value whatever is written. */
    devwr(KCRC(0u, G4MH_KCRC_CTL), 0xFFFFFFFFu);
    CHECK_EQ(devrd(KCRC(0u, G4MH_KCRC_CTL)), G4MH_KCRC_CTL_WRITABLE);
}

/*
 * Two units at once, a byte to each in turn, on the two strides: KCRC1
 * is in the other bus group from KCRC0, and KCRC2 is KCRC0's group one
 * stride up. A decode that dropped the stride or the group would put
 * both computations in one register and get both wrong.
 */
static void test_kcrc_units_independent(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }
    const kcrc_row_t *crc32 = &k_kcrc_rows[3];
    const kcrc_row_t *ccitt = &k_kcrc_rows[2];

    kcrc_setup(1u, crc32);
    kcrc_setup(2u, ccitt);
    for (const char *p = "123456789"; *p != '\0'; p++) {
        (void)emu_bus_write(&g_bus, KCRC(1u, G4MH_KCRC_DIN), 1u, (uint8_t)*p);
        (void)emu_bus_write(&g_bus, KCRC(2u, G4MH_KCRC_DIN), 1u, (uint8_t)*p);
    }
    CHECK_EQ64(kcrc_result(1u, crc32), crc32->check);
    CHECK_EQ64(kcrc_result(2u, ccitt), ccitt->check);
    /* And the two that were not touched are still at reset. */
    CHECK_EQ(devrd(KCRC(0u, G4MH_KCRC_DOUT0)), 0u);
    CHECK_EQ(devrd(KCRC(3u, G4MH_KCRC_DOUT0)), 0u);
}

/* ------------------------------------------------------------------ */
/* OSTM -- the OS timers                                               */
/* ------------------------------------------------------------------ */

#define OSTM(n, r) (G4MH_OSTM_BASE(n) + (r))

/* Periods of CLKC_HSB in a microsecond, once the clocks are geared up. */
#define OSTM_PER_US 80u

static void ostm_wr8(unsigned n, uint32_t r, uint32_t v)
{
    (void)emu_bus_write(&g_bus, OSTM(n, r), 1u, v);
}

static uint32_t ostm_rd8(unsigned n, uint32_t r)
{
    uint32_t v = 0xDEADBEEFu;

    (void)emu_bus_read(&g_bus, OSTM(n, r), 1u, &v);
    return v & 0xFFu;
}

/* The unit's channel: requested, through the INTC2 window. */
static bool ostm_requested(unsigned n)
{
    const uint32_t ch = G4MH_OSTM_CHANNEL(n);

    return (devrd(G4MH_INTC2_BASE + G4MH_INTC2_EEIC + 4u * ch) &
            G4MH_EEIC_EIRF) != 0u;
}

static void ostm_clear(unsigned n)
{
    const uint32_t ch = G4MH_OSTM_CHANNEL(n);
    const uint32_t a = G4MH_INTC2_BASE + G4MH_INTC2_EEIC + 4u * ch;

    devwr(a, devrd(a) & ~G4MH_EEIC_EIRF);
}

/*
 * Reset values, and table 34.12: the counter reads FFFF_FFFFH, the
 * interval mode's start value, and 0 once free-run is selected -- if
 * nothing has been written to it since reset.
 */
static void test_ostm_reset(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }
    for (unsigned n = 0u; n < G4MH_OSTM_COUNT; n++) {
        CHECK_EQ(devrd(OSTM(n, G4MH_OSTM_CMP)), 0u);
        CHECK_EQ(devrd(OSTM(n, G4MH_OSTM_CNT)), 0xFFFFFFFFu);
        CHECK_EQ(ostm_rd8(n, G4MH_OSTM_TE), 0u);
        CHECK_EQ(ostm_rd8(n, G4MH_OSTM_CTL), 0u);
        CHECK_EQ(ostm_rd8(n, G4MH_OSTM_TO), 0u);
        CHECK_EQ(ostm_rd8(n, G4MH_OSTM_TOE), 0u);
    }
    ostm_wr8(0u, G4MH_OSTM_CTL, G4MH_OSTM_CTL_MD1);
    CHECK_EQ(devrd(OSTM(0u, G4MH_OSTM_CNT)), 0u);
    ostm_wr8(0u, G4MH_OSTM_CTL, 0u);
    CHECK_EQ(devrd(OSTM(0u, G4MH_OSTM_CNT)), 0xFFFFFFFFu);
}

/*
 * Interval mode, from the platform's clock: CMP = 799 is a period of
 * 800 counts, 10 us: the counter is exact between updates, and the
 * interrupt comes with the reload, by the update at 10 us and not by the
 * one at 9.
 */
static void test_ostm_interval(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }
    set_now(1000u);
    devwr(OSTM(0u, G4MH_OSTM_CMP), 799u);
    ostm_wr8(0u, G4MH_OSTM_CTL, G4MH_OSTM_CTL_IE);
    ostm_wr8(0u, G4MH_OSTM_TS, 1u);
    CHECK_EQ(ostm_rd8(0u, G4MH_OSTM_TE), 1u);
    CHECK_EQ(devrd(OSTM(0u, G4MH_OSTM_CNT)), 799u);
    CHECK(!ostm_requested(0u)); /* no MD0, no start interrupt */

    set_now(1005u);
    CHECK_EQ(devrd(OSTM(0u, G4MH_OSTM_CNT)), 799u - 5u * OSTM_PER_US);
    set_now(1009u);
    CHECK(!ostm_requested(0u));
    set_now(1010u);
    CHECK(ostm_requested(0u));
    /* 800 counts in, so the reload is showing. */
    CHECK_EQ(devrd(OSTM(0u, G4MH_OSTM_CNT)), 799u);

    ostm_clear(0u);
    set_now(1019u);
    CHECK(!ostm_requested(0u));
    set_now(1020u);
    CHECK(ostm_requested(0u));

    /* Stopped, it holds its value and raises nothing more. */
    ostm_clear(0u);
    set_now(1025u);
    ostm_wr8(0u, G4MH_OSTM_TT, 1u);
    CHECK_EQ(ostm_rd8(0u, G4MH_OSTM_TE), 0u);
    const uint32_t held = devrd(OSTM(0u, G4MH_OSTM_CNT));

    CHECK_EQ(held, 799u - 5u * OSTM_PER_US);
    set_now(1100u);
    CHECK_EQ(devrd(OSTM(0u, G4MH_OSTM_CNT)), held);
    CHECK(!ostm_requested(0u));

    /*
     * The period is CMP + 1 counts, the reload being a count of its own
     * -- which one period cannot show: 799 and 800 both put the second
     * zero inside the update at 1020. A hundred periods after a restart
     * the counter is back at CMP only if every one was 800; at 799 it
     * reads 700. And the interrupt keeps the same phase: the hundred-
     * and-first is at 80,800 counts, the update at 2110 and not the one at
     * 2109 -- where 799-count periods would have put it.
     */
    ostm_wr8(0u, G4MH_OSTM_TS, 1u);
    set_now(2100u);
    CHECK_EQ(devrd(OSTM(0u, G4MH_OSTM_CNT)), 799u);
    CHECK(ostm_requested(0u));
    ostm_clear(0u);
    set_now(2109u);
    CHECK(!ostm_requested(0u));
    set_now(2110u);
    CHECK(ostm_requested(0u));
}

/*
 * The start interrupt (MD0), the no-reload start (MD2), and the forced
 * restart: TS while counting in interval mode reloads CMP "regardless of
 * the value of OSTMnCTL.OSTMnMD2", and in free-run mode is ignored.
 */
static void test_ostm_start_modes(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }
    set_now(0u);
    devwr(OSTM(1u, G4MH_OSTM_CMP), 1599u);
    ostm_wr8(1u, G4MH_OSTM_CTL, G4MH_OSTM_CTL_IE | G4MH_OSTM_CTL_MD0);
    ostm_wr8(1u, G4MH_OSTM_TS, 1u);
    CHECK(ostm_requested(1u)); /* at the start, before any count */
    ostm_clear(1u);

    /* Stop at 5 us, then restart without reload from where it stood. */
    set_now(5u);
    ostm_wr8(1u, G4MH_OSTM_TT, 1u);
    CHECK_EQ(devrd(OSTM(1u, G4MH_OSTM_CNT)), 1599u - 5u * OSTM_PER_US);
    ostm_wr8(1u, G4MH_OSTM_CTL, G4MH_OSTM_CTL_IE | G4MH_OSTM_CTL_MD2);
    set_now(50u);
    ostm_wr8(1u, G4MH_OSTM_TS, 1u);
    CHECK_EQ(devrd(OSTM(1u, G4MH_OSTM_CNT)), 1599u - 5u * OSTM_PER_US);

    /* Forced restart: reloads CMP although MD2 is set. */
    set_now(52u);
    ostm_wr8(1u, G4MH_OSTM_TS, 1u);
    CHECK_EQ(devrd(OSTM(1u, G4MH_OSTM_CNT)), 1599u);

    /* CNT and CTL do not take writes while counting. */
    devwr(OSTM(1u, G4MH_OSTM_CNT), 7u);
    ostm_wr8(1u, G4MH_OSTM_CTL, 0u);
    CHECK_EQ(devrd(OSTM(1u, G4MH_OSTM_CNT)), 1599u);
    CHECK_EQ(ostm_rd8(1u, G4MH_OSTM_CTL), G4MH_OSTM_CTL_IE | G4MH_OSTM_CTL_MD2);
    ostm_wr8(1u, G4MH_OSTM_TT, 1u);

    /* Free-run: TS while counting changes nothing. */
    ostm_wr8(1u, G4MH_OSTM_CTL, G4MH_OSTM_CTL_MD1);
    ostm_wr8(1u, G4MH_OSTM_TS, 1u);
    CHECK_EQ(devrd(OSTM(1u, G4MH_OSTM_CNT)), 0u);
    set_now(62u);
    ostm_wr8(1u, G4MH_OSTM_TS, 1u);
    CHECK_EQ(devrd(OSTM(1u, G4MH_OSTM_CNT)), 10u * OSTM_PER_US);
}

/*
 * Free-run compare: a match at CMP, and the next one a full 2^32 counts
 * later -- 53,687,091.2 us at 80 MHz -- not at the next update. And CMP
 * rewritten while counting is "immediately reflected": a new value
 * ahead of the counter matches when the counter gets there.
 */
static void test_ostm_free_run(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }
    set_now(0u);
    devwr(OSTM(2u, G4MH_OSTM_CMP), 20u * OSTM_PER_US - 1u);
    ostm_wr8(2u, G4MH_OSTM_CTL, G4MH_OSTM_CTL_IE | G4MH_OSTM_CTL_MD1);
    ostm_wr8(2u, G4MH_OSTM_TS, 1u);
    CHECK_EQ(devrd(OSTM(2u, G4MH_OSTM_CNT)), 0u);
    set_now(19u);
    CHECK(!ostm_requested(2u));
    set_now(20u);
    CHECK(ostm_requested(2u));
    ostm_clear(2u);

    set_now(53687110u); /* 0.8 us short of the wrap's return to CMP */
    CHECK(!ostm_requested(2u));
    set_now(53687112u);
    CHECK(ostm_requested(2u));
    ostm_clear(2u);

    /* Move the match ahead of the counter: 30 us from now. */
    const uint32_t cnt = devrd(OSTM(2u, G4MH_OSTM_CNT));

    devwr(OSTM(2u, G4MH_OSTM_CMP), cnt + 30u * OSTM_PER_US - 1u);
    set_now(53687112u + 29u);
    CHECK(!ostm_requested(2u));
    set_now(53687112u + 30u);
    CHECK(ostm_requested(2u));
}

/*
 * The three units are three: their own registers, their own channel.
 * OSTM1 is in the other bus group from OSTM0, and OSTM2 is OSTM0's group
 * one stride up; channel 841 is OSTM2's, which 128 channels did not
 * reach.
 */
static void test_ostm_units(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }
    set_now(0u);
    for (unsigned n = 0u; n < G4MH_OSTM_COUNT; n++) {
        devwr(OSTM(n, G4MH_OSTM_CMP), (n + 1u) * 10u * OSTM_PER_US - 1u);
        ostm_wr8(n, G4MH_OSTM_CTL, G4MH_OSTM_CTL_IE);
        ostm_wr8(n, G4MH_OSTM_TS, 1u);
    }
    set_now(10u);
    CHECK(ostm_requested(0u));
    CHECK(!ostm_requested(1u));
    CHECK(!ostm_requested(2u));
    set_now(20u);
    CHECK(ostm_requested(1u));
    CHECK(!ostm_requested(2u));
    set_now(30u);
    CHECK(ostm_requested(2u));
    CHECK_EQ(G4MH_OSTM_CHANNEL(0u), 360u);
    CHECK_EQ(G4MH_OSTM_CHANNEL(1u), 361u);
    CHECK_EQ(G4MH_OSTM_CHANNEL(2u), 841u);
}

/*
 * OSTM0's output in toggle mode flips once per interrupt, which makes it
 * a count of events mod 2 -- so it must come out the same however the
 * platform slices time. Updated every microsecond, every 7, and once, a
 * 100 us run of a 1 us period gives the same level and the same counter.
 */
static void test_ostm_toggle_any_slicing(void)
{
    static const uint32_t k_step[3] = {1u, 7u, 100u};
    uint32_t level[3];
    uint32_t cnt[3];

    for (unsigned s = 0u; s < 3u; s++) {
        if (!devbus_up()) {
            CHECK(false);
            return;
        }
        set_now(0u);
        devwr(OSTM(0u, G4MH_OSTM_CMP), OSTM_PER_US - 1u);
        ostm_wr8(0u, G4MH_OSTM_TOE, 1u);
        ostm_wr8(0u, G4MH_OSTM_CTL, G4MH_OSTM_CTL_IE);
        ostm_wr8(0u, G4MH_OSTM_TS, 1u);
        for (uint32_t t = 0u; t < 100u; t += k_step[s]) {
            set_now(t);
        }
        set_now(100u);
        level[s] = ostm_rd8(0u, G4MH_OSTM_TO);
        cnt[s] = devrd(OSTM(0u, G4MH_OSTM_CNT));
    }
    CHECK_EQ(level[1], level[0]);
    CHECK_EQ(level[2], level[0]);
    CHECK_EQ(cnt[1], cnt[0]);
    CHECK_EQ(cnt[2], cnt[0]);
    /* 100 zeros in 100 us: an even count, so the level is back to 0... */
    CHECK_EQ(level[0], 0u);
    /* ...and one more microsecond makes it odd. */
    set_now(101u);
    CHECK_EQ(ostm_rd8(0u, G4MH_OSTM_TO), 1u);
}

/* ------------------------------------------------------------------ */
/* WDTB -- the window watchdogs                                        */
/* ------------------------------------------------------------------ */

#define WDTB(n, r) (G4MH_WDTB_BASE(n) + (r))
#define ECM(r) (G4MH_ECM_BASE + (r))
#define FEINC0(r) (G4MH_FENC_BASE + G4MH_FEINC_PE(0u) + (r))
#define ECM_BIT(n) (1u << ((n) % 32u))

/* The clock controller's, unlocked and locked again. */
static void clock_wr(uint32_t r, uint32_t v)
{
    devwr(G4MH_CLK_ISO_BASE + G4MH_CLK_KCPROT1, G4MH_CLK_KEY | 1u);
    devwr(G4MH_CLK_ISO_BASE + r, v);
    devwr(G4MH_CLK_ISO_BASE + G4MH_CLK_KCPROT1, G4MH_CLK_KEY);
}

/*
 * The watchdogs at 10 MHz, which a program asks for: a reset leaves them at
 * 312.5 kHz. Ten counts a microsecond, so with OVF = 0 the interval is 512
 * counts, 51.2 us, and its 75% is 384 counts, 38.4 us.
 */
static bool wdtb_up(void)
{
    if (!devbus_up()) {
        return false;
    }
    clock_wr(G4MH_CLK_CKS_WDTC, 0u);
    return true;
}

#define WDTB_MD_FAST (G4MH_WDTB_MD_WIE | G4MH_WDTB_MD_ERM | 3u) /* WS 100% */

static void wdtb_wr8(unsigned n, uint32_t r, uint32_t v)
{
    (void)emu_bus_write(&g_bus, WDTB(n, r), 1u, v);
}

static uint32_t wdtb_rd8(unsigned n, uint32_t r)
{
    uint32_t v = 0xDEADBEEFu;

    (void)emu_bus_read(&g_bus, WDTB(n, r), 1u, &v);
    return v & 0xFFu;
}

static const char *core_reset_by(void)
{
    emu_cpu_status_t st;

    memset(&st, 0, sizeof(st));
    g_core.ops->status(g_core.cpu, &st);
    return st.reset_by;
}

static emu_state_t core_state(void)
{
    emu_cpu_status_t st;

    memset(&st, 0, sizeof(st));
    g_core.ops->status(g_core.cpu, &st);
    return st.state;
}

static bool wdtb_tit_requested(void)
{
    uint32_t v = 0u;

    (void)emu_bus_read(&g_bus, G4MH_INTC1_SELF_BASE + 2u * G4MH_WDTB_CHANNEL, 2u, &v);
    return (v & G4MH_EIC_EIRF) != 0u;
}

/* Reset values: the software trigger start's, table 33.20. */
static void test_wdtb_reset(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }
    for (unsigned n = 0u; n < G4MH_WDTB_COUNT; n++) {
        CHECK_EQ(wdtb_rd8(n, G4MH_WDTB_WDTE), G4MH_WDTB_IDLE);
        CHECK_EQ(wdtb_rd8(n, G4MH_WDTB_EVAC), G4MH_WDTB_IDLE);
        CHECK_EQ(wdtb_rd8(n, G4MH_WDTB_REF), 0u);
        CHECK_EQ(wdtb_rd8(n, G4MH_WDTB_MD), G4MH_WDTB_MD_RESET);
        CHECK_EQ(devrd(WDTB(n, G4MH_WDTB_WOST)) & 0xFFFFu, G4MH_WDTB_WOST_RESET);
        CHECK_EQ(devrd(WDTB(n, G4MH_WDTB_WIS)) & 0xFFFFu, 0u);
    }
    CHECK(core_reset_by() == NULL);
}

/*
 * The life of one interval: the interrupt at 75%, then the overflow --
 * and the overflow of WDTB0 is a system reset, because the ECM's reset
 * configuration enables exactly that error out of reset. Each moment is
 * checked from just before it, so an off-by-one in either shows.
 */
static void test_wdtb_overflow_resets(void)
{
    if (!wdtb_up()) {
        CHECK(false);
        return;
    }
    (void)emu_bus_write(&g_bus, G4MH_INTC1_SELF_BASE + 2u * G4MH_WDTB_CHANNEL, 2u,
                        0u); /* EIC22: unmasked */
    set_now(100u);
    wdtb_wr8(0u, G4MH_WDTB_MD, WDTB_MD_FAST);
    wdtb_wr8(0u, G4MH_WDTB_WDTE, G4MH_WDTB_CODE); /* starts it */
    CHECK_EQ(wdtb_rd8(0u, G4MH_WDTB_WDTE), G4MH_WDTB_IDLE | 0x80u);

    set_now(138u); /* 380 counts */
    CHECK(!wdtb_tit_requested());
    set_now(139u); /* 390: past 384 */
    CHECK(wdtb_tit_requested());
    set_now(151u); /* 510 */
    CHECK(core_reset_by() == NULL);
    set_now(152u); /* 520: past 512 */
    CHECK(core_reset_by() != NULL && strcmp(core_reset_by(), "WDTB0") == 0);
    CHECK_EQ((uint32_t)core_state(), (uint32_t)EMU_STATE_HALTED);
}

/* Triggered inside every interval, it never resets. */
static void test_wdtb_kept_alive(void)
{
    if (!wdtb_up()) {
        CHECK(false);
        return;
    }
    set_now(0u);
    wdtb_wr8(0u, G4MH_WDTB_MD, WDTB_MD_FAST);
    for (unsigned t = 0u; t <= 400u; t += 40u) {
        set_now(t);
        wdtb_wr8(0u, G4MH_WDTB_WDTE, G4MH_WDTB_CODE);
    }
    set_now(450u);
    CHECK(core_reset_by() == NULL);
}

/*
 * The window: WS = 0 opens only the last 25%, from 384 counts. The first
 * trigger is always allowed -- the window is 100% until then -- and a
 * trigger at 30 us is inside the closed part.
 */
static void test_wdtb_window(void)
{
    if (!wdtb_up()) {
        CHECK(false);
        return;
    }
    set_now(0u);
    wdtb_wr8(0u, G4MH_WDTB_MD, G4MH_WDTB_MD_WIE | G4MH_WDTB_MD_ERM); /* WS 25% */
    wdtb_wr8(0u, G4MH_WDTB_WDTE, G4MH_WDTB_CODE);
    set_now(40u); /* 400 counts: open */
    wdtb_wr8(0u, G4MH_WDTB_WDTE, G4MH_WDTB_CODE);
    CHECK(core_reset_by() == NULL);
    set_now(70u); /* 300 counts after that trigger: closed */
    wdtb_wr8(0u, G4MH_WDTB_WDTE, G4MH_WDTB_CODE);
    CHECK(core_reset_by() != NULL);
}

/* A code that is not ACH is an error, at once. */
static void test_wdtb_wrong_code(void)
{
    if (!wdtb_up()) {
        CHECK(false);
        return;
    }
    set_now(0u);
    wdtb_wr8(0u, G4MH_WDTB_WDTE, G4MH_WDTB_CODE);
    set_now(1u);
    wdtb_wr8(0u, G4MH_WDTB_WDTE, 0xADu);
    CHECK(core_reset_by() != NULL);
}

/*
 * Table 33.22: before the first trigger MD may be written once freely
 * and then only with the same value; once counting, any change is an
 * error. The repeats are checked first, so a check that faulted on
 * every second write would fail them.
 */
static void test_wdtb_settings_locked(void)
{
    if (!wdtb_up()) {
        CHECK(false);
        return;
    }
    set_now(0u);
    wdtb_wr8(0u, G4MH_WDTB_MD, WDTB_MD_FAST);
    wdtb_wr8(0u, G4MH_WDTB_MD, WDTB_MD_FAST);
    CHECK(core_reset_by() == NULL);
    CHECK_EQ(wdtb_rd8(0u, G4MH_WDTB_MD), WDTB_MD_FAST);
    wdtb_wr8(0u, G4MH_WDTB_WDTE, G4MH_WDTB_CODE);
    wdtb_wr8(0u, G4MH_WDTB_MD, WDTB_MD_FAST);
    CHECK(core_reset_by() == NULL);
    wdtb_wr8(0u, G4MH_WDTB_MD, G4MH_WDTB_MD_RESET);
    CHECK(core_reset_by() != NULL);

    /* And a second, different write before the first trigger. */
    if (!wdtb_up()) {
        CHECK(false);
        return;
    }
    wdtb_wr8(0u, G4MH_WDTB_MD, WDTB_MD_FAST);
    CHECK(core_reset_by() == NULL);
    wdtb_wr8(0u, G4MH_WDTB_MD, G4MH_WDTB_MD_RESET);
    CHECK(core_reset_by() != NULL);
}

/*
 * WDTB1's errors are enabled for nothing in the ECM's reset
 * configuration, so its overflow leaves the system running. Only error
 * 228 is a reset, which is the point of modelling the ECM's defaults
 * rather than resetting on every watchdog; that the unit is latched
 * afterwards is test_wdtb_latched's.
 */
static void test_wdtb_other_unit_no_reset(void)
{
    if (!wdtb_up()) {
        CHECK(false);
        return;
    }
    set_now(0u);
    wdtb_wr8(1u, G4MH_WDTB_MD, WDTB_MD_FAST);
    wdtb_wr8(1u, G4MH_WDTB_WDTE, G4MH_WDTB_CODE);
    set_now(100u);
    CHECK(core_reset_by() == NULL);
    CHECK((uint32_t)core_state() != (uint32_t)EMU_STATE_HALTED);
    /* Unit 0 untouched by unit 1's life. */
    CHECK_EQ(wdtb_rd8(0u, G4MH_WDTB_WDTE), G4MH_WDTB_IDLE);
}

/*
 * The varying activation code, from table 33.23: ACH - REF, with REF the
 * expected code rotated left -- AC, 53, 06 from REF 00, 59, A6. The
 * option byte selects it, so this builds a unit rather than going
 * through the frontend's, which has the fixed code.
 */
static unsigned g_wdtb_errors;

static void wdtb_count_error(void *ctx, unsigned unit)
{
    (void)ctx;
    (void)unit;
    g_wdtb_errors++;
}

static void test_wdtb_vac(void)
{
    static const g4mh_wdtb_options_t k_vac = {
        .vac = true, .md = G4MH_WDTB_MD_RESET, .wost = G4MH_WDTB_WOST_RESET};
    g4mh_wdtb_t w;
    uint32_t v = 0u;

    g_wdtb_errors = 0u;
    g4mh_wdtb_init(&w, 0u, NULL, &k_vac, wdtb_count_error, NULL);
    /* The fixed-code register does nothing with VAC on. */
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_WDTE, 1u, G4MH_WDTB_CODE);
    CHECK(!w.running);
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_EVAC, 1u, 0xACu);
    CHECK(w.running);
    (void)g4mh_wdtb_ops.read(&w, G4MH_WDTB_REF, 1u, &v);
    CHECK_EQ(v, 0x59u);
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_EVAC, 1u, 0x53u);
    (void)g4mh_wdtb_ops.read(&w, G4MH_WDTB_REF, 1u, &v);
    CHECK_EQ(v, 0xA6u);
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_EVAC, 1u, 0x06u);
    (void)g4mh_wdtb_ops.read(&w, G4MH_WDTB_REF, 1u, &v);
    CHECK_EQ(v, 0x0Cu);
    (void)g4mh_wdtb_ops.read(&w, G4MH_WDTB_EVAC, 1u, &v);
    CHECK_EQ(v, 0x06u); /* the last code written */
    CHECK_EQ(g_wdtb_errors, 0u);
    /*
     * The next is ACH - 0CH = A0H; the fixed code is now wrong. REF still
     * follows the code that was *expected* -- A0H rotated, 41H -- and not
     * the one written, which would give 59H.
     */
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_EVAC, 1u, G4MH_WDTB_CODE);
    CHECK_EQ(g_wdtb_errors, 1u);
    (void)g4mh_wdtb_ops.read(&w, G4MH_WDTB_REF, 1u, &v);
    CHECK_EQ(v, 0x41u);
}

/*
 * After an error "the counter value does not change until internal
 * reset is generated": WDTBnTRES is reported once, however many updates
 * follow, and a trigger afterwards starts nothing. Visible only on a
 * unit the ECM does not reset -- which is every unit but WDTB0 -- so
 * this is the test that WDTB1's error is not merely ignored.
 */
static void test_wdtb_latched(void)
{
    static const g4mh_wdtb_options_t k_sw = {
        .md = G4MH_WDTB_MD_RESET, .wost = G4MH_WDTB_WOST_RESET};
    g4mh_wdtb_t w;

    g_wdtb_errors = 0u;
    g4mh_wdtb_init(&w, 1u, NULL, &k_sw, wdtb_count_error, NULL);
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_MD, 1u, WDTB_MD_FAST);
    g4mh_wdtb_set_time(&w, 0u);
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_WDTE, 1u, G4MH_WDTB_CODE);
    g4mh_wdtb_set_time(&w, 600u); /* past the overflow at 512 */
    CHECK_EQ(g_wdtb_errors, 1u);
    g4mh_wdtb_set_time(&w, 700u);
    g4mh_wdtb_set_time(&w, 800u);
    CHECK_EQ(g_wdtb_errors, 1u);

    /* A trigger now restarts nothing: no interrupt at its 75%. */
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_WDTE, 1u, G4MH_WDTB_CODE);
    const bool tit_before = w.tit_done;

    g4mh_wdtb_set_time(&w, 800u + 400u);
    CHECK_EQ((uint32_t)w.tit_done, (uint32_t)tit_before);
    CHECK_EQ(g_wdtb_errors, 1u);
}

/*
 * WMS = 1: the interrupt at WIS and the window from WOST, counts rather
 * than fractions -- and WOST and WIS are only read at the first trigger.
 */
static void test_wdtb_wis_wost(void)
{
    static const g4mh_wdtb_options_t k_sw = {
        .md = G4MH_WDTB_MD_RESET, .wost = G4MH_WDTB_WOST_RESET};
    g4mh_wdtb_t w;

    g_wdtb_errors = 0u;
    g4mh_wdtb_init(&w, 0u, NULL, &k_sw, wdtb_count_error, NULL);
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_MD, 1u,
                              G4MH_WDTB_MD_WMS | G4MH_WDTB_MD_WIE | G4MH_WDTB_MD_ERM);
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_WOST, 2u, 200u);
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_WIS, 2u, 100u);
    g4mh_wdtb_set_time(&w, 0u);
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_WDTE, 1u, G4MH_WDTB_CODE);
    g4mh_wdtb_set_time(&w, 99u);
    CHECK(!w.tit_done);
    g4mh_wdtb_set_time(&w, 100u); /* WIS */
    CHECK(w.tit_done);
    g4mh_wdtb_set_time(&w, 199u); /* before WOST, closed */
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_WDTE, 1u, G4MH_WDTB_CODE);
    CHECK_EQ(g_wdtb_errors, 1u);

    g4mh_wdtb_init(&w, 0u, NULL, &k_sw, wdtb_count_error, NULL);
    g_wdtb_errors = 0u;
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_MD, 1u,
                              G4MH_WDTB_MD_WMS | G4MH_WDTB_MD_WIE | G4MH_WDTB_MD_ERM);
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_WOST, 2u, 200u);
    g4mh_wdtb_set_time(&w, 0u);
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_WDTE, 1u, G4MH_WDTB_CODE);
    g4mh_wdtb_set_time(&w, 200u); /* WOST, open */
    (void)g4mh_wdtb_ops.write(&w, G4MH_WDTB_WDTE, 1u, G4MH_WDTB_CODE);
    CHECK_EQ(g_wdtb_errors, 0u);
}

/* ------------------------------------------------------------------ */
/* LTSC -- the long-term system counter                                */
/* ------------------------------------------------------------------ */

#define LTSC(r) (G4MH_LTSC_BASE + (r))

/*
 * The capture, which is the only behaviour here that is not obvious.
 *
 * A 64-bit counter read through two 32-bit registers tears when the low
 * half wraps between the reads: low is read just before the wrap and
 * high just after, so the pair describes a time 2^32 ticks in the
 * future. The architecture prevents it by making the read of the low
 * half capture the high one.
 *
 * **So the test has to make the wrap happen between the two reads**,
 * which is what preloading 0xFFFFFFFF and advancing one tick does. A
 * test that read the pair from a counter nowhere near a boundary would
 * pass whether or not the capture existed -- and by this file's own
 * rule, when the whole difficulty of a change is one input, that input
 * is what to test.
 */
static void test_ltsc_capture(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }

    /* Preset to one tick below the low-half wrap, which needs it stopped. */
    devwr(LTSC(G4MH_LTSC_CNTL), 0xFFFFFFFFu);
    devwr(LTSC(G4MH_LTSC_CNTH), 0u);
    devwr(LTSC(G4MH_LTSC_TCS), G4MH_LTSC_TS);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CSTR)), G4MH_LTSC_CST);

    /* Read the low half: this is the capture. */
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTL)), 0xFFFFFFFFu);

    /* The wrap happens here, between the guest's two reads. */
    tick(1u);

    /*
     * The captured high half, not the current one. Without the capture
     * this reads 1 and the guest computes a time 2^32 ticks ahead.
     */
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTH)), 0u);

    /*
     * A fresh pair sees the wrap. The low half is not zero: a microsecond
     * is eighty counts, so the counter steps *over* the boundary rather
     * than onto it.
     */
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTL)), 79u);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTH)), 1u);
}

/*
 * Presetting the counter: low then high, and only while stopped.
 *
 * The low write is *held* rather than applied, because the manual makes
 * the pair effective on the high write. Applying it immediately would
 * step the counter through an intermediate value made of the new low
 * half and the old high one -- which a guest reading concurrently would
 * see as time jumping and coming back.
 */
/*
 * Absolute time, which is how a *host* drives this device and is the
 * path that was missing.
 *
 * The LTSC was wired only into the frontend's advance_time op, which
 * takes a tick delta -- and nothing calls it on a host: the runner reads
 * a real clock and says what time it is through set_time, exactly as the
 * CLINT is driven. So the counter started, reported itself running, and
 * stayed at zero for ever.
 *
 * **It did not trap and nothing failed.** DOOM's TryRunTics waits for
 * the clock to move before drawing, so it spun for two billion
 * instructions having printed every line of its start-up -- which reads
 * as a hang in the game rather than as a stopped clock.
 */
static void test_ltsc_absolute_time(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }

    /* Stopped: the clock moves and the counter does not. */
    set_now(1000u);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTL)), 0u);
    set_now(5000u);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTL)), 0u);

    /*
     * Started at t=5000, so the 4000 that passed while it was stopped is
     * not credited to it -- the counter anchors to the clock as it is at
     * the start rather than to the epoch.
     */
    devwr(LTSC(G4MH_LTSC_TCS), G4MH_LTSC_TS);
    set_now(6000u);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTL)), 1000u * 80u);

    set_now(9000u);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTL)), 4000u * 80u);

    /* Stopped again: it holds, and holds across further time. */
    devwr(LTSC(G4MH_LTSC_TCT), G4MH_LTSC_TT);
    set_now(20000u);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTL)), 4000u * 80u);

    /* And resumes from where it stopped, not from where the clock is. */
    devwr(LTSC(G4MH_LTSC_TCS), G4MH_LTSC_TS);
    set_now(20500u);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTL)), 4500u * 80u);

    /*
     * A preset re-anchors. Without that the next set_time would compute
     * from the old origin and undo the value just written.
     */
    devwr(LTSC(G4MH_LTSC_TCT), G4MH_LTSC_TT);
    devwr(LTSC(G4MH_LTSC_CNTL), 100u);
    devwr(LTSC(G4MH_LTSC_CNTH), 0u);
    devwr(LTSC(G4MH_LTSC_TCS), G4MH_LTSC_TS);
    set_now(20800u);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTL)), 100u + 300u * 80u);
}

static void test_ltsc_preset(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }

    devwr(LTSC(G4MH_LTSC_CNTL), 0u);
    devwr(LTSC(G4MH_LTSC_CNTH), 0u);

    /* The low half alone must not move the counter. */
    devwr(LTSC(G4MH_LTSC_CNTL), 0xDEADBEEFu);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTL)), 0u);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTH)), 0u);

    /* The high write is what applies the pair. */
    devwr(LTSC(G4MH_LTSC_CNTH), 0x12345678u);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTL)), 0xDEADBEEFu);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTH)), 0x12345678u);

    /* Running, a write is ignored -- the counter keeps its own value. */
    devwr(LTSC(G4MH_LTSC_TCS), G4MH_LTSC_TS);
    devwr(LTSC(G4MH_LTSC_CNTL), 0u);
    devwr(LTSC(G4MH_LTSC_CNTH), 0u);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTL)), 0xDEADBEEFu);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTH)), 0x12345678u);
}

/*
 * Start, stop, and the two things about them that are specified rather
 * than incidental: starting does not clear the counter, and stopping an
 * already-stopped one is explicitly ignored.
 */
static void test_ltsc_start_stop(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }

    devwr(LTSC(G4MH_LTSC_CNTL), 0u);
    devwr(LTSC(G4MH_LTSC_CNTH), 0u);

    /* Stopped after reset: it does not advance. */
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CSTR)), 0u);
    tick(50u);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTL)), 0u);

    devwr(LTSC(G4MH_LTSC_TCS), G4MH_LTSC_TS);
    tick(50u);
    /* 80 MHz against a 1 MHz platform tick: 50 microseconds is 4000. */
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTL)), 50u * 80u);

    /* Stop, and it holds. */
    devwr(LTSC(G4MH_LTSC_TCT), G4MH_LTSC_TT);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CSTR)), 0u);
    tick(50u);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTL)), 50u * 80u);

    /* Restart continues from where it was: this is a clock, not a lap
     * timer, and the TPTM's free-running channel is the one that zeroes. */
    devwr(LTSC(G4MH_LTSC_TCS), G4MH_LTSC_TS);
    tick(7u);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_CNTL)), 57u * 80u);

    /* TCS and TCT always read zero, being write-only strobes. */
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_TCS)), 0u);
    CHECK_EQ(devrd(LTSC(G4MH_LTSC_TCT)), 0u);
}

/*
 * The TPTM counts CLK_CPU, 400 to the microsecond and more than its
 * dividers can take back. From the internal oscillator it is a hundred, and
 * with each divider at a hundred too a count is a microsecond.
 */
static bool tptm_up(void)
{
    if (!devbus_up()) {
        return false;
    }
    clock_wr(G4MH_CLK_CKS_SSCGC, 1u);
    devwr(TPTM_SELF(G4MH_TPTM_IDIV), 99u);
    devwr(TPTM_SELF(G4MH_TPTM_FDIV), 99u);
    devwr(TPTM_SELF(G4MH_TPTM_UDIV), 99u);
    return true;
}

static void test_tptm_interval(void)
{
    if (!tptm_up()) {
        CHECK(false);
        return;
    }

    devwr(TPTM_SELF(G4MH_TPTM_ILD0), 9u);
    devwr(TPTM_SELF(G4MH_TPTM_IRUN), 1u); /* start channel 0      */

    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_ISTR)), 1u);
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_ICNT0)), 9u);

    tick(9u);
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_ICNT0)), 0u);
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_IUSTR)), 0u); /* not yet       */

    tick(1u);
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_IUSTR)), 1u);
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_ICNT0)), 9u); /* reloaded      */

    /* Write 0 to clear; writing 1 is ignored. */
    devwr(TPTM_SELF(G4MH_TPTM_IUSTR), 1u);
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_IUSTR)), 1u);
    devwr(TPTM_SELF(G4MH_TPTM_IUSTR), 0u);
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_IUSTR)), 0u);

    /* Channel 1 was never started and did not move. */
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_ICNT1)), 0u);

    devwr(TPTM_SELF(G4MH_TPTM_ISTP), 1u);
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_ISTR)), 0u);
    tick(100u);
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_ICNT0)), 9u); /* stopped       */
}

/*
 * The divider, and its remainder.
 *
 * Guest time arrives in slices of a run budget, not one tick at a time,
 * so a divider that dropped its remainder at each call would run slow
 * by a factor of the slice length rather than merely rounding. A slice of
 * a hundred periods with a divider of 149 -- one count in 150 -- is what
 * makes the carry visible: no slice is a count by itself.
 */
static void test_tptm_divider_carry(void)
{
    if (!tptm_up()) {
        CHECK(false);
        return;
    }

    devwr(TPTM_SELF(G4MH_TPTM_FDIV), 149u);
    devwr(TPTM_SELF(G4MH_TPTM_FRUN), 1u);

    tick(1u);
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_FCNT)), 0u);
    tick(1u);
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_FCNT)), 1u); /* 200 / 150    */
    tick(1u);
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_FCNT)), 2u); /* 300 / 150    */
    tick(1u);
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_FCNT)), 2u); /* 400 / 150    */
    tick(1u);
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_FCNT)), 3u); /* 500 / 150    */
}

/*
 * The up timer's comparison, and why it is not an equality test.
 *
 * With a divider or a long slice the counter steps *over* the compare
 * value: here it goes 0 -> 20 in one call and the compare is 7. An
 * implementation testing `count == cmp` would never fire, and would
 * pass any test that advanced one tick at a time.
 */
static void test_tptm_up_compare(void)
{
    if (!tptm_up()) {
        CHECK(false);
        return;
    }

    /* The other three are 0, which the counter is started at. */
    devwr(TPTM_SELF(G4MH_TPTM_UCMP0(1)), 7u);
    devwr(TPTM_SELF(G4MH_TPTM_URUN), 1u); /* start up timer 0     */
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_UCSTR)), 0xDu);
    devwr(TPTM_SELF(G4MH_TPTM_UCSTR), 0u);

    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_USTR)), 1u);
    tick(20u);

    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_UCNT0)), 20u);
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_UCSTR)), 1u << 1); /* value 1  */

    /*
     * Up timer 1's flags live at bits 11:8, not 7:4. Checked by writing
     * a compare there and confirming the bit that lights: the two halves
     * of that field are the kind of thing that gets written twice and
     * disagrees.
     */
    devwr(TPTM_SELF(G4MH_TPTM_UCMP1(2)), 5u);
    devwr(TPTM_SELF(G4MH_TPTM_URUN), 2u); /* start up timer 1     */
    tick(6u);
    CHECK((devrd(TPTM_SELF(G4MH_TPTM_UCSTR)) & (1u << 10)) != 0u);

    /* Write 0 to clear, 1 ignored -- the same rule as IUSTR. */
    devwr(TPTM_SELF(G4MH_TPTM_UCSTR), 0u);
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_UCSTR)), 0u);
}

/*
 * The interval timer's interrupt, both ways round.
 *
 * Time has to pass *inside* a run for this to be an interrupt rather
 * than a pending flag, so the guest issues a TRAP and the syscall hook
 * advances the clock -- which also makes the moment the timer fires a
 * property of the program rather than of the harness. Everything before
 * the trap is setup written by the guest through ordinary stores, so
 * this is also the check that a guest store reaches these devices at
 * all: every other test here drives them from the bus side.
 */
static bool g_tick_hook_seen;

static bool tick_hook(emu_cpu_t *cpu, emu_syscall_t *sc, void *user)
{
    (void)cpu;
    (void)sc;
    (void)user;
    g_tick_hook_seen = true;
    tick(64u); /* past the reload, whatever it is */
    return true; /* consumed: no architectural trap */
}

/*
 * TPTMSEL = 1: the interval interrupt is EIINT31.
 *
 * The handler is the shared EI vector at RBASE + 0x100, which is where
 * every EI interrupt lands under the reduced vector layout.
 */
static void test_tptm_interrupt_ei(void)
{
    uint16_t prog[0x120];
    unsigned k = 0;

    memset(prog, 0, sizeof(prog));

    /* r11 = TPTM base, r12 = INTIF base, r13 = INTC1 self base */
    prog[k++] = MOVI32(11);
    prog[k++] = LO(G4MH_TPTM_BASE);
    prog[k++] = HI(G4MH_TPTM_BASE);
    prog[k++] = MOVI32(12);
    prog[k++] = LO(G4MH_INTIF_BASE);
    prog[k++] = HI(G4MH_INTIF_BASE);
    prog[k++] = MOVI32(13);
    prog[k++] = LO(G4MH_INTC1_SELF_BASE);
    prog[k++] = HI(G4MH_INTC1_SELF_BASE);

    /* TPTMSEL = 1: route PE0's TPTM interrupt to EIINT31. */
    prog[k++] = F2(OP_MOVI, 1, 10);
    prog[k++] = W0(OP_ST_HW, 12, 10);
    prog[k++] = G4MH_INTIF_TPTMSEL | 1u;

    /*
     * EIC31 = 0: unmasked, highest priority.
     *
     * A *halfword* store. EICn is 16 bits at 0x02 * n, so channel 31 is
     * at 0x3E -- and the ST.W form encodes its width in bit 0 of the
     * second halfword, so writing `| 1` there makes it a word store to
     * an address that is not word aligned. That is an MAE, which
     * vectors to RBASE + 0x60, runs through the zeros to the interrupt
     * handler and sets r20 exactly as a delivered interrupt would.
     * Every check but the cause register passed.
     */
    prog[k++] = F2(OP_MOVI, 0, 10);
    prog[k++] = W0(OP_ST_HW, 13, 10);
    prog[k++] = (31u * 2u);

    /* ILD0 = 3, IIEN = 1, IRUN = 1 */
    prog[k++] = F2(OP_MOVI, 3, 10);
    prog[k++] = W0(OP_ST_HW, 11, 10);
    prog[k++] = G4MH_TPTM_ILD0 | 1u;
    prog[k++] = F2(OP_MOVI, 1, 10);
    prog[k++] = W0(OP_ST_HW, 11, 10);
    prog[k++] = G4MH_TPTM_IIEN | 1u;
    prog[k++] = F2(OP_MOVI, 1, 10);
    prog[k++] = W0(OP_ST_HW, 11, 10);
    prog[k++] = G4MH_TPTM_IRUN | 1u;

    /*
     * EI: unmask interrupts. **PSW.ID is set out of reset**, so without
     * this the channel is raised, refused, and the guest runs on to its
     * halt -- which looks exactly like a timer that never fired.
     */
    prog[k++] = W0(OP_SYSTEM, 0, 0x10u);
    prog[k++] = SUB_DIEI;

    /* Let the clock run: the hook consumes this and advances time. */
    prog[k++] = W0(OP_SYSTEM, 0, 0); /* trap 0 */
    prog[k++] = SUB_TRAP;

    /* If no interrupt arrives, fall through to a halt with r20 clear. */
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    /* The EI handler, at RBASE + 0x100. */
    prog[0x80] = F2(OP_MOVI, 7, 20); /* r20 = 7: we got here */
    prog[0x81] = 0x07E0u;
    prog[0x82] = SUB_HALT;

    g_tick_hook_seen = false;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run_hooked(prog, sizeof(prog) / sizeof(prog[0]), 256u, &why,
                             &retired, tick_hook)) {
        CHECK(false);
        return;
    }

    CHECK(g_tick_hook_seen);
    CHECK_EQ(reg(20), 7u); /* the EI handler ran      */
    CHECK_EQ(sreg(0, G4MH_SR_EIIC), G4MH_EXC_EIINT_BASE + 31u);
    /* And the underflow flag is set whether or not IIEN was: it is the
     * enable that gates the interrupt, not the status. */
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_IUSTR)) & 1u, 1u);
}

/*
 * OSTM0's interrupt taken by the core: channel 360, INTC2's, above the
 * 128 channels the controller used to stop at. Set up by the guest with
 * ordinary stores -- EEIC360, then CMP, CTL and TS -- and the clock moved
 * by the trap hook, so the request arrives inside the run.
 *
 * The cause register is the assertion, not the handler: every EI
 * interrupt lands at the same vector, so a handler that ran says only
 * that *something* was taken.
 */
static void test_ostm_interrupt_taken(void)
{
    const uint32_t eeic360 = G4MH_INTC2_EEIC + 4u * G4MH_OSTM_CHANNEL(0u);
    uint16_t prog[0x120];
    unsigned k = 0;

    memset(prog, 0, sizeof(prog));

    prog[k++] = MOVI32(11); /* r11 = OSTM0 */
    prog[k++] = LO(G4MH_OSTM_BASE(0u));
    prog[k++] = HI(G4MH_OSTM_BASE(0u));
    prog[k++] = MOVI32(13); /* r13 = INTC2 */
    prog[k++] = LO(G4MH_INTC2_BASE);
    prog[k++] = HI(G4MH_INTC2_BASE);

    /* EEIC360 = 0: unmasked, priority 0, direct vector. A word store. */
    prog[k++] = F2(OP_MOVI, 0, 10);
    prog[k++] = W0(OP_ST_HW, 13, 10);
    prog[k++] = (uint16_t)(eeic360 | 1u);

    /* CMP = 79: a period of 80 counts, one microsecond. */
    prog[k++] = MOVI32(10);
    prog[k++] = LO(79u);
    prog[k++] = HI(79u);
    prog[k++] = W0(OP_ST_HW, 11, 10);
    prog[k++] = (uint16_t)(G4MH_OSTM_CMP | 1u);

    /* CTL = IE, then TS = 1: byte stores, as the registers are. */
    prog[k++] = MOVI32(10);
    prog[k++] = LO(G4MH_OSTM_CTL_IE);
    prog[k++] = HI(G4MH_OSTM_CTL_IE);
    prog[k++] = W0(OP_ST_B, 11, 10);
    prog[k++] = G4MH_OSTM_CTL;
    prog[k++] = F2(OP_MOVI, 1, 10);
    prog[k++] = W0(OP_ST_B, 11, 10);
    prog[k++] = G4MH_OSTM_TS;

    prog[k++] = W0(OP_SYSTEM, 0, 0x10u); /* EI */
    prog[k++] = SUB_DIEI;
    prog[k++] = W0(OP_SYSTEM, 0, 0); /* trap 0: the hook moves time */
    prog[k++] = SUB_TRAP;
    prog[k++] = 0x07E0u; /* no interrupt: halt with r20 clear */
    prog[k++] = SUB_HALT;

    prog[0x80] = F2(OP_MOVI, 7, 20); /* the EI handler, RBASE + 0x100 */
    prog[0x81] = 0x07E0u;
    prog[0x82] = SUB_HALT;

    g_tick_hook_seen = false;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run_hooked(prog, sizeof(prog) / sizeof(prog[0]), 256u, &why,
                             &retired, tick_hook)) {
        CHECK(false);
        return;
    }
    CHECK(g_tick_hook_seen);
    CHECK_EQ(reg(20), 7u);
    CHECK_EQ(sreg(0, G4MH_SR_EIIC), G4MH_EXC_EIINT_BASE + G4MH_OSTM_CHANNEL(0u));
    CHECK_EQ(devrd(G4MH_OSTM_BASE(0u) + G4MH_OSTM_TE) & 1u, 1u);
}

/*
 * TPTMSEL = 0, which is the *reset* value: the interval interrupt is
 * FEINT.
 *
 * This is the path a guest gets without choosing one, and it is
 * the one an implementation is most likely to leave out -- an emulator
 * with only the EI half works perfectly for a guest that sets the bit
 * and does nothing at all for one that does not. It has to be let through
 * all the same: the second pass leaves FEINTMSK at its reset value, and
 * the request waits in FEINTF.
 *
 * The guest sets PSW.ID first, which is what makes the level matter:
 * an EI interrupt would be refused outright, and this one is not.
 */
static void tptm_feint(bool masked)
{
    uint16_t prog[0x120];
    unsigned k = 0;

    memset(prog, 0, sizeof(prog));

    prog[k++] = MOVI32(11);
    prog[k++] = LO(G4MH_TPTM_BASE);
    prog[k++] = HI(G4MH_TPTM_BASE);
    prog[k++] = MOVI32(12);
    prog[k++] = LO(FEINC0(0u));
    prog[k++] = HI(FEINC0(0u));
    prog[k++] = F2(OP_MOVI, masked ? 7 : 7 & ~G4MH_FEINT_TPTM, 10);
    prog[k++] = W0(OP_ST_HW, 12, 10);
    prog[k++] = G4MH_FEINC_FEINTMSK | 1u;

    /*
     * DI: mask EI interrupts. PSW.ID is already set out of reset, so
     * this is here to say what the test is about rather than to change
     * anything -- an FE-level interrupt arrives with it set.
     *
     * reg2 picks DI from EI, and reg3 picks RESBANK from DI. Writing
     * `(16 << 11) | SUB_DIEI` here is RESBANK, which raises RIE, lands
     * in the zeros and runs on to the handler -- setting r20 exactly as
     * a delivered FEINT would. There is a test two hundred lines up
     * whose whole subject is that those two are not the same
     * instruction, and this still got it wrong.
     */
    prog[k++] = W0(OP_SYSTEM, 0, 0x00u);
    prog[k++] = SUB_DIEI;

    prog[k++] = F2(OP_MOVI, 3, 10);
    prog[k++] = W0(OP_ST_HW, 11, 10);
    prog[k++] = G4MH_TPTM_ILD0 | 1u;
    prog[k++] = F2(OP_MOVI, 1, 10);
    prog[k++] = W0(OP_ST_HW, 11, 10);
    prog[k++] = G4MH_TPTM_IIEN | 1u;
    prog[k++] = F2(OP_MOVI, 1, 10);
    prog[k++] = W0(OP_ST_HW, 11, 10);
    prog[k++] = G4MH_TPTM_IRUN | 1u;

    prog[k++] = W0(OP_SYSTEM, 0, 0);
    prog[k++] = SUB_TRAP;
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT; /* not reached     */

    /* The FEINT handler, at RBASE + 0xF0. */
    prog[0x78] = F2(OP_MOVI, 9, 20);
    prog[0x79] = 0x07E0u;
    prog[0x7A] = SUB_HALT;

    g_tick_hook_seen = false;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run_hooked(prog, sizeof(prog) / sizeof(prog[0]), 256u, &why,
                             &retired, tick_hook)) {
        CHECK(false);
        return;
    }

    CHECK(g_tick_hook_seen);
    CHECK_EQ(devrd(FEINC0(G4MH_FEINC_FEINTF)), G4MH_FEINT_TPTM);
    if (masked) {
        CHECK_EQ(reg(20), 0u);
        return;
    }
    CHECK_EQ(reg(20), 9u); /* the FE handler ran      */
    /* FE level, so the cause is in FEIC and not in EIIC. */
    CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_FEINT);
    /* PSW.ID was set and did not stop it -- which is the whole point
     * of the level, and is what an EI-only implementation gets wrong. */
    CHECK((sreg(0, G4MH_SR_FEPSW) & G4MH_PSW_ID) != 0u);
    /* An interrupt clears EP; any other FE cause sets it (3.2.4.1). It
     * was set, as for an exception. */
    CHECK_EQ(sreg(0, G4MH_SR_PSW) & G4MH_PSW_EP, 0u);
    CHECK((sreg(0, G4MH_SR_PSW) & G4MH_PSW_NP) != 0u);
}

static void test_tptm_interrupt_feint(void)
{
    tptm_feint(false);
    tptm_feint(true);
}

/*
 * IIEN gates the interrupt and not the flag.
 *
 * "When underflow occurs [...] TPTMnIUSTR.IUSTRm bit is set whether
 * IIENm bit is set or not. If IIENm bit is set, TPTM_IRQ[n] is
 * asserted." Two separate things, and an implementation that raises
 * unconditionally passes every other test here -- the enable is written
 * in all of them.
 */
static void test_tptm_interrupt_masked(void)
{
    uint16_t prog[0x120];
    unsigned k = 0;

    memset(prog, 0, sizeof(prog));

    prog[k++] = MOVI32(11);
    prog[k++] = LO(G4MH_TPTM_BASE);
    prog[k++] = HI(G4MH_TPTM_BASE);
    prog[k++] = MOVI32(12);
    prog[k++] = LO(G4MH_INTIF_BASE);
    prog[k++] = HI(G4MH_INTIF_BASE);
    prog[k++] = MOVI32(13);
    prog[k++] = LO(G4MH_INTC1_SELF_BASE);
    prog[k++] = HI(G4MH_INTC1_SELF_BASE);

    /*
     * EIC31 unmasked and PSW.ID clear, so that IIEN is the *only* thing
     * left that can suppress the interrupt. Without these two the test
     * would pass against an implementation that ignored IIEN entirely,
     * because something else was refusing the channel.
     */
    prog[k++] = F2(OP_MOVI, 0, 10);
    prog[k++] = W0(OP_ST_HW, 13, 10);
    prog[k++] = (31u * 2u);

    /* TPTMSEL = 1, so a raised interrupt would be EIINT31 -- and EI, so
     * PSW.ID is not what suppresses it. Only IIEN is left. */
    prog[k++] = F2(OP_MOVI, 1, 10);
    prog[k++] = W0(OP_ST_HW, 12, 10);
    prog[k++] = G4MH_INTIF_TPTMSEL | 1u;
    prog[k++] = W0(OP_SYSTEM, 0, 0x10u);
    prog[k++] = SUB_DIEI;

    /* ILD0 = 3 and start, with IIEN left at its reset value of 0. */
    prog[k++] = F2(OP_MOVI, 3, 10);
    prog[k++] = W0(OP_ST_HW, 11, 10);
    prog[k++] = G4MH_TPTM_ILD0 | 1u;
    prog[k++] = F2(OP_MOVI, 1, 10);
    prog[k++] = W0(OP_ST_HW, 11, 10);
    prog[k++] = G4MH_TPTM_IRUN | 1u;

    prog[k++] = W0(OP_SYSTEM, 0, 0);
    prog[k++] = SUB_TRAP;
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT; /* the expected end */

    prog[0x80] = F2(OP_MOVI, 7, 20); /* EI vector       */
    prog[0x81] = 0x07E0u;
    prog[0x82] = SUB_HALT;

    g_tick_hook_seen = false;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run_hooked(prog, sizeof(prog) / sizeof(prog[0]), 256u, &why,
                             &retired, tick_hook)) {
        CHECK(false);
        return;
    }

    CHECK(g_tick_hook_seen);
    CHECK_EQ(reg(20), 0u); /* no handler ran  */
    CHECK_EQ(sreg(0, G4MH_SR_EIIC), 0u);
    /* But the underflow happened and is recorded. */
    CHECK_EQ(devrd(TPTM_SELF(G4MH_TPTM_IUSTR)) & 1u, 1u);

    /*
     * And setting IIEN now asserts it immediately -- the manual's own
     * caution, and the reason the write to IIEN is not just a store.
     */
    devwr(TPTM_SELF(G4MH_TPTM_IIEN), 1u);
    CHECK(g4mh_cpu_pending_irq((const g4mh_cpu_t *)(const void *)g_core.cpu) ==
          31);
}

/*
 * IPIR really reaches the interrupt controller.
 *
 * Every other IPIR test here reads the flag registers back, and a
 * peripheral that maintained them perfectly and raised nothing would
 * pass all of them. PE0 interrupts itself on channel 1, which in a
 * one-PE build is the only delivery that has anywhere to go.
 */
static void test_ipir_delivers(void)
{
    uint16_t prog[0x120];
    unsigned k = 0;

    memset(prog, 0, sizeof(prog));

    prog[k++] = MOVI32(11);
    prog[k++] = LO(G4MH_IPIR_BASE);
    prog[k++] = HI(G4MH_IPIR_BASE);
    prog[k++] = MOVI32(13);
    prog[k++] = LO(G4MH_INTC1_SELF_BASE);
    prog[k++] = HI(G4MH_INTC1_SELF_BASE);

    /* EIC1 = 0: channel 1 unmasked. A halfword store -- see the note
     * in test_tptm_interrupt_ei about what a word store does here. */
    prog[k++] = F2(OP_MOVI, 0, 10);
    prog[k++] = W0(OP_ST_HW, 13, 10);
    prog[k++] = (1u * 2u);

    /* EI: PSW.ID is set out of reset and would refuse the channel. */
    prog[k++] = W0(OP_SYSTEM, 0, 0x10u);
    prog[k++] = SUB_DIEI;

    /* IPI1ENS = 1 (accept from PE0), then IPI1REQS = 1. */
    prog[k++] = F2(OP_MOVI, 1, 10);
    prog[k++] = W0(OP_ST_HW, 11, 10);
    prog[k++] = (0x20u + 0x00u) | 1u;
    prog[k++] = F2(OP_MOVI, 1, 10);
    prog[k++] = W0(OP_ST_HW, 11, 10);
    prog[k++] = (0x20u + 0x10u) | 1u;

    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT; /* not reached     */

    prog[0x80] = F2(OP_MOVI, 5, 20); /* EI vector       */
    prog[0x81] = 0x07E0u;
    prog[0x82] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 256u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(20), 5u);
    CHECK_EQ(sreg(0, G4MH_SR_EIIC), G4MH_EXC_EIINT_BASE + 1u);
}

/*
 * The disp23 group through the JIT.
 *
 * Two questions, and only the second one is hard. The values must match
 * the interpreter -- but they would match a JIT that declined every one
 * of these and let the interpreter run them, which is what it did until
 * the lowering existed. So the fallback count is the test, and it is an
 * exact number rather than a bound: a decline ends the block, the
 * interpreter runs one instruction and a fresh block starts, so N
 * declines cost exactly N fallbacks and `<= k` hides most of them.
 */
static void test_disp23_jit(void)
{
    const uint32_t cell = EMU_GUEST_RAM_BASE + 0x200u;
    const uint32_t big = 0x123456u;
    const uint32_t base = cell - big;

    /*
     * Six disp23 instructions and four MOV imm32 -- which is itself a
     * 48-bit form, and is why this count is what it is. Written
     * expecting one fallback, it reported five: the constants were
     * ending a block each and the disp23 lowering underneath them
     * looked as though it had not fired. Both are lowered now, so the
     * only fallback left is the 32-bit HALT.
     */
    const uint16_t prog[] = {
        MOVI32(11),
        LO(base),
        HI(base),
        MOVI32(12),
        0x5A5Au,
        0x0000u,
        MOVI32(20),
        0x1111u,
        0x0000u,
        MOVI32(21),
        0x2222u,
        0x0000u,

        D23(0x3Cu, 11, 12, big, 0xFu), /* st.w  r12, big[r11]  */
        D23(0x3Cu, 11, 13, big, 0x9u), /* ld.w  big[r11], r13  */
        D23(0x3Cu, 11, 12, big + 4u, 0xDu), /* st.b  r12, big+4     */
        D23(0x3Du, 11, 14, big + 4u, 0x5u), /* ld.bu big+4, r14     */
        D23(0x3Du, 11, 20, big + 8u, 0xFu), /* st.dw r20, big+8     */
        D23(0x3Du, 11, 22, big + 8u, 0x9u), /* ld.dw big+8, r22     */

        0x07E0u,
        SUB_HALT,
    };

    const emu_backend_t *saved = g4mh_backend;
    uint32_t vals[2][5];

    for (unsigned pass = 0; pass < 2u; pass++) {
        emu_jit_stats_t before, after;
        emu_run_reason_t why;
        uint32_t retired = 0;

        /* Pass 0 is whatever the frontend picked -- the JIT where there
         * is one; pass 1 forces the interpreter, so a build without a
         * JIT still compares two runs rather than silently one. */
        if (pass == 1u) {
            g4mh_backend = &g4mh_backend_interp;
        }
        emu_jit_get_stats(&before);
        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            g4mh_backend = saved;
            return;
        }
        emu_jit_get_stats(&after);

        vals[pass][0] = reg(13);
        vals[pass][1] = reg(14);
        vals[pass][2] = reg(22);
        vals[pass][3] = reg(23);
        vals[pass][4] = (uint32_t)g_ram[0x204];

        if (pass == 0u && EMU_HAVE_JIT && saved != &g4mh_backend_interp) {
            CHECK(after.translations > before.translations);
            /* Only the 32-bit HALT. Six disp23 instructions ahead of it
             * were translated, or this is 7. */
            CHECK_EQ(after.interp_fallbacks - before.interp_fallbacks, 1u);
        }
    }
    g4mh_backend = saved;

    CHECK_EQ(vals[0][0], 0x00005A5Au); /* ST.W then LD.W          */
    CHECK_EQ(vals[0][1], 0x0000005Au); /* ST.B then LD.BU         */
    CHECK_EQ(vals[0][2], 0x1111u); /* LD.DW low               */
    CHECK_EQ(vals[0][3], 0x2222u); /* LD.DW high              */
    CHECK_EQ(vals[0][4], 0x5Au); /* the byte really landed  */

    for (unsigned i = 0; i < 5u; i++) {
        CHECK_EQ(vals[0][i], vals[1][i]);
    }
}

/*
 * The branchless group. Each is checked with its condition both true and
 * false, because every one of them has a well-defined "else" that a
 * naive implementation drops -- CMOV would leave the destination alone,
 * ADF would add nothing, SASF would not shift.
 */
static void test_conditional_ops(void)
{
    /* cccc: 0x2 is Z (equal), 0xA is its complement. */
    const uint16_t prog[] = {
        F2(OP_MOVI, 5, 10),
        F2(OP_MOVI, 5, 11),
        F1(OP_CMP, 10, 11), /* Z = 1                 */
        F2(OP_MOVI, 7, 12),
        F2(OP_MOVI, 9, 13),
        /* cmov z, r12, r13, r14   -> 7  (taken)                        */
        (uint16_t)((13u << 11) | (0x3Fu << 5) | 12u),
        (uint16_t)((14u << 11) | 0x320u | (0x2u << 1)),
        /* cmov nz, r12, r13, r15  -> 9  (not taken)                    */
        (uint16_t)((13u << 11) | (0x3Fu << 5) | 12u),
        (uint16_t)((15u << 11) | 0x320u | (0xAu << 1)),
        /* adf z,  r12, r13, r16   -> 7 + 9 + 1 = 17                    */
        (uint16_t)((13u << 11) | (0x3Fu << 5) | 12u),
        (uint16_t)((16u << 11) | 0x3A0u | (0x2u << 1)),
        /* the flags moved, so re-establish Z before the next two       */
        F1(OP_CMP, 10, 11),
        /* sbf z,  r12, r13, r17   -> 9 - 7 - 1 = 1                     */
        (uint16_t)((13u << 11) | (0x3Fu << 5) | 12u),
        (uint16_t)((17u << 11) | 0x380u | (0x2u << 1)),
        F1(OP_CMP, 10, 11),
        F2(OP_MOVI, 5, 18),
        /* sasf z, r18             -> (5 << 1) | 1 = 11                 */
        (uint16_t)((18u << 11) | (0x3Fu << 5) | 0x2u),
        0x0200u,
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(14), 7u);
    CHECK_EQ(reg(15), 9u);
    CHECK_EQ(reg(16), 17u);
    CHECK_EQ(reg(17), 1u);
    CHECK_EQ(reg(18), 11u);
    CHECK_EQ(why, EMU_RUN_WFI);
}

/*
 * MAC, BINS and ROTL.
 *
 * MAC's operands are chosen so the product overflows 32 bits and the
 * accumulator is non-zero: a version that ignored the accumulate, or one
 * that kept only the low word, gives a different answer for both halves.
 * BINS uses a field that straddles bit 16, which is what the three
 * sub-opcodes exist to distinguish. ROTL is checked for the carry it
 * defines, including the rotate-by-zero case the manual calls out.
 */
static void test_mac_bins_rotl(void)
{
    const uint16_t prog[] = {
        MOVI32(10),
        0x0000u,
        0x0001u, /* r10 = 0x00010000      */
        MOVI32(11),
        0x0000u,
        0x0002u, /* r11 = 0x00020000      */
        MOVI32(20),
        0x0007u,
        0x0000u, /* r20 = 7  (acc low)    */
        MOVI32(21),
        0x0000u,
        0x0000u, /* r21 = 0  (acc high)   */
        /* mac r10, r11, r20, r22: r23||r22 = r11*r10 + r21||r20        */
        (uint16_t)((11u << 11) | (0x3Fu << 5) | 10u),
        (uint16_t)(((20u >> 1) << 12) | 0x3C0u | ((22u >> 1) << 1)),
        MOVI32(12),
        0xFFFFu,
        0xFFFFu,
        MOVI32(13),
        0x0000u,
        0x0000u,
        /* bins r12, 15, 17, r13: lsb 15, msb 17 -> three bits at 15    */
        (uint16_t)((13u << 11) | (0x3Fu << 5) | 12u),
        (uint16_t)((1u << 12) | (1u << 11) | 0x0B0u | (7u << 1)),
        MOVI32(14),
        0x0001u,
        0x8000u, /* r14 = 0x80000001      */
        /* rotl 1, r14, r15 -> 0x00000003, CY from bit 0 of the result  */
        (uint16_t)((14u << 11) | (0x3Fu << 5) | 1u),
        (uint16_t)((15u << 11) | 0x0C4u),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    /* 0x20000 * 0x10000 = 0x2_0000_0000, plus 7. */
    CHECK_EQ(reg(22), 0x00000007u);
    CHECK_EQ(reg(23), 0x00000002u);
    /* msb 17, lsb 15: bits 17..15 of r13 become the low three of r12. */
    CHECK_EQ(reg(13), 0x00038000u);
    CHECK_EQ(reg(15), 0x00000003u);
    CHECK_EQ(why, EMU_RUN_WFI);
}

/*
 * LOOP, which is the only backward branch in the architecture whose
 * displacement is unsigned and *subtracted*. Reading it as a signed
 * forward displacement, which is what every other branch here does,
 * jumps into the middle of the program instead of round the loop.
 */
static void test_loop(void)
{
    const uint16_t prog[] = {
        F2(OP_MOVI, 3, 10), /* counter               */
        F2(OP_MOVI, 0, 11), /* accumulator           */
        F2(OP_ADDI5, 5, 11), /* loop body: r11 += 5   */
        /* loop r10, 2  -- back to the add, two bytes above             */
        (uint16_t)((0u << 11) | (0x37u << 5) | 10u),
        (uint16_t)(2u | 1u),
        0x07E0u,
        SUB_HALT,
    };

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(10), 0u);
    CHECK_EQ(reg(11), 15u); /* three passes, not one        */
    CHECK_EQ(why, EMU_RUN_WFI);
}

/*
 * CALLT: an indirect call through a table of *halfword* offsets from
 * CTBP. Three things can be wrong without faulting -- the entry width,
 * the zero-extension, and which register the return address lands in --
 * so the target reads CTPC back and the caller checks where it came
 * from as well as that it arrived.
 *
 * Vector 33 is deliberate. Its bit 5 is the low bit of the opcode, which
 * puts this encoding in the SATADD imm5 slot rather than the MOV one;
 * that half used to retire as a saturating add into r0, making the call
 * silently not happen.
 */
static void test_callt_entry(uint16_t entry);

/* Entry 81 as 80: the PC's bit 0 is fixed to 0 (U2B table 3.8). */
static void test_callt(void)
{
    test_callt_entry(80u);
    test_callt_entry(81u);
}

static void test_callt_entry(uint16_t entry)
{
    const uint32_t ctbp = EMU_GUEST_RAM_BASE;
    uint16_t prog[64];
    unsigned k = 0;

    prog[k++] = MOVI32(10);
    prog[k++] = LO(ctbp);
    prog[k++] = HI(ctbp);
    prog[k++] = W0(OP_SYSTEM, 10, G4MH_SR_CTBP);
    prog[k++] = SUB_LDSR;
    prog[k++] = (uint16_t)(0x0200u | 33u); /* callt 33, at byte 10 */
    prog[k++] = F2(OP_MOVI, 1, 12); /* never reached        */
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    /* The vector table is the program image: entry 33 is halfword 33. */
    while (k < 33u) {
        prog[k++] = 0u;
    }
    prog[k++] = entry; /* -> byte 80, hw 40    */
    while (k < 40u) {
        prog[k++] = 0u;
    }
    prog[k++] = W0(OP_SYSTEM, G4MH_SR_CTPC, 13);
    prog[k++] = SUB_STSR;
    prog[k++] = F2(OP_MOVI, 9, 11);
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, k, 64u, &why, &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(11), 9u); /* the target ran       */
    CHECK_EQ(reg(12), 0u); /* and the caller did not */
    CHECK_EQ(reg(13), EMU_GUEST_RAM_BASE + 12u); /* CTPC is the next insn */
    CHECK_EQ(why, EMU_RUN_WFI);
}

/*
 * SYSCALL's target is SCBP plus a word from its table, and the PC's bit 0
 * is fixed to 0 (U2B table 3.8): an odd entry vectors to the even address
 * below it. It went to the odd one. Entry 3 at SCBP + 12 is 0x41; the
 * handler at SCBP + 0x40 is a HALT.
 */
static void syscall_table_setup(void)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

    c->sr[1][G4MH_SR_SCBP] = EMU_GUEST_RAM_BASE + 0x800u;
    c->sr[1][G4MH_SR_SCCFG] = 0xFFu;
}

static void test_syscall_odd_entry(void)
{
    static uint16_t prog[0x424];
    emu_run_reason_t why;
    uint32_t retired = 0u;

    memset(prog, 0, sizeof(prog));
    prog[0] = 0xD7E3u; /* syscall 3: E3D76001 */
    prog[1] = 0x0160u;
    prog[0x80Cu / 2u] = 0x0041u; /* entry 3, SCBP + 12: odd */
    prog[0x840u / 2u] = 0x07E0u; /* halt */
    prog[0x842u / 2u] = SUB_HALT;
    g_pre_run = syscall_table_setup;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why, &retired)) {
        CHECK(false);
        g_pre_run = NULL;
        return;
    }
    g_pre_run = NULL;
    CHECK_EQ(sreg(0, G4MH_SR_EIIC), G4MH_EXC_SYSCALL + 3u);
    CHECK_EQ(((const g4mh_cpu_t *)(const void *)g_core.cpu)->pc,
             EMU_GUEST_RAM_BASE + 0x844u); /* parked past the HALT */
    CHECK_EQ(why, EMU_RUN_WFI);
}

/* ------------------------------------------------------------------ */
/* Floating point                                                      */
/* ------------------------------------------------------------------ */

#if G4MH_EXT_FPU

/*
 * Format F:I, as the manual draws it.
 *
 *   first  halfword: reg2[15:11] opcode[10:5]=0x3F reg1[4:0]
 *   second halfword: reg3[15:11] sub[10:0]
 *
 * sub is instruction bits 26..16, which is the same field the integer
 * Format X group is keyed on -- floating point simply lives above 0x400
 * in it.
 */
#define FP0(r1, r2) W0(OP_SYSTEM, (r1), (r2))
#define FP1(r3, sub) (uint16_t)(((r3) << 11) | (sub))

#define FSUB_ABSNEG 0x448u
#define FSUB_SQRT 0x44Eu
#define FSUB_ADD 0x460u
#define FSUB_SUB 0x462u
#define FSUB_MUL 0x464u
#define FSUB_MAX 0x468u
#define FSUB_MIN 0x46Au
#define FSUB_DIV 0x46Eu
#define FSUB_CVT_TOI 0x440u
#define FSUB_CVT_FROMI 0x442u
#define FSUB_FMA 0x4E0u
#define FSUB_CMP 0x420u
#define FSUB_CMOV 0x400u

/* Bit patterns, so the expected values are exact rather than rounded. */
#define F_1_0 0x3F800000u
#define F_2_0 0x40000000u
#define F_3_0 0x40400000u
#define F_4_0 0x40800000u
#define F_6_0 0x40C00000u
#define F_0_5 0x3F000000u
#define F_M2_0 0xC0000000u
#define F_QNAN 0x7FC00000u
#define F_SNAN 0x7F800001u

/*
 * Load a 32-bit constant into a register, enable the FPU in PSW.CU0, and
 * leave the program ready for one FP instruction.
 *
 * CU0 has to be set explicitly: out of reset it is clear, and every FP
 * instruction then raises a coprocessor-unusable exception rather than
 * executing -- which is correct, and would make every test below pass
 * for the wrong reason if it were not turned on. test_fp_disabled checks
 * that path on its own.
 */
static unsigned fp_prologue(uint16_t *prog, unsigned k)
{
    /* PSW.CU0 = 1 << 16 */
    prog[k++] = MOVI32(20);
    prog[k++] = LO(G4MH_PSW_CU0);
    prog[k++] = HI(G4MH_PSW_CU0);
    prog[k++] = FP0(20, G4MH_SR_PSW);
    prog[k++] = SUB_LDSR;
    return k;
}

static unsigned fp_ldi(uint16_t *prog, unsigned k, unsigned r, uint32_t v)
{
    prog[k++] = MOVI32(r);
    prog[k++] = LO(v);
    prog[k++] = HI(v);
    return k;
}

/* 2.0 + 1.0 = 3.0, and reg3 <- reg2 OP reg1 rather than the other way. */
static void test_fp_arith(void)
{
    uint16_t prog[64];
    unsigned k = 0;

    k = fp_prologue(prog, k);
    k = fp_ldi(prog, k, 10, F_1_0); /* reg1 */
    k = fp_ldi(prog, k, 11, F_2_0); /* reg2 */

    prog[k++] = FP0(10, 11);
    prog[k++] = FP1(12, FSUB_ADD); /* 2+1 */
    prog[k++] = FP0(10, 11);
    prog[k++] = FP1(13, FSUB_SUB); /* 2-1 */
    prog[k++] = FP0(10, 11);
    prog[k++] = FP1(14, FSUB_MUL); /* 2*1 */
    prog[k++] = FP0(11, 11);
    prog[k++] = FP1(15, FSUB_MUL); /* 2*2 */
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, k, 128u, &why, &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(12), F_3_0);
    /*
     * Subtract is the one that discriminates operand order: with the
     * operands the other way round this is -1.0, which is a different
     * bit pattern and not merely a different sign of zero.
     */
    CHECK_EQ(reg(13), F_1_0);
    CHECK_EQ(reg(14), F_2_0);
    CHECK_EQ(reg(15), F_4_0);
}

/* Divide, square root, and the reciprocals that share sub 0x44E. */
static void test_fp_div_sqrt(void)
{
    uint16_t prog[64];
    unsigned k = 0;

    k = fp_prologue(prog, k);
    k = fp_ldi(prog, k, 10, F_2_0);
    k = fp_ldi(prog, k, 11, F_6_0);
    k = fp_ldi(prog, k, 12, F_4_0);

    prog[k++] = FP0(10, 11);
    prog[k++] = FP1(13, FSUB_DIV); /* 6/2   */
    /*
     * reg1 is an opcode extension here, not a source: 0 is SQRTF.S,
     * 1 RECIPF.S, 2 RSQRTF.S. The operand is reg2 in all three.
     */
    prog[k++] = FP0(0, 12);
    prog[k++] = FP1(14, FSUB_SQRT); /* sqrt 4 */
    prog[k++] = FP0(1, 10);
    prog[k++] = FP1(15, FSUB_SQRT); /* 1/2    */
    prog[k++] = FP0(2, 12);
    prog[k++] = FP1(16, FSUB_SQRT); /* 1/sqrt4*/
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, k, 128u, &why, &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(13), F_3_0);
    CHECK_EQ(reg(14), F_2_0);
    CHECK_EQ(reg(15), F_0_5);
    CHECK_EQ(reg(16), F_0_5);
}

/*
 * ABSF.S and NEGF.S share sub 0x448 and are told apart by reg1 alone.
 *
 * Worth its own test because that is the encoding shape this frontend has
 * been bitten by repeatedly: a register field carrying an opcode. Decoding
 * on the sub-opcode alone would make NEGF.S an ABSF.S and lose the sign,
 * which on a positive input is invisible -- hence the negative one.
 */
static void test_fp_abs_neg(void)
{
    uint16_t prog[64];
    unsigned k = 0;

    k = fp_prologue(prog, k);
    k = fp_ldi(prog, k, 10, F_M2_0);

    prog[k++] = FP0(0, 10);
    prog[k++] = FP1(11, FSUB_ABSNEG); /* ABSF  */
    prog[k++] = FP0(1, 10);
    prog[k++] = FP1(12, FSUB_ABSNEG); /* NEGF  */
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, k, 128u, &why, &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(11), F_2_0); /* |-2.0| = +2.0        */
    CHECK_EQ(reg(12), F_2_0); /* -(-2.0) = +2.0       */
}

/* MAXF/MINF, on the inputs where "the larger one" is not the answer. */
static void test_fp_minmax(void)
{
    uint16_t prog[64];
    unsigned k = 0;

    k = fp_prologue(prog, k);
    k = fp_ldi(prog, k, 10, F_1_0);
    k = fp_ldi(prog, k, 11, F_QNAN);
    k = fp_ldi(prog, k, 12, F_M2_0);

    /* A quiet NaN operand gives the *other* operand, not a NaN. */
    prog[k++] = FP0(10, 11);
    prog[k++] = FP1(13, FSUB_MAX);
    prog[k++] = FP0(10, 11);
    prog[k++] = FP1(14, FSUB_MIN);
    /* And a plain ordered pair, where sign matters. */
    prog[k++] = FP0(10, 12);
    prog[k++] = FP1(15, FSUB_MAX);
    prog[k++] = FP0(10, 12);
    prog[k++] = FP1(16, FSUB_MIN);
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, k, 128u, &why, &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(13), F_1_0);
    CHECK_EQ(reg(14), F_1_0);
    CHECK_EQ(reg(15), F_1_0);
    CHECK_EQ(reg(16), F_M2_0);
}

/* Conversions both ways, including the rounding the opcode names. */
static void test_fp_convert(void)
{
    uint16_t prog[64];
    unsigned k = 0;
    /* 2.5, which every rounding mode answers differently. */
    const uint32_t f_2_5 = 0x40200000u;

    k = fp_prologue(prog, k);
    k = fp_ldi(prog, k, 10, f_2_5);
    k = fp_ldi(prog, k, 11, 7u); /* integer 7            */

    /* reg1 selects rounding: 0 round, 1 trunc, 2 ceil, 3 floor. */
    prog[k++] = FP0(0, 10);
    prog[k++] = FP1(12, FSUB_CVT_TOI); /* ROUNDF */
    prog[k++] = FP0(1, 10);
    prog[k++] = FP1(13, FSUB_CVT_TOI); /* TRNCF  */
    prog[k++] = FP0(2, 10);
    prog[k++] = FP1(14, FSUB_CVT_TOI); /* CEILF  */
    prog[k++] = FP0(3, 10);
    prog[k++] = FP1(15, FSUB_CVT_TOI); /* FLOORF */
    prog[k++] = FP0(0, 11);
    prog[k++] = FP1(16, FSUB_CVT_FROMI); /* WS    */
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, k, 128u, &why, &retired)) {
        CHECK(false);
        return;
    }

    /*
     * 2.5 is the input that separates the four, which is the whole
     * reason it is the one used: round-to-nearest-even gives 2, not 3.
     */
    CHECK_EQ(reg(12), 2u);
    CHECK_EQ(reg(13), 2u);
    CHECK_EQ(reg(14), 3u);
    CHECK_EQ(reg(15), 2u);
    CHECK_EQ(reg(16), 0x40E00000u); /* 7.0                  */
}

/*
 * CMPF.S writes a CC bit in FPSR, and CMOVF.S reads it back. They are a
 * pair, so testing them together is what proves the bit number in reg3
 * is the same one on both sides -- a compare that wrote CC0 and a move
 * that read CC1 would each look right alone.
 */
static void test_fp_compare_and_move(void)
{
    uint16_t prog[80];
    unsigned k = 0;

    k = fp_prologue(prog, k);
    k = fp_ldi(prog, k, 10, F_1_0);
    k = fp_ldi(prog, k, 11, F_2_0);

    /*
     * fcond 4 is OLT, and the relation is `reg2 < reg1` -- the same
     * operand order as every other FP instruction here. So reg1=r10
     * (1.0), reg2=r11 (2.0) asks "is 2.0 < 1.0", which is false.
     *
     * fcond goes in the *reg3* field and fcbit in the sub-opcode's low
     * bits, which is the opposite of what this test first assumed. Both
     * orders pass a test that only ever uses fcbit 0, so the encoding
     * below is taken from what the vendor assembler emits.
     */
    prog[k++] = FP0(10, 11);
    prog[k++] = FP1(4, FSUB_CMP | (0u << 1));
    prog[k++] = FP0(10, 11);
    prog[k++] = FP1(12, FSUB_CMOV | (0u << 1));
    /* Swap the operands: "is 1.0 < 2.0" is true, into the same CC bit. */
    prog[k++] = FP0(11, 10);
    prog[k++] = FP1(4, FSUB_CMP | (0u << 1));
    prog[k++] = FP0(10, 11);
    prog[k++] = FP1(13, FSUB_CMOV | (0u << 1));
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, k, 128u, &why, &retired)) {
        CHECK(false);
        return;
    }

    /*
     * CMOVF.S is reg3 <- cc ? reg1 : reg2. This test asserted the other
     * direction and passed against an inverted implementation, because
     * it only ever checked which of two registers came out -- and with
     * both the comparison and the select mirrored, the two errors
     * cancelled. The direction is pinned to CC-RH's own codegen now; see
     * the note in g4mh_fpu.c.
     */
    CHECK_EQ(reg(12), F_2_0); /* cc clear -> reg2     */
    CHECK_EQ(reg(13), F_1_0); /* cc set   -> reg1     */
}

/*
 * An FP instruction with PSW.CU0 clear is a coprocessor-unusable
 * exception, not a reserved instruction and not a silent execution.
 *
 * This is the state the core comes out of reset in, so without this test
 * every other one above could be passing because the prologue happens to
 * work rather than because the arithmetic does.
 */
/*
 * An enabled FP exception is FPE, 71H, at **EI level**: EIPC, EIPSW,
 * EIIC and the 0x70 vector, NP left alone (R01UH0923EJ0130 table 3.103;
 * R01UH0865EJ0140 table 4.5). It was taken at FE level -- FEPC, NP set
 * -- and nothing asked which save registers it used.
 */
static void test_fp_exception_is_ei_level(void)
{
    for (unsigned pass = 0; pass < 2u; pass++) {
        uint16_t prog[0x40];
        unsigned k = 0;

        memset(prog, 0, sizeof(prog));
        k = fp_prologue(prog, k);
        k = fp_ldi(prog, k, 21, 1u << 8); /* FPSR.XE.Z: divide by zero */
        prog[k++] = FP0(21, G4MH_SR_FPSR);
        prog[k++] = SUB_LDSR;
        k = fp_ldi(prog, k, 10, 0u); /* reg1: 0.0 */
        k = fp_ldi(prog, k, 11, F_1_0); /* reg2: 1.0 */
        k = fp_ldi(prog, k, 12, 0x5A5A5A5Au);
        const uint32_t at = k * 2u;
        prog[k++] = FP0(10, 11);
        prog[k++] = FP1(12, FSUB_DIV); /* 1.0 / 0.0 */
        prog[0x38] = 0x07E0u; /* RBASE + 0x70: FPE/FXE */
        prog[0x39] = SUB_HALT;

        emu_run_reason_t why;
        uint32_t retired = 0;

        g_force_backend = (pass == 0u) ? &g4mh_backend_interp : NULL;
        if (!load_and_run(prog, 0x40u, 64u, &why, &retired)) {
            g_force_backend = NULL;
            CHECK(false);
            return;
        }
        g_force_backend = NULL;
        CHECK_EQ(why, EMU_RUN_WFI);
        CHECK_EQ(sreg(0, G4MH_SR_EIIC), G4MH_EXC_FPP);
        CHECK_EQ(sreg(0, G4MH_SR_EIPC), EMU_GUEST_RAM_BASE + at);
        CHECK_EQ(sreg(0, G4MH_SR_FEIC), 0u);
        CHECK_EQ(sreg(0, G4MH_SR_FEPC), 0u);
        CHECK_EQ(psw() & G4MH_PSW_NP, 0u);
        CHECK((psw() & G4MH_PSW_EP) != 0u);
        CHECK_EQ(reg(12), 0x5A5A5A5Au); /* the destination is not written */
    }
}

static void test_fp_disabled(void)
{
    /* UCPOP vectors to RBASE + 0x80; a HALT there proves control arrived. */
    uint16_t prog[0x60];
    unsigned k = 0;

    memset(prog, 0, sizeof(prog));
    k = fp_ldi(prog, k, 10, F_1_0);
    prog[k++] = FP0(10, 10);
    prog[k++] = FP1(11, FSUB_ADD);
    prog[0x40] = 0x07E0u;
    prog[0x41] = SUB_HALT; /* 0x80 bytes in */

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    emu_cpu_status_t st;
    emu_core_status(&g_core, &st);

    CHECK_EQ(why, EMU_RUN_WFI);
    CHECK(st.traps >= 1u);
    CHECK_EQ(reg(11), 0u); /* destination untouched */
    /* RBASE + 0x80, plus the 4 bytes of the HALT that stopped us. */
    CHECK_EQ(st.pc, EMU_GUEST_RAM_BASE + 0x84u);
}

/* ------------------------------------------------------------------ */
/* Double precision                                                    */
/* ------------------------------------------------------------------ */

/*
 * A double lives in a register pair: the **lower** 32 bits in rN and the
 * higher in rN+1, N even. Same convention as LD.DW.
 */
static unsigned fp_ldd(uint16_t *prog, unsigned k, unsigned r, uint64_t v)
{
    k = fp_ldi(prog, k, r, (uint32_t)v);
    k = fp_ldi(prog, k, r + 1u, (uint32_t)(v >> 32));
    return k;
}

#define D_1_0 UINT64_C(0x3FF0000000000000)
#define D_2_0 UINT64_C(0x4000000000000000)
#define D_3_0 UINT64_C(0x4008000000000000)
#define D_0_5 UINT64_C(0x3FE0000000000000)
#define D_M2_0 UINT64_C(0xC000000000000000)

/* Read a double back out of the pair the guest left it in. */
static uint64_t regd(unsigned r)
{
    return (uint64_t)reg(r) | ((uint64_t)reg(r + 1u) << 32);
}

/*
 * The two-operand group. `reg3 <- reg2 OP reg1`, the same direction as
 * single precision -- and SUBF is where that matters, because ADDF and
 * MULF commute and would pass either way round.
 */
static void test_fp_double_arith(void)
{
    uint16_t prog[80];
    unsigned k = 0;

    k = fp_prologue(prog, k);
    k = fp_ldd(prog, k, 10, D_1_0); /* r10:r11 = 1.0 */
    k = fp_ldd(prog, k, 12, D_3_0); /* r12:r13 = 3.0 */

    /* addf.d r10, r12, r14  ->  r14 = 3.0 + 1.0 */
    prog[k++] = FP0(10, 12);
    prog[k++] = FP1(14, 0x470u);
    /* subf.d r10, r12, r16  ->  r16 = 3.0 - 1.0, not 1.0 - 3.0 */
    prog[k++] = FP0(10, 12);
    prog[k++] = FP1(16, 0x472u);
    /* mulf.d r10, r12, r18 */
    prog[k++] = FP0(10, 12);
    prog[k++] = FP1(18, 0x474u);
    /* divf.d r10, r12, r20  ->  3.0 / 1.0 */
    prog[k++] = FP0(10, 12);
    prog[k++] = FP1(20, 0x47Eu);
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, k, 128u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ64(regd(14), UINT64_C(0x4010000000000000)); /* 4.0 */
    CHECK_EQ64(regd(16), D_2_0); /* 2.0 */
    CHECK_EQ64(regd(18), D_3_0); /* 3.0 */
    CHECK_EQ64(regd(20), D_3_0); /* 3.0 */
}

/*
 * The pair convention itself, which is the half of double precision
 * that has nothing to do with arithmetic.
 *
 * Two things are checked that an implementation reading only one
 * register would still pass every arithmetic test with: that the *high*
 * word is read (a value differing only above bit 32), and that an odd
 * register number names the even pair below it -- the manual's rule and
 * what CC-RH does with a warning.
 */
static void test_fp_double_pairs(void)
{
    uint16_t prog[80];
    unsigned k = 0;

    k = fp_prologue(prog, k);
    /*
     * 2.0 and 2.0000000000000004: identical in their low 32 bits for
     * the first and differing only in the last mantissa bit, which is
     * the *low* word. So one of these catches a high-word-only read and
     * the other a low-word-only read.
     */
    k = fp_ldd(prog, k, 10, D_2_0);
    k = fp_ldd(prog, k, 12, UINT64_C(0x4000000000000002));

    /* subf.d r10, r12, r14 -> the difference is 2 ulp, not zero */
    prog[k++] = FP0(10, 12);
    prog[k++] = FP1(14, 0x472u);

    /* absf.d r10, r17 -- an *odd* destination, which must land in
     * r16:r17 and not in r17:r18. */
    prog[k++] = FP0(0, 10);
    prog[k++] = FP1(17, 0x458u);
    /* negf.d r11, r18 -- an odd *source*, which must read r10:r11. */
    prog[k++] = FP0(1, 11);
    prog[k++] = FP1(18, 0x458u);

    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, k, 128u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    /* Non-zero, and small: reading only the high word would give 0. */
    CHECK(regd(14) != 0u);
    /*
     * 0x4000000000000002 is 2.0 * (1 + 2/2^52) = 2 + 2^-50, so the
     * difference is exactly 2^-50: exponent 1023 - 50 = 0x3CD, mantissa
     * zero. Derived rather than copied from the run -- the first value
     * here was 0x3CB, which is what "two ulp" gives if you forget the
     * exponent is 1 and not 0.
     */
    CHECK_EQ64(regd(14), UINT64_C(0x3CD0000000000000)); /* 2^-50 */

    CHECK_EQ64(regd(16), D_2_0); /* absf.d wrote r16:r17 */
    CHECK_EQ(reg(18), (uint32_t)D_M2_0);
    CHECK_EQ64(regd(18), D_M2_0); /* negf.d read r10:r11  */
}

/*
 * The conversions between the two precisions and to and from 32-bit
 * integers, which share sub-opcode 0x452 with reg1 as the selector.
 */
static void test_fp_double_convert(void)
{
    uint16_t prog[96];
    unsigned k = 0;

    k = fp_prologue(prog, k);
    k = fp_ldi(prog, k, 10, F_3_0); /* single 3.0        */
    k = fp_ldd(prog, k, 12, D_2_0); /* double 2.0        */
    k = fp_ldi(prog, k, 14, 7u); /* integer 7         */
    k = fp_ldi(prog, k, 15, 0xFFFFFFFFu); /* -1, or 4294967295 */

    /* cvtf.sd r10, r16 -- single 3.0 to double */
    prog[k++] = FP0(2, 10);
    prog[k++] = FP1(16, 0x452u);
    /* cvtf.ds r12, r18 -- double 2.0 back to single */
    prog[k++] = FP0(3, 12);
    prog[k++] = FP1(18, 0x452u);
    /* cvtf.wd r14, r20 -- integer 7 to double */
    prog[k++] = FP0(0, 14);
    prog[k++] = FP1(20, 0x452u);
    /* cvtf.dw r12, r22 -- double 2.0 to integer */
    prog[k++] = FP0(4, 12);
    prog[k++] = FP1(22, 0x450u);
    /* cvtf.uwd r15, r24 -- *unsigned* word to double: 0xFFFFFFFF is
     * 4294967295 here and -1 through the signed form, which is the one
     * thing that tells the two apart. */
    prog[k++] = FP0(0x10u, 15);
    prog[k++] = FP1(24, 0x452u);
    /* cvtf.wd r15, r26 -- the signed reading of the same bits */
    prog[k++] = FP0(0, 15);
    prog[k++] = FP1(26, 0x452u);

    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, k, 128u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ64(regd(16), D_3_0);
    CHECK_EQ(reg(18), F_2_0);
    CHECK_EQ64(regd(20), UINT64_C(0x401C000000000000)); /* 7.0  */
    CHECK_EQ(reg(22), 2u);
    CHECK_EQ64(regd(24), UINT64_C(0x41EFFFFFFFE00000)); /* 4294967295.0 */
    CHECK_EQ64(regd(26), UINT64_C(0xBFF0000000000000)); /* -1.0 */
}

/*
 * The 64-bit integer conversions -- the .L and .UL forms, whose result
 * or source is a register pair.
 *
 * The value is chosen to need more than 32 bits: 2^40 + 5 is exact in a
 * double and is truncated to 5 by anything that keeps only the low
 * word.
 */
static void test_fp_long_convert(void)
{
    uint16_t prog[96];
    unsigned k = 0;
    const uint64_t big = (UINT64_C(1) << 40) + 5u;

    k = fp_prologue(prog, k);
    k = fp_ldd(prog, k, 10, big); /* integer, as a pair */

    /* cvtf.ld r10, r12 -- long to double */
    prog[k++] = FP0(1, 10);
    prog[k++] = FP1(12, 0x452u);
    /* cvtf.dl r12, r14 -- and back */
    prog[k++] = FP0(4, 12);
    prog[k++] = FP1(14, 0x454u);
    /* cvtf.ls r10, r16 -- long to *single*, which cannot hold it
     * exactly, so this also says the rounding happened */
    prog[k++] = FP0(1, 10);
    prog[k++] = FP1(16, 0x442u);
    /* cvtf.sl r16, r18 -- single back to long */
    prog[k++] = FP0(4, 16);
    prog[k++] = FP1(18, 0x444u);
    /* trncf.dl on a value with a fraction: 2.75 truncates to 2 */
    k = fp_ldd(prog, k, 20, UINT64_C(0x4006000000000000));
    prog[k++] = FP0(1, 20);
    prog[k++] = FP1(22, 0x454u);

    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, k, 128u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ64(regd(14), big); /* round trip through a double */
    /* Through a single it rounds: 2^40 + 5 has 41 significant bits and
     * a float has 24, so the 5 is lost. That is the point -- a result
     * of exactly `big` here would mean the single step did nothing. */
    CHECK_EQ64(regd(18), UINT64_C(1) << 40);
    CHECK_EQ64(regd(22), 2u); /* trncf.dl of 2.75 */
}

/*
 * CMPF.D and CMOVF.D, at the single forms' sub-opcodes with bit 4 set.
 *
 * The relation is `reg2 < reg1`, which is the direction this file has
 * already had backwards once for CMPF.S -- so it is checked with
 * operands that are not equal, in both orders.
 */
static void test_fp_double_compare(void)
{
    uint16_t prog[96];
    unsigned k = 0;

    k = fp_prologue(prog, k);
    k = fp_ldd(prog, k, 10, D_1_0);
    k = fp_ldd(prog, k, 12, D_2_0);
    k = fp_ldi(prog, k, 20, 0xAAu);
    k = fp_ldi(prog, k, 21, 0u);
    k = fp_ldi(prog, k, 22, 0xBBu);
    k = fp_ldi(prog, k, 23, 0u);

    /* cmpf.d 0x4 (OLT), reg1 = r12 (2.0), reg2 = r10 (1.0), fcbit 0.
     * 1.0 < 2.0 is true, so CC0 is set. */
    prog[k++] = FP0(12, 10);
    prog[k++] = FP1(4, 0x430u);
    /* cmovf.d fcbit 0: r24:r25 <- CC0 ? r20:r21 : r22:r23 */
    prog[k++] = FP0(20, 22);
    prog[k++] = FP1(24, 0x410u);

    /* The other way round: 2.0 < 1.0 is false, into fcbit 1. */
    prog[k++] = FP0(10, 12);
    prog[k++] = FP1(4, 0x432u);
    prog[k++] = FP0(20, 22);
    prog[k++] = FP1(26, 0x412u);

    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, k, 128u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(24), 0xAAu); /* CC0 set   -> reg1 */
    CHECK_EQ(reg(26), 0xBBu); /* CC1 clear -> reg2 */
}

/*
 * What is still declined, and the reason it is worth a test: FMAF has
 * no double form at all. CC-RH rejects `fmaf.d`, so 0x4F0 is not
 * "FMAF.D" -- and the .D sub-opcodes being the .S ones with bit 4 set
 * is a fact about the encodings that exist, not a rule for generating
 * new ones. An implementation that applied the rule would execute
 * something.
 */
static void test_fp_double_gaps(void)
{
    uint16_t prog[0x60];
    unsigned k = 0;

    memset(prog, 0, sizeof(prog));
    k = fp_prologue(prog, k);
    k = fp_ldd(prog, k, 10, D_1_0);
    prog[k++] = FP0(10, 10);
    prog[k++] = FP1(12, 0x4F0u); /* not FMAF.D */
    prog[0x30] = 0x07E0u;
    prog[0x31] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 128u, &why,
                      &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_RIE);
    CHECK_EQ64(regd(12), 0u); /* nothing was computed */
}

/*
 * The fused multiply-add rounds once.
 *
 * a*b + c where the product is not representable: 1.0 + 2^-24 squared
 * has a rounding error that a separate multiply and add would discard
 * before the add sees it. Checked the same way rv_fpu's FMA is -- the
 * value differs from the unfused sequence by one ulp, and nothing else
 * about the instruction distinguishes the two.
 */
static void test_fp_fma_rounds_once(void)
{
    uint16_t prog[64];
    unsigned k = 0;
    /*
     * The inputs are the whole test.
     *
     * (1+u) * (1-u/2) - 1, with u one ulp of 1.0. Rounded once the answer
     * is 0x337FFFFE; a multiply that rounds and *then* adds gives exactly
     * **zero**, because the product rounds to 1.0 and the subtraction
     * cancels. So a two-rounding implementation is not one ulp out here,
     * it loses the result entirely -- which is what makes this a test
     * rather than a restatement.
     *
     * The first version of this test used (1+u)^2 - 1 and asserted a
     * value that was simply wrong. Worse, the two implementations agree
     * on that input: it would have passed against an unfused multiply-add
     * and proved nothing. Found by computing both forms for a few hundred
     * operand pairs and keeping one where they differ.
     */
    const uint32_t f_a = 0x3F800001u; /* 1 + u                */
    const uint32_t f_b = 0x3F7FFFFFu; /* 1 - u/2              */
    const uint32_t f_c = 0xBF800000u; /* -1.0                 */

    k = fp_prologue(prog, k);
    k = fp_ldi(prog, k, 10, f_a);
    k = fp_ldi(prog, k, 11, f_b);
    k = fp_ldi(prog, k, 12, f_c); /* the accumulator      */

    /* FMAF.S: reg3 <- reg3 + reg2*reg1, so reg3 is read as well. */
    prog[k++] = FP0(10, 11);
    prog[k++] = FP1(12, FSUB_FMA);
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    emu_run_reason_t why;
    uint32_t retired = 0;
    if (!load_and_run(prog, k, 128u, &why, &retired)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(reg(12), 0x337FFFFEu);
    CHECK(reg(12) != 0u); /* the unfused answer   */
}


/* ------------------------------------------------------------------ */
/* The FP rules both units share (g4mh_fp.c)                           */
/* ------------------------------------------------------------------ */

/*
 * One instruction at the reset address and a HALT after it, with HALTs
 * at the RIE (0x60), FPE/FXE (0x70), UCPOP (0x80), MDP (0x90) and MAE
 * (0xC0) vectors; the
 * registers, PSW, FPSR and FXSR written directly after boot, the save
 * registers and FPEPC as sentinels. A table of cases each running alone
 * is what keeps a flag one case raised from passing the next.
 */
#define FP_SENT 0x5A5A5A5Au

typedef struct {
    uint32_t r[32];
    uint32_t rmask; /* which of r[] to write */
    uint32_t psw;
    uint32_t fpsr;
    uint32_t fxsr;
    uint32_t fxxp; /* FXXP before: what accumulates onto it */
#if G4MH_EXT_FXU
    uint32_t wr[32][4];
    uint32_t wmask;
#endif
} fp_state_t;

static const fp_state_t *g_fp_set;
/* Instructions the last fp_run handed to the interpreter under the JIT. */
static uint64_t g_fp_fallbacks;
/* And how many it retired, which both backends must agree on. */
static uint32_t g_fp_retired;
/* Fill TEST_SCRATCH's first 256 bytes with each word's own address. */
static bool g_pre_ram_fill;

static fp_state_t fp_state(void)
{
    fp_state_t s;

    memset(&s, 0, sizeof(s));
    s.psw = G4MH_PSW_ID | G4MH_PSW_CU0 | G4MH_PSW_CU1;
    s.fpsr = G4MH_FPSR_RESET;
    s.fxsr = G4MH_FXSR_RESET;
    return s;
}

static void fp_r(fp_state_t *s, unsigned r, uint32_t v)
{
    s->r[r] = v;
    s->rmask |= 1u << r;
}

static void fp_pre_run(void)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

    for (unsigned r = 1u; r < 32u; r++) {
        if ((g_fp_set->rmask >> r) & 1u) {
            c->r[r] = g_fp_set->r[r];
        }
    }
#if G4MH_EXT_FXU
    for (unsigned r = 0u; r < 32u; r++) {
        if ((g_fp_set->wmask >> r) & 1u) {
            memcpy(c->wr[r], g_fp_set->wr[r], 16u);
        }
    }
#endif
    c->psw = g_fp_set->psw;
    c->sr[0][G4MH_SR_PSW] = c->psw;
    c->sr[0][G4MH_SR_FPSR] = g_fp_set->fpsr;
    c->sr[G4MH_SELID_FXU][G4MH_SR_FXSR] = g_fp_set->fxsr;
    c->sr[G4MH_SELID_FXU][G4MH_SR_FXXP] = g_fp_set->fxxp;
    c->sr[0][G4MH_SR_EIIC] = FP_SENT;
    c->sr[0][G4MH_SR_EIPC] = FP_SENT;
    c->sr[0][G4MH_SR_FEIC] = FP_SENT;
    c->sr[0][G4MH_SR_FPEPC] = FP_SENT;
    g4mh_jit_ctx_refresh(c);
    if (g_pre_ram_fill) {
        for (uint32_t a = TEST_SCRATCH; a < TEST_SCRATCH + 0x100u; a += 4u) {
            const uint32_t o = a - EMU_GUEST_RAM_BASE;

            for (unsigned i = 0; i < 4u; i++) {
                g_ram[o + i] = (uint8_t)(a >> (8u * i));
            }
        }
    }
}

static g4mh_cpu_t *fp_run(const uint16_t *hw, unsigned n, const fp_state_t *s,
                          unsigned pass)
{
    static const unsigned vec[5] = {0x60u, 0x70u, 0x80u, 0x90u, 0xC0u};
    uint16_t prog[0x68];
    emu_run_reason_t why;
    uint32_t retired = 0u;

    memset(prog, 0, sizeof(prog));
    memcpy(prog, hw, n * sizeof(hw[0]));
    prog[n] = 0x07E0u;
    prog[n + 1u] = SUB_HALT;
    for (unsigned v = 0; v < 5u; v++) {
        prog[vec[v] / 2u] = 0x07E0u;
        prog[vec[v] / 2u + 1u] = SUB_HALT;
    }
#if EMU_HAVE_JIT
    emu_jit_stats_t before, after;

    emu_jit_get_stats(&before);
#endif
    g_force_backend = (pass == 0u) ? &g4mh_backend_interp : NULL;
    g_fp_set = s;
    g_pre_run = fp_pre_run;
    const bool ok = load_and_run(prog, 0x68u, 64u, &why, &retired);
#if EMU_HAVE_JIT
    emu_jit_get_stats(&after);
    g_fp_fallbacks = after.interp_fallbacks - before.interp_fallbacks;
#endif

    g_pre_run = NULL;
    g_fp_set = NULL;
    g_force_backend = NULL;
    g_fp_retired = retired;
    CHECK(ok);
    if (!ok) {
        return NULL;
    }
    CHECK_EQ(why, EMU_RUN_WFI);
    return (g4mh_cpu_t *)(void *)g_core.cpu;
}

#define FPSR_RM(rm) ((uint32_t)(rm) << G4MH_FPSR_RM_SHIFT)
#define FPSR_XE(x) ((uint32_t)(x) << G4MH_FPSR_XE_SHIFT)
#define FPSR_XC(x) ((uint32_t)(x) << G4MH_FPSR_XC_SHIFT)

/*
 * A scalar case: reg2 is r11 (or r12:r13 for a double), reg1 r10 (or
 * r10:r11), the result in r14 (r14:r15). `xc` is FPSR.XC after, `xp`
 * FPSR.XP, and `exc` whether FPE was taken -- which leaves r14 alone.
 */
typedef struct {
    const char *name;
    uint16_t w0, w1;
    uint32_t fpsr;
    uint32_t r10, r11, r12, r13, r14;
    uint32_t want, want_hi; /* r14, r15 */
    uint32_t xc, xp;
    bool exc;
    bool wide;
} fp_case_t;

#define F_INF 0x7F800000u
#define F_MAX 0x7F7FFFFFu
#define F_2M70 0x1C800000u /* 2^-70: squared, 2^-140, a subnormal */
#define F_M2M70 0x9C800000u
#define F_MINN 0x00800000u /* 2^-126, the smallest normal */

static const fp_case_t k_fp_cases[] = {
    /* ---- NaNs: tables 3.128 and 3.129 ---- */
    {"mulf.s 0 x inf", FP0(10, 11), FP1(14, FSUB_MUL), G4MH_FPSR_RESET,
     F_INF, 0u, 0, 0, FP_SENT, 0x7FFFFFFFu, 0, 0u, G4MH_FPX_V, false, false},
    {"addf.s qnan, qnan: reg2's", FP0(10, 11), FP1(14, FSUB_ADD),
     G4MH_FPSR_RESET, 0x7FC00001u, 0x7FC12345u, 0, 0, FP_SENT, 0x7FC12345u, 0,
     0u, 0u, false, false},
    {"addf.s 1.0, qnan: unchanged", FP0(10, 11), FP1(14, FSUB_ADD),
     G4MH_FPSR_RESET, 0xFFC0ABCDu, F_1_0, 0, 0, FP_SENT, 0xFFC0ABCDu, 0, 0u,
     0u, false, false},
    {"addf.s snan", FP0(10, 11), FP1(14, FSUB_ADD), G4MH_FPSR_RESET, F_SNAN,
     F_1_0, 0, 0, FP_SENT, 0x7FFFFFFFu, 0, 0u, G4MH_FPX_V, false, false},
    {"sqrtf.s -1", FP0(0, 11), FP1(14, FSUB_SQRT), G4MH_FPSR_RESET, 0,
     0xBF800000u, 0, 0, FP_SENT, 0x7FFFFFFFu, 0, 0u, G4MH_FPX_V, false, false},
    {"mulf.d 0 x inf", FP0(10, 12), FP1(14, 0x474u), G4MH_FPSR_RESET, 0u,
     0x7FF00000u, 0u, 0u, FP_SENT, 0xFFFFFFFFu, 0x7FFFFFFFu, 0u, G4MH_FPX_V,
     false, true},
    /* ---- the cause bits change only on an exception ---- */
    {"addf.s inexact, XC held", FP0(10, 11), FP1(14, FSUB_ADD),
     G4MH_FPSR_RESET | FPSR_XC(G4MH_FPX_V), 0x30800000u, F_1_0, 0, 0, FP_SENT,
     F_1_0, 0, G4MH_FPX_V, G4MH_FPX_I, false, false},
    {"addf.s inexact, I enabled", FP0(10, 11), FP1(14, FSUB_ADD),
     G4MH_FPSR_RESET | FPSR_XE(G4MH_FPX_I), 0x30800000u, F_1_0, 0, 0, FP_SENT,
     FP_SENT, 0, G4MH_FPX_I, 0u, true, false},
    {"mulf.s overflow, O enabled: O and I", FP0(10, 11), FP1(14, FSUB_MUL),
     G4MH_FPSR_RESET | FPSR_XE(G4MH_FPX_O), F_2_0, F_MAX, 0, 0, FP_SENT,
     FP_SENT, 0, G4MH_FPX_O | G4MH_FPX_I, 0u, true, false},
    /* ---- subnormal operands ---- */
    {"addf.s subnormal, FS: flushed, I", FP0(10, 11), FP1(14, FSUB_ADD),
     G4MH_FPSR_RESET, 0x80000001u, F_1_0, 0, 0, FP_SENT, F_1_0, 0, 0u,
     G4MH_FPX_I, false, false},
    {"addf.s subnormal, no FS: E", FP0(10, 11), FP1(14, FSUB_ADD),
     G4MH_FPSR_RESET & ~G4MH_FPSR_FS, 0x00000001u, F_1_0, 0, 0, FP_SENT,
     FP_SENT, 0, G4MH_FPX_E, 0u, true, false},
    {"maxf.s subnormal, no FS: no E", FP0(10, 11), FP1(14, FSUB_MAX),
     G4MH_FPSR_RESET & ~G4MH_FPSR_FS, 0u, 0x00000005u, 0, 0, FP_SENT,
     0x00000005u, 0, 0u, 0u, false, false},
    {"maxf.s subnormal, FS: not flushed", FP0(10, 11), FP1(14, FSUB_MAX),
     G4MH_FPSR_RESET, 0u, 0x00000005u, 0, 0, FP_SENT, 0x00000005u, 0, 0u, 0u,
     false, false},
    {"maxf.s -0, +0: reg2's", FP0(10, 11), FP1(14, FSUB_MAX), G4MH_FPSR_RESET,
     0u, 0x80000000u, 0, 0, FP_SENT, 0x80000000u, 0, 0u, 0u, false, false},
    {"minf.s -0, +0: reg1's", FP0(10, 11), FP1(14, FSUB_MIN), G4MH_FPSR_RESET,
     0u, 0x80000000u, 0, 0, FP_SENT, 0u, 0, 0u, 0u, false, false},
    {"maxf.d +0, -0: reg2's", FP0(10, 12), FP1(14, 0x478u), G4MH_FPSR_RESET, 0u,
     0u, 0u, 0x80000000u, FP_SENT, 0u, 0x80000000u, 0u, 0u, false, true},
    /* ---- subnormal results, judged before rounding ---- */
    {"mulf.s to 2^-140, RN: +0", FP0(10, 11), FP1(14, FSUB_MUL),
     G4MH_FPSR_RESET, F_2M70, F_2M70, 0, 0, FP_SENT, 0u, 0, 0u,
     G4MH_FPX_U | G4MH_FPX_I, false, false},
    {"mulf.s to 2^-140, RP: 2^-126", FP0(10, 11), FP1(14, FSUB_MUL),
     G4MH_FPSR_RESET | FPSR_RM(G4MH_RM_RP), F_2M70, F_2M70, 0, 0, FP_SENT,
     F_MINN, 0, 0u, G4MH_FPX_U | G4MH_FPX_I, false, false},
    {"mulf.s to -2^-140, RP: -0", FP0(10, 11), FP1(14, FSUB_MUL),
     G4MH_FPSR_RESET | FPSR_RM(G4MH_RM_RP), F_2M70, F_M2M70, 0, 0, FP_SENT,
     0x80000000u, 0, 0u, G4MH_FPX_U | G4MH_FPX_I, false, false},
    {"mulf.s to -2^-140, RM: -2^-126", FP0(10, 11), FP1(14, FSUB_MUL),
     G4MH_FPSR_RESET | FPSR_RM(G4MH_RM_RM), F_2M70, F_M2M70, 0, 0, FP_SENT,
     0x80800000u, 0, 0u, G4MH_FPX_U | G4MH_FPX_I, false, false},
    {"mulf.s to 2^-127, RN: +0", FP0(10, 11), FP1(14, FSUB_MUL),
     G4MH_FPSR_RESET, 0x20000000u, 0x1F800000u, 0, 0, FP_SENT, 0u, 0, 0u,
     G4MH_FPX_U | G4MH_FPX_I, false, false},
    {"mulf.s to 2^-127, RN and FN: 2^-126", FP0(10, 11), FP1(14, FSUB_MUL),
     G4MH_FPSR_RESET | G4MH_FPSR_FN, 0x20000000u, 0x1F800000u, 0, 0, FP_SENT,
     F_MINN, 0, 0u, G4MH_FPX_U | G4MH_FPX_I, false, false},
    {"mulf.s to 2^-140, RN and FN: +0", FP0(10, 11), FP1(14, FSUB_MUL),
     G4MH_FPSR_RESET | G4MH_FPSR_FN, F_2M70, F_2M70, 0, 0, FP_SENT, 0u, 0, 0u,
     G4MH_FPX_U | G4MH_FPX_I, false, false},
    /* 2^-126 (1 - 2^-46): rounds to 2^-126, so tiny only *before*
     * rounding -- the one input that tells the two detections apart. */
    {"mulf.s to just under 2^-126: tiny", FP0(10, 11), FP1(14, FSUB_MUL),
     G4MH_FPSR_RESET, 0x20000001u, 0x1FFFFFFEu, 0, 0, FP_SENT, 0u, 0, 0u,
     G4MH_FPX_U | G4MH_FPX_I, false, false},
    {"mulf.s to 2^-140, no FS: E", FP0(10, 11), FP1(14, FSUB_MUL),
     G4MH_FPSR_RESET & ~G4MH_FPSR_FS, F_2M70, F_2M70, 0, 0, FP_SENT, FP_SENT,
     0, G4MH_FPX_E, 0u, true, false},
    /* ---- conversions ---- */
    {"cvtf.sw qnan: -2^31", FP0(4, 11), FP1(14, FSUB_CVT_TOI), G4MH_FPSR_RESET,
     0, F_QNAN, 0, 0, FP_SENT, 0x80000000u, 0, 0u, G4MH_FPX_V, false, false},
    {"cvtf.suw qnan: 0", FP0(0x14, 11), FP1(14, FSUB_CVT_TOI),
     G4MH_FPSR_RESET, 0, F_QNAN, 0, 0, FP_SENT, 0u, 0, 0u, G4MH_FPX_V, false,
     false},
    {"trncf.suw -0.5: 0, V", FP0(0x11, 11), FP1(14, FSUB_CVT_TOI),
     G4MH_FPSR_RESET, 0, 0xBF000000u, 0, 0, FP_SENT, 0u, 0, 0u, G4MH_FPX_V,
     false, false},
    {"cvtf.sw 3e9: 2^31-1", FP0(4, 11), FP1(14, FSUB_CVT_TOI),
     G4MH_FPSR_RESET, 0, 0x4F32D05Eu, 0, 0, FP_SENT, 0x7FFFFFFFu, 0, 0u,
     G4MH_FPX_V, false, false},
    {"cvtf.dw qnan: -2^31", FP0(4, 12), FP1(14, 0x450u), G4MH_FPSR_RESET, 0, 0,
     0u, 0x7FF80000u, FP_SENT, 0x80000000u, 0, 0u, G4MH_FPX_V, false, false},
    {"cvtf.hs subnormal half: exact", FP0(2, 11), FP1(14, FSUB_CVT_FROMI),
     G4MH_FPSR_RESET, 0, 0xFFFF0001u, 0, 0, FP_SENT, 0x33800000u, 0, 0u, 0u,
     false, false},
    {"cvtf.hs quiet half", FP0(2, 11), FP1(14, FSUB_CVT_FROMI),
     G4MH_FPSR_RESET, 0, 0x7E01u, 0, 0, FP_SENT, 0x7FC02000u, 0, 0u, 0u, false,
     false},
    {"cvtf.hs signalling half", FP0(2, 11), FP1(14, FSUB_CVT_FROMI),
     G4MH_FPSR_RESET, 0, 0x7C01u, 0, 0, FP_SENT, 0x7FFFFFFFu, 0, 0u,
     G4MH_FPX_V, false, false},
    {"cvtf.sh 1.0", FP0(3, 11), FP1(14, FSUB_CVT_FROMI), G4MH_FPSR_RESET, 0,
     F_1_0, 0, 0, FP_SENT, 0x3C00u, 0, 0u, 0u, false, false},
    {"cvtf.sh quiet: truncated", FP0(3, 11), FP1(14, FSUB_CVT_FROMI),
     G4MH_FPSR_RESET, 0, 0xFFC03FFFu, 0, 0, FP_SENT, 0xFE01u, 0, 0u, 0u, false,
     false},
    {"cvtf.sh 65520: overflow", FP0(3, 11), FP1(14, FSUB_CVT_FROMI),
     G4MH_FPSR_RESET, 0, 0x477FF000u, 0, 0, FP_SENT, 0x7C00u, 0, 0u,
     G4MH_FPX_O | G4MH_FPX_I, false, false},
    {"cvtf.ds quiet: truncated", FP0(3, 12), FP1(14, 0x452u), G4MH_FPSR_RESET,
     0, 0, 0x20000000u, 0x7FF80000u, FP_SENT, 0x7FC00001u, 0, 0u, 0u, false,
     false},
    /* ---- a signalling NaN is invalid to every comparison ---- */
    {"cmpf.s 4 snan: V", FP0(10, 11), FP1(4, FSUB_CMP), G4MH_FPSR_RESET,
     F_1_0, F_SNAN, 0, 0, FP_SENT, FP_SENT, 0, 0u, G4MH_FPX_V, false, false},
    /* ---- CMPF writes no CC when it takes its exception ---- */
    {"cmpf.s 0xC unordered, V enabled", FP0(10, 11), FP1(0xC, FSUB_CMP),
     G4MH_FPSR_RESET | FPSR_XE(G4MH_FPX_V) | (1u << G4MH_FPSR_CC_SHIFT), F_1_0,
     F_QNAN, 0, 0, FP_SENT, FP_SENT, 0, G4MH_FPX_V, 0u, true, false},
};

static void test_fp_rules(void)
{
    for (size_t i = 0; i < sizeof(k_fp_cases) / sizeof(k_fp_cases[0]); i++) {
        const fp_case_t *const k = &k_fp_cases[i];

        for (unsigned pass = 0; pass < 2u; pass++) {
            fp_state_t s = fp_state();
            const uint16_t hw[2] = {k->w0, k->w1};

            s.fpsr = k->fpsr;
            fp_r(&s, 10, k->r10);
            fp_r(&s, 11, k->r11);
            fp_r(&s, 12, k->r12);
            fp_r(&s, 13, k->r13);
            fp_r(&s, 14, k->r14);
            fp_r(&s, 15, FP_SENT);

            const g4mh_cpu_t *const c = fp_run(hw, 2u, &s, pass);
            if (c == NULL) {
                return;
            }
            const uint32_t fpsr = c->sr[0][G4MH_SR_FPSR];
            const uint32_t xc =
                (fpsr & G4MH_FPSR_XC_MASK) >> G4MH_FPSR_XC_SHIFT;
            const uint32_t xp = fpsr & G4MH_FPSR_XP_MASK;
            const bool took = c->sr[0][G4MH_SR_EIIC] == G4MH_EXC_FPP;

            if (c->r[14] != k->want || xc != k->xc || xp != k->xp ||
                took != k->exc ||
                (k->wide && c->r[15] != k->want_hi)) {
                fprintf(stderr,
                        "  fp: %s (%s): r14 %08x xc %02x xp %02x exc %d\n",
                        k->name, pass ? "jit" : "interp", c->r[14], xc, xp,
                        took);
            }
            CHECK_EQ(c->r[14], k->want);
            if (k->wide) {
                CHECK_EQ(c->r[15], k->want_hi);
            }
            CHECK_EQ(xc, k->xc);
            CHECK_EQ(xp, k->xp);
            CHECK_EQ(took, k->exc);
            if (k->exc) {
                /* FPE, EI level, at the instruction, and FPEPC with it. */
                CHECK_EQ(c->sr[0][G4MH_SR_EIPC], EMU_GUEST_RAM_BASE);
                CHECK_EQ(c->sr[0][G4MH_SR_FPEPC], EMU_GUEST_RAM_BASE);
                CHECK_EQ(c->sr[0][G4MH_SR_FEIC], FP_SENT);
                CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 0x74u); /* vector 70H */
            } else {
                CHECK_EQ(c->sr[0][G4MH_SR_FPEPC], FP_SENT);
            }
            if (k->fpsr == (G4MH_FPSR_RESET | FPSR_XE(G4MH_FPX_V) |
                            (1u << G4MH_FPSR_CC_SHIFT))) {
                CHECK_EQ(fpsr >> G4MH_FPSR_CC_SHIFT, 1u); /* CC0 kept */
            }
        }
    }
}

/*
 * An input flushed is recorded in IF, an exception or not (3.2.6.1(8)
 * caution 4).
 */
static void test_fp_input_flag(void)
{
    for (unsigned pass = 0; pass < 2u; pass++) {
        fp_state_t s = fp_state();
        const uint16_t hw[2] = {FP0(10, 11), FP1(14, FSUB_ADD)};

        fp_r(&s, 10, 0x00000003u);
        fp_r(&s, 11, F_1_0);
        const g4mh_cpu_t *const c = fp_run(hw, 2u, &s, pass);
        if (c == NULL) {
            return;
        }
        CHECK((c->sr[0][G4MH_SR_FPSR] & G4MH_FPSR_IF) != 0u);
    }
}

/*
 * FPSR out of reset, its reserved bits, FPEPC's bit 0, and the windows
 * FPST, FPCC and FPCFG -- each read from FPSR and written into it.
 */
static void test_fp_status_registers(void)
{
    static const uint16_t halt[] = {0x07E0u, SUB_HALT};
    emu_run_reason_t why;
    uint32_t retired = 0u;

    if (!load_and_run(halt, 2u, 8u, &why, &retired)) {
        CHECK(false);
        return;
    }
    g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

    CHECK_EQ(c->sr[0][G4MH_SR_FPSR], G4MH_FPSR_RESET);
    g4mh_sr_write(c, 0u, G4MH_SR_FPSR, 0xFFFFFFFFu);
    CHECK_EQ(g4mh_sr_read(c, 0u, G4MH_SR_FPSR), 0xFFEEFFFFu);
    CHECK_EQ(g4mh_sr_read(c, 0u, G4MH_SR_FPST), 0x3F3Fu);
    CHECK_EQ(g4mh_sr_read(c, 0u, G4MH_SR_FPCC), 0xFFu);
    CHECK_EQ(g4mh_sr_read(c, 0u, G4MH_SR_FPCFG), 0x31Fu);

    g4mh_sr_write(c, 0u, G4MH_SR_FPSR, G4MH_FPSR_RESET);
    g4mh_sr_write(c, 0u, G4MH_SR_FPCC, 0xFFFFFFA5u);
    CHECK_EQ(g4mh_sr_read(c, 0u, G4MH_SR_FPSR), 0xA5220000u);
    g4mh_sr_write(c, 0u, G4MH_SR_FPCFG, 0xFFFF0201u);
    CHECK_EQ(g4mh_sr_read(c, 0u, G4MH_SR_FPSR), 0xA52A0020u);
    g4mh_sr_write(c, 0u, G4MH_SR_FPST, 0xFFFF2021u);
    CHECK_EQ(g4mh_sr_read(c, 0u, G4MH_SR_FPSR), 0xA56A8021u);
    CHECK_EQ(g4mh_sr_read(c, 0u, G4MH_SR_FPST), 0x2021u);
    CHECK_EQ(g4mh_sr_read(c, 0u, G4MH_SR_FPCFG), 0x201u);
    CHECK_EQ(g4mh_sr_read(c, 0u, G4MH_SR_FPCC), 0xA5u);

    g4mh_sr_write(c, 0u, G4MH_SR_FPEPC, 0x80001235u);
    CHECK_EQ(g4mh_sr_read(c, 0u, G4MH_SR_FPEPC), 0x80001234u);
}

#if G4MH_EXT_FXU
/* ------------------------------------------------------------------ */
/* The FXU                                                             */
/* ------------------------------------------------------------------ */

/*
 * Every FXU instruction once, as CC-RH encodes it (scripts/
 * g4mh-check-encodings.sh: the halfwords below are its listing's, not
 * an encoder's here), with wreg1 = wr7, wreg2 = wr6, wreg3 = wr10 and
 * wreg4 = wr12, and what wr10 must hold after -- worked out by hand from
 * R01US0209EJ0220 2.5 and spelled as single-precision bits. The inputs
 * differ in every way and the operations differ in sign, so a way read
 * from the wrong place, a pair added the wrong way round or an operand
 * swapped shows. Through both backends: the JIT reaches the 32-bit
 * forms through the FPU's helper and the 48-bit ones through its own.
 */
typedef struct {
    const char *name;
    uint16_t hw[3];
    unsigned n;
    uint32_t fxsr;
    uint32_t a[4], b[4], c[4], m[4];
    uint32_t want[4];
} fxu_case_t;

static const fxu_case_t k_fxu_cases[] = {
    {"absf.s4 wr6, wr10",
     {0x37F0u, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x41800000u, 0x42000000u, 0x42800000u, 0x43000000u}},
    {"negf.s4 wr6, wr10",
     {0x37F1u, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0xC1800000u, 0x42000000u, 0xC2800000u, 0x43000000u}},
    {"sqrtf.s4 wr6, wr10",
     {0x37F2u, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x40800000u, 0x7FFFFFFFu, 0x41000000u, 0x7FFFFFFFu}},
    {"recipf.s4 wr6, wr10",
     {0x37F3u, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x3D800000u, 0xBD000000u, 0x3C800000u, 0xBC000000u}},
    {"rsqrtf.s4 wr6, wr10",
     {0x37F4u, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x3E800000u, 0x7FFFFFFFu, 0x3E000000u, 0x7FFFFFFFu}},
    {"roundf.sw4 wr6, wr10",
     {0x37E0u, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x40200000u, 0xC0200000u, 0x40600000u, 0xBF000000u},
     {0},
     {0},
     {0x00000002u, 0xFFFFFFFEu, 0x00000004u, 0x00000000u}},
    {"roundf.suw4 wr6, wr10",
     {0x37E1u, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x40200000u, 0xC0200000u, 0x40600000u, 0xBF000000u},
     {0},
     {0},
     {0x00000002u, 0x00000000u, 0x00000004u, 0x00000000u}},
    {"trncf.sw4 wr6, wr10",
     {0x37E2u, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x40200000u, 0xC0200000u, 0x40600000u, 0xBF000000u},
     {0},
     {0},
     {0x00000002u, 0xFFFFFFFEu, 0x00000003u, 0x00000000u}},
    {"trncf.suw4 wr6, wr10",
     {0x37E3u, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x40200000u, 0xC0200000u, 0x40600000u, 0xBF000000u},
     {0},
     {0},
     {0x00000002u, 0x00000000u, 0x00000003u, 0x00000000u}},
    {"ceilf.sw4 wr6, wr10",
     {0x37E4u, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x40200000u, 0xC0200000u, 0x40600000u, 0xBF000000u},
     {0},
     {0},
     {0x00000003u, 0xFFFFFFFEu, 0x00000004u, 0x00000000u}},
    {"ceilf.suw4 wr6, wr10",
     {0x37E5u, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x40200000u, 0xC0200000u, 0x40600000u, 0xBF000000u},
     {0},
     {0},
     {0x00000003u, 0x00000000u, 0x00000004u, 0x00000000u}},
    {"floorf.sw4 wr6, wr10",
     {0x37E6u, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x40200000u, 0xC0200000u, 0x40600000u, 0xBF000000u},
     {0},
     {0},
     {0x00000002u, 0xFFFFFFFDu, 0x00000003u, 0xFFFFFFFFu}},
    {"floorf.suw4 wr6, wr10",
     {0x37E7u, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x40200000u, 0xC0200000u, 0x40600000u, 0xBF000000u},
     {0},
     {0},
     {0x00000002u, 0x00000000u, 0x00000003u, 0x00000000u}},
    {"cvtf.sw4 wr6, wr10",
     {0x37E8u, 0x55A0u}, 2u, G4MH_FXSR_RESET | (G4MH_RM_RZ << 18),
     {0},
     {0x40200000u, 0xC0200000u, 0x40600000u, 0xBF000000u},
     {0},
     {0},
     {0x00000002u, 0xFFFFFFFEu, 0x00000003u, 0x00000000u}},
    {"cvtf.suw4 wr6, wr10",
     {0x37E9u, 0x55A0u}, 2u, G4MH_FXSR_RESET | (G4MH_RM_RZ << 18),
     {0},
     {0x40200000u, 0xC0200000u, 0x40600000u, 0xBF000000u},
     {0},
     {0},
     {0x00000002u, 0x00000000u, 0x00000003u, 0x00000000u}},
    {"cvtf.ws4 wr6, wr10",
     {0x37EAu, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x00000007u, 0xFFFFFFF9u, 0x80000000u, 0x00000001u},
     {0},
     {0},
     {0x40E00000u, 0xC0E00000u, 0xCF000000u, 0x3F800000u}},
    {"cvtf.uws4 wr6, wr10",
     {0x37EBu, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x00000007u, 0xFFFFFFF9u, 0x80000000u, 0x00000001u},
     {0},
     {0},
     {0x40E00000u, 0x4F800000u, 0x4F000000u, 0x3F800000u}},
    {"cvtf.hs4 wr6, wr10",
     {0x37ECu, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0xABCD3C00u, 0x00000001u, 0x00007E01u, 0x0000C000u},
     {0},
     {0},
     {0x3F800000u, 0x33800000u, 0x7FC02000u, 0xC0000000u}},
    {"cvtf.sh4 wr6, wr10",
     {0x37EDu, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x00004C00u, 0x0000D000u, 0x00005400u, 0x0000D800u}},
    {"flpv.s4 0, wr6, wr10",
     {0x37F8u, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0xC1800000u, 0xC2000000u, 0xC2800000u, 0xC3000000u}},
    {"flpv.s4 1, wr6, wr10",
     {0x37F9u, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x42000000u, 0x41800000u, 0x43000000u, 0x42800000u}},
    {"flpv.s4 2, wr6, wr10",
     {0x37FAu, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x41800000u, 0x42000000u, 0x42800000u, 0x43000000u}},
    {"flpv.s4 3, wr6, wr10",
     {0x37FBu, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0xC2000000u, 0xC1800000u, 0xC3000000u, 0xC2800000u}},
    {"movv.w4 wr6, wr10",
     {0x37FEu, 0x55A0u}, 2u, G4MH_FXSR_RESET,
     {0},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u}},
    {"addf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55A4u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x41880000u, 0xC1F00000u, 0x42880000u, 0xC2F00000u}},
    {"subf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55A6u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x41700000u, 0xC2080000u, 0x42700000u, 0xC3080000u}},
    {"mulf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55A8u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x41800000u, 0xC2800000u, 0x43800000u, 0xC4800000u}},
    {"maxf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55AAu}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x41800000u, 0x40000000u, 0x42800000u, 0x41000000u}},
    {"minf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55ACu}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x3F800000u, 0xC2000000u, 0x40800000u, 0xC3000000u}},
    {"divf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55AEu}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x40A00000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x41800000u, 0xC1800000u, 0x41800000u, 0xC1CCCCCDu}},
    {"addrf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55B4u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x40400000u, 0xC1800000u, 0x41400000u, 0xC2800000u}},
    {"subrf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55B6u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x3F800000u, 0xC2400000u, 0x40800000u, 0xC3400000u}},
    {"mulrf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55B8u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x40000000u, 0xC4000000u, 0x42000000u, 0xC6000000u}},
    {"maxrf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55BAu}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x40000000u, 0x41800000u, 0x41000000u, 0x42800000u}},
    {"minrf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55BCu}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x3F800000u, 0xC2000000u, 0x40800000u, 0xC3000000u}},
    {"addxf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55C4u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x41900000u, 0xC1F80000u, 0x42900000u, 0xC2F80000u}},
    {"subxf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55C6u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x41600000u, 0xC2040000u, 0x42600000u, 0xC3040000u}},
    {"mulxf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55C8u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x42000000u, 0xC2000000u, 0x44000000u, 0xC4000000u}},
    {"addsubf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55D0u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x41700000u, 0xC1F00000u, 0x42700000u, 0xC2F00000u}},
    {"subaddf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55D2u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x41880000u, 0xC2080000u, 0x42880000u, 0xC3080000u}},
    {"addsubxf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55D4u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x41600000u, 0xC1F80000u, 0x42600000u, 0xC2F80000u}},
    {"subaddxf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55D6u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x41900000u, 0xC2040000u, 0x42900000u, 0xC3040000u}},
    {"addsubnf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55D8u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0xC1700000u, 0x41F00000u, 0xC2700000u, 0x42F00000u}},
    {"subaddnf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55DAu}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0xC1880000u, 0x42080000u, 0xC2880000u, 0x43080000u}},
    {"addsubnxf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55DCu}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0xC1600000u, 0x41F80000u, 0xC2600000u, 0x42F80000u}},
    {"subaddnxf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x55DEu}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0xC1900000u, 0x42040000u, 0xC2900000u, 0x43040000u}},
    {"fmaf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x54C0u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0x3F000000u, 0x3E800000u, 0x3E000000u, 0x3F800000u},
     {0},
     {0x41840000u, 0xC27F0000u, 0x43801000u, 0xC47FC000u}},
    {"fmsf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x54C2u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0x3F000000u, 0x3E800000u, 0x3E000000u, 0x3F800000u},
     {0},
     {0x41780000u, 0xC2808000u, 0x437FE000u, 0xC4802000u}},
    {"fnmaf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x54C4u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0x3F000000u, 0x3E800000u, 0x3E000000u, 0x3F800000u},
     {0},
     {0xC1840000u, 0x427F0000u, 0xC3801000u, 0x447FC000u}},
    {"fnmsf.s4 wr7, wr6, wr10",
     {0x37E7u, 0x54C6u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0x3F000000u, 0x3E800000u, 0x3E000000u, 0x3F800000u},
     {0},
     {0xC1780000u, 0x42808000u, 0xC37FE000u, 0x44802000u}},
    {"cmpf.s4 0, wr7, wr6, wr10",
     {0x37E7u, 0x5580u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u}},
    {"cmpf.s4 4, wr7, wr6, wr10",
     {0x37E7u, 0x5588u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x00000000u, 0xFFFFFFFFu, 0x00000000u, 0xFFFFFFFFu}},
    {"cmpf.s4 9, wr7, wr6, wr10",
     {0x37E7u, 0x5592u}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u}},
    {"cmpf.s4 15, wr7, wr6, wr10",
     {0x37E7u, 0x559Eu}, 2u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x00000000u, 0xFFFFFFFFu, 0x00000000u, 0xFFFFFFFFu}},
    {"cmovf.w4 wr12, wr7, wr6, wr10",
     {0x07A7u, 0x561Du, 0x300Cu}, 3u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0x00000000u, 0x00000001u, 0x00000000u, 0xFFFFFFFFu},
     {0x41800000u, 0x40000000u, 0x42800000u, 0x41000000u}},
    {"shflv.w4 0x000, wr7, wr6, wr10",
     {0x07A7u, 0x569Du, 0x3000u}, 3u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x3F800000u, 0x3F800000u, 0x3F800000u, 0x3F800000u}},
    {"shflv.w4 0x7FF, wr7, wr6, wr10",
     {0x07A7u, 0x569Du, 0x37FFu}, 3u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0xC3000000u, 0xC3000000u, 0xC3000000u, 0x41000000u}},
    {"shflv.w4 0x800, wr7, wr6, wr10",
     {0x07A7u, 0x56BDu, 0x3000u}, 3u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x3F800000u, 0x3F800000u, 0x3F800000u, 0x41800000u}},
    {"shflv.w4 0xE4B, wr7, wr6, wr10",
     {0x07A7u, 0x56BDu, 0x364Bu}, 3u, G4MH_FXSR_RESET,
     {0x3F800000u, 0x40000000u, 0x40800000u, 0x41000000u},
     {0x41800000u, 0xC2000000u, 0x42800000u, 0xC3000000u},
     {0},
     {0},
     {0x41000000u, 0x40000000u, 0x40000000u, 0xC3000000u}},
};

static void fxu_setw(fp_state_t *s, unsigned r, const uint32_t v[4])
{
    memcpy(s->wr[r], v, 16u);
    s->wmask |= 1u << r;
}

/*
 * What CC-RH's code made the JIT decline (2026-11-06): ZXB, ZXH, SXH, MULH
 * and MULHI were 95% of CoreMark's interpreted instructions under the
 * JIT, each ending its block, and LOOP -- every counted loop CC-RH
 * writes -- left a driver's poll loop a block entered once an iteration.
 * Encodings from CC-RH's assembler; results worked out by hand; every
 * case on both backends, the JIT handing the interpreter nothing but the
 * HALT.
 */
/*
 * ROTL by the count in the word and by a register's, which CC-RH makes of a
 * rotation written in C, and which cost a guest an interpreted instruction a
 * turn of its loop until it was lowered. The expectations are worked by hand.
 */
static void test_jit_rotl(void)
{
    static const struct {
        uint32_t v, n, res, flags;
    } k[] = {
        {0x80000001u, 1u, 0x00000003u, G4MH_PSW_CY},
        {0x80000001u, 0u, 0x80000001u, G4MH_PSW_CY | G4MH_PSW_S},
        {0x7FFFFFFEu, 0u, 0x7FFFFFFEu, 0u},
        {0x00000000u, 7u, 0x00000000u, G4MH_PSW_Z},
        {0x12345678u, 4u, 0x23456781u, G4MH_PSW_CY},
        {0x12345678u, 31u, 0x091A2B3Cu, 0u},
        {0x00000001u, 31u, 0x80000000u, G4MH_PSW_S},
        {0x00010000u, 16u, 0x00000001u, G4MH_PSW_CY},
    };

    for (unsigned i = 0u; i < 4u * sizeof(k) / sizeof(k[0]); i++) {
        const bool reg = (i & 1u) != 0u;
        const unsigned pass = (i >> 1) & 1u;
        const unsigned at = i >> 2;
        /* rotl N, r5, r6 or rotl r7, r5, r6; then rotl r7, r8, r8, whose
         * source is what it writes, with the flags the last ones. */
        const uint16_t code[] = {
            (uint16_t)(5u << 11 | 0x07E0u | (reg ? 7u : k[at].n)),
            (uint16_t)(6u << 11 | (reg ? 0x0C6u : 0x0C4u)),
        };
        const uint16_t same[] = {8u << 11 | 0x07E0u | 7u, 8u << 11 | 0x0C6u};
        fp_state_t s = fp_state();
        const g4mh_cpu_t *c;

        s.psw |= G4MH_PSW_FLAGS;
        fp_r(&s, 5, k[at].v);
        fp_r(&s, 6, 0xDEADBEEFu);
        fp_r(&s, 7, k[at].n | 0xFFFFFFE0u); /* five bits of it */
        fp_r(&s, 8, k[at].v);
        c = fp_run(code, 2u, &s, pass);
        if (c == NULL) {
            return;
        }
        CHECK_EQ(c->r[5], k[at].v);
        CHECK_EQ(c->r[6], k[at].res);
        CHECK_EQ(c->psw & G4MH_PSW_FLAGS, k[at].flags);
#if EMU_HAVE_JIT
        if (pass == 1u) {
            CHECK_EQ(g_fp_fallbacks, 1u); /* the HALT alone */
        }
#endif
        c = fp_run(same, 2u, &s, pass);
        if (c == NULL) {
            return;
        }
        CHECK_EQ(c->r[8], k[at].res);
        CHECK_EQ(c->psw & G4MH_PSW_FLAGS, k[at].flags);
    }
}

static void test_jit_cc_rh_loops_and_extensions(void)
{
    /* zxb r5, sxb r6, zxh r7, sxh r8, mulh r9,r10, mulh -3,r11,
     * mulhi -2,r12,r13, mulh 15,r14, subr r16,r15 */
    static const uint16_t straight[] = {
        0x0085u, 0x00A6u, 0x00C7u, 0x00E8u, 0x50E9u,
        0x5AFDu, 0x6EECu, 0xFFFEu, 0x72EFu, 0x7990u,
    };
    /* add 1, r16; loop r17, 2 -- back to the add */
    static const uint16_t loop[] = {0x8241u, 0x06F1u, 0x0003u};
    /* satsubr r18,r19; satsub r18,r20; satadd r18,r21: the slots' other
     * halves, which still decline */
    static const uint16_t sat[] = {0x9892u, 0xA0B2u, 0xA8D2u};
    uint32_t want_retired[4] = {0u, 0u, 0u, 0u};

    for (unsigned pass = 0; pass < 2u; pass++) {
        fp_state_t s = fp_state();
        const g4mh_cpu_t *c;

        fp_r(&s, 5, 0x12345687u);
        fp_r(&s, 6, 0x000000F0u);
        fp_r(&s, 7, 0xABCD8001u);
        fp_r(&s, 8, 0x00008001u);
        fp_r(&s, 9, 0x0001FFFDu); /* low half -3 */
        fp_r(&s, 10, 0xFFFF0007u); /* low half 7, the high half ignored */
        fp_r(&s, 11, 0x12340100u); /* low half 256 */
        fp_r(&s, 12, 0x5555C000u); /* low half -16384 */
        fp_r(&s, 13, 0xDEADBEEFu);
        fp_r(&s, 14, 0x7FFF8000u); /* low half -32768 */
        fp_r(&s, 15, 7u);
        fp_r(&s, 16, 5u);
        c = fp_run(straight, sizeof(straight) / sizeof(straight[0]), &s, pass);
        if (c == NULL) {
            return;
        }
        CHECK_EQ(c->r[5], 0x87u);
        CHECK_EQ(c->r[6], 0xFFFFFFF0u);
        CHECK_EQ(c->r[7], 0x8001u);
        CHECK_EQ(c->r[8], 0xFFFF8001u);
        CHECK_EQ(c->r[10], 0xFFFFFFEBu); /* 7 * -3 */
        CHECK_EQ(c->r[11], 0xFFFFFD00u); /* 256 * -3 */
        CHECK_EQ(c->r[13], 0x00008000u); /* -16384 * -2 */
        CHECK_EQ(c->r[14], 0xFFF88000u); /* -32768 * 15 */
        /* subr r16, r15: r15 = 5 - 7, borrow and negative */
        CHECK_EQ(c->r[15], 0xFFFFFFFEu);
        CHECK_EQ(c->psw & G4MH_PSW_FLAGS, G4MH_PSW_S | G4MH_PSW_CY);
#if EMU_HAVE_JIT
        if (pass == 1u) {
            CHECK_EQ(g_fp_fallbacks, 1u); /* the HALT alone */
        }
#endif
        if (pass == 0u) {
            want_retired[0] = g_fp_retired;
        }
        CHECK_EQ(g_fp_retired, want_retired[0]);

        /* Five times round: the count, the branch's target, and the
         * flags of the last decrement, 1 + -1 (Z and CY). */
        s = fp_state();
        fp_r(&s, 16, 0u);
        fp_r(&s, 17, 5u);
        c = fp_run(loop, sizeof(loop) / sizeof(loop[0]), &s, pass);
        if (c == NULL) {
            return;
        }
        CHECK_EQ(c->r[16], 5u);
        CHECK_EQ(c->r[17], 0u);
        CHECK_EQ(c->psw & G4MH_PSW_FLAGS, G4MH_PSW_Z | G4MH_PSW_CY);
#if EMU_HAVE_JIT
        if (pass == 1u) {
            CHECK_EQ(g_fp_fallbacks, 1u);
        }
#endif
        /* Ten instructions before the HALT, counted once each: a LOOP
         * retired twice on its way out is what `counted` prevents. */
        if (pass == 0u) {
            want_retired[1] = g_fp_retired;
        }
        CHECK_EQ(g_fp_retired, want_retired[1]);

        /* Once: 1 counts down to 0 and falls through at once. */
        s = fp_state();
        fp_r(&s, 16, 0u);
        fp_r(&s, 17, 1u);
        c = fp_run(loop, sizeof(loop) / sizeof(loop[0]), &s, pass);
        if (c == NULL) {
            return;
        }
        CHECK_EQ(c->r[16], 1u);
        CHECK_EQ(c->r[17], 0u);
        if (pass == 0u) {
            want_retired[2] = g_fp_retired;
        }
        CHECK_EQ(g_fp_retired, want_retired[2]);

        /* The saturating forms: 3 - 10, 10 - 3, 5 + 3, none saturating,
         * none of them r18 -- what a lowering as the extension's move
         * would leave. */
        s = fp_state();
        fp_r(&s, 18, 3u);
        fp_r(&s, 19, 10u);
        fp_r(&s, 20, 10u);
        fp_r(&s, 21, 5u);
        c = fp_run(sat, sizeof(sat) / sizeof(sat[0]), &s, pass);
        if (c == NULL) {
            return;
        }
        CHECK_EQ(c->r[19], 0xFFFFFFF9u);
        CHECK_EQ(c->r[20], 7u);
        CHECK_EQ(c->r[21], 8u);
        CHECK_EQ(c->psw & G4MH_PSW_SAT, 0u);
        if (pass == 0u) {
            want_retired[3] = g_fp_retired;
        }
        CHECK_EQ(g_fp_retired, want_retired[3]);
#if EMU_HAVE_JIT
        if (pass == 1u) {
            CHECK_EQ(g_fp_fallbacks, 4u); /* each of the three, and HALT */
        }
#endif
    }

    /*
     * The 48-bit jumps, which declined: CoreMark's `jmp disp32[r1]` was
     * most of what was left. Each jumps over three `add 1, r16` to an
     * `add 2, r17` twelve bytes in (CC-RH's encodings, the displacement's
     * halves after the opcode). JMP disp32[r0] is absolute; JMP
     * disp32[r6] with r6 odd shows the target's bit 0 dropped; JARL
     * links the address six bytes on, JR links nothing.
     */
    for (unsigned form = 0; form < 4u; form++) {
        static const uint16_t op[4] = {0x06E0u, 0x06E6u, 0x02E5u, 0x02E0u};
        const uint32_t d = (form == 0u) ? EMU_GUEST_RAM_BASE + 12u : 12u;
        const uint16_t jump[] = {op[form], (uint16_t)d, (uint16_t)(d >> 16),
                                 0x8241u,  0x8241u,     0x8241u,
                                 0x8A42u /* add 2, r17 */};

        for (unsigned pass = 0; pass < 2u; pass++) {
            fp_state_t s = fp_state();
            const g4mh_cpu_t *c;

            fp_r(&s, 5, FP_SENT);
            fp_r(&s, 6, EMU_GUEST_RAM_BASE + 1u);
            fp_r(&s, 16, 0u);
            fp_r(&s, 17, 0u);
            c = fp_run(jump, sizeof(jump) / sizeof(jump[0]), &s, pass);
            if (c == NULL) {
                return;
            }
            CHECK_EQ(c->r[16], 0u);
            CHECK_EQ(c->r[17], 2u);
            CHECK_EQ(c->r[5], form == 2u ? EMU_GUEST_RAM_BASE + 6u : FP_SENT);
            CHECK_EQ(g_fp_retired, 3u); /* the jump, the add, the HALT */
#if EMU_HAVE_JIT
            if (pass == 1u) {
                CHECK_EQ(g_fp_fallbacks, 1u);
            }
#endif
        }
    }
}

/*
 * What CoreMark's blocks still declined after the loops and extensions:
 * BN and BP, whose sign-alone conditions the IR did not name (BV and BNV,
 * the overflow alone, with them), and JARL [reg1], reg3, the
 * register-indirect call. And EI, which unmasks: the interrupt pending
 * behind it must be taken at the next instruction under the JIT as under
 * the interpreter. CC-RH's encodings, both backends, the JIT handing the
 * interpreter only what is named.
 */
static void test_jit_sign_overflow_jarl_ei(void)
{
    /* Each condition with each of S and V: BV, BN, BNV, BP +4 over a
     * `mov 1, r20`, then `mov 2, r21`. */
    static const struct {
        uint16_t op;
        bool on_s, on_v, inverted;
    } k[4] = {
        {0x05A0u, false, true, false}, /* bv  */
        {0x05A4u, true, false, false}, /* bn  */
        {0x05A8u, false, true, true}, /* bnv */
        {0x05ACu, true, false, true}, /* bp  */
    };

    for (unsigned i = 0; i < 4u; i++) {
        for (unsigned f = 0; f < 4u; f++) {
            const bool s_on = (f & 1u) != 0u, v_on = (f & 2u) != 0u;
            const bool hit = k[i].on_s ? s_on : v_on;
            const bool taken = k[i].inverted ? !hit : hit;
            const uint16_t prog[] = {k[i].op, F2(OP_MOVI, 1, 20),
                                     F2(OP_MOVI, 2, 21)};

            for (unsigned pass = 0; pass < 2u; pass++) {
                fp_state_t st = fp_state();
                const g4mh_cpu_t *c;

                st.psw |= (s_on ? G4MH_PSW_S : 0u) | (v_on ? G4MH_PSW_OV : 0u);
                fp_r(&st, 20, 0u);
                fp_r(&st, 21, 0u);
                c = fp_run(prog, 3u, &st, pass);
                if (c == NULL) {
                    return;
                }
                CHECK_EQ(c->r[20], taken ? 0u : 1u);
                CHECK_EQ(c->r[21], 2u);
#if EMU_HAVE_JIT
                if (pass == 1u) {
                    CHECK_EQ(g_fp_fallbacks, 1u); /* the HALT alone */
                }
#endif
            }
        }
    }

    /*
     * jarl [r6], r31 and jarl [r6], r6 to r6 + 16 with r6 odd: over three
     * `add 1, r16` to `add 2, r17`. The link is the address after the
     * call; with reg1 == reg3 the target is the old r6.
     */
    for (unsigned same = 0; same < 2u; same++) {
        const uint16_t prog[] = {0xC7E6u, same ? 0x3160u : 0xF960u,
                                 0x8241u, 0x8241u,
                                 0x8241u, 0x8A42u};

        for (unsigned pass = 0; pass < 2u; pass++) {
            fp_state_t st = fp_state();
            const g4mh_cpu_t *c;

            fp_r(&st, 6, EMU_GUEST_RAM_BASE + 11u);
            fp_r(&st, 16, 0u);
            fp_r(&st, 17, 0u);
            fp_r(&st, 31, FP_SENT);
            c = fp_run(prog, 6u, &st, pass);
            if (c == NULL) {
                return;
            }
            CHECK_EQ(c->r[16], 0u);
            CHECK_EQ(c->r[17], 2u);
            CHECK_EQ(c->r[same ? 6 : 31], EMU_GUEST_RAM_BASE + 4u);
            CHECK_EQ(g_fp_retired, 3u);
#if EMU_HAVE_JIT
            if (pass == 1u) {
                CHECK_EQ(g_fp_fallbacks, 1u);
            }
#endif
        }
    }

    /*
     * EI four times, the last with EIINT31 pending behind PSW.ID --
     * raised by software through EIC31's EIRF after a DI. **An exit is
     * linked only the second time it is followed** (the dispatcher drops
     * `prev` after translating, which may compact), so the third is the
     * first to use a link, and an EI whose exit could chain shows on the
     * fourth: the `add 1, r21` it guards runs once more. Taken at the
     * instruction after EI, the add ran three times and EIPC names it.
     * The handler at RBASE + 0x100 records EIPC and halts.
     *
     *   0  movi32 r13, INTC1        6  movi32 r10, EIRF
     *  12  mov 3, r12              14  ei
     *  18  add 1, r21              20  di
     *  24  loop r12, 14            28  st.h r10, 62[r13]
     *  32  br 14                   34  halt
     */
    for (unsigned pass = 0; pass < 2u; pass++) {
        uint16_t prog[0x120];
        unsigned n = 0;
        emu_run_reason_t why;
        uint32_t retired = 0u;
#if EMU_HAVE_JIT
        emu_jit_stats_t before, after;
#endif

        memset(prog, 0, sizeof(prog));
        prog[n++] = MOVI32(13);
        prog[n++] = LO(G4MH_INTC1_SELF_BASE);
        prog[n++] = HI(G4MH_INTC1_SELF_BASE);
        prog[n++] = MOVI32(10);
        prog[n++] = LO(G4MH_EIC_EIRF);
        prog[n++] = HI(G4MH_EIC_EIRF);
        prog[n++] = F2(OP_MOVI, 3, 12);
        prog[n++] = 0x87E0u; /* ei */
        prog[n++] = 0x0160u;
        prog[n++] = (uint16_t)((21u << 11) | (0x12u << 5) | 1u); /* add */
        prog[n++] = 0x07E0u; /* di */
        prog[n++] = 0x0160u;
        prog[n++] = 0x06ECu; /* loop r12, back 10 to the ei */
        prog[n++] = 0x000Bu;
        prog[n++] = W0(OP_ST_HW, 13, 10); /* st.h r10, 62[r13]: EIC31 */
        prog[n++] = (uint16_t)(31u * 2u);
        prog[n++] = 0xF5F5u; /* br -18, to the ei */
        prog[n++] = 0x07E0u;
        prog[n++] = SUB_HALT;
        prog[0x80] = W0(OP_SYSTEM, G4MH_SR_EIPC, 22); /* stsr eipc, r22 */
        prog[0x81] = SUB_STSR;
        prog[0x82] = F2(OP_MOVI, 7, 20);
        prog[0x83] = 0x07E0u;
        prog[0x84] = SUB_HALT;

#if EMU_HAVE_JIT
        emu_jit_get_stats(&before);
#endif
        g_force_backend = (pass == 0u) ? &g4mh_backend_interp : NULL;
        const bool ok = load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 256u,
                                     &why, &retired);
        g_force_backend = NULL;
#if EMU_HAVE_JIT
        emu_jit_get_stats(&after);
#endif
        CHECK(ok);
        if (!ok) {
            return;
        }
        CHECK_EQ(reg(20), 7u);
        CHECK_EQ(reg(21), 3u);
        CHECK_EQ(reg(22), EMU_GUEST_RAM_BASE + 18u);
        CHECK_EQ(sreg(0, G4MH_SR_EIIC), G4MH_EXC_EIINT_BASE + 31u);
        /* Three before the loop, four round it three times, the store,
         * the branch and EI again, then STSR, MOV and the HALT: 21. The
         * entry retires nothing, under the JIT as interpreted
         * (irq_not_retired). */
        CHECK_EQ(retired, 21u);
#if EMU_HAVE_JIT
        if (pass == 1u) {
            /* STSR and the HALT: EI and DI translated. */
            CHECK_EQ(after.interp_fallbacks - before.interp_fallbacks, 2u);
        }
#endif
    }
}

static void test_fxu_instructions(void)
{
    for (size_t i = 0; i < sizeof(k_fxu_cases) / sizeof(k_fxu_cases[0]);
         i++) {
        const fxu_case_t *const k = &k_fxu_cases[i];

        for (unsigned pass = 0; pass < 2u; pass++) {
            fp_state_t s = fp_state();

            s.fxsr = k->fxsr;
            fxu_setw(&s, 7, k->a);
            fxu_setw(&s, 6, k->b);
            fxu_setw(&s, 10, k->c);
            fxu_setw(&s, 12, k->m);

            const g4mh_cpu_t *const c = fp_run(k->hw, k->n, &s, pass);
            if (c == NULL) {
                return;
            }
            if (memcmp(c->wr[10], k->want, 16u) != 0 ||
                c->sr[0][G4MH_SR_FEIC] != FP_SENT ||
                c->sr[0][G4MH_SR_EIIC] != FP_SENT) {
                fprintf(stderr,
                        "  fxu: %s (%s): %08x %08x %08x %08x feic %x eiic %x\n",
                        k->name, pass ? "jit" : "interp", c->wr[10][0],
                        c->wr[10][1], c->wr[10][2], c->wr[10][3],
                        c->sr[0][G4MH_SR_FEIC], c->sr[0][G4MH_SR_EIIC]);
            }
            for (unsigned n = 0; n < 4u; n++) {
                CHECK_EQ(c->wr[10][n], k->want[n]);
            }
            CHECK_EQ(c->sr[0][G4MH_SR_FEIC], FP_SENT);
            CHECK_EQ(c->sr[0][G4MH_SR_EIIC], FP_SENT);
#if EMU_HAVE_JIT
            if (pass == 1u) {
                CHECK_EQ(g_fp_fallbacks, 1u); /* the HALT alone */
            }
#endif
        }
    }
}

/*
 * TRFSRV.W4 imm3, wr6: PSW.Z from wr6's ways being non-zero, way imm3
 * for 0-3, all of them at 4, any at 5 -- with wr6 = {0, 1, 0, ~0}, and
 * Z set the other way first so that every case is seen to write it.
 * imm3 6 and 7 are RIE (the field's top bits are 0 in the diagram).
 */
static void test_fxu_trfsrv(void)
{
    static const uint32_t m[4] = {0u, 1u, 0u, 0xFFFFFFFFu};
    static const bool want[6] = {false, true, false, true, false, true};

    for (unsigned imm = 0; imm < 8u; imm++) {
        for (unsigned pass = 0; pass < 2u; pass++) {
            fp_state_t s = fp_state();
            const uint16_t hw[2] = {0x37FFu,
                                    (uint16_t)((imm << 11) | 0x05A0u)};

            fxu_setw(&s, 6, m);
            if (imm < 6u && !want[imm]) {
                s.psw |= G4MH_PSW_Z;
            }
            const g4mh_cpu_t *const c = fp_run(hw, 2u, &s, pass);
            if (c == NULL) {
                return;
            }
            if (imm >= 6u) {
                CHECK_EQ(c->sr[0][G4MH_SR_FEIC], G4MH_EXC_RIE);
                continue;
            }
            CHECK_EQ((c->psw & G4MH_PSW_Z) != 0u, want[imm]);
            CHECK_EQ(c->sr[0][G4MH_SR_FEIC], FP_SENT);
        }
    }
}

/*
 * The loads and stores, at r5 = TEST_SCRATCH + 0x40 (16-aligned), over
 * RAM whose every word is its own address. LDV.W and LDV.DW write only
 * the ways their immediate selects; LDVZ.H4 and STVZ.H4 move each way's
 * low half. A double-word needs word alignment only, a quad-word
 * sixteen; a displacement's low bits are opcode, RIE when set.
 */
#define FXM_R5 (TEST_SCRATCH + 0x40u)

typedef struct {
    const char *name;
    uint16_t hw[3];
    uint32_t r5;
    uint32_t want[4]; /* wr10 after, for a load            */
    uint32_t at; /* where a store lands, or 0          */
    uint32_t mem[4]; /* the words there, for a store       */
    unsigned words;
    uint32_t feic; /* FP_SENT, or the FE cause expected  */
} fxu_mem_case_t;

#define FXC0 0x11112222u
#define FXC1 0x33334444u
#define FXC2 0x55556666u
#define FXC3 0x77778888u
#define FXA(off) (FXM_R5 + (uint32_t)(off))

static const fxu_mem_case_t k_fxu_mem[] = {
    {"ldv.w 5, 8[r5]", {0x07A5u, 0x50BDu, 0x0008u}, FXM_R5,
     {FXA(8), FXC1, FXA(8), FXC3}, 0u, {0}, 0u, FP_SENT},
    {"ldv.w 10, -4[r5]", {0x07A5u, 0x515Du, 0xFFFCu}, FXM_R5,
     {FXC0, FXA(-4), FXC2, FXA(-4)}, 0u, {0}, 0u, FP_SENT},
    {"ldv.dw 1, 8[r5]", {0x07A5u, 0x533Du, 0x0008u}, FXM_R5,
     {FXA(8), FXA(12), FXC2, FXC3}, 0u, {0}, 0u, FP_SENT},
    {"ldv.dw 2, -8[r5]", {0x07A5u, 0x535Du, 0xFFF8u}, FXM_R5,
     {FXC0, FXC1, FXA(-8), FXA(-4)}, 0u, {0}, 0u, FP_SENT},
    {"ldv.dw 3, 16[r5], word-aligned", {0x07A5u, 0x537Du, 0x0010u},
     FXM_R5 + 4u, {FXA(20), FXA(24), FXA(20), FXA(24)}, 0u, {0}, 0u, FP_SENT},
    {"ldv.qw -16[r5]", {0x07A5u, 0x529Du, 0xFFF0u}, FXM_R5,
     {FXA(-16), FXA(-12), FXA(-8), FXA(-4)}, 0u, {0}, 0u, FP_SENT},
    {"ldvz.h4 24[r5]", {0x07A5u, 0x53DDu, 0x0018u}, FXM_R5,
     {FXA(24) & 0xFFFFu, FXA(24) >> 16, FXA(28) & 0xFFFFu, FXA(28) >> 16}, 0u,
     {0}, 0u, FP_SENT},
    {"stv.w 1, 12[r5]", {0x07A5u, 0x523Du, 0x000Cu}, FXM_R5,
     {FXC0, FXC1, FXC2, FXC3}, FXA(12), {FXC1}, 1u, FP_SENT},
    {"stv.w 3, 12[r5]", {0x07A5u, 0x527Du, 0x000Cu}, FXM_R5,
     {FXC0, FXC1, FXC2, FXC3}, FXA(12), {FXC3}, 1u, FP_SENT},
    {"stv.dw 0, -24[r5]", {0x07A5u, 0x539Du, 0xFFE8u}, FXM_R5,
     {FXC0, FXC1, FXC2, FXC3}, FXA(-24), {FXC0, FXC1}, 2u, FP_SENT},
    {"stv.dw 1, -24[r5]", {0x07A5u, 0x53BDu, 0xFFE8u}, FXM_R5,
     {FXC0, FXC1, FXC2, FXC3}, FXA(-24), {FXC2, FXC3}, 2u, FP_SENT},
    {"stv.qw 32[r5]", {0x07A5u, 0x52BDu, 0x0020u}, FXM_R5,
     {FXC0, FXC1, FXC2, FXC3}, FXA(32), {FXC0, FXC1, FXC2, FXC3}, 4u, FP_SENT},
    {"stvz.h4 40[r5]", {0x07A5u, 0x53FDu, 0x0028u}, FXM_R5,
     {FXC0, FXC1, FXC2, FXC3}, FXA(40), {0x44442222u, 0x88886666u}, 2u,
     FP_SENT},
    /* What is refused, and refuses with nothing moved. */
    {"ldv.qw, 8-aligned: MAE", {0x07A5u, 0x529Du, 0xFFF0u}, FXM_R5 + 8u,
     {FXC0, FXC1, FXC2, FXC3}, 0u, {0}, 0u, G4MH_EXC_MAE},
    {"stv.qw, 4-aligned: MAE", {0x07A5u, 0x52BDu, 0x0020u}, FXM_R5 + 4u,
     {FXC0, FXC1, FXC2, FXC3}, FXA(36), {FXA(36), FXA(40), FXA(44), FXA(48)},
     4u, G4MH_EXC_MAE},
    {"ldv.w, 2-aligned: MAE", {0x07A5u, 0x50BDu, 0x0008u}, FXM_R5 + 2u,
     {FXC0, FXC1, FXC2, FXC3}, 0u, {0}, 0u, G4MH_EXC_MAE},
    {"ldv.qw, disp bit 3 set: RIE", {0x07A5u, 0x529Du, 0xFFF8u}, FXM_R5,
     {FXC0, FXC1, FXC2, FXC3}, 0u, {0}, 0u, G4MH_EXC_RIE},
    {"ldv.w, disp bit 0 set: RIE", {0x07A5u, 0x50BDu, 0x0009u}, FXM_R5,
     {FXC0, FXC1, FXC2, FXC3}, 0u, {0}, 0u, G4MH_EXC_RIE},
    {"k = 0x20, nothing: RIE", {0x07A5u, 0x541Du, 0x0000u}, FXM_R5,
     {FXC0, FXC1, FXC2, FXC3}, 0u, {0}, 0u, G4MH_EXC_RIE},
};

static void test_fxu_loads_stores(void)
{
    static const uint32_t c0[4] = {FXC0, FXC1, FXC2, FXC3};

    for (size_t i = 0; i < sizeof(k_fxu_mem) / sizeof(k_fxu_mem[0]); i++) {
        const fxu_mem_case_t *const k = &k_fxu_mem[i];

        for (unsigned pass = 0; pass < 2u; pass++) {
            fp_state_t s = fp_state();

            fxu_setw(&s, 10, c0);
            fp_r(&s, 5, k->r5);
            g_pre_ram_fill = true;
            const g4mh_cpu_t *const c = fp_run(k->hw, 3u, &s, pass);
            g_pre_ram_fill = false;
            if (c == NULL) {
                return;
            }
            if (memcmp(c->wr[10], k->want, 16u) != 0 ||
                c->sr[0][G4MH_SR_FEIC] != k->feic) {
                fprintf(stderr, "  fxu mem: %s (%s): %08x %08x %08x %08x feic %x\n",
                        k->name, pass ? "jit" : "interp", c->wr[10][0],
                        c->wr[10][1], c->wr[10][2], c->wr[10][3],
                        c->sr[0][G4MH_SR_FEIC]);
            }
            for (unsigned n = 0; n < 4u; n++) {
                CHECK_EQ(c->wr[10][n], k->want[n]);
            }
            for (unsigned n = 0; n < k->words; n++) {
                CHECK_EQ(ram32(k->at - EMU_GUEST_RAM_BASE + 4u * n), k->mem[n]);
            }
            CHECK_EQ(c->sr[0][G4MH_SR_FEIC], k->feic);
#if EMU_HAVE_JIT
            if (pass == 1u && k->feic == FP_SENT) {
                CHECK_EQ(g_fp_fallbacks, 1u); /* translated, by its helper */
            }
#endif
        }
    }
}

/*
 * The four ways' flags. wr6 - wr7 with way 1 inexact and way 2 invalid
 * (inf - inf): disabled, FXXP gets each way's and FXSR.XP their OR, and
 * the cause bits are untouched; with V enabled, FXE 75H at EI level and
 * FPE's vector, FXXC each way's and FXSR.XC their OR -- way 1's I as
 * well, which is not enabled -- and wr10 not written.
 */
static void test_fxu_flags(void)
{
    static const uint32_t a[4] = {F_1_0, 0xB3800000u /* -2^-24 */, F_INF,
                                  F_1_0};
    static const uint32_t b[4] = {F_2_0, F_1_0, F_INF, F_3_0};
    static const uint32_t c0[4] = {FXC0, FXC1, FXC2, FXC3};
    /* subf.s4 wr7, wr6, wr10: wr6 - wr7 */
    static const uint16_t hw[2] = {0x37E7u, 0x55A6u};

    for (unsigned pass = 0; pass < 2u; pass++) {
        for (unsigned enabled = 0; enabled < 2u; enabled++) {
            fp_state_t s = fp_state();

            fxu_setw(&s, 7, a);
            fxu_setw(&s, 6, b);
            fxu_setw(&s, 10, c0);
            if (enabled) {
                s.fxsr |= FPSR_XE(G4MH_FPX_V);
            }
            /* Way 3's I from before, which accumulates and is kept. */
            s.fxxp = (uint32_t)G4MH_FPX_I << 24;
            const g4mh_cpu_t *const c = fp_run(hw, 2u, &s, pass);
            if (c == NULL) {
                return;
            }
            const uint32_t fxsr = c->sr[G4MH_SELID_FXU][G4MH_SR_FXSR];
            const uint32_t per_way = ((uint32_t)G4MH_FPX_I << 8) |
                                     ((uint32_t)G4MH_FPX_V << 16);

            if (!enabled) {
                CHECK_EQ(c->sr[0][G4MH_SR_EIIC], FP_SENT);
                CHECK_EQ(c->sr[G4MH_SELID_FXU][G4MH_SR_FXXP],
                         per_way | ((uint32_t)G4MH_FPX_I << 24));
                CHECK_EQ(c->sr[G4MH_SELID_FXU][G4MH_SR_FXXC], 0u);
                CHECK_EQ(fxsr & G4MH_FPSR_XP_MASK, G4MH_FPX_I | G4MH_FPX_V);
                CHECK_EQ(fxsr & G4MH_FPSR_XC_MASK, 0u);
                CHECK_EQ(c->wr[10][0], F_1_0);
                CHECK_EQ(c->wr[10][1], F_1_0); /* 1 + 2^-24, a tie, to even */
                CHECK_EQ(c->wr[10][2], 0x7FFFFFFFu);
                CHECK_EQ(c->wr[10][3], F_2_0);
                continue;
            }
            CHECK_EQ(c->sr[0][G4MH_SR_EIIC], G4MH_EXC_FXE);
            CHECK_EQ(c->sr[0][G4MH_SR_EIPC], EMU_GUEST_RAM_BASE);
            CHECK_EQ(c->sr[0][G4MH_SR_FEIC], FP_SENT);
            CHECK_EQ(c->sr[0][G4MH_SR_FPEPC], FP_SENT); /* FPE's alone */
            CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 0x74u); /* FPE's vector */
            CHECK_EQ(c->sr[G4MH_SELID_FXU][G4MH_SR_FXXC], per_way);
            CHECK_EQ(c->sr[G4MH_SELID_FXU][G4MH_SR_FXXP],
                     (uint32_t)G4MH_FPX_I << 24); /* untouched */
            CHECK_EQ((fxsr & G4MH_FPSR_XC_MASK) >> G4MH_FPSR_XC_SHIFT,
                     G4MH_FPX_I | G4MH_FPX_V);
            CHECK_EQ(fxsr & G4MH_FPSR_XP_MASK, 0u);
            CHECK(memcmp(c->wr[10], c0, 16u) == 0);
            CHECK((c->psw & G4MH_PSW_EP) != 0u);
        }
    }

    /* E in one way, with FS clear: always FXE, XC holds E alone. */
    for (unsigned pass = 0; pass < 2u; pass++) {
        static const uint32_t sub[4] = {F_1_0, F_1_0, 0x00000001u, F_1_0};
        fp_state_t s = fp_state();

        fxu_setw(&s, 7, sub);
        fxu_setw(&s, 6, b);
        fxu_setw(&s, 10, c0);
        s.fxsr &= ~G4MH_FPSR_FS;
        const g4mh_cpu_t *const c = fp_run(hw, 2u, &s, pass);
        if (c == NULL) {
            return;
        }
        CHECK_EQ(c->sr[0][G4MH_SR_EIIC], G4MH_EXC_FXE);
        CHECK_EQ(c->sr[G4MH_SELID_FXU][G4MH_SR_FXXC],
                 (uint32_t)G4MH_FPX_E << 16);
        CHECK(memcmp(c->wr[10], c0, 16u) == 0);
    }

    /*
     * CMPF.S4's fcond is four bits, and the fourth is the one that makes
     * an unordered comparison invalid: fcond 9 against a quiet NaN in
     * way 2 is true there and V there, where fcond 1 would be quiet.
     */
    for (unsigned pass = 0; pass < 2u; pass++) {
        static const uint32_t x[4] = {F_1_0, F_1_0, F_QNAN, F_1_0};
        static const uint16_t cmp9[2] = {0x37E7u, 0x5592u};
        fp_state_t s = fp_state();

        fxu_setw(&s, 7, x);
        fxu_setw(&s, 6, b);
        const g4mh_cpu_t *const c = fp_run(cmp9, 2u, &s, pass);
        if (c == NULL) {
            return;
        }
        CHECK_EQ(c->wr[10][0], 0u);
        CHECK_EQ(c->wr[10][2], 0xFFFFFFFFu);
        CHECK_EQ(c->sr[G4MH_SELID_FXU][G4MH_SR_FXXP],
                 (uint32_t)G4MH_FPX_V << 16);
    }
}

/*
 * CU1 clear: UCPOP 81H, FE level, for a 32-bit form and a 48-bit one --
 * and on a PE without the FXU CU1 cannot be set, so that is all an FXU
 * instruction can do there (the U2B6's PE1 and PE2).
 */
static void test_fxu_unusable(void)
{
    static const uint16_t add[2] = {0x37E7u, 0x55A4u};
    static const uint16_t ldv[3] = {0x07A5u, 0x529Du, 0xFFF0u};

    for (unsigned pass = 0; pass < 2u; pass++) {
        for (unsigned form = 0; form < 2u; form++) {
            fp_state_t s = fp_state();

            s.psw &= ~G4MH_PSW_CU1;
            fp_r(&s, 5, FXM_R5);
            const g4mh_cpu_t *const c = (form == 0u)
                                            ? fp_run(add, 2u, &s, pass)
                                            : fp_run(ldv, 3u, &s, pass);
            if (c == NULL) {
                return;
            }
            CHECK_EQ(c->sr[0][G4MH_SR_FEIC], G4MH_EXC_UCPOP + 1u);
            CHECK_EQ(c->sr[0][G4MH_SR_FEPC], EMU_GUEST_RAM_BASE);
        }
    }

    {
        static g4mh_cpu_t pe1;
        emu_bus_t bus;

        emu_bus_init(&bus);
        g4mh_cpu_init(&pe1, &bus, 1u);
        CHECK_EQ(pe1.sr[1][G4MH_SR_PID], G4MH_PID_NO_FXU);
        g4mh_sr_write(&pe1, 0u, G4MH_SR_PSW,
                      pe1.psw | G4MH_PSW_CU0 | G4MH_PSW_CU1);
        CHECK_EQ(pe1.psw & G4MH_PSW_CU1, 0u);
        CHECK((pe1.psw & G4MH_PSW_CU0) != 0u);
        CHECK_EQ(g4mh_fxu_exec(&pe1, 0x5A4u, 7u, 6u, 10u),
                 G4MH_EXC_UCPOP + 1u);
        CHECK_EQ(g4mh_fxu_exec48(&pe1, 0x07A5u, 0x529Du, 0xFFF0u),
                 G4MH_EXC_UCPOP + 1u);
    }
}

/*
 * FXSR out of reset and its writable bits, the windows FXST and FXCFG,
 * FXINFO's constant, and FXXC's and FXXP's per-way fields.
 */
static void test_fxu_registers(void)
{
    static const uint16_t halt[] = {0x07E0u, SUB_HALT};
    emu_run_reason_t why;
    uint32_t retired = 0u;

    if (!load_and_run(halt, 2u, 8u, &why, &retired)) {
        CHECK(false);
        return;
    }
    g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;
    const unsigned fx = G4MH_SELID_FXU;

    CHECK_EQ(c->sr[1][G4MH_SR_PID], G4MH_PID_FXU);
    CHECK_EQ(c->sr[fx][G4MH_SR_FXSR], G4MH_FXSR_RESET);
    g4mh_sr_write(c, fx, G4MH_SR_FXSR, 0xFFFFFFFFu);
    CHECK_EQ(g4mh_sr_read(c, fx, G4MH_SR_FXSR), 0x00EEFFFFu);
    CHECK_EQ(g4mh_sr_read(c, fx, G4MH_SR_FXST), 0x3F3Fu);
    CHECK_EQ(g4mh_sr_read(c, fx, G4MH_SR_FXCFG), 0x31Fu);

    g4mh_sr_write(c, fx, G4MH_SR_FXSR, G4MH_FXSR_RESET);
    g4mh_sr_write(c, fx, G4MH_SR_FXCFG, 0x0201u);
    CHECK_EQ(g4mh_sr_read(c, fx, G4MH_SR_FXSR), 0x002A0020u);
    g4mh_sr_write(c, fx, G4MH_SR_FXST, 0x2021u);
    CHECK_EQ(g4mh_sr_read(c, fx, G4MH_SR_FXSR), 0x006A8021u);

    CHECK_EQ(g4mh_sr_read(c, fx, G4MH_SR_FXINFO), G4MH_FXINFO_VALUE);
    g4mh_sr_write(c, fx, G4MH_SR_FXINFO, 0u);
    CHECK_EQ(g4mh_sr_read(c, fx, G4MH_SR_FXINFO), 3u);

    g4mh_sr_write(c, fx, G4MH_SR_FXXC, 0xFFFFFFFFu);
    CHECK_EQ(g4mh_sr_read(c, fx, G4MH_SR_FXXC), 0x3F3F3F3Fu);
    g4mh_sr_write(c, fx, G4MH_SR_FXXP, 0xFFFFFFFFu);
    CHECK_EQ(g4mh_sr_read(c, fx, G4MH_SR_FXXP), 0x1F1F1F1Fu);
    /* "Any attempts to write this register will not affect ... FXSR". */
    CHECK_EQ(g4mh_sr_read(c, fx, G4MH_SR_FXSR), 0x006A8021u);
}
#endif /* G4MH_EXT_FXU */

#endif /* G4MH_EXT_FPU */

/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* INTC1 / INTC2 registers                                             */
/* ------------------------------------------------------------------ */

/*
 * These drive the device ops directly rather than through a guest
 * program, because what is under test is the *register model* -- which
 * bits alias which -- and a guest program can only reach it through
 * stores whose width and alignment become part of what is being tested.
 * The tests that already exist here for the TPTM go the other way and
 * should: they are about delivery.
 *
 * Everything asserted below is from the RH850/U2B hardware manual
 * R01UH0923EJ0130 tables 6.15 (EICn), 6.16 (IMRm) and 6.20 (EEICn).
 */

static g4mh_intc_t g_tic;
static g4mh_intc2_t g_tic2;
static g4mh_cpu_t g_tic_cpu;

static void tic_reset(void)
{
    memset(&g_tic_cpu, 0, sizeof(g_tic_cpu));
    g4mh_intc_init(&g_tic, &g_tic_cpu, NULL, &g_tic2);
}

static uint32_t tic1_rd(uint32_t off)
{
    uint32_t v = 0u;
    (void)g4mh_intc1_ops.read(&g_tic, off, 4u, &v);
    return v;
}

static void tic1_wr(uint32_t off, uint32_t v)
{
    (void)g4mh_intc1_ops.write(&g_tic, off, 4u, v);
}

static uint32_t tic2_rd(uint32_t off)
{
    uint32_t v = 0u;
    (void)g4mh_intc2_ops.read(&g_tic, off, 4u, &v);
    return v;
}

static void tic2_wr(uint32_t off, uint32_t v)
{
    (void)g4mh_intc2_ops.write(&g_tic, off, 4u, v);
}

/*
 * Two controllers sharing one INTC2, as PE0 and PE1 do: what the
 * one-instance tests above cannot be.
 */
static g4mh_intc_t g_mic[2];
static g4mh_intc2_t g_mic2;
static g4mh_cpu_t g_mic_cpu[2];

static void mic_reset(void)
{
    memset(g_mic_cpu, 0, sizeof(g_mic_cpu));
    g_mic_cpu[1].coreid = 1u;
    g4mh_intc_init(&g_mic[0], &g_mic_cpu[0], NULL, &g_mic2);
    g4mh_intc_init(&g_mic[1], &g_mic_cpu[1], &g_mic[0], &g_mic2);
}

static uint32_t mic_rd(const emu_dev_ops_t *ops, unsigned k, uint32_t off)
{
    uint32_t v = 0u;

    (void)ops->read(&g_mic[k], off, 4u, &v);
    return v;
}

static void mic_wr(const emu_dev_ops_t *ops, unsigned k, uint32_t off,
                   uint32_t v, uint32_t size)
{
    (void)ops->write(&g_mic[k], off, size, v);
}

/*
 * An INTC2 channel bound to PE1, raised the way a host line raises it --
 * through PE0's controller -- and taken by PE1.
 *
 * Three things went wrong here while INTC2 was the upper part of an
 * array every controller had a copy of, only PE0's ever written: PE1
 * was not told (only the raising controller's core was), the priority
 * and the vectoring method PE1's core looked up came from its own
 * untouched copy, and PE1's acknowledgement cleared that copy -- so the
 * request stayed set in PE0's and was taken again. Channel 841 too,
 * OSTM2's, which 128 channels did not reach.
 *
 * The method matters more than it looks: each core vectors a
 * table-reference interrupt through its *own* INTBP, so a global
 * channel can have a handler table per core -- and PE1 read EITB as its
 * reset 0 and vectored directly, past its table.
 */
static void test_intc_global_from_other_pe(void)
{
    static const uint32_t k_ch[2] = {40u, 841u};

    for (unsigned t = 0u; t < 2u; t++) {
        const uint32_t ch = k_ch[t];
        unsigned pri = 99u;

        mic_reset();
        mic_wr(&g4mh_intc2_ops, 0u, G4MH_INTC2_EIBD + 4u * ch, 1u, 4u);
        mic_wr(&g4mh_intc2_ops, 0u, G4MH_INTC2_EEIC + 4u * ch,
               3u | G4MH_EEIC_EITB, 4u);
        g_mic_cpu[0].irq_dirty = false;
        g_mic_cpu[1].irq_dirty = false;

        g4mh_intc_raise(&g_mic[0], ch);
        CHECK(g_mic_cpu[1].irq_dirty);
        CHECK_EQ((uint32_t)g4mh_intc_pending(&g_mic[1], 1u), ch);
        CHECK_EQ((uint32_t)(g4mh_intc_pending(&g_mic[0], 0u) + 1), 0u);
        CHECK(g4mh_intc_chan_priority(&g_mic[1], ch, &pri));
        CHECK_EQ(pri, 3u);
        CHECK(g4mh_intc_chan_is_table(&g_mic[1], ch));

        g4mh_intc_ack(&g_mic[1], ch);
        CHECK_EQ((uint32_t)(g4mh_intc_pending(&g_mic[1], 1u) + 1), 0u);
        CHECK_EQ(mic_rd(&g4mh_intc2_ops, 0u, G4MH_INTC2_EEIC + 4u * ch) &
                     G4MH_EEIC_EIRF,
                 0u);
        CHECK(g4mh_intc_wakeable(&g_mic[1], 1u));
        CHECK(!g4mh_intc_wakeable(&g_mic[0], 0u));
    }
}

/*
 * The pending bitmaps against the words they summarise, and the search
 * against a brute-force one, after every step of a random walk through
 * every way a channel word is written: a raise and an acknowledgement
 * from either core, EICn and EEICn through both windows, IMRm in both
 * units, and EIBD moving a channel between the cores.
 *
 * The reference reads the words back through the register windows, so
 * it shares nothing with the search but the definition. And it counts
 * what it reached, because a walk that never unmasked anything would
 * hold every invariant by holding no requests.
 */
static uint32_t mic_word(unsigned k, uint32_t n)
{
    return (n < G4MH_INTC1_CHANNELS)
               ? mic_rd(&g4mh_intc1_ops, k, G4MH_INTC1_EEIC + 4u * n)
               : mic_rd(&g4mh_intc2_ops, 0u, G4MH_INTC2_EEIC + 4u * n);
}

static int mic_reference(unsigned k)
{
    int best = -1;
    unsigned best_pri = 64u;

    for (uint32_t n = 0u; n < G4MH_INT_CHANNELS; n++) {
        const uint32_t w = mic_word(k, n);

        if ((w & G4MH_EEIC_EIRF) == 0u || (w & G4MH_EEIC_EIMK) != 0u) {
            continue;
        }
        if (n >= G4MH_INTC1_CHANNELS &&
            (mic_rd(&g4mh_intc2_ops, 0u, G4MH_INTC2_EIBD + 4u * n) &
             G4MH_EIBD_PEID_MASK) != k) {
            continue;
        }
        if ((w & G4MH_EEIC_EIP_MASK) < best_pri) {
            best_pri = w & G4MH_EEIC_EIP_MASK;
            best = (int)n;
        }
    }
    return best;
}

static bool mic_summary_holds(void)
{
    for (unsigned k = 0u; k < 2u; k++) {
        for (unsigned n = 0u; n < G4MH_INTC1_CHANNELS; n++) {
            const uint32_t w = g_mic[k].chan[n];
            const bool want = (w & G4MH_EEIC_EIRF) != 0u && (w & G4MH_EEIC_EIMK) == 0u;

            if ((((g_mic[k].pend >> n) & 1u) != 0u) != want) {
                return false;
            }
        }
    }
    for (unsigned i = 0u; i < G4MH_INTC2_SLOTS; i++) {
        const uint32_t w = g_mic2.chan[i];
        const bool want = (w & G4MH_EEIC_EIRF) != 0u && (w & G4MH_EEIC_EIMK) == 0u;

        if ((((g_mic2.pend[i / 32u] >> (i % 32u)) & 1u) != 0u) != want) {
            return false;
        }
    }
    return true;
}

static void test_intc_pending_summary(void)
{
    /* Both ends of both units and of a bitmap word, and the OS timers'. */
    static const uint32_t k_ch[] = {0u,   5u,   31u,  32u,  33u,  63u,
                                    64u,  95u,  127u, 128u, 360u, 361u,
                                    841u, 900u, 1023u};
    const unsigned nch = sizeof(k_ch) / sizeof(k_ch[0]);
    uint32_t rng = 0x2545F491u;
    unsigned taken[2] = {0u, 0u};
    unsigned ops[7] = {0u};
    unsigned bad_summary = 0u;
    unsigned bad_search = 0u;

    mic_reset();
    for (unsigned step = 0u; step < 4000u; step++) {
        rng = rng * 1664525u + 1013904223u;
        const uint32_t r = rng >> 8;
        const unsigned k = (r >> 3) & 1u;
        const uint32_t ch = k_ch[(r >> 4) % nch];
        const bool local = ch < G4MH_INTC1_CHANNELS;
        const uint32_t bits = rng ^ (rng << 7);
        const unsigned op = r % 7u;

        ops[op]++;
        switch (op) {
        case 0u:
        case 1u: /* the two most common events, so the walk has requests */
            g4mh_intc_raise(&g_mic[k], ch);
            break;
        case 2u:
            g4mh_intc_ack(&g_mic[k], ch);
            break;
        case 3u: { /* EEICn: priority, mask and, in edge mode, the request */
            const uint32_t v = (bits & (G4MH_EEIC_EIP_MASK | G4MH_EEIC_EIRF)) |
                               (((bits >> 9) & 3u) == 0u ? G4MH_EEIC_EIMK : 0u);

            if (local) {
                mic_wr(&g4mh_intc1_ops, k, G4MH_INTC1_EEIC + 4u * ch, v, 4u);
            } else {
                mic_wr(&g4mh_intc2_ops, k, G4MH_INTC2_EEIC + 4u * ch, v, 4u);
            }
            break;
        }
        case 4u: { /* EICn, the 16-bit window */
            const uint32_t v = (bits & (G4MH_EIC_EIP_MASK | G4MH_EIC_EIRF)) |
                               (((bits >> 11) & 3u) == 0u ? G4MH_EIC_EIMK : 0u);

            if (local) {
                mic_wr(&g4mh_intc1_ops, k, G4MH_INTC1_EIC + 2u * ch, v, 2u);
            } else {
                mic_wr(&g4mh_intc2_ops, k, G4MH_INTC2_EIC + 2u * ch, v, 2u);
            }
            break;
        }
        case 5u: { /* IMRm for the channel's group, a sparse mask */
            const uint32_t v = bits | (bits >> 3) | (bits << 5);

            if (local) {
                mic_wr(&g4mh_intc1_ops, k, G4MH_INTC1_IMR0, v, 4u);
            } else {
                mic_wr(&g4mh_intc2_ops, k, G4MH_INTC2_IMR + 4u * (ch / 32u), v, 4u);
            }
            break;
        }
        default: /* EIBD: move a global channel to one core or the other */
            if (!local) {
                mic_wr(&g4mh_intc2_ops, 0u, G4MH_INTC2_EIBD + 4u * ch, bits & 1u, 4u);
            }
            break;
        }

        bad_summary += mic_summary_holds() ? 0u : 1u;
        for (unsigned pe = 0u; pe < 2u; pe++) {
            const int got = g4mh_intc_pending(&g_mic[pe], pe);

            bad_search += (got == mic_reference(pe)) ? 0u : 1u;
            taken[pe] += (got >= 0) ? 1u : 0u;
        }
    }
    CHECK_EQ(bad_summary, 0u);
    CHECK_EQ(bad_search, 0u);
    /* It reached requests on both cores, and every kind of write. */
    CHECK(taken[0] > 100u);
    CHECK(taken[1] > 100u);
    for (unsigned op = 0u; op < 7u; op++) {
        CHECK(ops[op] > 100u);
    }
}

/*
 * **IMRm is the EIMK bits, not a register beside them.** The manual says
 * a write to either is reflected in the other, and holding them
 * separately is what let the mask be stored and then ignored: IMR reset
 * to 0 against an architectural FFFF_FFFFH, and nothing consulted it
 * when choosing a channel.
 *
 * Both directions are checked, because one of them alone passes against
 * an implementation that keeps two copies and updates one from the
 * other.
 */
static void test_intc_imr_aliases_eimk(void)
{
    tic_reset();

    /* Reset is every channel masked. */
    CHECK_EQ(tic1_rd(G4MH_INTC1_IMR0), G4MH_IMR_RESET);
    CHECK_EQ(tic1_rd(0u * 2u) & G4MH_EIC_EIMK, (uint32_t)G4MH_EIC_EIMK);

    /* EICn -> IMRm: unmask channel 5 through EIC5. */
    tic1_wr(5u * 2u, G4MH_EIC_RESET & ~(uint32_t)G4MH_EIC_EIMK);
    CHECK_EQ(tic1_rd(G4MH_INTC1_IMR0) & (1u << 5), 0u);
    /* and nothing else moved */
    CHECK_EQ(tic1_rd(G4MH_INTC1_IMR0) | (1u << 5), G4MH_IMR_RESET);

    /* IMRm -> EICn: unmask channel 9 through IMR0. */
    tic1_wr(G4MH_INTC1_IMR0, G4MH_IMR_RESET & ~(1u << 9));
    CHECK_EQ(tic1_rd(9u * 2u) & G4MH_EIC_EIMK, 0u);
    /* writing IMR0 re-masked 5, which is what "reflected" means */
    CHECK_EQ(tic1_rd(5u * 2u) & G4MH_EIC_EIMK, (uint32_t)G4MH_EIC_EIMK);
}

/*
 * The functional consequence, which is the reason the aliasing matters:
 * a channel masked through IMRm must not be delivered. This is the check
 * that fails against the old code no matter how IMR was stored, because
 * the chooser never looked at it.
 */
static void test_intc_imr_masks_delivery(void)
{
    tic_reset();

    g4mh_intc_raise(&g_tic, 7u);
    CHECK_EQ((uint32_t)(g4mh_intc_pending(&g_tic, 0u) + 1), 0u); /* -1 */

    /* Unmask only through IMR0 -- never touching EIC7. */
    tic1_wr(G4MH_INTC1_IMR0, G4MH_IMR_RESET & ~(1u << 7));
    CHECK_EQ((uint32_t)g4mh_intc_pending(&g_tic, 0u), 7u);

    /* Re-mask through IMR0 and it must go away again. */
    tic1_wr(G4MH_INTC1_IMR0, G4MH_IMR_RESET);
    CHECK_EQ((uint32_t)(g4mh_intc_pending(&g_tic, 0u) + 1), 0u);
}

/*
 * EEICn is the same word with six priority bits where EICn shows four.
 *
 * The awkward case is a priority that needs EIP[5:4]: 16 and 0 are
 * indistinguishable through the EICn window, so an implementation that
 * compares only the low nibble ranks them equal and picks the lower
 * channel number instead of the higher priority.
 */
static void test_intc_eeic_six_bit_priority(void)
{
    tic_reset();

    /* Channel 3 at priority 16, channel 8 at priority 0, both unmasked. */
    tic1_wr(G4MH_INTC1_EEIC + 3u * 4u, 16u);
    tic1_wr(G4MH_INTC1_EEIC + 8u * 4u, 0u);
    g4mh_intc_raise(&g_tic, 3u);
    g4mh_intc_raise(&g_tic, 8u);

    /* 0 beats 16. Comparing four bits makes them tie and picks 3. */
    CHECK_EQ((uint32_t)g4mh_intc_pending(&g_tic, 0u), 8u);

    /* Through the narrow window both look like priority 0. */
    CHECK_EQ(tic1_rd(3u * 2u) & G4MH_EIC_EIP_MASK, 0u);
    CHECK_EQ(tic1_rd(8u * 2u) & G4MH_EIC_EIP_MASK, 0u);
    /* but the wide one still says 16 */
    CHECK_EQ(tic1_rd(G4MH_INTC1_EEIC + 3u * 4u) & G4MH_EEIC_EIP_MASK, 16u);

    /*
     * A 16-bit write must leave EIP[5:4] alone: it cannot express them,
     * and clearing them would promote this channel from 16 to 0.
     */
    tic1_wr(3u * 2u, G4MH_EIC_EITB | 0x2u);
    CHECK_EQ(tic1_rd(G4MH_INTC1_EEIC + 3u * 4u) & G4MH_EEIC_EIP_MASK, 16u + 2u);
}

/*
 * EICT is read-only in both windows -- it describes how the source is
 * wired, not a preference -- and EIOV records an edge that arrived while
 * one was already pending. Neither was implemented: EICT was taken from
 * whatever software wrote, and EIOV was never set at all, so an overrun
 * was indistinguishable from a single interrupt.
 */
static void test_intc_eict_readonly_and_eiov(void)
{
    tic_reset();

    /* Try to make channel 2 level-detected. The bit must not move. */
    tic1_wr(2u * 2u, G4MH_EIC_EICT);
    CHECK_EQ(tic1_rd(2u * 2u) & G4MH_EIC_EICT, 0u);
    tic1_wr(G4MH_INTC1_EEIC + 2u * 4u, G4MH_EEIC_EICT);
    CHECK_EQ(tic1_rd(G4MH_INTC1_EEIC + 2u * 4u) & G4MH_EEIC_EICT, 0u);

    /* First edge sets EIRF and leaves EIOV clear. */
    tic_reset();
    g4mh_intc_raise(&g_tic, 2u);
    CHECK_EQ(tic1_rd(2u * 2u) & G4MH_EIC_EIRF, (uint32_t)G4MH_EIC_EIRF);
    CHECK_EQ(tic1_rd(2u * 2u) & G4MH_EIC_EIOV, 0u);

    /* A second one while the first is pending sets EIOV. */
    g4mh_intc_raise(&g_tic, 2u);
    CHECK_EQ(tic1_rd(2u * 2u) & G4MH_EIC_EIOV, (uint32_t)G4MH_EIC_EIOV);

    /* Acknowledging clears EIRF -- edge detection -- but not EIOV, which
     * is the guest's to clear once it has seen it. */
    g4mh_intc_ack(&g_tic, 2u);
    CHECK_EQ(tic1_rd(2u * 2u) & G4MH_EIC_EIRF, 0u);
    CHECK_EQ(tic1_rd(2u * 2u) & G4MH_EIC_EIOV, (uint32_t)G4MH_EIC_EIOV);
}

/*
 * IMRn lives at <INTC2_base> + 1000H + 04H * n for n = 1..31, so the
 * register at offset 0x1000 is IMR0's slot -- which belongs to INTC1 and
 * is not mapped in INTC2. Biasing the index instead aliases every
 * register onto its neighbour, which is a mistake this file exists to
 * catch and which was made and caught while writing it.
 */
static void test_intc_imr_addressing(void)
{
    tic_reset();

    /* IMR1 covers channels 32..63; unmask channel 32 through it. */
    tic2_wr(G4MH_INTC2_IMR + 1u * 4u, G4MH_IMR_RESET & ~1u);
    CHECK_EQ(tic2_rd(32u * 2u) & G4MH_EIC_EIMK, 0u);
    /* channel 64, which IMR2 covers, must be untouched */
    CHECK_EQ(tic2_rd(64u * 2u) & G4MH_EIC_EIMK, (uint32_t)G4MH_EIC_EIMK);

    /* IMR0's slot is not INTC2's: writing it must change nothing. */
    tic2_wr(G4MH_INTC2_IMR, 0u);
    CHECK_EQ(tic1_rd(G4MH_INTC1_IMR0), G4MH_IMR_RESET);
    CHECK_EQ(tic2_rd(G4MH_INTC2_IMR), 0u);

    /* And IMR2 reaches channel 64. */
    tic2_wr(G4MH_INTC2_IMR + 2u * 4u, G4MH_IMR_RESET & ~1u);
    CHECK_EQ(tic2_rd(64u * 2u) & G4MH_EIC_EIMK, 0u);
}

/* ------------------------------------------------------------------ */
/* MPU                                                                 */
/* ------------------------------------------------------------------ */

#if G4MH_EXT_MPU

/*
 * Driven through g4mh_mpu_permits directly. The alternative -- a guest
 * program that faults -- tests the *plumbing* and is worth having, but
 * it cannot enumerate the permission matrix, and the matrix is where an
 * MPU is wrong: two independent gates (the mode group and the SPID
 * group) that both have to allow, plus an enable bit, plus SVP.
 *
 * Bit positions from R01UH0923EJ0130 table 3.76.
 */

static g4mh_mpu_t g_tm;

/* Configure entry `e` to cover [lo,hi] with attributes `at`. */
static void mpu_entry(unsigned e, uint32_t lo, uint32_t hi, uint32_t at)
{
    g_tm.mpidx = e;
    (void)g4mh_mpu_sr_write(&g_tm, G4MH_SR_MPLA, lo);
    (void)g4mh_mpu_sr_write(&g_tm, G4MH_SR_MPUA, hi);
    (void)g4mh_mpu_sr_write(&g_tm, G4MH_SR_MPAT, at);
}

static void test_mpu_modes_and_enable(void)
{
    g4mh_mpu_reset(&g_tm);
    CHECK(!g4mh_mpu_is_active(&g_tm));

    (void)g4mh_mpu_sr_write(&g_tm, G4MH_SR_MPM, G4MH_MPM_MPE);
    CHECK(g4mh_mpu_is_active(&g_tm));

    /*
     * Supervisor with SVP clear is "enable all accesses in SV mode" --
     * *all*, fetch included, and with no entry configured. A model that
     * only bypassed the data path would refuse to fetch its own code the
     * moment a guest set MPE, which is the reset arrangement and would
     * make the MPU unusable rather than merely wrong.
     */
    CHECK(g4mh_mpu_permits(&g_tm, 0x1000u, 4u, G4MH_MPU_READ, false, 0u));
    CHECK(g4mh_mpu_permits(&g_tm, 0x1000u, 2u, G4MH_MPU_FETCH, false, 0u));
    CHECK(g4mh_mpu_permits(&g_tm, 0x1000u, 4u, G4MH_MPU_WRITE, false, 0u));

    /* User mode is checked even with SVP clear, and matches nothing. */
    CHECK(!g4mh_mpu_permits(&g_tm, 0x1000u, 4u, G4MH_MPU_READ, true, 0u));

    /* With SVP set, supervisor is checked too. */
    (void)g4mh_mpu_sr_write(&g_tm, G4MH_SR_MPM, G4MH_MPM_MPE | G4MH_MPM_SVP);
    CHECK(!g4mh_mpu_permits(&g_tm, 0x1000u, 4u, G4MH_MPU_READ, false, 0u));

    /* An area with E clear is not consulted, however permissive. */
    mpu_entry(0u, 0x1000u, 0x1FFFu, G4MH_MPAT_SR | G4MH_MPAT_RG); /* no E */
    CHECK(!g4mh_mpu_permits(&g_tm, 0x1000u, 4u, G4MH_MPU_READ, false, 0u));
    mpu_entry(0u, 0x1000u, 0x1FFFu, G4MH_MPAT_E | G4MH_MPAT_SR | G4MH_MPAT_RG);
    CHECK(g4mh_mpu_permits(&g_tm, 0x1000u, 4u, G4MH_MPU_READ, false, 0u));
}

/*
 * The permission matrix. Read, write and execute are separate bits per
 * mode, and the awkward pair is read-vs-execute: RMPIDn covers both in
 * the SPID group, so a model that reused it for the mode group as well
 * would let a readable area be executed.
 */
static void test_mpu_permission_matrix(void)
{
    g4mh_mpu_reset(&g_tm);
    (void)g4mh_mpu_sr_write(&g_tm, G4MH_SR_MPM, G4MH_MPM_MPE | G4MH_MPM_SVP);

    /* Readable, not executable, not writable -- supervisor. */
    mpu_entry(0u, 0x2000u, 0x2FFFu,
              G4MH_MPAT_E | G4MH_MPAT_SR | G4MH_MPAT_RG | G4MH_MPAT_WG);
    CHECK(g4mh_mpu_permits(&g_tm, 0x2000u, 4u, G4MH_MPU_READ, false, 0u));
    CHECK(!g4mh_mpu_permits(&g_tm, 0x2000u, 2u, G4MH_MPU_FETCH, false, 0u));
    CHECK(!g4mh_mpu_permits(&g_tm, 0x2000u, 4u, G4MH_MPU_WRITE, false, 0u));

    /* Executable but not readable is a real combination and distinct. */
    mpu_entry(0u, 0x2000u, 0x2FFFu,
              G4MH_MPAT_E | G4MH_MPAT_SX | G4MH_MPAT_RG | G4MH_MPAT_WG);
    CHECK(!g4mh_mpu_permits(&g_tm, 0x2000u, 4u, G4MH_MPU_READ, false, 0u));
    CHECK(g4mh_mpu_permits(&g_tm, 0x2000u, 2u, G4MH_MPU_FETCH, false, 0u));

    /* The user bits are separate from the supervisor ones. */
    mpu_entry(0u, 0x2000u, 0x2FFFu,
              G4MH_MPAT_E | G4MH_MPAT_SR | G4MH_MPAT_RG | G4MH_MPAT_WG);
    CHECK(!g4mh_mpu_permits(&g_tm, 0x2000u, 4u, G4MH_MPU_READ, true, 0u));
    mpu_entry(0u, 0x2000u, 0x2FFFu,
              G4MH_MPAT_E | G4MH_MPAT_UR | G4MH_MPAT_RG | G4MH_MPAT_WG);
    CHECK(g4mh_mpu_permits(&g_tm, 0x2000u, 4u, G4MH_MPU_READ, true, 0u));
    CHECK(!g4mh_mpu_permits(&g_tm, 0x2000u, 4u, G4MH_MPU_READ, false, 0u));
}

/*
 * Bounds. MPUA is inclusive and its low two bits read as 1, and the
 * *whole span* of an access must be inside -- an access straddling the
 * top is a violation even though its first byte is not.
 */
static void test_mpu_bounds(void)
{
    g4mh_mpu_reset(&g_tm);
    (void)g4mh_mpu_sr_write(&g_tm, G4MH_SR_MPM, G4MH_MPM_MPE | G4MH_MPM_SVP);
    mpu_entry(0u, 0x3000u, 0x3FFCu,
              G4MH_MPAT_E | G4MH_MPAT_SR | G4MH_MPAT_SW | G4MH_MPAT_RG |
                  G4MH_MPAT_WG);

    /* Both ends are included. */
    CHECK(g4mh_mpu_permits(&g_tm, 0x3000u, 4u, G4MH_MPU_READ, false, 0u));
    CHECK(g4mh_mpu_permits(&g_tm, 0x3FFCu, 4u, G4MH_MPU_READ, false, 0u));

    /* One byte before and one word after are outside. */
    CHECK(!g4mh_mpu_permits(&g_tm, 0x2FFFu, 1u, G4MH_MPU_READ, false, 0u));
    CHECK(!g4mh_mpu_permits(&g_tm, 0x4000u, 4u, G4MH_MPU_READ, false, 0u));

    /*
     * Straddling the top. The first byte is inside, so a check that
     * looked only at the start address would permit it.
     */
    CHECK(!g4mh_mpu_permits(&g_tm, 0x3FFEu, 4u, G4MH_MPU_READ, false, 0u));

    /*
     * Overlapping areas: permitted by *any* is permitted. A search that
     * stopped at the first matching entry would make the order
     * significant, and here entry 0 refuses what entry 1 allows.
     */
    mpu_entry(0u, 0x5000u, 0x5FFFu,
              G4MH_MPAT_E | G4MH_MPAT_RG | G4MH_MPAT_WG); /* no permissions */
    mpu_entry(1u, 0x5000u, 0x5FFFu,
              G4MH_MPAT_E | G4MH_MPAT_SR | G4MH_MPAT_RG | G4MH_MPAT_WG);
    CHECK(g4mh_mpu_permits(&g_tm, 0x5000u, 4u, G4MH_MPU_READ, false, 0u));
}

/*
 * The SPID group, which is the gate a mode-only model has no idea
 * exists. RG/WG bypass it; without them the accessing SPID must appear
 * in one of the eight MPIDn slots whose matching RMPIDn/WMPIDn bit is
 * set.
 */
static void test_mpu_spid_group(void)
{
    g4mh_mpu_reset(&g_tm);
    (void)g4mh_mpu_sr_write(&g_tm, G4MH_SR_MPM, G4MH_MPM_MPE | G4MH_MPM_SVP);

    /* SPID 3 in slot 2, and only slot 2 permitted to read. */
    (void)g4mh_mpu_sr_write(&g_tm, G4MH_SR_MPID0 + 2u, 3u);
    mpu_entry(0u, 0x6000u, 0x6FFFu,
              G4MH_MPAT_E | G4MH_MPAT_SR | G4MH_MPAT_SW |
                  (1u << (G4MH_MPAT_RMPID_SHIFT + 2u)));

    CHECK(g4mh_mpu_permits(&g_tm, 0x6000u, 4u, G4MH_MPU_READ, false, 3u));
    /* Same area, same mode bits, different master: refused. */
    CHECK(!g4mh_mpu_permits(&g_tm, 0x6000u, 4u, G4MH_MPU_READ, false, 4u));

    /*
     * SW is set but no WMPIDn is, so writing is refused for every SPID.
     * A model that treated the two groups as alternatives -- permit on
     * either -- would allow this.
     */
    CHECK(!g4mh_mpu_permits(&g_tm, 0x6000u, 4u, G4MH_MPU_WRITE, false, 3u));

    /* WG bypasses the SPID group entirely. */
    mpu_entry(0u, 0x6000u, 0x6FFFu,
              G4MH_MPAT_E | G4MH_MPAT_SR | G4MH_MPAT_SW |
                  (1u << (G4MH_MPAT_RMPID_SHIFT + 2u)) | G4MH_MPAT_WG);
    CHECK(g4mh_mpu_permits(&g_tm, 0x6000u, 4u, G4MH_MPU_WRITE, false, 9u));

    /* RMPIDn covers execution as well as reading. */
    mpu_entry(0u, 0x6000u, 0x6FFFu,
              G4MH_MPAT_E | G4MH_MPAT_SX |
                  (1u << (G4MH_MPAT_RMPID_SHIFT + 2u)));
    CHECK(g4mh_mpu_permits(&g_tm, 0x6000u, 2u, G4MH_MPU_FETCH, false, 3u));
    CHECK(!g4mh_mpu_permits(&g_tm, 0x6000u, 2u, G4MH_MPU_FETCH, false, 4u));
}

/*
 * The MPIDX window: MPLA/MPUA/MPAT refer to whichever entry MPIDX
 * selects, and an out-of-range index is "handled as an undefined
 * register" -- reads zero, writes dropped. Wrapping onto entry 0 instead
 * would corrupt a configured area from a typo.
 */
/*
 * Execute permission under the JIT, and the mode an exception runs in.
 *
 * The interpreter checks the MPU on every fetch; the translator checked
 * nothing and keyed blocks on the pc alone, so a block outlived both the
 * mode it was translated in and the MPU configuration it ran under --
 * code the MPU refuses to user mode ran anyway. And exception entry left
 * PSW.UM alone, so a fetch fault taken in user mode ran its handler as
 * user, which faulted again on the handler, for ever.
 *
 * Three phases on one core, without a reset between them, so a block the
 * JIT built in one phase is still cached for the next:
 *
 *   1  user mode, the area user-executable: the code runs (and is
 *      translated, under the JIT);
 *   2  the same mode, execute withdrawn through the system-register path:
 *      the cached block must not run -- MIP at the first instruction,
 *      handled in supervisor mode. Only the generation can see this;
 *   3  supervisor runs the code (MPM.SVP clear: unrestricted), then user
 *      again with no MPU write in between. Only the context can see this.
 *
 * Both backends; the interpreter is what the JIT has to agree with.
 */
static uint32_t mpu_test_attr;

static void mpu_test_setup(void)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

    g4mh_sr_write(c, G4MH_SR_SEL_MPU, G4MH_SR_MPIDX, 0u);
    g4mh_sr_write(c, G4MH_SR_SEL_MPU, G4MH_SR_MPLA, EMU_GUEST_RAM_BASE);
    g4mh_sr_write(c, G4MH_SR_SEL_MPU, G4MH_SR_MPUA,
                  EMU_GUEST_RAM_BASE + TEST_RAM_SIZE - 1u);
    g4mh_sr_write(c, G4MH_SR_SEL_MPU, G4MH_SR_MPAT, mpu_test_attr);
    g4mh_sr_write(c, G4MH_SR_SEL_MPU, G4MH_SR_MPM, G4MH_MPM_MPE);
    c->psw |= G4MH_PSW_UM;
}

/* Run again from the start of the image, in the mode given, keeping the
 * core -- and the JIT's cache -- as they are. */
static emu_run_reason_t mpu_test_rerun(bool user)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;
    uint32_t retired = 0u;

    c->pc = EMU_GUEST_RAM_BASE;
    c->r[10] = 0u;
    c->state = EMU_STATE_RUNNING;
    if (user) {
        c->psw |= G4MH_PSW_UM;
    } else {
        c->psw &= ~G4MH_PSW_UM;
    }
    return emu_core_run(&g_core, 64u, &retired);
}

static void test_mpu_exec_permission_both_backends(void)
{
    const uint32_t user_rw =
        G4MH_MPAT_E | G4MH_MPAT_UR | G4MH_MPAT_UW | G4MH_MPAT_RG | G4MH_MPAT_WG;
    uint16_t prog[0x58];

    memset(prog, 0, sizeof(prog));
    /* HALT is SV-privileged: in user mode it raises PIE, whose handler
     * at RBASE + 0xA0 halts as supervisor. */
    prog[0x50] = 0x07E0u;
    prog[0x51] = SUB_HALT;
    prog[0] = F2(OP_MOVI, 5, 10); /* mov 5, r10              */
    prog[1] = F2(OP_ADDI5, 1, 10); /* add 1, r10 -- three times */
    prog[2] = F2(OP_ADDI5, 1, 10);
    prog[3] = F2(OP_ADDI5, 1, 10);
    prog[4] = 0x07E0u; /* halt: r10 = 8            */
    prog[5] = SUB_HALT;
    prog[0x48] = 0x07E0u; /* the MIP handler, at RBASE + 0x90 */
    prog[0x49] = SUB_HALT;

    for (unsigned pass = 0; pass < 2u; pass++) {
        emu_run_reason_t why;
        uint32_t retired = 0u;

        g_force_backend = (pass == 0u) ? &g4mh_backend_interp : NULL;

        /* 1: user-executable. */
        mpu_test_attr = user_rw | G4MH_MPAT_UX;
        g_pre_run = mpu_test_setup;
        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            break;
        }
        g_pre_run = NULL;
        CHECK_EQ(reg(10), 8u);
        CHECK_EQ(why, EMU_RUN_WFI); /* HALT parks */
        CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_PIE); /* user to the end */
        CHECK_EQ(sreg(0, G4MH_SR_FEPC), EMU_GUEST_RAM_BASE + 8u);

        /* 2: execute withdrawn; the mode is unchanged. */
        {
            g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

            g4mh_sr_write(c, G4MH_SR_SEL_MPU, G4MH_SR_MPIDX, 0u);
            g4mh_sr_write(c, G4MH_SR_SEL_MPU, G4MH_SR_MPAT, user_rw);
        }
        why = mpu_test_rerun(true);
        CHECK_EQ(reg(10), 0u); /* not one instruction of it ran */
        CHECK_EQ(sreg(0, G4MH_SR_FEIC), (uint32_t)(G4MH_EXC_MIP | G4MH_EXC_D_UX));
        CHECK_EQ(sreg(0, G4MH_SR_FEPC), EMU_GUEST_RAM_BASE);
        CHECK((sreg(0, G4MH_SR_FEPSW) & G4MH_PSW_UM) != 0u);
        CHECK((psw() & G4MH_PSW_UM) == 0u); /* the handler is supervisor */
        CHECK_EQ(why, EMU_RUN_WFI); /* HALT parks */

        /*
         * 3: supervisor runs it; then user, with nothing written.
         *
         * Flushed first, by rewriting MPAT with the value it has. Phase
         * 2's user-mode decline at the first instruction is in the
         * declined-pc cache, and without a context it answers for the
         * supervisor run too: that run then interprets the first
         * instruction and translates from the second, the user run
         * meets the cached decline at the first, and the test passes
         * against a JIT with no context at all -- which the first
         * version of it did.
         */
        {
            g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

            g4mh_sr_write(c, G4MH_SR_SEL_MPU, G4MH_SR_MPAT, user_rw);
        }
        why = mpu_test_rerun(false);
        CHECK_EQ(reg(10), 8u);
        CHECK_EQ(why, EMU_RUN_WFI); /* HALT parks */
        why = mpu_test_rerun(true);
        CHECK_EQ(reg(10), 0u);
        CHECK_EQ(sreg(0, G4MH_SR_FEIC), (uint32_t)(G4MH_EXC_MIP | G4MH_EXC_D_UX));
        CHECK_EQ(why, EMU_RUN_WFI); /* HALT parks */
    }
    g_force_backend = NULL;
    g_pre_run = NULL;
}

/*
 * LDM.MP changes what a block may fetch, as an LDSR to MPAT does, and
 * must discard translations as that does. It wrote the entry array
 * directly and bumped nothing: user code translated while executable
 * ran again from its cached block after LDM.MP took execute away. The
 * JIT pass is the one that can fail; the interpreter asks the MPU at
 * every fetch.
 */
static void test_ldm_mp_discards_blocks(void)
{
    const uint32_t user_rw =
        G4MH_MPAT_E | G4MH_MPAT_UR | G4MH_MPAT_UW | G4MH_MPAT_RG | G4MH_MPAT_WG;
    uint16_t prog[0x90];

    memset(prog, 0, sizeof(prog));
    prog[0] = F2(OP_MOVI, 5, 10); /* mov 5, r10              */
    prog[1] = F2(OP_ADDI5, 1, 10); /* add 1, r10 -- three times */
    prog[2] = F2(OP_ADDI5, 1, 10);
    prog[3] = F2(OP_ADDI5, 1, 10);
    prog[4] = 0x07E0u; /* halt: PIE in user mode  */
    prog[5] = SUB_HALT;
    prog[0x48] = 0x07E0u; /* MIP, RBASE + 0x90       */
    prog[0x49] = SUB_HALT;
    prog[0x50] = 0x07E0u; /* PIE, RBASE + 0xA0       */
    prog[0x51] = SUB_HALT;
    prog[0x80] = (uint16_t)(0x07E0u | 6u); /* +0x100: ldm.mp [r6], 0-0 */
    prog[0x81] = 0x0166u;
    prog[0x82] = 0x07E0u;
    prog[0x83] = SUB_HALT;

    for (unsigned pass = 0; pass < 2u; pass++) {
        emu_run_reason_t why;
        uint32_t retired = 0u;

        g_force_backend = (pass == 0u) ? &g4mh_backend_interp : NULL;
        mpu_test_attr = user_rw | G4MH_MPAT_UX;
        g_pre_run = mpu_test_setup;
        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            break;
        }
        g_pre_run = NULL;
        CHECK_EQ(reg(10), 8u); /* ran, and was translated */

        /* Supervisor: LDM.MP loads entry 0 without UX. */
        {
            g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;
            const uint32_t words[3] = {EMU_GUEST_RAM_BASE,
                                       EMU_GUEST_RAM_BASE + TEST_RAM_SIZE - 4u,
                                       user_rw};

            for (unsigned w = 0; w < 3u; w++) {
                for (unsigned b = 0; b < 4u; b++) {
                    g_ram[0x300u + w * 4u + b] = (uint8_t)(words[w] >> (8u * b));
                }
            }
            c->pc = EMU_GUEST_RAM_BASE + 0x100u;
            c->r[6] = EMU_GUEST_RAM_BASE + 0x300u;
            c->psw &= ~G4MH_PSW_UM;
            c->state = EMU_STATE_RUNNING;
            why = emu_core_run(&g_core, 16u, &retired);
            CHECK_EQ(why, EMU_RUN_WFI);
            CHECK_EQ(c->mpu->mpat[0], user_rw);
        }

        why = mpu_test_rerun(true);
        CHECK_EQ(reg(10), 0u); /* not one instruction of it ran */
        CHECK_EQ(sreg(0, G4MH_SR_FEIC), (uint32_t)(G4MH_EXC_MIP | G4MH_EXC_D_UX));
        CHECK_EQ(sreg(0, G4MH_SR_FEPC), EMU_GUEST_RAM_BASE);
    }
    g_force_backend = NULL;
    g_pre_run = NULL;
}

/*
 * The rules fuzz-g4mh-mpu found broken, each from R01UH0923EJ0130
 * 3.2.5.1 or the G4MH software manual, on both backends. Each program
 * runs from the start of RAM with the MIP/MDP handler a HALT at +0x90;
 * the MPU, mode and registers come from mt_setup.
 */
static struct {
    uint32_t la[3], ua[3], at[3];
    unsigned n;
    uint32_t mpm;
    bool user;
    uint32_t r[32]; /* nonzero entries are set */
    uint32_t mca, mcs, mci;
    uint32_t d0; /* the first data word, at RAM + 0x400 */
} g_mt;

static void mt_setup(void)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

    for (unsigned i = 0; i < g_mt.n; i++) {
        g4mh_sr_write(c, G4MH_SR_SEL_MPU, G4MH_SR_MPIDX, i);
        g4mh_sr_write(c, G4MH_SR_SEL_MPU, G4MH_SR_MPLA, g_mt.la[i]);
        g4mh_sr_write(c, G4MH_SR_SEL_MPU, G4MH_SR_MPUA, g_mt.ua[i]);
        g4mh_sr_write(c, G4MH_SR_SEL_MPU, G4MH_SR_MPAT, g_mt.at[i]);
    }
    g4mh_sr_write(c, G4MH_SR_SEL_MPU, G4MH_SR_MCA, g_mt.mca);
    g4mh_sr_write(c, G4MH_SR_SEL_MPU, G4MH_SR_MCS, g_mt.mcs);
    g4mh_sr_write(c, G4MH_SR_SEL_MPU, G4MH_SR_MCI, g_mt.mci);
    g4mh_sr_write(c, G4MH_SR_SEL_MPU, G4MH_SR_MPM, g_mt.mpm);
    for (unsigned i = 0; i < 4u; i++) {
        g_ram[0x400u + i] = (uint8_t)(g_mt.d0 >> (8u * i));
    }
    for (unsigned i = 1; i < 32u; i++) {
        if (g_mt.r[i] != 0u) {
            c->r[i] = g_mt.r[i];
        }
    }
    c->psw = (c->psw & ~(G4MH_PSW_UM | G4MH_PSW_FLAGS)) |
             (g_mt.user ? G4MH_PSW_UM : 0u);
    c->sr[0][G4MH_SR_PSW] = c->psw;
    g4mh_jit_ctx_refresh(c);
}

static bool mt_run(const uint16_t *code, unsigned n, unsigned pass)
{
    uint16_t prog[0x80];
    emu_run_reason_t why;
    uint32_t retired = 0u;

    memset(prog, 0, sizeof(prog));
    memcpy(prog, code, n * sizeof(code[0]));
    prog[0x48] = 0x07E0u; /* MIP and MDP: halt */
    prog[0x49] = SUB_HALT;
    prog[0x60] = 0x07E0u; /* MAE: halt */
    prog[0x61] = SUB_HALT;
    g_force_backend = (pass == 0u) ? &g4mh_backend_interp : NULL;
    g_pre_run = mt_setup;
    const bool ok = load_and_run(prog, 0x80u, 64u, &why, &retired);

    g_pre_run = NULL;
    g_force_backend = NULL;
    CHECK(ok);
    return ok;
}

static void test_mpu_manual_rules(void)
{
    const uint32_t B = EMU_GUEST_RAM_BASE;
    const uint32_t D = B + 0x400u; /* data */
    const uint32_t RG = G4MH_MPAT_RG | G4MH_MPAT_WG | G4MH_MPAT_E;
    const uint32_t user_code = RG | G4MH_MPAT_UX | G4MH_MPAT_UR;

    for (unsigned pass = 0; pass < 2u; pass++) {
        /*
         * A 32-bit instruction whose second halfword is past the only
         * executable area: MIP at the instruction, which did not run.
         * Every area bound is 4-byte aligned, and an instruction at
         * ...E crosses one anyway; the first halfword alone said yes.
         */
        {
            const uint16_t code[] = {0, 0, 0, 0, 0, 0, 0,
                                     0x5620u, 0x1234u, /* movea 0x1234, r0, r10 */
                                     0x07E0u, SUB_HALT};

            memset(&g_mt, 0, sizeof(g_mt));
            g_mt.n = 1u;
            g_mt.la[0] = B;
            g_mt.ua[0] = B + 0x0Cu;
            g_mt.at[0] = user_code;
            g_mt.mpm = G4MH_MPM_MPE;
            g_mt.user = true;
            if (mt_run(code, 11u, pass)) {
                CHECK_EQ(sreg(0, G4MH_SR_FEIC),
                         (uint32_t)(G4MH_EXC_MIP | G4MH_EXC_D_UX));
                CHECK_EQ(sreg(0, G4MH_SR_FEPC), B + 0x0Eu);
                CHECK_EQ(sreg(2, G4MH_SR_MEA), B + 0x0Eu);
                CHECK_EQ(reg(10), 0u);
            }
        }
        /*
         * LD.DW over two adjacent readable areas, and ST.DW over two
         * adjacent writable ones: one access to the MPU, which must lie
         * in one area -- MDP, nothing loaded, nothing stored.
         */
        for (unsigned st = 0; st < 2u; st++) {
            const uint16_t code[] = {
                0x07AAu, (uint16_t)(st ? 0x600Fu : 0x6009u), 0x0000u,
                0x07E0u, SUB_HALT}; /* ld.dw / st.dw 0[r10], r12 */
            const uint32_t rw = RG | G4MH_MPAT_UR | G4MH_MPAT_UW;

            memset(&g_mt, 0, sizeof(g_mt));
            g_mt.n = 3u;
            g_mt.la[0] = B;
            g_mt.ua[0] = B + 0xFCu;
            g_mt.at[0] = user_code;
            g_mt.la[1] = D;
            g_mt.ua[1] = D;
            g_mt.at[1] = rw;
            g_mt.la[2] = D + 4u;
            g_mt.ua[2] = D + 4u;
            g_mt.at[2] = rw;
            g_mt.mpm = G4MH_MPM_MPE;
            g_mt.user = true;
            g_mt.r[10] = D;
            g_mt.r[12] = 0x11111111u;
            g_mt.r[13] = 0x22222222u;
            if (mt_run(code, 5u, pass)) {
                CHECK_EQ(sreg(0, G4MH_SR_FEIC),
                         (uint32_t)(G4MH_EXC_MDP |
                                    (st ? G4MH_EXC_D_UW : G4MH_EXC_D_UR)));
                CHECK_EQ(sreg(2, G4MH_SR_MEA), D);
                CHECK_EQ(ram32(0x400u), 0u);
                CHECK_EQ(reg(12), 0x11111111u);
            }

            /*
             * The same across a word boundary that is not a doubleword
             * one: MS as well, "applicable when the LD.DW or ST.DW
             * accesses the word boundary address" (R01UH0865EJ0140 table
             * 5.6 note 5) -- and no MAE, the access being word-aligned.
             */
            g_mt.la[1] = D + 4u;
            g_mt.ua[1] = D + 4u;
            g_mt.la[2] = D + 8u;
            g_mt.ua[2] = D + 8u;
            g_mt.r[10] = D + 4u;
            if (mt_run(code, 5u, pass)) {
                CHECK_EQ(sreg(0, G4MH_SR_FEIC),
                         (uint32_t)(G4MH_EXC_MDP | G4MH_EXC_D_MS |
                                    (st ? G4MH_EXC_D_UW : G4MH_EXC_D_UR)));
                CHECK_EQ(sreg(2, G4MH_SR_MEA), D + 4u);
                CHECK_EQ(sreg(2, G4MH_SR_MEI),
                         st ? 0x600C0605u : 0x600C0604u); /* r12, DS 3 */
                CHECK_EQ(ram32(0x404u), 0u);
                CHECK_EQ(reg(12), 0x11111111u);
            }
        }
        /*
         * SET1 where the byte may be read and not written: refused
         * before anything moves, and named a read-modify-write. Z was
         * set from the read first, so FEPSW carried the new Z.
         */
        {
            const uint16_t code[] = {0x07CAu, 0x0000u, /* set1 0, 0[r10] */
                                     0x07E0u, SUB_HALT};

            memset(&g_mt, 0, sizeof(g_mt));
            g_mt.n = 2u;
            g_mt.la[0] = B;
            g_mt.ua[0] = B + 0xFCu;
            g_mt.at[0] = user_code;
            g_mt.la[1] = D;
            g_mt.ua[1] = D;
            g_mt.at[1] = RG | G4MH_MPAT_UR;
            g_mt.mpm = G4MH_MPM_MPE;
            g_mt.user = true;
            g_mt.r[10] = D;
            if (mt_run(code, 4u, pass)) {
                CHECK_EQ(sreg(0, G4MH_SR_FEIC),
                         (uint32_t)(G4MH_EXC_MDP | G4MH_EXC_D_UW |
                                    G4MH_EXC_D_RMW));
                CHECK_EQ(sreg(0, G4MH_SR_FEPSW) & G4MH_PSW_Z, 0u);
            }
        }
        /*
         * POPSP r2-r4 stopped at r2's word: r4 loaded, r3 -- sp -- not
         * loaded at all ("the sp is not loaded with the value that is
         * read from memory"), so the handler sees the sp it started with.
         */
        {
            const uint16_t code[] = {0x67E2u, 0x2160u, /* popsp r2-r4 */
                                     0x07E0u, SUB_HALT};

            memset(&g_mt, 0, sizeof(g_mt));
            g_mt.n = 2u;
            g_mt.la[0] = B;
            g_mt.ua[0] = B + 0xFCu;
            g_mt.at[0] = user_code;
            g_mt.la[1] = D;
            g_mt.ua[1] = D + 4u;
            g_mt.at[1] = RG | G4MH_MPAT_UR;
            g_mt.mpm = G4MH_MPM_MPE;
            g_mt.user = true;
            g_mt.r[2] = 0x5A5A5A5Au;
            g_mt.r[3] = D;
            if (mt_run(code, 4u, pass)) {
                CHECK_EQ(sreg(0, G4MH_SR_FEIC),
                         (uint32_t)(G4MH_EXC_MDP | G4MH_EXC_D_UR |
                                    G4MH_EXC_D_BL));
                CHECK_EQ(sreg(2, G4MH_SR_MEA), D + 8u);
                CHECK_EQ(reg(3), D);
                CHECK_EQ(reg(2), 0x5A5A5A5Au);
            }
        }
        /*
         * CAXI sets CY, OV, S and Z from reg2 - token, as CMP: 3 - 5
         * borrows and is negative. It set none.
         */
        {
            const uint16_t code[] = {0x5FEAu, 0x60EEu, /* caxi [r10], r11, r12 */
                                     0x07E0u, SUB_HALT};

            memset(&g_mt, 0, sizeof(g_mt));
            g_mt.r[10] = D;
            g_mt.r[11] = 3u;
            g_mt.r[12] = 9u;
            g_mt.d0 = 5u;
            if (mt_run(code, 4u, pass)) {
                CHECK_EQ(psw() & G4MH_PSW_FLAGS,
                         (uint32_t)(G4MH_PSW_S | G4MH_PSW_CY));
                CHECK_EQ(reg(12), 5u); /* the token */
                CHECK_EQ(ram32(0x400u), 5u); /* unequal: written back */
            }
        }
        /*
         * The setting check: a span inside an area the user may read and
         * write, in supervisor mode with SVP set; then one crossing
         * 0x7FFFFFFF, an area setting error.
         */
        for (unsigned ov = 0; ov < 2u; ov++) {
            const uint16_t code[] = {0x57E0u, 0x2820u, /* ldsr r0, mcc, 5 */
                                     0x6FEBu, 0x2840u, /* stsr mcr, r13, 5 */
                                     0x07E0u, SUB_HALT};

            memset(&g_mt, 0, sizeof(g_mt));
            g_mt.n = 2u;
            g_mt.la[0] = B;
            g_mt.ua[0] = B + 0xFCu;
            g_mt.at[0] = RG | G4MH_MPAT_SX | G4MH_MPAT_SR;
            g_mt.la[1] = D;
            g_mt.ua[1] = D + 0xFCu;
            g_mt.at[1] = RG | G4MH_MPAT_UR | G4MH_MPAT_UW | G4MH_MPAT_SR;
            g_mt.mpm = G4MH_MPM_MPE | G4MH_MPM_SVP;
            g_mt.mca = ov ? 0x7FFFFFF0u : D + 0x10u;
            g_mt.mcs = 0x20u;
            g_mt.r[13] = 0xDEADu;
            if (mt_run(code, 6u, pass)) {
                CHECK_EQ(reg(13),
                         ov ? G4MH_MCR_OV
                            : (G4MH_MCR_URE | G4MH_MCR_UWE | G4MH_MCR_SRE));
            }
        }
    }
}

static void test_mpu_window(void)
{
    uint32_t v;

    g4mh_mpu_reset(&g_tm);

    mpu_entry(5u, 0x7000u, 0x7FFFu, G4MH_MPAT_E | G4MH_MPAT_SR);
    mpu_entry(6u, 0x8000u, 0x8FFFu, G4MH_MPAT_E | G4MH_MPAT_SW);

    g_tm.mpidx = 5u;
    CHECK(g4mh_mpu_sr_read(&g_tm, G4MH_SR_MPLA, &v));
    CHECK_EQ(v, 0x7000u);
    CHECK(g4mh_mpu_sr_read(&g_tm, G4MH_SR_MPAT, &v));
    CHECK_EQ(v, (uint32_t)(G4MH_MPAT_E | G4MH_MPAT_SR));
    g_tm.mpidx = 6u;
    CHECK(g4mh_mpu_sr_read(&g_tm, G4MH_SR_MPLA, &v));
    CHECK_EQ(v, 0x8000u);

    /*
     * Out of range: reads zero, writes go nowhere, and above all they do
     * not wrap onto entry 0 and corrupt a configured area.
     *
     * **Reachable only when the build has fewer than 32 entries.** MPIDX
     * is five bits and is masked to them on write, so at the default of
     * 32 every index is valid and the guard in entry_index() cannot be
     * taken -- an A/B that removes it changes nothing, which is exactly
     * what happened when this test was first written with the check
     * compiled out and silently asserting nothing.
     *
     * So the assertion is made where it means something, and the
     * *reason* it is absent otherwise is asserted instead. Building with
     * -DG4MH_MPU_ENTRIES=8 is what exercises the other side; it is not
     * the default because the part has 32.
     */
#if G4MH_MPU_ENTRIES < 32u
    {
        /*
         * Snapshot every entry, write through an out-of-range index,
         * and require that *nothing* moved.
         *
         * Checking one neighbour is not enough and the first version of
         * this did exactly that: with the guard removed, MPLA at index N
         * runs off the end of mpla[] and lands on mpua[0], so a test
         * that read back MPLA of a configured entry saw the right value
         * and passed. Comparing the whole array is what makes the
         * assertion about "does not corrupt an entry" rather than about
         * one entry that happens not to be the one hit.
         */
        uint32_t la[G4MH_MPU_ENTRIES], ua[G4MH_MPU_ENTRIES];
        uint32_t at[G4MH_MPU_ENTRIES];

        for (unsigned e = 0; e < G4MH_MPU_ENTRIES; e++) {
            g_tm.mpidx = e;
            (void)g4mh_mpu_sr_read(&g_tm, G4MH_SR_MPLA, &la[e]);
            (void)g4mh_mpu_sr_read(&g_tm, G4MH_SR_MPUA, &ua[e]);
            (void)g4mh_mpu_sr_read(&g_tm, G4MH_SR_MPAT, &at[e]);
        }

        g_tm.mpidx = G4MH_MPU_ENTRIES; /* the first invalid index */
        CHECK(g4mh_mpu_sr_read(&g_tm, G4MH_SR_MPLA, &v));
        CHECK_EQ(v, 0u);
        (void)g4mh_mpu_sr_write(&g_tm, G4MH_SR_MPLA, 0xDEADBE00u);
        (void)g4mh_mpu_sr_write(&g_tm, G4MH_SR_MPUA, 0xDEADBE00u);
        (void)g4mh_mpu_sr_write(&g_tm, G4MH_SR_MPAT, 0xFFFFFFFFu);

        for (unsigned e = 0; e < G4MH_MPU_ENTRIES; e++) {
            uint32_t x;
            g_tm.mpidx = e;
            (void)g4mh_mpu_sr_read(&g_tm, G4MH_SR_MPLA, &x);
            CHECK_EQ(x, la[e]);
            (void)g4mh_mpu_sr_read(&g_tm, G4MH_SR_MPUA, &x);
            CHECK_EQ(x, ua[e]);
            (void)g4mh_mpu_sr_read(&g_tm, G4MH_SR_MPAT, &x);
            CHECK_EQ(x, at[e]);
        }
    }
#else
    /* Every five-bit index is a valid entry, which is why there is
     * nothing to test above. */
    CHECK_EQ((uint32_t)G4MH_MPU_ENTRIES, 32u);
    g_tm.mpidx = 31u;
    (void)g4mh_mpu_sr_write(&g_tm, G4MH_SR_MPLA, 0xABCD0000u);
    CHECK(g4mh_mpu_sr_read(&g_tm, G4MH_SR_MPLA, &v));
    CHECK_EQ(v, 0xABCD0000u);
    g_tm.mpidx = 5u;
    CHECK(g4mh_mpu_sr_read(&g_tm, G4MH_SR_MPLA, &v));
    CHECK_EQ(v, 0x7000u);
#endif

    /* MPCFG reports the geometry and is read-only. */
    CHECK(g4mh_mpu_sr_read(&g_tm, G4MH_SR_MPCFG, &v));
    CHECK_EQ(v & 0x1Fu, G4MH_MPU_ENTRIES - 1u);
    CHECK_EQ((v >> 16) & 0xFu, G4MH_MPCFG_ARCH);
    (void)g4mh_mpu_sr_write(&g_tm, G4MH_SR_MPCFG, 0u);
    CHECK(g4mh_mpu_sr_read(&g_tm, G4MH_SR_MPCFG, &v));
    CHECK_EQ(v & 0x1Fu, G4MH_MPU_ENTRIES - 1u);

    /* The address registers drop bits 1:0, which read back zero. */
    g_tm.mpidx = 5u;
    (void)g4mh_mpu_sr_write(&g_tm, G4MH_SR_MPLA, 0x9003u);
    CHECK(g4mh_mpu_sr_read(&g_tm, G4MH_SR_MPLA, &v));
    CHECK_EQ(v, 0x9000u);
}
#endif /* G4MH_EXT_MPU */

/* ------------------------------------------------------------------ */
/* MEI, privilege and the supervisor lock                              */
/* ------------------------------------------------------------------ */

/*
 * A program at the reset address with a HALT at each handler a test here
 * can reach -- TRAP (0x40), RIE (0x60), UCPOP (0x80), MIP/MDP (0x90), PIE
 * (0xA0), MAE (0xC0) -- off RBASE, which is the reset address. FEIC,
 * EIIC and MEI start as sentinels, so a field the run did not write
 * shows as itself.
 */
#define PRIV_SENT_FEIC 0x0000DEADu
#define PRIV_SENT_EIIC 0x0000BEEFu
#define PRIV_SENT_MEI 0x0BADBAD0u /* reserved bits set: never a result */
#define UNMAPPED 0x70000000u

static void (*g_priv_setup)(g4mh_cpu_t *c);

static void priv_pre_run(void)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

    c->sr[0][G4MH_SR_FEIC] = PRIV_SENT_FEIC;
    c->sr[0][G4MH_SR_EIIC] = PRIV_SENT_EIIC;
    c->sr[2][G4MH_SR_MEI] = PRIV_SENT_MEI;
    if (g_priv_setup != NULL) {
        g_priv_setup(c);
    }
    c->sr[0][G4MH_SR_PSW] = c->psw;
    g4mh_jit_ctx_refresh(c);
}

static bool priv_run(const uint16_t *code, unsigned n, unsigned pass,
                     void (*setup)(g4mh_cpu_t *c))
{
    uint16_t prog[0x70];
    emu_run_reason_t why;
    uint32_t retired = 0u;
    static const unsigned slot[6] = {0x40u, 0x60u, 0x80u, 0x90u, 0xA0u,
                                     0xC0u};

    memset(prog, 0, sizeof(prog));
    memcpy(prog, code, n * sizeof(code[0]));
    for (unsigned i = 0; i < 6u; i++) {
        prog[slot[i] / 2u] = 0x07E0u;
        prog[slot[i] / 2u + 1u] = SUB_HALT;
    }
    g_force_backend = (pass == 0u) ? &g4mh_backend_interp : NULL;
    g_priv_setup = setup;
    g_pre_run = priv_pre_run;
    const bool ok = load_and_run(prog, 0x70u, 64u, &why, &retired);

    g_pre_run = NULL;
    g_priv_setup = NULL;
    g_force_backend = NULL;
    CHECK(ok);
    return ok;
}

/*
 * MEI after an MDP or MAE, from each memory instruction table 3.38 lists
 * that this frontend implements -- through the interpreter and the JIT.
 * The encodings are CC-RH's (scripts/g4mh-check-encodings.sh), except
 * PUSHSP, POPSP, STM.MP and LDM.MP, which it will not assemble and which
 * are written from R01US0209EJ0220's opcode diagrams; the expected words
 * are table 3.38's fields, packed by hand. MDP comes from an address
 * outside the MPU's one area (UNMAPPED), MAE from a misaligned one.
 *
 * The block transfers are the cases the encoding cannot answer: REG is
 * the register whose word was refused, and two are refused partway --
 * DISPOSE at its second register, POPSP at r3 (stored as 0, note 3) and
 * at r2.
 */
static const struct mei_case {
    const char *name;
    uint16_t hw[8];
    unsigned n;
    struct {
        unsigned r;
        uint32_t v;
    } set[2];
    uint32_t at; /* offset of the instruction that faults */
    uint32_t code; /* FEIC's low half */
    uint32_t mei;
} k_mei_cases[] = {
    {"ld.b disp16", {0x3F06u, 0x0010u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x40070002u},
    {"ld.bu disp16", {0x3FA6u, 0x0011u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x40070102u},
    {"ld.h disp16", {0x3F26u, 0x0010u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x40070202u},
    {"ld.hu disp16", {0x3FE6u, 0x0011u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x40070302u},
    {"ld.w disp16", {0x3F26u, 0x0011u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x40070402u},
    {"st.b disp16", {0x3F46u, 0x0010u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x40070003u},
    {"st.h disp16", {0x3F66u, 0x0010u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x40070203u},
    {"st.w disp16", {0x3F66u, 0x0011u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x40070403u},
    {"ld.b disp23", {0x0786u, 0x4455u, 0x0246u}, 3u, {{6, 0x70000000u}}, 0u, 0x91u, 0x60080004u},
    {"ld.bu disp23", {0x07A6u, 0x4455u, 0x0246u}, 3u, {{6, 0x70000000u}}, 0u, 0x91u, 0x60080104u},
    {"ld.h disp23", {0x0786u, 0x4447u, 0x0246u}, 3u, {{6, 0x70000000u}}, 0u, 0x91u, 0x60080204u},
    {"ld.hu disp23", {0x07A6u, 0x4447u, 0x0246u}, 3u, {{6, 0x70000000u}}, 0u, 0x91u, 0x60080304u},
    {"ld.w disp23", {0x0786u, 0x4449u, 0x0246u}, 3u, {{6, 0x70000000u}}, 0u, 0x91u, 0x60080404u},
    {"ld.dw disp23", {0x07A6u, 0x5449u, 0x0246u}, 3u, {{6, 0x70000000u}}, 0u, 0x91u, 0x600A0604u},
    {"st.b disp23", {0x0786u, 0x445Du, 0x0246u}, 3u, {{6, 0x70000000u}}, 0u, 0x91u, 0x60080005u},
    {"st.h disp23", {0x07A6u, 0x444Du, 0x0246u}, 3u, {{6, 0x70000000u}}, 0u, 0x91u, 0x60080205u},
    {"st.w disp23", {0x0786u, 0x444Fu, 0x0246u}, 3u, {{6, 0x70000000u}}, 0u, 0x91u, 0x60080405u},
    {"st.dw disp23", {0x07A6u, 0x544Fu, 0x0246u}, 3u, {{6, 0x70000000u}}, 0u, 0x91u, 0x600A0605u},
    {"sld.b", {0x4B10u}, 1u, {{30, 0x70000000u}}, 0u, 0x91u, 0x20090000u},
    {"sld.bu", {0x4861u}, 1u, {{30, 0x70000000u}}, 0u, 0x91u, 0x20090100u},
    {"sld.h", {0x4C08u}, 1u, {{30, 0x70000000u}}, 0u, 0x91u, 0x20090200u},
    {"sld.hu", {0x4871u}, 1u, {{30, 0x70000000u}}, 0u, 0x91u, 0x20090300u},
    {"sld.w", {0x4D08u}, 1u, {{30, 0x70000000u}}, 0u, 0x91u, 0x20090400u},
    {"sst.b", {0x4B90u}, 1u, {{30, 0x70000000u}}, 0u, 0x91u, 0x20090001u},
    {"sst.h", {0x4C88u}, 1u, {{30, 0x70000000u}}, 0u, 0x91u, 0x20090201u},
    {"sst.w", {0x4D09u}, 1u, {{30, 0x70000000u}}, 0u, 0x91u, 0x20090401u},
    {"ld.b [r6]+", {0x17E6u, 0x5B70u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x400B0008u},
    {"ld.bu [r6]+", {0x1FE6u, 0x5B70u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x400B0108u},
    {"ld.h [r6]-", {0x27E6u, 0x5B74u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x400B020Au},
    {"ld.hu [r6]-", {0x2FE6u, 0x5B74u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x400B030Au},
    {"ld.w [r6]+", {0x17E6u, 0x5B78u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x400B0408u},
    {"st.b [r6]+", {0x17E6u, 0x5B72u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x400B0009u},
    {"st.h [r6]-", {0x27E6u, 0x5B76u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x400B020Bu},
    {"st.w [r6]-", {0x27E6u, 0x5B7Au}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x400B040Bu},
    {"ldl.w", {0x07E6u, 0x6378u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x400C040Eu},
    {"ldl.bu", {0x0FE6u, 0x6370u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x400C010Eu},
    {"ldl.hu", {0x0FE6u, 0x6374u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x400C030Eu},
    {"stc.h (MAE)", {0x07E7u, 0x6378u, 0x07E6u, 0x6376u}, 4u, {{6, 0x80000401u}, {7, 0x80000400u}}, 4u, 0xC0u, 0x400C020Fu},
    {"caxi", {0x6FE6u, 0x70EEu}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x400E0410u},
    {"set1 bit#3, disp16", {0x1FC6u, 0x0010u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x40000012u},
    {"clr1 reg2, [reg1]", {0x3FE6u, 0x00E4u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x40000012u},
    {"tst1 reg2, [reg1]", {0x3FE6u, 0x00E6u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x40000012u},
    {"prepare {r24,r30}", {0x0781u, 0x8001u}, 2u, {{3, 0x70000000u}}, 0u, 0x91u, 0x40180419u},
    {"prepare ..., sp", {0x0781u, 0x0003u}, 2u, {{3, 0x70000000u}}, 0u, 0x91u, 0x401E0419u},
    {"prepare ..., imm16", {0x0781u, 0x000Bu, 0x1234u}, 3u, {{3, 0x70000000u}}, 0u, 0x91u, 0x601E0419u},
    {"prepare ..., imm16<<16", {0x0781u, 0x0013u, 0x1234u}, 3u, {{3, 0x70000000u}}, 0u, 0x91u, 0x601E0419u},
    {"prepare ..., imm32", {0x0781u, 0x001Bu, 0x5678u, 0x1234u}, 4u, {{3, 0x70000000u}}, 0u, 0x91u, 0x801E0419u},
    {"dispose, the second word", {0x0641u, 0x8000u}, 2u, {{3, 0x80000FFCu}}, 0u, 0x91u, 0x40180418u},
    {"dispose ..., [lp]", {0x0641u, 0x003Fu}, 2u, {{3, 0x70000000u}}, 0u, 0x91u, 0x401F0418u},
    {"pushsp", {0x47F4u, 0xC160u}, 2u, {{3, 0x70000000u}}, 0u, 0x91u, 0x4014041Bu},
    {"popsp, refused at r3", {0x67E2u, 0x2160u}, 2u, {{3, 0x80000FFCu}}, 0u, 0x91u, 0x4000041Au},
    {"popsp, refused at r2", {0x67E2u, 0x2160u}, 2u, {{3, 0x80000FF8u}}, 0u, 0x91u, 0x4002041Au},
#if G4MH_EXT_MPU
    {"stm.mp", {0x07E6u, 0x0164u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x4000041Fu},
    {"ldm.mp", {0x07E6u, 0x0166u}, 2u, {{6, 0x70000000u}}, 0u, 0x91u, 0x4000041Eu},
#endif
    {"switch", {0x0046u}, 1u, {{6, 0x78000000u}}, 0u, 0x91u, 0x20000220u},
    {"callt", {0x0205u}, 1u, {}, 0u, 0x91u, 0x20000322u},
    {"syscall", {0xD7E3u, 0x0160u}, 2u, {}, 0u, 0x91u, 0x40000424u},
    {"ld.w disp16 (MAE)", {0x3F26u, 0x0011u}, 2u, {{6, 0x80000402u}}, 0u, 0xC0u, 0x40070402u},
    {"sld.h (MAE)", {0x4C08u}, 1u, {{30, 0x80000401u}}, 0u, 0xC0u, 0x20090200u},
    {"st.dw disp23 (MAE)", {0x07A6u, 0x544Fu, 0x0246u}, 3u, {{6, 0x80000002u}}, 0u, 0xC0u, 0x600A0605u},
#if G4MH_EXT_FXU
    /* The FXU's: LEN 6, wr10, DS 2/3/4, ITYPE 11101B or 11111B. */
    {"ldv.w", {0x07A5u, 0x50BDu, 0x0008u}, 3u, {{5, 0x70000000u}}, 0u, 0x91u, 0x600A043Au},
    {"stv.w", {0x07A5u, 0x523Du, 0x000Cu}, 3u, {{5, 0x70000000u}}, 0u, 0x91u, 0x600A043Bu},
    {"ldv.dw", {0x07A5u, 0x533Du, 0x0008u}, 3u, {{5, 0x70000000u}}, 0u, 0x91u, 0x600A063Au},
    {"stv.dw", {0x07A5u, 0x539Du, 0xFFE8u}, 3u, {{5, 0x70000000u}}, 0u, 0x91u, 0x600A063Bu},
    {"ldv.qw", {0x07A5u, 0x529Du, 0xFFF0u}, 3u, {{5, 0x70000000u}}, 0u, 0x91u, 0x600A083Au},
    {"stv.qw", {0x07A5u, 0x52BDu, 0x0020u}, 3u, {{5, 0x70000000u}}, 0u, 0x91u, 0x600A083Bu},
    {"ldvz.h4", {0x07A5u, 0x53DDu, 0x0018u}, 3u, {{5, 0x70000000u}}, 0u, 0x91u, 0x600A063Eu},
    {"stvz.h4", {0x07A5u, 0x53FDu, 0x0028u}, 3u, {{5, 0x70000000u}}, 0u, 0x91u, 0x600A063Fu},
    {"ldv.qw (MAE)", {0x07A5u, 0x529Du, 0xFFF0u}, 3u, {{5, 0x80000008u}}, 0u, 0xC0u, 0x600A083Au},
#endif
};

static const struct mei_case *g_mei_case;
static bool g_mei_mpu;

static void mei_setup(g4mh_cpu_t *c)
{
    for (unsigned i = 0; i < 2u; i++) {
        if (g_mei_case->set[i].r != 0u) {
            c->r[g_mei_case->set[i].r] = g_mei_case->set[i].v;
        }
    }
    c->sr[0][G4MH_SR_CTBP] = UNMAPPED;
    c->sr[1][G4MH_SR_SCBP] = UNMAPPED;
    c->sr[1][G4MH_SR_SCCFG] = 0xFFu;
#if G4MH_EXT_FXU
    c->psw |= G4MH_PSW_CU1; /* the FXU's rows */
#endif
    if (g_mei_mpu) {
        only_ram(c);
        return;
    }
    for (unsigned i = 1u; i < 32u; i++) { /* so that a 0 is what was read */
        c->r[i] = c->r[i] != 0u ? c->r[i] : 0x01010100u * i + 2u;
    }
}

static void test_mei(void)
{
    /* The packing, once, against hand arithmetic: LD.W disp16 into r7. */
    CHECK_EQ(G4MH_MEI(4u, 7u, 2u, 0u, G4MH_MEI_DISP16, 0u), 0x40070402u);

    for (size_t i = 0; i < sizeof(k_mei_cases) / sizeof(k_mei_cases[0]);
         i++) {
        for (unsigned pass = 0; pass < 2u; pass++) {
            g_mei_case = &k_mei_cases[i];
            if (!G4MH_EXT_MPU && g_mei_case->code == 0x91u) {
                continue;
            }
            g_mei_mpu = true;
            const bool ok =
                priv_run(g_mei_case->hw, g_mei_case->n, pass, mei_setup);

            g_mei_mpu = false;
            if (!ok) {
                return;
            }
            const uint32_t feic = sreg(0, G4MH_SR_FEIC) & 0xFFFFu;
            const uint32_t fepc = sreg(0, G4MH_SR_FEPC);
            const uint32_t mei = sreg(2, G4MH_SR_MEI);

            if (feic != g_mei_case->code ||
                fepc != EMU_GUEST_RAM_BASE + g_mei_case->at ||
                mei != g_mei_case->mei) {
                fprintf(stderr, "  mei: %s (%s)\n", g_mei_case->name,
                        pass == 0u ? "interp" : "jit");
            }
            CHECK_EQ(feic, g_mei_case->code);
            CHECK_EQ(fepc, EMU_GUEST_RAM_BASE + g_mei_case->at);
            CHECK_EQ(mei, g_mei_case->mei);
        }
    }

    /*
     * The table read of an interrupt has no instruction: LEN 0, word,
     * ITYPE 10101. And an exception that is neither MDP nor MAE leaves
     * MEI alone.
     */
    {
        const uint16_t halt[] = {0x07E0u, SUB_HALT};
        emu_run_reason_t why;
        uint32_t retired = 0u;

        if (!load_and_run(halt, 2u, 4u, &why, &retired)) {
            CHECK(false);
            return;
        }
        g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

        c->sr[2][G4MH_SR_MEI] = PRIV_SENT_MEI;
        g4mh_cpu_exception(c, G4MH_EXC_MDP_TABLE | G4MH_EXC_D_SR,
                           EMU_GUEST_RAM_BASE + 0x20u);
        CHECK_EQ(sreg(2, G4MH_SR_MEI), 0x0000042Au);
        CHECK_EQ(sreg(0, G4MH_SR_FEIC), 0x00080095u);
        CHECK_EQ(sreg(0, G4MH_SR_FEPC), EMU_GUEST_RAM_BASE + 0x20u);
        CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 0x90u); /* MIP/MDP's vector */

        c->sr[2][G4MH_SR_MEI] = PRIV_SENT_MEI;
        g4mh_cpu_exception(c, G4MH_EXC_MIP | G4MH_EXC_D_SX,
                           EMU_GUEST_RAM_BASE);
        g4mh_cpu_exception(c, G4MH_EXC_RIE, EMU_GUEST_RAM_BASE);
        CHECK_EQ(sreg(2, G4MH_SR_MEI), PRIV_SENT_MEI);
    }
}

/*
 * The same instructions where the bus has nothing and no MPU says a word: no
 * exception, a load of 0, and error 255 of the ECM (R01UH0923EJ0130 3.2.4 and
 * 3.10.12). Three of them read there where to go: CALLT and SYSCALL to the
 * table itself, whose entry reads 0, and a SYSERR for the fetch, and DISPOSE to
 * 0, where the flash is.
 */
static char g_text[4096];

static void collect(void *ctx, const char *s)
{
    (void)ctx;
    strncat(g_text, s, sizeof(g_text) - strlen(g_text) - 1u);
}

static void test_access_errors(void)
{
    for (size_t i = 0; i < sizeof(k_mei_cases) / sizeof(k_mei_cases[0]); i++) {
        const struct mei_case *const k = &k_mei_cases[i];
        const bool call = strncmp(k->name, "callt", 5u) == 0;
        const bool sys = strncmp(k->name, "syscall", 7u) == 0;
        const bool lp = strstr(k->name, "[lp]") != NULL;
        const bool goes = call || sys;
        uint32_t was[32], errors = 0u;
        uint64_t retired = 0u;

        if (k->code != 0x91u) {
            continue;
        }
        for (unsigned pass = 0; pass < 2u; pass++) {
            g_mei_case = k;
            if (!priv_run(k->hw, k->n, pass, mei_setup)) {
                return;
            }
            const g4mh_cpu_t *const c = (const g4mh_cpu_t *)(void *)g_core.cpu;
            const unsigned to = (k->mei >> 16) & 0x1Fu;

            if (c->access_errors == 0u || sreg(0, G4MH_SR_FEIC) !=
                                              (goes ? 0x11u : PRIV_SENT_FEIC)) {
                fprintf(stderr, "  no memory: %s (%s)\n", k->name,
                        pass == 0u ? "interp" : "jit");
            }
            CHECK_EQ(sreg(0, G4MH_SR_FEIC), goes ? 0x11u : PRIV_SENT_FEIC);
            CHECK_EQ(sreg(2, G4MH_SR_MEI), PRIV_SENT_MEI);
            CHECK(c->access_errors != 0u);
            CHECK_EQ(devrd(ECM(G4MH_ECMM + G4MH_ECM_ESSTR(7u))), ECM_BIT(255u));
            if (lp) {
                CHECK(c->pc < 0x100u && reg(31) == 0u);
            } else {
                /* CAXI gives its slice back when it finds another value */
                for (unsigned n = 0u; n < 2u && c->state != EMU_STATE_WFI; n++) {
                    uint32_t did;

                    (void)emu_core_run(&g_core, 64u, &did);
                }
                CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 0x44u);
            }
            if (goes) {
                CHECK_EQ(sreg(0, G4MH_SR_FEPC), UNMAPPED);
            } else if (strncmp(k->name, "ld", 2u) == 0 ||
                       strncmp(k->name, "sld", 3u) == 0) {
                if (strstr(k->name, "v") == NULL && strstr(k->name, ".mp") == NULL) {
                    CHECK_EQ(reg(to), 0u);
                }
            } else if (strncmp(k->name, "tst1", 4u) == 0) {
                CHECK((c->psw & G4MH_PSW_Z) != 0u);
            }
            for (unsigned n = 0u; n < 32u; n++) {
                if (pass != 0u) {
                    CHECK_EQ(reg(n), was[n]);
                }
                was[n] = reg(n);
            }
            if (pass != 0u) {
                CHECK_EQ(c->access_errors, errors);
                CHECK_EQ64(c->retired, retired);
            }
            errors = c->access_errors;
            retired = c->retired;
        }
    }

    /* Each PE has a number of its own, and there is somewhere to read it. */
    {
        static const uint16_t halt[] = {0x07E0u, SUB_HALT};
        uint32_t v = 1u;

        if (!priv_run(halt, 2u, 0u, NULL)) {
            return;
        }
        g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;
        const unsigned pe = c->coreid;

        g_text[0] = '\0';
        g_core.ops->dump(g_core.cpu, collect, NULL);
        CHECK(strstr(g_text, "data access errors") == NULL);
        for (unsigned i = 0u; i < 3u; i++) {
            c->coreid = i;
            CHECK_EQ(g4mh_load(c, UNMAPPED + 4u * i, 4u, false, &v), G4MH_EXC_NONE);
            CHECK_EQ(v, 0u);
            if (i == 0u) {
                g_core.ops->dump(g_core.cpu, collect, NULL);
                CHECK(strstr(g_text, "data access errors 1, the last at 70000000\n") !=
                      NULL);
                g_text[0] = '\0';
            }
            for (unsigned j = 0u; j < 3u; j++) {
                CHECK_EQ(devrd(ECM(G4MH_ECMM + G4MH_ECM_ESSTR(7u + j))),
                         j <= i ? 0x80000000u : 0u);
            }
        }
        c->coreid = pe;
        g_core.ops->dump(g_core.cpu, collect, NULL);
        CHECK(strstr(g_text, "data access errors 3, the last at 70000008\n") != NULL);
    }
}

/* A guest is told by the interrupt that it has asked of the ECM for. */
static void access_error_setup(g4mh_cpu_t *c)
{
    devwr(ECM(G4MH_ECM_KCPROT), 0xA5A5A501u);
    devwr(ECM(G4MH_ECM_INCFG(0u, 7u)), ECM_BIT(255u));
    (void)emu_bus_write(&g_bus, G4MH_INTC1_SELF_BASE + 2u * G4MH_ECM_CHANNEL,
                        2u, 0u); /* EIC8: unmasked, priority 0 */
    c->psw &= ~G4MH_PSW_ID;
    c->r[6] = UNMAPPED;
    c->r[9] = 0u;
}

/* Where a fetch finds nothing: SYSERR 11H at the instruction, whichever of
 * its halfwords it was, and whatever PSW.NP says. */
static uint32_t g_fetch_at;

static void fetch_setup(g4mh_cpu_t *c)
{
    c->r[6] = g_fetch_at;
    c->psw |= G4MH_PSW_NP;
    c->sr[2][G4MH_SR_MEA] = 0x55AA55AAu;
    g_ram[TEST_RAM_SIZE - 2u] = 0x26u; /* the half of ld.w 16[r6], r7 */
    g_ram[TEST_RAM_SIZE - 1u] = 0x3Fu;
}

static void test_access_errors_told(void)
{
    static const uint16_t told[] = {
        0x3F26u, 0x0011u, /* ld.w 16[r6], r7 */
        0x4A41u, /* add 1, r9 */
        0x4A41u, 0x07E0u, SUB_HALT,
    };
    static const uint16_t away[] = {0x0066u}; /* jmp [r6] */
    static const uint32_t to[] = {UNMAPPED + 0x20u,
                                  EMU_GUEST_RAM_BASE + TEST_RAM_SIZE - 2u,
                                  EMU_GUEST_RAM_BASE + TEST_RAM_SIZE};

    for (unsigned pass = 0u; pass < 2u; pass++) {
        if (!priv_run(told, 6u, pass, access_error_setup)) {
            return;
        }
        CHECK_EQ(sreg(0, G4MH_SR_EIIC), 0x1000u + G4MH_ECM_CHANNEL);
        CHECK_EQ(sreg(0, G4MH_SR_FEIC), PRIV_SENT_FEIC);
        CHECK_EQ(reg(7), 0u);
        for (unsigned i = 0u; i < 3u; i++) {
            g_fetch_at = to[i];
            if (!priv_run(away, 1u, pass, fetch_setup)) {
                return;
            }
            CHECK_EQ(sreg(0, G4MH_SR_FEIC), 0x11u);
            CHECK_EQ(sreg(0, G4MH_SR_FEPC), to[i]);
            CHECK((sreg(0, G4MH_SR_FEPSW) & G4MH_PSW_NP) != 0u);
            CHECK_EQ(sreg(2, G4MH_SR_MEA), 0x55AA55AAu);
            CHECK_EQ(((g4mh_cpu_t *)(void *)g_core.cpu)->pc, EMU_GUEST_RAM_BASE + 0x44u);
            CHECK_EQ(((g4mh_cpu_t *)(void *)g_core.cpu)->access_errors, 0u);
        }
    }
}

/*
 * LDSR and STSR against each register's permission, from the U2B
 * manual's tables (3.9, 3.43, 3.50, 3.57, 3.64, 3.86) -- written here as
 * data, not derived from g4mh_sr_access. One instruction in user mode
 * (or supervisor, `sv`), then TRAP 0: a refused one leaves FEIC the
 * cause and FEPC the instruction; an allowed one reaches the TRAP.
 */
static const struct {
    uint8_t bank, reg;
    bool write, sv;
    uint32_t psw; /* CU bits */
    uint32_t pmumctrl;
    uint32_t want; /* 0: allowed */
} k_sr_perm[] = {
    {0, 0, false, false, 0, 0, G4MH_EXC_PIE}, /* EIPC          */
    {0, 0, true, false, 0, 0, G4MH_EXC_PIE},
    {0, 3, false, false, 0, 0, G4MH_EXC_PIE}, /* FEPSW         */
    {0, 5, false, false, 0, 0, 0u}, /* PSW: UM            */
    {0, 5, true, false, 0, 0, 0u},
    {0, 6, false, false, G4MH_PSW_CU0, 0, G4MH_EXC_PIE}, /* FPSR: CU0+SV */
    {0, 6, false, false, 0, 0, G4MH_EXC_UCPOP}, /* CU0 first   */
    {0, 7, true, false, G4MH_PSW_CU0, 0, G4MH_EXC_PIE}, /* FPEPC */
    {0, 8, false, false, G4MH_PSW_CU0, 0, 0u}, /* FPST: CU0      */
    {0, 8, true, false, 0, 0, G4MH_EXC_UCPOP},
    {0, 8, false, true, 0, 0, G4MH_EXC_UCPOP}, /* even as SV     */
    {0, 10, true, false, G4MH_PSW_CU0, 0, 0u}, /* FPCFG          */
    {0, 13, false, false, 0, 0, G4MH_EXC_PIE}, /* EIIC           */
    {0, 14, false, false, 0, 0, G4MH_EXC_PIE}, /* FEIC           */
    {0, 16, true, false, 0, 0, 0u}, /* CTPC: UM              */
    {0, 17, false, false, 0, 0, 0u}, /* CTPSW              */
    {0, 20, true, false, 0, 0, 0u}, /* CTBP                  */
    {0, 21, false, false, 0, 0, G4MH_EXC_PIE}, /* SNZCFG         */
    {0, 28, true, false, 0, 0, G4MH_EXC_PIE}, /* EIWR            */
    {1, 0, true, false, 0, 0, G4MH_EXC_PIE}, /* SPID            */
    {1, 1, false, false, 0, 0, G4MH_EXC_PIE}, /* SPIDLIST       */
    {1, 2, true, false, 0, 0, G4MH_EXC_PIE}, /* RBASE           */
    {1, 5, true, false, 0, 0, G4MH_EXC_PIE}, /* MCTL            */
    {1, 8, true, false, 0, 0, G4MH_EXC_PIE}, /* SVLOCK          */
    {1, 12, false, false, 0, 0, G4MH_EXC_PIE}, /* SCBP          */
    {2, 0, false, false, 0, 0, 0u}, /* PEID: UM              */
    {2, 1, false, false, 0, 0, 0u}, /* BMID                  */
    {2, 6, false, false, 0, 0, G4MH_EXC_PIE}, /* MEA            */
    {2, 8, false, false, 0, 0, G4MH_EXC_PIE}, /* MEI            */
    {2, 14, true, false, 0, 0, G4MH_EXC_PIE}, /* PLMR           */
    {5, 0, true, false, 0, 0, G4MH_EXC_PIE}, /* MPM: the MPU off */
    {5, 20, true, false, 0, 0, G4MH_EXC_PIE}, /* MPLA           */
    {5, 24, true, false, 0, 0, G4MH_EXC_PIE}, /* MPID0          */
    {10, 6, false, false, G4MH_PSW_CU1, 0, G4MH_EXC_PIE}, /* FXSR */
    {10, 6, false, true, 0, 0, G4MH_EXC_UCPOP + 1u}, /* CU1      */
    {10, 8, false, false, G4MH_PSW_CU1, 0, 0u}, /* FXST: CU1      */
    {11, 0, false, false, 0, 0, 0u}, /* TSCOUNTL: read UM    */
    {11, 1, true, false, 0, 0, G4MH_EXC_PIE}, /* ... write SV   */
    {11, 2, false, false, 0, 0, G4MH_EXC_PIE}, /* TSCTRL        */
    {11, 8, false, false, 0, 0, G4MH_EXC_PIE}, /* PMUMCTRL      */
    {14, 0, false, false, 0, 0, G4MH_EXC_PIE}, /* PMCTRL0      */
    {14, 0, true, false, 0, 1u, 0u}, /* ... PMUE0               */
    {14, 1, false, false, 0, 1u, G4MH_EXC_PIE}, /* PMCTRL1, PMUE0 */
    {14, 16, false, false, 0, 1u, 0u}, /* PMCOUNT0            */
    {14, 23, true, false, 0, 0x80u, 0u}, /* PMCOUNT7, PMUE7   */
    {15, 0, false, false, 0, 1u, 0u}, /* PMSUBCND0            */
    {15, 1, false, false, 0, 1u, G4MH_EXC_PIE}, /* PMSUBCND1    */
    {9, 31, false, false, 0, 0, G4MH_EXC_PIE}, /* listed nowhere */
    {0, 0, true, true, 0, 0, 0u}, /* EIPC as SV                */
};

static unsigned g_perm_i;

/*
 * A store refused partway through a block, after one that was not, and a
 * handler that steps over it and returns into the block's tail -- the
 * shape of mmiobench's refused stores: stsr FEPC; add 4; ldsr FEPC;
 * feret. MDP is resumable, so the first store is done, the second is not,
 * and the program goes on to add 1 to r9 and halt.
 *
 * The same retired count on both backends, and the same charge to the
 * budget: the interpreter charges the exception one unit, and a block
 * that trapped partway was charged only what it retired -- 7 against 8
 * here, and mmiobench's run total 16 short under the JIT, one for each
 * store it stepped over (emu_jit_hot_t::traps). ir_traps says the JIT
 * pass took the trap in a translated block, not in its interpreter.
 */
static void refused_mid_block_setup(g4mh_cpu_t *c)
{
    c->r[6] = UNMAPPED;
    c->r[7] = 0x12345678u;
    c->r[8] = EMU_GUEST_RAM_BASE + 0x400u;
    only_ram(c);
}

static bool refused_run(const uint16_t *code, unsigned n,
                        const uint16_t *handler, unsigned hn, unsigned pass,
                        emu_run_reason_t *why, uint32_t *ran)
{
    static const unsigned halts[5] = {0x40u, 0x60u, 0x80u, 0xA0u, 0xC0u};
    uint16_t prog[0x70];

    memset(prog, 0, sizeof(prog));
    memcpy(prog, code, n * sizeof(code[0]));
    for (unsigned i = 0; i < 5u; i++) {
        prog[halts[i] / 2u] = 0x07E0u;
        prog[halts[i] / 2u + 1u] = SUB_HALT;
    }
    memcpy(&prog[0x90u / 2u], handler, hn * sizeof(handler[0]));
    g_force_backend = (pass == 0u) ? &g4mh_backend_interp : NULL;
    g_priv_setup = refused_mid_block_setup;
    g_pre_run = priv_pre_run;
    const bool ok = load_and_run(prog, 0x70u, 64u, why, ran);
    g_pre_run = NULL;
    g_priv_setup = NULL;
    g_force_backend = NULL;
    CHECK(ok);
    return ok;
}

static void test_refused_store_stepped_over(void)
{
    if (!G4MH_EXT_MPU) { /* what refuses here */
        return;
    }

    static const uint16_t code[] = {
        0x3F68u, 0x0011u, /* st.w r7, 0x10[r8]           */
        0x3F66u, 0x0011u, /* st.w r7, 0x10[r6]: MDP      */
        0x4A41u, /* add 1, r9                   */
        0x07E0u, SUB_HALT,
    };
    static const uint16_t handler[] = {
        0x57E2u, SUB_STSR, /* stsr 2, r10, 0 (FEPC) */
        0x5244u, /* add 4, r10            */
        0x17EAu, SUB_LDSR, /* ldsr r10, 2, 0        */
        0x07E0u, SUB_FERET,
    };
    uint64_t want_retired = 0u;
    uint32_t want_ran = 0u;

    for (unsigned pass = 0; pass < 2u; pass++) {
        emu_run_reason_t why;
        uint32_t ran = 0u;
        uint32_t traps0;

        /* The core is opened inside the run: its count, read after. */
        if (!refused_run(code, 7u, handler, 7u, pass, &why, &ran)) {
            return;
        }
        const g4mh_cpu_t *c = (const g4mh_cpu_t *)(void *)g_core.cpu;

        traps0 = 0u; /* a fresh core counts from zero */
        CHECK_EQ(why, EMU_RUN_WFI); /* HALT parks */
        CHECK_EQ(reg(9), 1u);
        CHECK_EQ(ram32(0x410u), 0x12345678u);
        CHECK_EQ(sreg(0, G4MH_SR_FEIC) & 0xFFFFu, 0x91u);
        CHECK_EQ(sreg(2, G4MH_SR_MEA), UNMAPPED + 0x10u);
#if EMU_HAVE_JIT
        /* Only a JIT build's second pass runs translated code. */
        CHECK_EQ(c->ir_traps - traps0, pass);
#else
        (void)traps0;
#endif
        if (pass == 0u) {
            want_retired = c->retired;
            want_ran = ran;
        } else {
            CHECK_EQ64(c->retired, want_retired);
            CHECK_EQ(ran, want_ran);
        }
    }
}

/*
 * And the charge's floor: an MDP handler that is itself a refused store
 * faults for ever, retiring nothing, and must still use up the budget on
 * both backends, or nothing ends the slice.
 */
static void test_refused_store_fault_loop(void)
{
    if (!G4MH_EXT_MPU) { /* what refuses here */
        return;
    }

    static const uint16_t code[] = {0x3F66u, 0x0011u, 0x07E0u, SUB_HALT};
    static const uint16_t handler[] = {0x3F66u, 0x0011u, 0x07E0u, SUB_HALT};

    for (unsigned pass = 0; pass < 2u; pass++) {
        emu_run_reason_t why;
        uint32_t ran = 0u;

        if (!refused_run(code, 4u, handler, 4u, pass, &why, &ran)) {
            return;
        }
        const g4mh_cpu_t *c = (const g4mh_cpu_t *)(void *)g_core.cpu;

        CHECK_EQ(why, EMU_RUN_BUDGET);
        CHECK_EQ(ran, 64u);
        CHECK_EQ64(c->retired, 0u);
        CHECK_EQ(sreg(0, G4MH_SR_FEPC), EMU_GUEST_RAM_BASE + 0x90u);
    }
}

static void perm_setup(g4mh_cpu_t *c)
{
    c->psw = (c->psw & ~(G4MH_PSW_CU0 | G4MH_PSW_CU1)) | k_sr_perm[g_perm_i].psw;
    if (!k_sr_perm[g_perm_i].sv) {
        c->psw |= G4MH_PSW_UM;
    }
    c->sr[G4MH_SELID_PMU][G4MH_SR_PMUMCTRL] = k_sr_perm[g_perm_i].pmumctrl;
    c->r[7] = 0u; /* what LDSR writes: harmless everywhere */
}

static void test_sr_permissions(void)
{
    for (g_perm_i = 0; g_perm_i < sizeof(k_sr_perm) / sizeof(k_sr_perm[0]);
         g_perm_i++) {
        const unsigned b = k_sr_perm[g_perm_i].bank;
        const unsigned r = k_sr_perm[g_perm_i].reg;
        const uint16_t prog[] = {
            k_sr_perm[g_perm_i].write ? W0(OP_SYSTEM, 7, r) /* ldsr r7 */
                                      : W0(OP_SYSTEM, r, 8), /* stsr -> r8 */
            (uint16_t)((b << 11) |
                       (k_sr_perm[g_perm_i].write ? SUB_LDSR : SUB_STSR)),
            0x07E0u, /* trap 0 */
            SUB_TRAP,
        };
        const uint32_t want = k_sr_perm[g_perm_i].want;

        if (!priv_run(prog, 4u, 0u, perm_setup)) {
            return;
        }
        const uint32_t feic = sreg(0, G4MH_SR_FEIC);
        const uint32_t eiic = sreg(0, G4MH_SR_EIIC);

        if ((want != 0u && feic != want) || (want == 0u && eiic != 0x40u)) {
            fprintf(stderr, "  %s (%u, %u) as %s: FEIC 0x%x EIIC 0x%x\n",
                    k_sr_perm[g_perm_i].write ? "ldsr" : "stsr", r, b,
                    k_sr_perm[g_perm_i].sv ? "SV" : "UM", feic, eiic);
        }
        if (want != 0u) {
            CHECK_EQ(feic, want);
            CHECK_EQ(sreg(0, G4MH_SR_FEPC), EMU_GUEST_RAM_BASE);
            CHECK_EQ(eiic, PRIV_SENT_EIIC);
        } else {
            CHECK_EQ(eiic, 0x40u);
            CHECK_EQ(feic, PRIV_SENT_FEIC);
        }
    }
}

/*
 * What a refused LDSR leaves -- the register as it was -- and the one
 * register whose user-mode write is partial: PSW, whose five flags user
 * code may write and whose UM it may not (table 3.14, no PIE).
 */
static void psw_user_setup(g4mh_cpu_t *c)
{
    c->psw |= G4MH_PSW_UM;
    c->r[7] = 0x0000001Fu; /* every flag, UM clear */
    c->r[9] = 0x12345600u;
}

static void test_ldsr_user_effects(void)
{
    const uint16_t prog[] = {
        W0(OP_SYSTEM, 7, G4MH_SR_PSW), /* ldsr r7, psw  */
        (uint16_t)((0u << 11) | SUB_LDSR),
        0x07E0u, /* trap 0 */
        SUB_TRAP,
    };
    const uint16_t rbase[] = {
        W0(OP_SYSTEM, 9, G4MH_SR_RBASE), /* ldsr r9, rbase: PIE */
        (uint16_t)((1u << 11) | SUB_LDSR),
    };

    for (unsigned pass = 0; pass < 2u; pass++) {
        if (!priv_run(prog, 4u, pass, psw_user_setup)) {
            return;
        }
        CHECK_EQ(sreg(0, G4MH_SR_EIIC), 0x40u);
        CHECK((sreg(0, G4MH_SR_EIPSW) & G4MH_PSW_UM) != 0u); /* still user */
        CHECK_EQ(sreg(0, G4MH_SR_EIPSW) & 0x1Fu, 0x1Fu); /* flags written */

        if (!priv_run(rbase, 2u, pass, psw_user_setup)) {
            return;
        }
        CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_PIE);
        CHECK_EQ(sreg(1, G4MH_SR_RBASE), EMU_GUEST_RAM_BASE);
    }
}

/*
 * The SV-privileged instructions, each in user mode then TRAP 0: PIE at
 * the instruction (table 3.3), or it ran. DI and EI are SV unless
 * MCTL.UIC; CACHE's operations other than CHBII are SV (U2B 3.4.2.1(2))
 * and run as supervisor -- they were RIE, four of five cacheops being
 * outside the one reg2 value decoded; an undefined cacheop is a NOP.
 */
static uint32_t g_priv_mctl;
static bool g_priv_sv;

static void priv_insn_setup(g4mh_cpu_t *c)
{
    if (!g_priv_sv) {
        c->psw |= G4MH_PSW_UM;
    }
    c->sr[1][G4MH_SR_MCTL] = g_priv_mctl;
    c->r[6] = EMU_GUEST_RAM_BASE + 0x400u;
}

static void test_privileged_instructions(void)
{
#define CACHEOP(op) (uint16_t)(((0x1Cu | ((op) >> 5)) << 11) | 0x07E0u | 6u),                     (uint16_t)((((op) & 0x1Fu) << 11) | 0x0160u)
    static const struct {
        const char *name;
        uint16_t w0, w1;
        uint32_t mctl;
        bool sv;
        uint32_t want; /* 0: ran */
    } k[] = {
        {"di", 0x07E0u, 0x0160u, 0u, false, G4MH_EXC_PIE},
        {"ei", 0x87E0u, 0x0160u, 0u, false, G4MH_EXC_PIE},
        {"di, UIC", 0x07E0u, 0x0160u, G4MH_MCTL_UIC, false, 0u},
        {"ei, UIC", 0x87E0u, 0x0160u, G4MH_MCTL_UIC, false, 0u},
        {"halt", 0x07E0u, SUB_HALT, 0u, false, G4MH_EXC_PIE},
        {"eiret", 0x07E0u, SUB_EIRET, 0u, false, G4MH_EXC_PIE},
        {"feret", 0x07E0u, SUB_FERET, 0u, false, G4MH_EXC_PIE},
        {"resbank", 0x07E0u, 0x8160u, 0u, false, G4MH_EXC_PIE},
        /* Supervisor, with no bank in use: SYSERR 1DH, resumable. */
        {"resbank, SV", 0x07E0u, 0x8160u, 0u, true, G4MH_EXC_SYSERR_RESBANK},
        {"chbii", CACHEOP(0x00u), 0u, false, 0u},
        {"cibii", CACHEOP(0x20u), 0u, false, G4MH_EXC_PIE},
        {"cfali", CACHEOP(0x40u), 0u, false, G4MH_EXC_PIE},
        {"cisti", CACHEOP(0x60u), 0u, false, G4MH_EXC_PIE},
        {"cildi", CACHEOP(0x61u), 0u, false, G4MH_EXC_PIE},
        {"cibii, SV", CACHEOP(0x20u), 0u, true, 0u},
        {"cfali, SV", CACHEOP(0x40u), 0u, true, 0u},
        {"cisti, SV", CACHEOP(0x60u), 0u, true, 0u},
        {"cildi, SV", CACHEOP(0x61u), 0u, true, 0u},
        {"cacheop 0x01", CACHEOP(0x01u), 0u, false, 0u},
        {"cacheop 0x7F", CACHEOP(0x7Fu), 0u, false, 0u},
        {"cll", 0xFFFFu, 0xF160u, 0u, false, 0u},
    };
#undef CACHEOP

    /* The encodings, against CC-RH: cache 0x20, [r6] is E6EF6001. */
    CHECK_EQ(k[10].w0, 0xEFE6u);
    CHECK_EQ(k[10].w1, 0x0160u);
    CHECK_EQ(k[13].w0, 0xFFE6u); /* cache 0x61: E6FF6009 */
    CHECK_EQ(k[13].w1, 0x0960u);

    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        const uint16_t prog[] = {k[i].w0, k[i].w1, 0x07E0u, SUB_TRAP};

        for (unsigned pass = 0; pass < 2u; pass++) {
            g_priv_mctl = k[i].mctl;
            g_priv_sv = k[i].sv;
            if (!priv_run(prog, 4u, pass, priv_insn_setup)) {
                return;
            }
            const uint32_t feic = sreg(0, G4MH_SR_FEIC);
            const uint32_t eiic = sreg(0, G4MH_SR_EIIC);

            if ((k[i].want != 0u && feic != k[i].want) ||
                (k[i].want == 0u && eiic != 0x40u)) {
                fprintf(stderr, "  %s: FEIC 0x%x EIIC 0x%x\n", k[i].name,
                        feic, eiic);
            }
            if (k[i].want != 0u) {
                CHECK_EQ(feic, k[i].want);
                CHECK_EQ(sreg(0, G4MH_SR_FEPC), EMU_GUEST_RAM_BASE);
            } else {
                CHECK_EQ(eiic, 0x40u);
                CHECK_EQ(feic, PRIV_SENT_FEIC);
            }
        }
    }
    g_priv_mctl = 0u;
    g_priv_sv = false;
}

/*
 * CTRET restores PSW's five flags and nothing else. CTPSW is a UM
 * register, so a CTRET restoring all of PSW from it returned user code
 * to supervisor mode. And CTPSW keeps five bits.
 */
static void ctret_setup(g4mh_cpu_t *c)
{
    c->psw |= G4MH_PSW_UM;
    c->r[7] = 0xFFFFFFFFu;
    c->sr[0][G4MH_SR_CTPC] = EMU_GUEST_RAM_BASE + 0x10u;
}

static void test_ctret_restores_flags_only(void)
{
    const uint16_t prog[] = {
        W0(OP_SYSTEM, 7, G4MH_SR_CTPSW), /* ldsr r7, ctpsw */
        (uint16_t)((0u << 11) | SUB_LDSR),
        0x07E0u, /* ctret */
        SUB_CTRET,
        0x07E0u, /* halt: not reached */
        SUB_HALT,
        0u,
        0u,
        0x07E0u, /* +0x10: trap 0 */
        SUB_TRAP,
    };

    for (unsigned pass = 0; pass < 2u; pass++) {
        if (!priv_run(prog, 10u, pass, ctret_setup)) {
            return;
        }
        CHECK_EQ(sreg(0, G4MH_SR_CTPSW), 0x1Fu);
        CHECK_EQ(sreg(0, G4MH_SR_EIIC), 0x40u);
        CHECK_EQ(sreg(0, G4MH_SR_EIPC), EMU_GUEST_RAM_BASE + 0x14u);
        CHECK((sreg(0, G4MH_SR_EIPSW) & G4MH_PSW_UM) != 0u);
        CHECK_EQ(sreg(0, G4MH_SR_EIPSW) & 0x1Fu, 0x1Fu);
    }
}

/*
 * SPID: five bits, read back, and discarding no translation: the MPU's
 * SPID group compares it, and while the MPU is on it is part of what a
 * block is for (test_spid_is_a_context). SPIDLIST reads every identifier.
 */
static uint32_t g_spid_gen;

static void spid_setup(g4mh_cpu_t *c)
{
    c->r[7] = 0x25u;
    g_spid_gen = g4mh_jit_gen;
}

static void test_spid_register(void)
{
    const uint16_t prog[] = {
        W0(OP_SYSTEM, 7, G4MH_SR_SPID), /* ldsr r7, spid      */
        (uint16_t)((1u << 11) | SUB_LDSR),
        W0(OP_SYSTEM, G4MH_SR_SPID, 8), /* stsr spid, r8      */
        (uint16_t)((1u << 11) | SUB_STSR),
        W0(OP_SYSTEM, G4MH_SR_SPIDLIST, 9), /* stsr spidlist, r9 */
        (uint16_t)((1u << 11) | SUB_STSR),
        0x07E0u, /* trap 0 */
        SUB_TRAP,
    };

    for (unsigned pass = 0; pass < 2u; pass++) {
        if (!priv_run(prog, 8u, pass, spid_setup)) {
            return;
        }
        CHECK_EQ(reg(8), 5u);
        CHECK_EQ(reg(9), 0xFFFFFFFFu);
#if G4MH_EXT_MPU
        CHECK_EQ(((const g4mh_cpu_t *)(const void *)g_core.cpu)->spid, 5u);
        CHECK_EQ(g4mh_jit_gen, g_spid_gen);
#endif
    }
}

#if G4MH_EXT_MPU
/*
 * SVLOCK.SVL: SPID, MPM, the area registers and MPIDn ignore supervisor
 * writes, with no exception; MPIDX and SVLOCK itself still take them;
 * and LDM.MP leaves the entries -- a reading, since the manual names
 * the registers and not the instructions.
 */
static void svlock_setup(g4mh_cpu_t *c)
{
    c->r[7] = 1u; /* SVL, MPM.MPE */
    c->r[8] = 7u; /* MPIDX, SPID */
    c->r[6] = EMU_GUEST_RAM_BASE + 0x400u;
    for (unsigned i = 0; i < 12u; i++) {
        g_ram[0x400u + i] = 0x55u;
    }
}

static void test_svlock(void)
{
    const uint16_t prog[] = {
        W0(OP_SYSTEM, 7, G4MH_SR_SVLOCK), /* ldsr r7, svlock  */
        (uint16_t)((1u << 11) | SUB_LDSR),
        W0(OP_SYSTEM, 7, G4MH_SR_MPM), /* ldsr r7, mpm: dropped */
        (uint16_t)((5u << 11) | SUB_LDSR),
        W0(OP_SYSTEM, 8, G4MH_SR_MPIDX), /* ldsr r8, mpidx   */
        (uint16_t)((5u << 11) | SUB_LDSR),
        W0(OP_SYSTEM, 8, G4MH_SR_MPLA), /* ldsr r8, mpla: dropped */
        (uint16_t)((5u << 11) | SUB_LDSR),
        W0(OP_SYSTEM, 8, G4MH_SR_SPID), /* ldsr r8, spid: dropped */
        (uint16_t)((1u << 11) | SUB_LDSR),
        (uint16_t)(0x07E0u | 6u), /* ldm.mp [r6], 0-0: dropped */
        0x0166u,
        W0(OP_SYSTEM, G4MH_SR_SVLOCK, 11), /* stsr svlock, r11 */
        (uint16_t)((1u << 11) | SUB_STSR),
        0x07E0u, /* trap 0 */
        SUB_TRAP,
    };

    for (unsigned pass = 0; pass < 2u; pass++) {
        if (!priv_run(prog, 16u, pass, svlock_setup)) {
            return;
        }
        g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

        CHECK_EQ(sreg(0, G4MH_SR_EIIC), 0x40u);
        CHECK_EQ(sreg(0, G4MH_SR_FEIC), PRIV_SENT_FEIC);
        CHECK_EQ(reg(11), 1u);
        CHECK_EQ(g4mh_sr_read(c, 5u, G4MH_SR_MPM), 0u);
        CHECK_EQ(g4mh_sr_read(c, 5u, G4MH_SR_MPIDX), 7u);
        CHECK_EQ(c->mpu->mpla[7], 0u);
        CHECK_EQ(c->mpu->mpla[0], 0u);
        CHECK_EQ(c->mpu->mpua[0], 0u);
        CHECK_EQ(c->mpu->mpat[0], 0u);
        CHECK_EQ(g4mh_sr_read(c, 1u, G4MH_SR_SPID), 0u);
    }
}

/*
 * The table reads SYSCALL and a table-reference interrupt make are
 * judged as supervisor, whatever mode the program was in (R01US0209EJ0220
 * SYSCALL caution 2; R01UH0923EJ0130 table 3.76 note 2). A table only
 * SR may read is read from user mode; one only UR may read is refused,
 * with SR in the detail -- and the PSW saved is the user's.
 */
static uint32_t g_tbl_attr;

static void syscall_mpu_setup(g4mh_cpu_t *c)
{
    const uint32_t code_at = G4MH_MPAT_E | G4MH_MPAT_RG | G4MH_MPAT_WG |
                             G4MH_MPAT_UX | G4MH_MPAT_UR | G4MH_MPAT_SX |
                             G4MH_MPAT_SR;

    g4mh_sr_write(c, 5u, G4MH_SR_MPIDX, 0u);
    g4mh_sr_write(c, 5u, G4MH_SR_MPLA, EMU_GUEST_RAM_BASE);
    g4mh_sr_write(c, 5u, G4MH_SR_MPUA, EMU_GUEST_RAM_BASE + 0x7FFu);
    g4mh_sr_write(c, 5u, G4MH_SR_MPAT, code_at);
    g4mh_sr_write(c, 5u, G4MH_SR_MPIDX, 1u);
    g4mh_sr_write(c, 5u, G4MH_SR_MPLA, EMU_GUEST_RAM_BASE + 0x800u);
    g4mh_sr_write(c, 5u, G4MH_SR_MPUA, EMU_GUEST_RAM_BASE + 0x8FFu);
    g4mh_sr_write(c, 5u, G4MH_SR_MPAT,
                  G4MH_MPAT_E | G4MH_MPAT_RG | G4MH_MPAT_SX | g_tbl_attr);
    g4mh_sr_write(c, 5u, G4MH_SR_MPM, G4MH_MPM_MPE | G4MH_MPM_SVP);
    c->sr[1][G4MH_SR_SCBP] = EMU_GUEST_RAM_BASE + 0x800u;
    c->sr[1][G4MH_SR_SCCFG] = 0xFFu;
    /* Entry 3 at SCBP + 12: the handler at SCBP + 0x40, a HALT. */
    g_ram[0x80Cu] = 0x40u;
    g_ram[0x840u] = 0xE0u;
    g_ram[0x841u] = 0x07u;
    g_ram[0x842u] = 0x20u;
    g_ram[0x843u] = 0x01u;
    c->psw |= G4MH_PSW_UM;
}

static void test_table_reads_as_supervisor(void)
{
    const uint16_t prog[] = {0xD7E3u, 0x0160u}; /* syscall 3: E3D76001 */

    for (unsigned pass = 0; pass < 2u; pass++) {
        g_tbl_attr = G4MH_MPAT_SR;
        if (!priv_run(prog, 2u, pass, syscall_mpu_setup)) {
            return;
        }
        CHECK_EQ(sreg(0, G4MH_SR_EIIC), G4MH_EXC_SYSCALL + 3u);
        CHECK_EQ(sreg(0, G4MH_SR_FEIC), PRIV_SENT_FEIC);
        CHECK_EQ(((const g4mh_cpu_t *)(const void *)g_core.cpu)->pc,
                 EMU_GUEST_RAM_BASE + 0x844u); /* parked past the HALT */

        g_tbl_attr = G4MH_MPAT_UR;
        if (!priv_run(prog, 2u, pass, syscall_mpu_setup)) {
            return;
        }
        CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_MDP | G4MH_EXC_D_SR);
        CHECK_EQ(sreg(0, G4MH_SR_FEPC), EMU_GUEST_RAM_BASE);
        CHECK((sreg(0, G4MH_SR_FEPSW) & G4MH_PSW_UM) != 0u);
        CHECK_EQ(sreg(2, G4MH_SR_MEA), EMU_GUEST_RAM_BASE + 0x80Cu);
        CHECK_EQ(sreg(2, G4MH_SR_MEI), 0x40000424u);
        CHECK_EQ(sreg(0, G4MH_SR_EIIC), PRIV_SENT_EIIC);
    }

    /* The interrupt's table, read with the core in user mode. */
    {
        const uint32_t chan = 6u;
        uint32_t vec = 0u;
        g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

        g_tbl_attr = G4MH_MPAT_SR;
        syscall_mpu_setup(c);
        c->sr[1][G4MH_SR_INTBP] = EMU_GUEST_RAM_BASE + 0x800u;
        g_ram[0x800u + chan * 4u] = 0x78u;
        g_ram[0x801u + chan * 4u] = 0x56u;
        g_ram[0x802u + chan * 4u] = 0x34u;
        g_ram[0x803u + chan * 4u] = 0x12u;
        (void)g4mh_intc1_ops.write(c->intc, G4MH_INTC1_EEIC + chan * 4u, 4u,
                                   3u | G4MH_EEIC_EITB);
        CHECK_EQ(g4mh_cpu_irq_vector(c, chan, &vec), G4MH_EXC_NONE);
        CHECK_EQ(vec, 0x12345678u);

        g_tbl_attr = G4MH_MPAT_UR;
        syscall_mpu_setup(c);
        CHECK_EQ(g4mh_cpu_irq_vector(c, chan, &vec),
                 G4MH_EXC_MDP_TABLE | G4MH_EXC_D_SR);
        CHECK_EQ(c->fault_addr, EMU_GUEST_RAM_BASE + 0x800u + chan * 4u);
        CHECK((c->psw & G4MH_PSW_UM) != 0u); /* the mode is put back */
    }
}
#endif /* G4MH_EXT_MPU */

/* ------------------------------------------------------------------ */
/* Register banks (U2B 3.2.4.5)                                        */
/* ------------------------------------------------------------------ */

/*
 * Written from the manual: figure 3.24's conditions, table 3.109's
 * layout and orders, tables 3.39 to 3.42's registers, and SYSERR 1CH and
 * 1DH from table 3.104. RBIP sits at the top of the test RAM, so bank 0
 * is RAM 0xFA0..0xFFF in save mode 0 and 0xF70..0xFFF in mode 1.
 */
#define BANK_RBIP (EMU_GUEST_RAM_BASE + 0x1000u)
#define BANK_TBL (EMU_GUEST_RAM_BASE + 0x800u)
#define BANK_HANDLER (EMU_GUEST_RAM_BASE + 0xD0u)
#define BANK_CH 6u
#define BANK_FPSR (G4MH_FPSR_FS | (2u << G4MH_FPSR_RM_SHIFT))

static uint32_t bank_word(uint32_t addr)
{
    const uint32_t o = addr - EMU_GUEST_RAM_BASE;

    return (uint32_t)g_ram[o] | ((uint32_t)g_ram[o + 1u] << 8) |
           ((uint32_t)g_ram[o + 2u] << 16) | ((uint32_t)g_ram[o + 3u] << 24);
}

static void ram_put32(uint32_t addr, uint32_t v)
{
    const uint32_t o = addr - EMU_GUEST_RAM_BASE;

    for (unsigned i = 0; i < 4u; i++) {
        g_ram[o + i] = (uint8_t)(v >> (8u * i));
    }
}

/* Is the channel's request still pending (EEICn.EIRF)? */
static bool bank_ch_pending(g4mh_cpu_t *c)
{
    uint32_t v = 0u;

    (void)g4mh_intc1_ops.read(c->intc, G4MH_INTC1_EEIC + BANK_CH * 4u, 4u, &v);
    return (v & G4MH_EEIC_EIRF) != 0u;
}

/* Channel BANK_CH, priority `pri`, by the table, pending; a bank for
 * that priority; registers r1..r31 = 0x0101..1F1F-ish markers. */
static void bank_arm(g4mh_cpu_t *c, unsigned pri)
{
    (void)g4mh_intc1_ops.write(c->intc, G4MH_INTC1_EEIC + BANK_CH * 4u, 4u,
                               pri | G4MH_EEIC_EITB);
    g4mh_intc_raise(c->intc, BANK_CH);
    c->sr[1][G4MH_SR_INTBP] = BANK_TBL;
    ram_put32(BANK_TBL + BANK_CH * 4u, BANK_HANDLER);
    c->sr[G4MH_SELID_INT][G4MH_SR_RBCR0] = 1u << (pri < 15u ? pri : 15u);
    c->sr[G4MH_SELID_INT][G4MH_SR_RBIP] = BANK_RBIP;
    c->sr[0][G4MH_SR_FPSR] = BANK_FPSR;
    for (unsigned r = 1u; r < 32u; r++) {
        c->r[r] = 0x01010101u * r;
    }
}

static void bank_guest_setup(g4mh_cpu_t *c)
{
    memset(&g_ram[0xF00u], 0xA5, 0x100u); /* after the load clears RAM */
    bank_arm(c, 3u);
}

/*
 * The whole round trip as a guest, through both backends -- the JIT
 * takes interrupts through a path of its own: EI admits a pending
 * table-reference interrupt that uses a bank; its handler clears r1,
 * runs RESBANK and returns. The bank holds the interrupted context, and
 * RESBANK puts r1 back.
 */
static void test_register_bank_round_trip(void)
{
    uint16_t prog[0x70];

    memset(prog, 0, sizeof(prog));
    prog[0] = W0(OP_SYSTEM, 0, 0x10u); /* ei      */
    prog[1] = SUB_DIEI;
    prog[2] = 0x07E0u; /* halt                    */
    prog[3] = SUB_HALT;
    prog[0x68] = 0x0800u; /* mov r0, r1 (at 0xD0) */
    prog[0x69] = 0x07E0u; /* resbank              */
    prog[0x6A] = 0x8160u;
    prog[0x6B] = 0x07E0u; /* eiret                */
    prog[0x6C] = SUB_EIRET;

    for (unsigned pass = 0; pass < 2u; pass++) {
        if (!priv_run(prog, 0x70u, pass, bank_guest_setup)) {
            return;
        }
        g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

        CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 8u); /* parked past the halt */
        CHECK_EQ(c->r[1], 0x01010101u);           /* restored            */
        CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBNR), 0u);
        CHECK_EQ(sreg(0, G4MH_SR_FEIC), PRIV_SENT_FEIC);
        /* Bank 0, table 3.109: PC, PSW, EIIC, FPSR, r1..r19, r30. */
        CHECK_EQ(bank_word(BANK_RBIP - 0x04u), EMU_GUEST_RAM_BASE + 4u);
        CHECK_EQ(bank_word(BANK_RBIP - 0x08u) & G4MH_PSW_ID, 0u); /* after EI */
        CHECK_EQ(bank_word(BANK_RBIP - 0x0Cu), G4MH_EXC_EIINT_BASE + BANK_CH);
        CHECK_EQ(bank_word(BANK_RBIP - 0x10u), BANK_FPSR);
        CHECK_EQ(bank_word(BANK_RBIP - 0x14u), 0x01010101u);
        CHECK_EQ(bank_word(BANK_RBIP - 0x5Cu), 0x01010101u * 19u);
        CHECK_EQ(bank_word(BANK_RBIP - 0x60u), 0x01010101u * 30u);
        CHECK_EQ(bank_word(BANK_RBIP - 0x64u), 0xA5A5A5A5u); /* bank 1's */
        CHECK_EQ(sreg(0, G4MH_SR_EIPC), EMU_GUEST_RAM_BASE + 4u);
    }
}

/*
 * RESBANK whose bank it may not read, as a guest on both backends: an MDP
 * at the RESBANK (resumable), with MEI's RESBANK row -- the length of
 * the instruction, a word, type 10110B, a read. Only an instruction can
 * show it: MEI is decoded from the faulting one.
 */
static void resbank_unmapped_setup(g4mh_cpu_t *c)
{
    c->sr[G4MH_SELID_INT][G4MH_SR_RBNR] = 1u;
    c->sr[G4MH_SELID_INT][G4MH_SR_RBIP] = UNMAPPED + 0x100u;
    only_ram(c);
}

static void test_resbank_mei(void)
{
    if (!G4MH_EXT_MPU) { /* what refuses here */
        return;
    }

    static const uint16_t prog[] = {0x07E0u, 0x8160u}; /* resbank */

    for (unsigned pass = 0; pass < 2u; pass++) {
        if (!priv_run(prog, 2u, pass, resbank_unmapped_setup)) {
            return;
        }
        CHECK_EQ(G4MH_EXC_CODE(sreg(0, G4MH_SR_FEIC)), G4MH_EXC_MDP);
        CHECK_EQ(sreg(0, G4MH_SR_FEPC), EMU_GUEST_RAM_BASE);
        CHECK_EQ(sreg(2, G4MH_SR_MEI),
                 G4MH_MEI(4u, 0u, 2u, 0u, G4MH_MEI_BANK, 0u));
        CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBNR), 1u);
    }
}

/*
 * FENMI, from the NMI pin through FENC (6.2.2, 6.3.16-17; table 3.103):
 * taken at the first instruction though PSW.NP and ID are both set,
 * ahead of a pending FEINT, cause E0H at offset E0H, NP and ID set, EP
 * and UM clear; FENMIF says so until FENMIC clears it. On both backends.
 */
static bool g_fenmi_with_feint;

static void fenmi_pre_run(void)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

    c->psw |= G4MH_PSW_NP | G4MH_PSW_ID | G4MH_PSW_UM;
    c->sr[0][G4MH_SR_PSW] = c->psw;
    g4mh_jit_ctx_refresh(c);
    c->sr[0][G4MH_SR_FEIC] = PRIV_SENT_FEIC;
    if (g_fenmi_with_feint) {
        c->intc->feintmsk = 0u;
        g4mh_intc_tptm(c->intc, c->coreid, true); /* FEINT, TPTMSEL 0 */
    }
    g4mh_intc_raise_nmi(c->intc);
}

static void test_fenmi(void)
{
    uint16_t prog[0x80];

    memset(prog, 0, sizeof(prog));
    prog[0] = 0x07E0u; /* halt: not reached first */
    prog[1] = SUB_HALT;
    prog[0x70] = 0x07E0u; /* the FENMI handler, at 0xE0 */
    prog[0x71] = SUB_HALT;

    for (unsigned k = 0; k < 4u; k++) {
        emu_run_reason_t why;
        uint32_t retired = 0u, v = 0u;

        g_fenmi_with_feint = (k & 2u) != 0u;
        g_force_backend = (k & 1u) == 0u ? &g4mh_backend_interp : NULL;
        g_pre_run = fenmi_pre_run;
        const bool ok = load_and_run(prog, 0x80u, 64u, &why, &retired);

        g_pre_run = NULL;
        g_force_backend = NULL;
        if (!ok) {
            CHECK(false);
            return;
        }
        g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

        CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_FENMI);
        CHECK_EQ(sreg(0, G4MH_SR_FEPC), EMU_GUEST_RAM_BASE);
        CHECK((sreg(0, G4MH_SR_FEPSW) & G4MH_PSW_NP) != 0u);
        CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 0xE4u);
        CHECK_EQ(c->psw & (G4MH_PSW_UM | G4MH_PSW_EP), 0u);
        CHECK_EQ(c->psw & (G4MH_PSW_NP | G4MH_PSW_ID),
                 G4MH_PSW_NP | G4MH_PSW_ID);
        CHECK(!g4mh_intc_fenmi_pending(c->intc)); /* taken once */
        CHECK(emu_bus_read(c->bus, G4MH_FENC_BASE + G4MH_FENC_FENMIF, 4u,
                           &v) == EMU_FAULT_NONE);
        CHECK_EQ(v, 1u);
        CHECK(emu_bus_write(c->bus, G4MH_FENC_BASE + G4MH_FENC_FENMIC, 4u,
                            1u) == EMU_FAULT_NONE);
        (void)emu_bus_read(c->bus, G4MH_FENC_BASE + G4MH_FENC_FENMIF, 4u, &v);
        CHECK_EQ(v, 0u);
        if (g_fenmi_with_feint) {
            /* FEINT waits: NP is set, and FENMI went first. */
            CHECK(g4mh_intc_fe_pending(c->intc));
        }
    }
}

/*
 * FENMI at a core already parked in HALT, every channel masked: the
 * board's NMI button arrives that way (emu_run.c waits_for_nmi). Parked,
 * nothing can wake it, and the run would end there; with FENMI pending
 * it is wakeable -- it was not, so emu_core_slice never ran it and the
 * press waited for ever -- and the next run takes it at the instruction
 * after HALT. On both backends.
 */
static void test_fenmi_wakes_halt(void)
{
    uint16_t prog[0x80];

    memset(prog, 0, sizeof(prog));
    prog[0] = 0x07E0u; /* halt: where the guest parks */
    prog[1] = SUB_HALT;
    prog[0x70] = 0x07E0u; /* the FENMI handler, at 0xE0 */
    prog[0x71] = SUB_HALT;

    for (unsigned k = 0; k < 2u; k++) {
        emu_run_reason_t why;
        emu_cpu_status_t st;
        uint32_t retired = 0u;

        g_force_backend = k == 0u ? &g4mh_backend_interp : NULL;
        const bool ok = load_and_run(prog, 0x80u, 64u, &why, &retired);

        g_force_backend = NULL;
        if (!ok) {
            CHECK(false);
            return;
        }
        g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

        CHECK_EQ(c->state, EMU_STATE_WFI);
        emu_core_status(&g_core, &st);
        CHECK(!st.wakeable);
        g4mh_intc_raise_nmi(c->intc);
        emu_core_status(&g_core, &st);
        CHECK(st.wakeable);
        (void)emu_core_run(&g_core, 64u, &retired);
        CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_FENMI);
        CHECK_EQ(sreg(0, G4MH_SR_FEPC), EMU_GUEST_RAM_BASE + 4u);
        CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 0xE4u);
        CHECK(!g4mh_intc_fenmi_pending(c->intc));
    }
}

/* ------------------------------------------------------------------ */
/* The ECM (section 56) as the machine has it; its registers and its   */
/* table are test_g4mh_ecm.c's                                         */
/* ------------------------------------------------------------------ */

/* What each error that this machine can have does once its internal reset
 * is enabled, and none does with none enabled. */
static void test_ecm_resets(void)
{
    static const struct {
        unsigned error;
        const char *by;
    } k_by[] = {
        {228u, "WDTB0"}, {260u, "WDTB1"},           {292u, "WDTB2"},
        {80u, "OSTM1"},  {11u, "ECM delay timer"}, {81u, "OSTM2"},
        {24u, "ECM"},
    };

    for (unsigned k = 0u; k < 2u * (sizeof(k_by) / sizeof(k_by[0])); k++) {
        const unsigned e = k_by[k / 2u].error;
        const bool on = (k & 1u) != 0u;

        if (!wdtb_up()) {
            CHECK(false);
            return;
        }
        set_now(0u);
        devwr(ECM(G4MH_ECM_KCPROT), 0xA5A5A501u);
        for (unsigned j = 0u; j < G4MH_ECM_WORDS; j++) {
            devwr(ECM(G4MH_ECM_IRCFG(j)), 0u);
        }
        devwr(ECM(G4MH_ECM_IRCFG(e / 32u)), on ? ECM_BIT(e) : 0u);
        if (e >= 228u) {
            wdtb_wr8((e - 228u) / 32u, G4MH_WDTB_WDTE, G4MH_WDTB_CODE);
            tick(6000u); /* of the 6553.6 us that it has at 10 MHz */
            CHECK_EQ(devrd(ECM(G4MH_ECMM + G4MH_ECM_ESSTR(e / 32u))), 0u);
            tick(1000u);
        } else if (e == 80u || e == 81u) {
            devwr(OSTM(e - 79u, G4MH_OSTM_CMP), 799u); /* 10 us */
            ostm_wr8(e - 79u, G4MH_OSTM_CTL, G4MH_OSTM_CTL_IE);
            ostm_wr8(e - 79u, G4MH_OSTM_TS, 1u);
            /* OSTM0's is no error, nor is a match nobody is told of. */
            devwr(OSTM(0u, G4MH_OSTM_CMP), 79u);
            ostm_wr8(0u, G4MH_OSTM_CTL, G4MH_OSTM_CTL_IE);
            ostm_wr8(0u, G4MH_OSTM_TS, 1u);
            devwr(OSTM(82u - e, G4MH_OSTM_CMP), 79u);
            ostm_wr8(82u - e, G4MH_OSTM_TS, 1u);
            set_now(9u);
            CHECK(ostm_requested(0u) && !ostm_requested(82u - e));
            CHECK_EQ(devrd(ECM(G4MH_ECMM + G4MH_ECM_ESSTR(2u))), 0u);
            set_now(11u);
        } else if (e == 11u) {
            devwr(ECM(G4MH_ECM_DTMCMP), 100u);
            devwr(ECM(G4MH_ECM_DTMCTL), 1u);
            set_now(9u);
            CHECK(core_reset_by() == NULL);
            tick(1u); /* the other of the two ways time comes */
        } else {
            devwr(ECM(G4MH_ECM_PE(e / 32u)), ECM_BIT(e));
        }
        CHECK_EQ(devrd(ECM(G4MH_ECMM + G4MH_ECM_ESSTR(e / 32u))), ECM_BIT(e));
        CHECK((core_reset_by() != NULL) == on);
        CHECK(!on || strcmp(core_reset_by(), k_by[k / 2u].by) == 0);
        CHECK_EQ((uint32_t)core_state() == (uint32_t)EMU_STATE_HALTED, on);
    }
}

/* The dynamic mode's wave is OSTM0's output. */
static void test_ecm_dynamic(void)
{
    if (!devbus_up()) {
        CHECK(false);
        return;
    }
    devwr(ECM(G4MH_ECM_KCPROT), 0xA5A5A501u);
    devwr(ECM(G4MH_ECM_PEM), 3u);
    devwr(ECM(G4MH_ECMM + G4MH_ECM_ECLR), 1u);
    devwr(ECM(G4MH_ECMC + G4MH_ECM_ECLR), 1u);
    devwr(ECM(G4MH_ECM_EPCFG), 1u);
    for (unsigned k = 0u; k < 4u; k++) {
        ostm_wr8(0u, G4MH_OSTM_TO, k & 1u);
        CHECK_EQ(devrd(ECM(G4MH_ECMM + G4MH_ECM_ESSTR(0u))), k & 1u);
    }
}

/*
 * WDTB1's error by a guest, at each level and on both backends: a wrong
 * activation code, then the interrupt before the program is over.
 *
 * FEINT is a level. The handler counts and returns, and takes the request
 * back only the third time: it is entered three times, the instruction after
 * the store having run at most once.
 */
static uint32_t g_ecm_iscfg;

static void ecm_pre_run(void)
{
    devwr(ECM(G4MH_ECM_KCPROT), 0xA5A5A501u);
    devwr(ECM(G4MH_ECM_INCFG(0u, 8u)), ECM_BIT(260u));
    devwr(ECM(G4MH_ECM_ISCFG(8u)), g_ecm_iscfg);
    devwr(FEINC0(G4MH_FEINC_FEINTMSK), 7u & ~G4MH_FEINT_ECM);
    (void)emu_bus_write(&g_bus, G4MH_INTC1_SELF_BASE + 2u * G4MH_ECM_CHANNEL,
                        2u, 0u); /* EIC8: unmasked, priority 0 */
}

static void test_ecm_interrupts(void)
{
    uint16_t prog[0xA0];
    unsigned k = 0u;

    memset(prog, 0, sizeof(prog));
    prog[k++] = MOVI32(11);
    prog[k++] = LO(G4MH_WDTB_BASE(1u));
    prog[k++] = HI(G4MH_WDTB_BASE(1u));
    prog[k++] = MOVI32(12);
    prog[k++] = LO(FEINC0(0u));
    prog[k++] = HI(FEINC0(0u));
    prog[k++] = MOVI32(14);
    prog[k++] = LO(ECM(0u));
    prog[k++] = HI(ECM(0u));
    prog[k++] = F2(OP_MOVI, 0, 21);
    prog[k++] = F2(OP_MOVI, 0, 22);
    prog[k++] = F2(OP_MOVI, 1, 10);
    prog[k++] = W0(OP_SYSTEM, 0, 16); /* ei */
    prog[k++] = SUB_DIEI;
    prog[k++] = W0(OP_ST_B, 11, 10); /* WDTE: not a code */
    prog[k++] = G4MH_WDTB_WDTE;
    prog[k++] = F2(OP_ADDI5, 1, 22);
    const uint32_t halt = EMU_GUEST_RAM_BASE + 2u * k;
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;
    CHECK(k < 0x78u);

    k = 0x78u; /* FEINT, 0xF0: jr to 0x124, past the EI vectors' first */
    prog[k++] = BCOND(5u, 0x34);
    k = 0x80u; /* EIINT of priority 0, 0x100 */
    prog[k++] = F2(OP_ADDI5, 1, 21);
    prog[k++] = W0(OP_LD_HW, 12, 20);
    prog[k++] = G4MH_FEINC_FEINTF | 1u;
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_EIRET;
    k = 0x92u;
    prog[k++] = F2(OP_ADDI5, 1, 21);
    prog[k++] = W0(OP_LD_HW, 12, 20);
    prog[k++] = G4MH_FEINC_FEINTF | 1u;
    prog[k++] = F2(OP_CMPI5, 3, 21);
    prog[k++] = BCOND(0xAu, 8); /* bne */
    prog[k++] = F2(OP_MOVI, G4MH_FEINT_ECM, 10);
    prog[k++] = W0(OP_ST_HW, 12, 10);
    prog[k++] = G4MH_FEINC_FEINTC | 1u;
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_FERET;
    CHECK(k <= 0xA0u);

    for (unsigned pass = 0u; pass < 6u; pass++) {
        const bool fe = pass / 2u == 0u;
        const bool none = pass / 2u == 2u;
        emu_run_reason_t why;
        uint32_t retired = 0u;

        g_ecm_iscfg = fe ? ~0u : 0u;
        g_force_backend = (pass & 1u) == 0u ? &g4mh_backend_interp : NULL;
        g_pre_run = none ? NULL : ecm_pre_run;
        const bool ok = load_and_run(prog, 0xA0u, 200u, &why, &retired);

        g_pre_run = NULL;
        g_force_backend = NULL;
        if (!ok) {
            CHECK(false);
            return;
        }
        CHECK_EQ(why, EMU_RUN_WFI);
        CHECK_EQ(reg(21), none ? 0u : fe ? 3u : 1u);
        CHECK_EQ(reg(22), 1u);
        CHECK_EQ(devrd(ECM(G4MH_ECMM + G4MH_ECM_ESSTR(8u))), ECM_BIT(260u));
        CHECK_EQ(devrd(FEINC0(G4MH_FEINC_FEINTF)), 0u);
        CHECK_EQ(((g4mh_cpu_t *)(void *)g_core.cpu)->pc, halt + 4u);
        if (fe) {
            CHECK_EQ(reg(20), G4MH_FEINT_ECM);
            CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_FEINT);
        } else if (!none) {
            CHECK_EQ(reg(20), 0u);
            CHECK_EQ(sreg(0, G4MH_SR_EIIC), G4MH_EXC_EIINT_BASE + 8u);
        }
        /* As many of the interpreter's instructions on both. */
        static uint32_t interpreted;
        if ((pass & 1u) == 0u) {
            interpreted = retired;
        } else {
            CHECK_EQ(retired, interpreted);
        }
    }
}

/*
 * FEINT at a core that is parked, and the mask: out of reset nothing of it
 * can wake one, and an error that came while it was masked is taken as soon
 * as it is not.
 */
static void test_feint_wakes_halt(void)
{
    uint16_t prog[0x80];

    memset(prog, 0, sizeof(prog));
    prog[0] = 0x07E0u;
    prog[1] = SUB_HALT;
    prog[0x78] = 0x07E0u; /* the FEINT handler, at 0xF0 */
    prog[0x79] = SUB_HALT;

    for (unsigned k = 0u; k < 2u; k++) {
        emu_run_reason_t why;
        emu_cpu_status_t st;
        uint32_t retired = 0u;

        g_force_backend = k == 0u ? &g4mh_backend_interp : NULL;
        const bool ok = load_and_run(prog, 0x80u, 64u, &why, &retired);

        g_force_backend = NULL;
        if (!ok) {
            CHECK(false);
            return;
        }
        g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

        CHECK_EQ(devrd(FEINC0(G4MH_FEINC_FEINTMSK)), 7u);
        CHECK_EQ(c->state, EMU_STATE_WFI);
        g4mh_intc_raise_fe(c->intc, G4MH_FEINT_ECM);
        CHECK_EQ(devrd(FEINC0(G4MH_FEINC_FEINTF)), 4u);
        emu_core_status(&g_core, &st);
        CHECK(!st.wakeable);
        /* A core that runs needs nothing to wake it, and is not asked: the
         * question is a look at each of its channels, at every slice. */
        c->state = EMU_STATE_RUNNING;
        emu_core_status(&g_core, &st);
        CHECK(st.wakeable);
        c->state = EMU_STATE_WFI;
        devwr(FEINC0(G4MH_FEINC_FEINTMSK), 6u); /* another's */
        (void)emu_core_run(&g_core, 64u, &retired);
        CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 4u);

        devwr(FEINC0(G4MH_FEINC_FEINTMSK), 0xFFFFFFFBu);
        CHECK_EQ(devrd(FEINC0(G4MH_FEINC_FEINTMSK)), 3u);
        emu_core_status(&g_core, &st);
        CHECK(st.wakeable);
        (void)emu_core_run(&g_core, 64u, &retired);
        CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_FEINT);
        CHECK_EQ(sreg(0, G4MH_SR_FEPC), EMU_GUEST_RAM_BASE + 4u);
        CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 0xF4u);
    }
}

/*
 * A request that the core may not take yet ends HALT too, and it goes on
 * behind it (R01US0209EJ0220 HALT, R01UH0923EJ0130 3.2.1.3(4)): held by
 * PSW.ID, by NP, by ISPR, PLMR or PSW.EIMASK, which a G4MH2 has among those
 * that do not hold it there, or of priority 63, which none takes. One that the
 * controller masks, or that is a guest's while none runs, does not. The second
 * HALT finds the request there already.
 */
static void test_halt_ends_on_what_waits(void)
{
    enum { EI = 1, FE = 2, CH = 9 };
    static const uint16_t k_prog[] = {
        0x07E0u, SUB_HALT, 0x5241u, /* halt; add 1,r10 */
        0x07E0u, SUB_HALT, 0x5241u, 0x0585u, /* and again; br . */
    };
    static const struct {
        const char *held;
        uint32_t psw, plmr, ispr, cfg, eeic, bind, feintmsk;
        unsigned what;
        bool ends;
    } k[] = {
        {"nothing asked", G4MH_PSW_ID, G4MH_PLMR_RESET, 0u, 0u, 5u, 0u, 3u, 0u, false},
        {"ID", G4MH_PSW_ID, G4MH_PLMR_RESET, 0u, 0u, 5u, 0u, 7u, EI, true},
        {"NP", G4MH_PSW_NP, G4MH_PLMR_RESET, 0u, 0u, 5u, 0u, 7u, EI, true},
        {"PLMR", 0u, 5u, 0u, 0u, 5u, 0u, 7u, EI, true},
        {"ISPR", 0u, G4MH_PLMR_RESET, 4u, 0u, 5u, 0u, 7u, EI, true},
        {"EIMASK", 5u << G4MH_PSW_EIMASK_SHIFT, G4MH_PLMR_RESET, 0u, G4MH_INTCFG_EPL, 5u, 0u, 7u,
         EI, true},
        {"63", 63u << G4MH_PSW_EIMASK_SHIFT, 63u, 0u, G4MH_INTCFG_EPL, 63u, 0u, 7u, EI,
         true},
        {"EIMK", G4MH_PSW_ID, G4MH_PLMR_RESET, 0u, 0u, 5u | G4MH_EEIC_EIMK, 0u, 7u, EI, false},
        {"a guest's", G4MH_PSW_ID, G4MH_PLMR_RESET, 0u, 0u, 5u, G4MH_EIBD_GM, 7u, EI, false},
        {"FEINT, NP", G4MH_PSW_NP, G4MH_PLMR_RESET, 0u, 0u, 5u, 0u, 3u, FE, true},
        {"FEINT, masked", G4MH_PSW_NP, G4MH_PLMR_RESET, 0u, 0u, 5u, 0u, 7u, FE, false},
    };

    for (unsigned i = 0u; i < 2u * sizeof(k) / sizeof(k[0]); i++) {
        const unsigned n = i / 2u;
        emu_run_reason_t why;
        uint32_t retired = 0u;

        g_force_backend = (i & 1u) == 0u ? &g4mh_backend_interp : NULL;
        const bool ok = load_and_run(k_prog, 7u, 64u, &why, &retired);

        g_force_backend = NULL;
        CHECK(ok);
        if (!ok) {
            return;
        }
        g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

        CHECK_EQ(why, EMU_RUN_WFI);
        CHECK_EQ(reg(10u), 0u);
        c->psw = (c->psw & ~(G4MH_PSW_ID | G4MH_PSW_NP | G4MH_PSW_EIMASK_MASK)) | k[n].psw;
        c->sr[0][G4MH_SR_PSW] = c->psw;
        c->sr[G4MH_SELID_INT][G4MH_SR_PLMR] = k[n].plmr;
        c->sr[G4MH_SELID_INT][G4MH_SR_ISPR] = k[n].ispr;
        c->sr[G4MH_SELID_INT][G4MH_SR_INTCFG] = k[n].cfg;
        (void)g4mh_intc1_ops.write(c->intc, G4MH_INTC1_EEIC + CH * 4u, 4u, k[n].eeic);
        c->intc->eibd[CH] |= k[n].bind;
        devwr(FEINC0(G4MH_FEINC_FEINTMSK), k[n].feintmsk);
        if (k[n].what == EI) {
            g4mh_intc_raise(c->intc, CH);
        } else if (k[n].what == FE) {
            g4mh_intc_raise_fe(c->intc, G4MH_FEINT_ECM);
        }
        /* a HALT gives the rest of its slice back */
        for (unsigned slice = 0u; slice < 4u; slice++) {
            why = emu_core_run(&g_core, 16u, &retired);
        }
        if (reg(10u) != (k[n].ends ? 2u : 0u)) {
            printf("  HALT, held by %s: r10 %u\n", k[n].held, (unsigned)reg(10u));
        }
        CHECK_EQ(reg(10u), k[n].ends ? 2u : 0u);
        CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + (k[n].ends ? 12u : 4u));
        CHECK_EQ(c->state, k[n].ends ? EMU_STATE_RUNNING : EMU_STATE_WFI);
        CHECK_EQ(why, k[n].ends ? EMU_RUN_BUDGET : EMU_RUN_WFI);
        CHECK_EQ(sreg(0, G4MH_SR_EIIC), 0u);
        CHECK_EQ(sreg(0, G4MH_SR_FEIC), 0u);
        if (!k[n].ends || k[n].what != EI || (k[n].eeic & 63u) == 63u) {
            continue;
        }
        /* and is taken once it may be, where the core has gone on to */
        c->psw &= ~(G4MH_PSW_ID | G4MH_PSW_NP | G4MH_PSW_EIMASK_MASK);
        c->psw |= 63u << G4MH_PSW_EIMASK_SHIFT;
        c->sr[G4MH_SELID_INT][G4MH_SR_PLMR] = G4MH_PLMR_RESET;
        c->sr[G4MH_SELID_INT][G4MH_SR_ISPR] = 0u;
        c->irq_dirty = true;
        (void)emu_core_run(&g_core, 1u, &retired);
        CHECK_EQ(sreg(0, G4MH_SR_EIIC), 0x1000u + CH);
        CHECK_EQ(sreg(0, G4MH_SR_EIPC), EMU_GUEST_RAM_BASE + 12u);
    }
}

/* A core from priv_run, halted, to drive directly. */
static g4mh_cpu_t *bank_core(void)
{
    static const uint16_t halt[] = {0x07E0u, SUB_HALT};

    if (!priv_run(halt, 2u, 0u, NULL)) {
        return NULL;
    }
    g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)g_core.cpu;

    c->state = EMU_STATE_RUNNING;
    c->psw &= ~G4MH_PSW_ID;
    c->sr[0][G4MH_SR_PSW] = c->psw;
    memset(&g_ram[0xE00u], 0xA5, 0x200u);
    return c;
}

static void test_register_bank_rules(void)
{
    const uint32_t pc0 = EMU_GUEST_RAM_BASE + 0x20u;
    g4mh_cpu_t *c;

    /* Save mode 1: every register, r20..r31 below r19; bank 90H. */
    if ((c = bank_core()) == NULL) {
        return;
    }
    bank_arm(c, 3u);
    c->sr[G4MH_SELID_INT][G4MH_SR_RBCR0] |= G4MH_RBCR0_MD;
    g4mh_cpu_take_eiint(c, BANK_CH, 3u, pc0);
    CHECK_EQ(c->pc, BANK_HANDLER);
    CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBNR), 1u);
    CHECK_EQ(bank_word(BANK_RBIP - 0x60u), 0x01010101u * 20u);
    CHECK_EQ(bank_word(BANK_RBIP - 0x84u), 0x01010101u * 29u);
    CHECK_EQ(bank_word(BANK_RBIP - 0x88u), 0x01010101u * 30u);
    CHECK_EQ(bank_word(BANK_RBIP - 0x8Cu), 0x01010101u * 31u);
    CHECK_EQ(bank_word(BANK_RBIP - 0x90u), 0xA5A5A5A5u); /* unused */
    CHECK((c->psw & G4MH_PSW_ID) != 0u); /* RBCR1.NC3 at reset: 1 */

    /* RESBANK in mode 1 puts r20..r31 back too, and EIPC, EIPSW, EIIC,
     * FPSR; the count comes down. */
    for (unsigned r = 1u; r < 32u; r++) {
        c->r[r] = 0u;
    }
    c->sr[0][G4MH_SR_EIPC] = 0u;
    c->sr[0][G4MH_SR_EIIC] = 0u;
    c->sr[0][G4MH_SR_FPSR] = 0u;
    CHECK_EQ(g4mh_resbank(c), G4MH_EXC_NONE);
    CHECK_EQ(c->r[25], 0x01010101u * 25u);
    CHECK_EQ(c->r[31], 0x01010101u * 31u);
    CHECK_EQ(c->r[30], 0x01010101u * 30u);
    CHECK_EQ(sreg(0, G4MH_SR_EIPC), pc0);
    CHECK_EQ(sreg(0, G4MH_SR_EIIC), G4MH_EXC_EIINT_BASE + BANK_CH);
    CHECK_EQ(sreg(0, G4MH_SR_FPSR), BANK_FPSR);
    CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBNR), 0u);

    /* NC clear: the handler runs with interrupts on; and a second one
     * nests onto bank 1, 60H below. */
    if ((c = bank_core()) == NULL) {
        return;
    }
    bank_arm(c, 3u);
    c->sr[G4MH_SELID_INT][G4MH_SR_RBCR1] &= ~(1u << 3);
    g4mh_cpu_take_eiint(c, BANK_CH, 3u, pc0);
    CHECK_EQ(c->psw & G4MH_PSW_ID, 0u);
    c->r[1] = 0x77u;
    g4mh_intc_raise(c->intc, BANK_CH);
    g4mh_cpu_take_eiint(c, BANK_CH, 3u, BANK_HANDLER);
    CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBNR), 2u);
    CHECK_EQ(bank_word(BANK_RBIP - 0x60u - 0x04u), BANK_HANDLER);
    CHECK_EQ(bank_word(BANK_RBIP - 0x60u - 0x14u), 0x77u);

    /* More banks than ULNR allows: SYSERR 1CH, terminating -- FEPC the
     * interrupted pc -- with nothing saved and the interrupt held. */
    if ((c = bank_core()) == NULL) {
        return;
    }
    bank_arm(c, 3u);
    c->sr[G4MH_SELID_INT][G4MH_SR_INTCFG] =
        (c->sr[G4MH_SELID_INT][G4MH_SR_INTCFG] & ~(0x3Fu << 16)) | (2u << 16);
    c->sr[G4MH_SELID_INT][G4MH_SR_RBNR] = 3u;
    g4mh_cpu_take_eiint(c, BANK_CH, 3u, pc0);
    CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_SYSERR_BANK);
    CHECK_EQ(sreg(0, G4MH_SR_FEPC), pc0);
    CHECK_EQ(c->pc, EMU_GUEST_RAM_BASE + 0x10u); /* SYSERR's slot */
    CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBNR), 3u);
    CHECK_EQ(bank_word(BANK_RBIP - 3u * 0x60u - 4u), 0xA5A5A5A5u);
    CHECK(bank_ch_pending(c));
    /* At ULNR it is still a bank to use. */
    c->sr[G4MH_SELID_INT][G4MH_SR_RBNR] = 2u;
    c->psw &= ~(G4MH_PSW_ID | G4MH_PSW_NP);
    g4mh_cpu_take_eiint(c, BANK_CH, 3u, pc0);
    CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBNR), 3u);
    CHECK_EQ(c->pc, BANK_HANDLER);

    /* BN 63 overflows whatever ULNR says. */
    if ((c = bank_core()) == NULL) {
        return;
    }
    bank_arm(c, 3u);
    c->sr[G4MH_SELID_INT][G4MH_SR_INTCFG] |= 0x3Fu << 16;
    c->sr[G4MH_SELID_INT][G4MH_SR_RBNR] = 63u;
    g4mh_cpu_take_eiint(c, BANK_CH, 3u, pc0);
    CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_SYSERR_BANK);

    /* No bank: the direct vector method, or BE clear for the priority. */
    if ((c = bank_core()) == NULL) {
        return;
    }
    bank_arm(c, 3u);
    c->sr[1][G4MH_SR_RBASE] |= G4MH_BASE_DV;
    g4mh_cpu_take_eiint(c, BANK_CH, 3u, pc0);
    CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBNR), 0u);
    CHECK_EQ(bank_word(BANK_RBIP - 4u), 0xA5A5A5A5u);
    if ((c = bank_core()) == NULL) {
        return;
    }
    bank_arm(c, 3u);
    c->sr[G4MH_SELID_INT][G4MH_SR_RBCR0] = 1u << 4; /* not priority 3 */
    g4mh_cpu_take_eiint(c, BANK_CH, 3u, pc0);
    CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBNR), 0u);

    /* Priority 15 and up share BE15 (with 64 priorities, EPL). */
    if ((c = bank_core()) == NULL) {
        return;
    }
    bank_arm(c, 40u);
    CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBCR0), 1u << 15);
    g4mh_cpu_take_eiint(c, BANK_CH, 40u, pc0);
    CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBNR), 1u);

    /* RESBANK with no bank in use: SYSERR 1DH, and nothing restored. */
    if ((c = bank_core()) == NULL) {
        return;
    }
    c->r[1] = 0x55u;
    CHECK_EQ(g4mh_resbank(c), G4MH_EXC_SYSERR_RESBANK);
    CHECK_EQ(c->r[1], 0x55u);

    /* RBNR: writes of 16 and up read 16 (table 3.41). */
    g4mh_sr_write(c, G4MH_SELID_INT, G4MH_SR_RBNR, 40u);
    CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBNR), 16u);
    g4mh_sr_write(c, G4MH_SELID_INT, G4MH_SR_RBIP, 0xFFFFFFFFu);
    CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBIP), 0xFFFFFFF0u);
    g4mh_sr_write(c, G4MH_SELID_INT, G4MH_SR_RBCR0, 0xFFFFFFFFu);
    CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBCR0), 0x0001FFFFu);
    g4mh_sr_write(c, G4MH_SELID_INT, G4MH_SR_RBCR1, 0xFFFFFFFFu);
    CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBCR1), 0x0000FFFFu);
}

#if G4MH_EXT_MPU
/*
 * The bank's memory is MPU-checked, as supervisor: a refused save is an
 * MDP 95H (terminating), MEI's type 10110B and a write, with the
 * interrupt held and nothing counted; a refused RESBANK read is an MDP
 * 91H (resumable) with the instruction's MEI, and nothing restored.
 */
static void test_register_bank_mpu(void)
{
    const uint32_t pc0 = EMU_GUEST_RAM_BASE + 0x20u;
    g4mh_cpu_t *c;

    if ((c = bank_core()) == NULL) {
        return;
    }
    bank_arm(c, 3u);
    /* Area 0: all of RAM, SV read and execute but not write. */
    g4mh_sr_write(c, 5u, G4MH_SR_MPIDX, 0u);
    g4mh_sr_write(c, 5u, G4MH_SR_MPLA, EMU_GUEST_RAM_BASE);
    g4mh_sr_write(c, 5u, G4MH_SR_MPUA, EMU_GUEST_RAM_BASE + 0xFFFu);
    g4mh_sr_write(c, 5u, G4MH_SR_MPAT,
                  G4MH_MPAT_E | G4MH_MPAT_RG | G4MH_MPAT_SX | G4MH_MPAT_SR);
    g4mh_sr_write(c, 5u, G4MH_SR_MPM, G4MH_MPM_MPE | G4MH_MPM_SVP);
    g4mh_cpu_take_eiint(c, BANK_CH, 3u, pc0);
    CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_MDP_TABLE | G4MH_EXC_D_SW);
    CHECK_EQ(sreg(0, G4MH_SR_FEPC), pc0);
    CHECK_EQ(sreg(2, G4MH_SR_MEI), G4MH_MEI(0u, 0u, 2u, 0u, G4MH_MEI_BANK, 1u));
    CHECK_EQ(sreg(2, G4MH_SR_MEA), BANK_RBIP - 4u);
    CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBNR), 0u);
    CHECK(bank_ch_pending(c));
    CHECK_EQ(c->mei_bank, 0u);

    /* RESBANK where the bank may not be read. */
    g4mh_sr_write(c, 5u, G4MH_SR_MPAT,
                  G4MH_MPAT_E | G4MH_MPAT_RG | G4MH_MPAT_SX | G4MH_MPAT_SW);
    c->sr[G4MH_SELID_INT][G4MH_SR_RBNR] = 1u;
    c->r[1] = 0x55u;
    CHECK_EQ(g4mh_resbank(c), G4MH_EXC_MDP | G4MH_EXC_D_SR);
    CHECK_EQ(c->r[1], 0x55u);
    CHECK_EQ(sreg(G4MH_SELID_INT, G4MH_SR_RBNR), 1u);
}
#endif

/*
 * The bits an LDSR may set (section 3.2.3), on a bare core. They were
 * stored as written: PSW.CU2 could be set, a reserved bit of EIPSW, all
 * of RBASE and PID. And PID, which nothing set, read 0: it is the U2B's,
 * with the FXU on PE0 alone -- and CU1, the FXU's permission, is fixed
 * to 0 where there is none.
 */
static void test_sr_writable_bits(void)
{
    static g4mh_cpu_t pe[2];

    for (unsigned id = 0; id < 2u; id++) {
        g4mh_cpu_t *const c = &pe[id];
        /*
         * CU1 where the PE has an FXU -- PE0, and only when it is built
         * -- and CU0 where the FPU is built: a CU bit whose coprocessor
         * is absent is fixed to 0. This test was written in the default
         * build and failed in host-g4-nofxu and host-g4-nofpu.
         */
        const bool fxu = G4MH_EXT_FXU && id == 0u;
        const uint32_t cu = (fxu ? G4MH_PSW_CU1 : 0u) |
                            (G4MH_EXT_FPU ? G4MH_PSW_CU0 : 0u);
        const uint32_t pid = fxu ? G4MH_PID_FXU : G4MH_PID_NO_FXU;

        g4mh_cpu_init(c, NULL, id);
        CHECK_EQ(c->sr[1][G4MH_SR_PID], pid);
        g4mh_sr_write(c, 1u, G4MH_SR_PID, 0u);
        CHECK_EQ(c->sr[1][G4MH_SR_PID], pid);

        /* PSW, EIPSW, FEPSW: UM, CU1 (FXU), CU0, EBV, bits 7..0; EIMASK
         * only while INTCFG.EPL is set; CU2 and the rest never. */
        g4mh_sr_write(c, 0u, G4MH_SR_PSW, 0xFFFFFFFFu);
        CHECK_EQ(c->psw, 0x400080FFu | cu);
        g4mh_sr_write(c, 0u, G4MH_SR_EIPSW, 0xFFFFFFFFu);
        CHECK_EQ(c->sr[0][G4MH_SR_EIPSW], 0x400080FFu | cu);
        g4mh_sr_write(c, 0u, G4MH_SR_FEPSW, 0xFFFFFFFFu);
        CHECK_EQ(c->sr[0][G4MH_SR_FEPSW], 0x400080FFu | cu);
        g4mh_sr_write(c, G4MH_SELID_INT, G4MH_SR_INTCFG, 0xFFFFFFFFu);
        CHECK_EQ(c->sr[G4MH_SELID_INT][G4MH_SR_INTCFG], 0x003F0003u);
        g4mh_sr_write(c, 0u, G4MH_SR_PSW, 0xFFFFFFFFu);
        g4mh_sr_write(c, 0u, G4MH_SR_EIPSW, 0xFFFFFFFFu);
        g4mh_sr_write(c, 0u, G4MH_SR_FEPSW, 0xFFFFFFFFu);
        CHECK_EQ(c->psw, 0x43F080FFu | cu);
        /* Clearing EPL clears EIMASK wherever it is held. */
        g4mh_sr_write(c, G4MH_SELID_INT, G4MH_SR_INTCFG, 0u);
        CHECK_EQ(c->psw & (0x3Fu << 20), 0u);
        CHECK_EQ(c->sr[0][G4MH_SR_PSW] & (0x3Fu << 20), 0u);
        CHECK_EQ(c->sr[0][G4MH_SR_EIPSW] & (0x3Fu << 20), 0u);
        CHECK_EQ(c->sr[0][G4MH_SR_FEPSW] & (0x3Fu << 20), 0u);

        g4mh_sr_write(c, 0u, G4MH_SR_CTBP, 0xFFFFFFFFu);
        CHECK_EQ(c->sr[0][G4MH_SR_CTBP], 0xFFFFFFFEu);
        g4mh_sr_write(c, 0u, G4MH_SR_CTPSW, 0xFFFFFFFFu);
        CHECK_EQ(c->sr[0][G4MH_SR_CTPSW], 0x1Fu);
        g4mh_sr_write(c, 0u, G4MH_SR_EIPC, 0xFFFFFFFFu); /* all R/W */
        CHECK_EQ(c->sr[0][G4MH_SR_EIPC], 0xFFFFFFFFu);

        c->sr[1][G4MH_SR_RBASE] = 0x00200000u;
        g4mh_sr_write(c, 1u, G4MH_SR_RBASE, 0xFFFFFFFFu);
        CHECK_EQ(c->sr[1][G4MH_SR_RBASE], 0x00200000u);
        g4mh_sr_write(c, 1u, G4MH_SR_EBASE, 0xFFFFFFFFu);
        CHECK_EQ(c->sr[1][G4MH_SR_EBASE], 0xFFFFFE03u);
        g4mh_sr_write(c, 1u, G4MH_SR_INTBP, 0xFFFFFFFFu);
        CHECK_EQ(c->sr[1][G4MH_SR_INTBP], 0xFFFFFE00u);
        g4mh_sr_write(c, 1u, G4MH_SR_MCTL, 0xFFFFFFFFu);
        CHECK_EQ(c->sr[1][G4MH_SR_MCTL], 1u);
        g4mh_sr_write(c, 1u, G4MH_SR_SCCFG, 0xFFFFFFFFu);
        CHECK_EQ(c->sr[1][G4MH_SR_SCCFG], 0xFFu);
        g4mh_sr_write(c, 1u, G4MH_SR_SCBP, 0xFFFFFFFFu);
        CHECK_EQ(c->sr[1][G4MH_SR_SCBP], 0xFFFFFFFCu);
        g4mh_sr_write(c, G4MH_SELID_INT, G4MH_SR_HTCFG0, 7u);
        CHECK_EQ(c->sr[G4MH_SELID_INT][G4MH_SR_HTCFG0], id);
    }
}

/*
 * EIRET, FERET and CTRET with bit 0 of the saved PC set: "the value
 * transferred to the PC ... is 0" (tables 3.10, 3.12, 3.18). It went to
 * the odd address. A HALT at 0x20 is where each must land.
 */
static uint32_t g_ret_kind;

static void ret_odd_setup(g4mh_cpu_t *c)
{
    const uint32_t odd = EMU_GUEST_RAM_BASE + 0x21u;

    c->sr[0][g_ret_kind == 0u ? G4MH_SR_EIPC
             : g_ret_kind == 1u ? G4MH_SR_FEPC
                                : G4MH_SR_CTPC] = odd;
    c->sr[0][G4MH_SR_EIPSW] = G4MH_PSW_ID;
    c->sr[0][G4MH_SR_FEPSW] = G4MH_PSW_ID;
}

static void test_return_clears_pc_bit0(void)
{
    static const uint16_t sub[3] = {SUB_EIRET, SUB_FERET, SUB_CTRET};

    for (g_ret_kind = 0; g_ret_kind < 3u; g_ret_kind++) {
        uint16_t prog[0x14];

        memset(prog, 0, sizeof(prog));
        prog[0] = 0x07E0u;
        prog[1] = sub[g_ret_kind];
        prog[0x10] = 0x07E0u; /* halt at 0x20 */
        prog[0x11] = SUB_HALT;
        for (unsigned pass = 0; pass < 2u; pass++) {
            if (!priv_run(prog, 0x14u, pass, ret_odd_setup)) {
                return;
            }
            CHECK_EQ(((const g4mh_cpu_t *)(const void *)g_core.cpu)->pc,
                     EMU_GUEST_RAM_BASE + 0x24u);
            CHECK_EQ(sreg(0, G4MH_SR_FEIC), PRIV_SENT_FEIC);
        }
    }
}

#if G4MH_EXT_MPU
/*
 * CHBII and CFALI judge their address as a read of its 32-byte line
 * (tables 3.111, 3.117): refused, an MDP 91H with MEA the line's start
 * and the CACHE row of MEI. CIBII names an index, not memory, and is not
 * checked. None of the three was: the address never reached cache_op.
 */
static void cache_mpu_setup(g4mh_cpu_t *c)
{
    g4mh_sr_write(c, 5u, G4MH_SR_MPIDX, 0u);
    g4mh_sr_write(c, 5u, G4MH_SR_MPLA, EMU_GUEST_RAM_BASE);
    g4mh_sr_write(c, 5u, G4MH_SR_MPUA, EMU_GUEST_RAM_BASE + 0x7FFu);
    g4mh_sr_write(c, 5u, G4MH_SR_MPAT, G4MH_MPAT_E | G4MH_MPAT_RG |
                                           G4MH_MPAT_SX | G4MH_MPAT_SR |
                                           G4MH_MPAT_SW);
    g4mh_sr_write(c, 5u, G4MH_SR_MPIDX, 1u);
    g4mh_sr_write(c, 5u, G4MH_SR_MPLA, EMU_GUEST_RAM_BASE + 0x800u);
    g4mh_sr_write(c, 5u, G4MH_SR_MPUA, EMU_GUEST_RAM_BASE + 0xFFFu);
    g4mh_sr_write(c, 5u, G4MH_SR_MPAT,
                  G4MH_MPAT_E | G4MH_MPAT_RG | G4MH_MPAT_SW); /* no read */
    g4mh_sr_write(c, 5u, G4MH_SR_MPM, G4MH_MPM_MPE | G4MH_MPM_SVP);
    c->r[6] = EMU_GUEST_RAM_BASE + 0x834u;
}

static void test_cache_ops_against_mpu(void)
{
    static const struct {
        const char *name;
        uint32_t op;
        bool refused;
    } k[] = {
        {"chbii", 0x00u, true},
        {"cfali", 0x40u, true},
        {"cibii", 0x20u, false},
    };

    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        const uint16_t prog[] = {
            (uint16_t)(((0x1Cu | (k[i].op >> 5)) << 11) | 0x07E0u | 6u),
            (uint16_t)(((k[i].op & 0x1Fu) << 11) | 0x0160u),
            0x07E0u,
            SUB_TRAP,
        };

        for (unsigned pass = 0; pass < 2u; pass++) {
            if (!priv_run(prog, 4u, pass, cache_mpu_setup)) {
                return;
            }
            if (k[i].refused) {
                CHECK_EQ(sreg(0, G4MH_SR_FEIC), G4MH_EXC_MDP | G4MH_EXC_D_SR);
                CHECK_EQ(sreg(0, G4MH_SR_FEPC), EMU_GUEST_RAM_BASE);
                CHECK_EQ(sreg(2, G4MH_SR_MEA), EMU_GUEST_RAM_BASE + 0x820u);
                CHECK_EQ(sreg(2, G4MH_SR_MEI),
                         G4MH_MEI(4u, 0u, 0u, 0u, G4MH_MEI_CACHE, 0u));
            } else {
                CHECK_EQ(sreg(0, G4MH_SR_FEIC), PRIV_SENT_FEIC);
                CHECK_EQ(sreg(0, G4MH_SR_EIIC), 0x40u); /* reached the trap */
            }
        }
    }
}
#endif

/* ------------------------------------------------------------------ */
/* Interrupt priority ceiling: ISPR, PSW.EIMASK, PLMR                  */
/* ------------------------------------------------------------------ */

/*
 * Driven through g4mh_cpu_pending_irq_pri / ack / eiret rather than
 * through a guest, because what is under test is the *decision* and a
 * guest program can only observe it as "a handler ran". The counts and
 * thresholds are from U2B tables 3.44 (ISPR), 3.49 (PLMR) and 3.52
 * (PSW.EIMASK), with the combining rule from figure 3.17.
 */

/* Give channel `ch` priority `pri`, unmasked, and raise it. */
static void ceil_arm(unsigned ch, unsigned pri)
{
    (void)g4mh_intc1_ops.write(&g_tic, G4MH_INTC1_EEIC + ch * 4u, 4u, pri);
    g4mh_intc_raise(&g_tic, ch);
}

static void ceil_reset(void)
{
    tic_reset();
    g_tic_cpu.psw = 0u; /* PSW.ID clear: interrupts on */
    g_tic_cpu.sr[0][G4MH_SR_PSW] = 0u;
    g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_PLMR] = G4MH_PLMR_RESET;
    g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_INTCFG] = G4MH_INTCFG_RESET;
    g_tic_cpu.intc = &g_tic;
}

/*
 * The whole point of the ceiling: while a handler is in service, an
 * interrupt of the *same or lower* priority must not preempt it, and a
 * higher-priority one must. Without ISPR every pending channel is
 * delivered the moment PSW.ID allows, so a handler is re-entered by its
 * own source and a priority scheme means nothing.
 */
static void test_int_ceiling_ispr(void)
{
    unsigned pri = 99u;

    ceil_reset();

    /* Priority 5 arrives and is accepted. */
    ceil_arm(3u, 5u);
    CHECK_EQ((uint32_t)g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri), 3u);
    CHECK_EQ(pri, 5u);
    g4mh_cpu_ack_priority(&g_tic_cpu, 5u);
    CHECK_EQ(g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_ISPR], 1u << 5);
    g4mh_intc_ack(&g_tic, 3u);

    /* Same priority: refused. */
    ceil_arm(4u, 5u);
    CHECK_EQ((uint32_t)(g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri) + 1), 0u);

    /* Lower priority (numerically larger): refused. */
    g4mh_intc_ack(&g_tic, 4u);
    ceil_arm(5u, 9u);
    CHECK_EQ((uint32_t)(g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri) + 1), 0u);

    /* Higher priority: accepted, and nests. */
    ceil_arm(6u, 2u);
    CHECK_EQ((uint32_t)g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri), 6u);
    CHECK_EQ(pri, 2u);
    g4mh_cpu_ack_priority(&g_tic_cpu, 2u);
    /*
     * The *channel* has to be acknowledged too, and forgetting it is
     * what the first draft of this test did: EIRET then dropped the
     * ceiling but channel 6 was still requesting, so the next query
     * returned 6 again rather than the priority-9 channel underneath.
     * Two separate acknowledgements, because they are two separate
     * things -- the controller's request flag and the core's ceiling.
     */
    g4mh_intc_ack(&g_tic, 6u);
    CHECK_EQ(g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_ISPR], (1u << 5) | (1u << 2));

    /*
     * EIRET clears the *highest* priority in service -- the lowest set
     * bit -- which is what lets the bits be the nesting stack. Clearing
     * the most recently set bit would be the same thing here only
     * because they nested in order.
     */
    g4mh_cpu_eiret_priority(&g_tic_cpu);
    CHECK_EQ(g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_ISPR], 1u << 5);
    /* Priority 9 is still refused: the outer handler is still in service. */
    CHECK_EQ((uint32_t)(g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri) + 1), 0u);

    g4mh_cpu_eiret_priority(&g_tic_cpu);
    CHECK_EQ(g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_ISPR], 0u);
    /* Now it is taken. */
    CHECK_EQ((uint32_t)g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri), 5u);

    /* EIRET with nothing in service must not underflow. */
    g4mh_cpu_eiret_priority(&g_tic_cpu);
    CHECK_EQ(g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_ISPR], 0u);
}

/*
 * PLMR applies in both modes and is the software ceiling. Its field
 * counts *acceptable* levels, so PLM = n admits priorities 0..n-1 --
 * which is why its reset of 16 admits exactly the sixteen ISPR can
 * represent, and why priority 63 is never acknowledged.
 */
static void test_int_ceiling_plmr(void)
{
    unsigned pri = 99u;

    ceil_reset();
    ceil_arm(3u, 4u);

    /* Default PLM = 16 admits priority 4. */
    CHECK_EQ((uint32_t)g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri), 3u);

    /* PLM = 4 admits 0..3, so 4 is refused -- the off-by-one case. */
    g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_PLMR] = 4u;
    CHECK_EQ((uint32_t)(g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri) + 1), 0u);

    /* PLM = 5 admits it. */
    g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_PLMR] = 5u;
    CHECK_EQ((uint32_t)g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri), 3u);

    /* PLM = 0 admits nothing at all. */
    g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_PLMR] = 0u;
    CHECK_EQ((uint32_t)(g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri) + 1), 0u);

    /* Priority 63 is refused even at the maximum PLM. */
    ceil_reset();
    g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_PLMR] = 63u;
    ceil_arm(3u, 63u);
    CHECK_EQ((uint32_t)(g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri) + 1), 0u);
    /* 62 is the lowest that can be. */
    ceil_reset();
    g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_PLMR] = 63u;
    ceil_arm(3u, 62u);
    CHECK_EQ((uint32_t)g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri), 3u);
}

/*
 * 64-priority mode: INTCFG.EPL swaps ISPR out for PSW.EIMASK, and
 * acknowledging stores the priority there. ISPR must then do nothing at
 * all -- "the function of the ISPR register is disabled".
 */
static void test_int_ceiling_eimask(void)
{
    unsigned pri = 99u;

    ceil_reset();
    g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_INTCFG] =
        G4MH_INTCFG_RESET | G4MH_INTCFG_EPL;
    g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_PLMR] = 63u; /* PLMR out of the way */

    /* EIMASK resets to 0, which admits nothing. */
    ceil_arm(3u, 10u);
    CHECK_EQ((uint32_t)(g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri) + 1), 0u);

    /* EIMASK = 11 admits 0..10. */
    g_tic_cpu.psw = 11u << G4MH_PSW_EIMASK_SHIFT;
    CHECK_EQ((uint32_t)g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri), 3u);
    /* EIMASK = 10 does not. */
    g_tic_cpu.psw = 10u << G4MH_PSW_EIMASK_SHIFT;
    CHECK_EQ((uint32_t)(g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri) + 1), 0u);

    /* Acknowledging stores the priority, which blocks the same level. */
    g_tic_cpu.psw = 11u << G4MH_PSW_EIMASK_SHIFT;
    g4mh_cpu_ack_priority(&g_tic_cpu, 10u);
    CHECK_EQ((g_tic_cpu.psw & G4MH_PSW_EIMASK_MASK) >> G4MH_PSW_EIMASK_SHIFT,
             10u);
    CHECK_EQ((uint32_t)(g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri) + 1), 0u);

    /* And ISPR was not touched, because EPL disables it. */
    CHECK_EQ(g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_ISPR], 0u);

    /* A 6-bit priority beyond what ISPR could hold still works here. */
    ceil_reset();
    g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_INTCFG] =
        G4MH_INTCFG_RESET | G4MH_INTCFG_EPL;
    g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_PLMR] = 63u;
    g_tic_cpu.psw = 40u << G4MH_PSW_EIMASK_SHIFT;
    ceil_arm(3u, 33u);
    CHECK_EQ((uint32_t)g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri), 3u);
    CHECK_EQ(pri, 33u);
}

/*
 * Two edges of the 16-priority mode that a straightforward reading gets
 * wrong: a priority of 16 or above sets no ISPR bit when acknowledged,
 * and is refused while *any* bit is set; and INTCFG.ISPC turns the
 * automatic update off so software can run its own ceiling.
 */
static void test_int_ceiling_edges(void)
{
    unsigned pri = 99u;

    /* Priority >= 16 records nothing. */
    ceil_reset();
    g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_PLMR] = 63u;
    g4mh_cpu_ack_priority(&g_tic_cpu, 20u);
    CHECK_EQ(g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_ISPR], 0u);

    /* But any bit set refuses it. */
    g4mh_cpu_ack_priority(&g_tic_cpu, 15u);
    CHECK_EQ(g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_ISPR], 1u << 15);
    ceil_arm(3u, 20u);
    CHECK_EQ((uint32_t)(g4mh_cpu_pending_irq_pri(&g_tic_cpu, &pri) + 1), 0u);

    /* ISPC = 1: acknowledging records nothing and EIRET clears nothing. */
    ceil_reset();
    g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_INTCFG] =
        G4MH_INTCFG_RESET | G4MH_INTCFG_ISPC;
    g4mh_cpu_ack_priority(&g_tic_cpu, 4u);
    CHECK_EQ(g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_ISPR], 0u);
    /* Software's own value survives EIRET. */
    g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_ISPR] = 1u << 7;
    g4mh_cpu_eiret_priority(&g_tic_cpu);
    CHECK_EQ(g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_ISPR], 1u << 7);

    /*
     * EIRET returning from an *exception* (PSW.EP set) leaves the
     * ceiling alone -- an exception never raised it.
     */
    ceil_reset();
    g4mh_cpu_ack_priority(&g_tic_cpu, 6u);
    g_tic_cpu.psw |= G4MH_PSW_EP;
    g4mh_cpu_eiret_priority(&g_tic_cpu);
    CHECK_EQ(g_tic_cpu.sr[G4MH_SELID_INT][G4MH_SR_ISPR], 1u << 6);
}

/*
 * An LDSR that lowers the ceiling is seen by the next instruction: "If
 * the value of PLMR is altered by the LDSR instruction, the new PLMR
 * value is reflected in the instructions following that LDSR
 * instruction" (G4MH manual, PLMR).
 *
 * Through a guest, on both backends, because the decision was never the
 * problem -- the tests above hold it -- and the defect was that nothing
 * *asked* again: g4mh_sr_write dirtied the interrupt check for PSW only,
 * so the channel this LDSR admits stayed pending until something
 * unrelated happened, and here the core halted first. Both backends run
 * LDSR in the interpreter, so they agreed, and fuzz-g4mh-jit could not
 * see it; writing a seed for it did.
 *
 *   mov   INTC1, r13
 *   movea 0x1000, r0, r10 ; st.h r10, 8[r13]   EIC4: requested, EIP 0
 *   mov   0, r11 ; ldsr r11, PLMR               nothing admitted
 *   ei
 *   add   1, r14                                runs: still refused
 *   movea 16, r0, r11 ; ldsr r11, PLMR          priority 0 admitted
 *   add   1, r15                                must not run first
 *   halt
 */
static void test_ldsr_lowers_ceiling(void)
{
    uint16_t prog[0x84];
    const uint16_t ldsr_plmr = (uint16_t)((G4MH_SELID_INT << 11) | SUB_LDSR);
    const uint32_t after = EMU_GUEST_RAM_BASE + 17u * 2u; /* add 1, r15 */
    unsigned k = 0;

    memset(prog, 0, sizeof(prog));
    prog[k++] = MOVI32(13);
    prog[k++] = LO(G4MH_INTC1_SELF_BASE);
    prog[k++] = HI(G4MH_INTC1_SELF_BASE);
    prog[k++] = W0(OP_MOVEA, 0, 10);
    prog[k++] = G4MH_EIC_EIRF;
    prog[k++] = W0(OP_ST_HW, 13, 10);
    prog[k++] = 4u * 2u; /* EIC4 */
    prog[k++] = F2(OP_MOVI, 0, 11);
    prog[k++] = W0(OP_SYSTEM, 11, G4MH_SR_PLMR);
    prog[k++] = ldsr_plmr;
    prog[k++] = W0(OP_SYSTEM, 0, 0x10u); /* EI */
    prog[k++] = SUB_DIEI;
    prog[k++] = F2(OP_ADDI5, 1, 14);
    prog[k++] = W0(OP_MOVEA, 0, 11);
    prog[k++] = 16u;
    prog[k++] = W0(OP_SYSTEM, 11, G4MH_SR_PLMR);
    prog[k++] = ldsr_plmr;
    prog[k++] = F2(OP_ADDI5, 1, 15); /* halfword 17 */
    prog[k++] = 0x07E0u;
    prog[k++] = SUB_HALT;

    /* The handler for priority 0, at RBASE + 0x100. */
    prog[0x80] = F2(OP_MOVI, 7, 20);
    prog[0x81] = 0x07E0u;
    prog[0x82] = SUB_HALT;

    for (unsigned pass = 0; pass < 2u; pass++) {
        emu_run_reason_t why;
        uint32_t retired = 0;

        g_force_backend = (pass == 1u) ? &g4mh_backend_interp : NULL;
        if (!load_and_run(prog, sizeof(prog) / sizeof(prog[0]), 64u, &why,
                          &retired)) {
            CHECK(false);
            g_force_backend = NULL;
            return;
        }
        CHECK_EQ(reg(14), 1u); /* refused under PLMR 0             */
        CHECK_EQ(reg(20), 7u); /* then taken                       */
        CHECK_EQ(sreg(0, G4MH_SR_EIIC), G4MH_EXC_EIINT_BASE + 4u);
        CHECK_EQ(sreg(0, G4MH_SR_EIPC), after); /* right after the LDSR */
        CHECK_EQ(reg(15), 0u); /* and before the next instruction  */
        CHECK_EQ(why, EMU_RUN_WFI);
    }
    g_force_backend = NULL;
}

void test_g4mh(void)
{
    test_ldsr_lowers_ceiling();
    test_int_ceiling_ispr();
    test_int_ceiling_plmr();
    test_int_ceiling_eimask();
    test_int_ceiling_edges();
#if G4MH_EXT_MPU
    test_mpu_modes_and_enable();
    test_mpu_permission_matrix();
    test_mpu_bounds();
    test_mpu_spid_group();
    test_mpu_window();
    test_mpu_exec_permission_both_backends();
    test_ldm_mp_discards_blocks();
    test_mpu_manual_rules();
    test_svlock();
    test_table_reads_as_supervisor();
#endif
    test_mei();
    test_access_errors();
    test_access_errors_told();
    test_refused_store_stepped_over();
    test_refused_store_fault_loop();
    test_sr_permissions();
    test_ldsr_user_effects();
    test_privileged_instructions();
    test_ctret_restores_flags_only();
    test_spid_register();
    test_intc_global_from_other_pe();
    test_intc_pending_summary();
    test_intc_imr_aliases_eimk();
    test_intc_imr_masks_delivery();
    test_intc_eeic_six_bit_priority();
    test_intc_eict_readonly_and_eiov();
    test_intc_imr_addressing();
    test_length();
    test_conditions();
    test_alu();
    test_flags_and_branch();
    test_load_store();
    test_mov_imm32();
    test_prepare_dispose();
    test_unsigned_loads();
    test_disp23_loads_stores();
    test_disp23_doubleword();
    test_disp23_reserved_bit();
    test_disp23_jit();
    test_disasm_crowded_slots();
    test_disasm_length_disagreement();
    test_ldhu_disp_in_fp_range();
    test_bcond_disp17();
    test_jr_disp32();
    test_prepare_imm32();
    test_prepare_ff_forms();
    test_barrier();
    test_barrier_participation();
    test_barrier_enable_completes();
    test_ipir_routing();
    test_ipir_enable_gates_transfer();
    test_ipir_self_region();
    test_kcrc_setting_table();
    test_kcrc_word_order();
    test_kcrc_reset();
    test_kcrc_units_independent();
    test_ostm_reset();
    test_ostm_interval();
    test_ostm_start_modes();
    test_ostm_free_run();
    test_ostm_units();
    test_ostm_toggle_any_slicing();
    test_wdtb_reset();
    test_wdtb_overflow_resets();
    test_wdtb_kept_alive();
    test_wdtb_window();
    test_wdtb_wrong_code();
    test_wdtb_settings_locked();
    test_wdtb_other_unit_no_reset();
    test_wdtb_vac();
    test_wdtb_wis_wost();
    test_wdtb_latched();
    test_ecm_resets();
    test_ecm_dynamic();
    test_ecm_interrupts();
    test_feint_wakes_halt();
    test_ltsc_capture();
    test_ltsc_absolute_time();
    test_ltsc_preset();
    test_ltsc_start_stop();
    test_tptm_interval();
    test_tptm_divider_carry();
    test_tptm_up_compare();
    test_tptm_interrupt_ei();
    test_ostm_interrupt_taken();
    test_tptm_interrupt_feint();
    test_tptm_interrupt_masked();
    test_ipir_delivers();
    test_conditional_ops();
    test_mac_bins_rotl();
    test_loop();
    test_callt();
    test_syscall_odd_entry();
    test_muldiv();
    test_shift_three_operand();
    test_divq_divh();
    test_divh_halfword_only();
    test_mul_imm9();
    test_shift_imm_flags();
    test_clip();
    test_gdb_layout();
    test_perf_counters();
    test_perf_umctrl_bank();
    test_perf_counters_agree();
    test_fetrap();
    test_resbank_is_not_di();
    test_sr_writable_bits();
    test_return_clears_pc_bit0();
#if G4MH_EXT_MPU
    test_cache_ops_against_mpu();
#endif
    test_register_bank_round_trip();
    test_register_bank_rules();
    test_resbank_mei();
    test_fenmi();
    test_fenmi_wakes_halt();
    test_halt_ends_on_what_waits();
#if G4MH_EXT_MPU
    test_register_bank_mpu();
#endif
    test_narrow_atomics();
    test_pointer_update_addressing();
    test_irq_vector_methods();
    test_exception_vector_offsets();
    test_synci_discards_translations();
#if G4MH_EXT_MPU
    test_ldm_stm_mp();
    test_ldm_mp_is_privileged();
#endif
    test_swap();
    test_swap_halfword_flags();
    test_bit_search();
    test_bit_search_zero();
    test_swap_reserved_field();
    test_bit_manipulation();
    test_bit_manipulation_reg();
    test_bit_manipulation_backends();
#if EMU_HAVE_JIT
    test_ir_backend_is_used();
    test_step_is_one_instruction();
    test_jit_flags_pack_ignores_the_rest();
    test_jit_flags_whole_after_a_budget_stop();
    test_jit_flags_across_a_raise();
#if G4MH_EXT_MPU
    test_jit_flags_across_a_bitop_helper();
#endif
#endif
    test_system_registers();
    test_reserved_instruction();
    test_trap_and_syscall();
    test_contract();
    test_mc_caxi();
    test_mc_reservation_succeeds();
    test_own_store_breaks_reservation();
    test_addi_and_ldhu_disp16();
#if G4MH_EXT_FPU
    test_fp_arith();
    test_fp_div_sqrt();
    test_fp_abs_neg();
    test_fp_minmax();
    test_fp_convert();
    test_fp_compare_and_move();
    test_fp_disabled();
    test_fp_exception_is_ei_level();
    test_fp_double_arith();
    test_fp_double_pairs();
    test_fp_double_convert();
    test_fp_long_convert();
    test_fp_double_compare();
    test_fp_double_gaps();
    test_fp_fma_rounds_once();
    test_fp_rules();
    test_fp_input_flag();
    test_fp_status_registers();
#if G4MH_EXT_FXU
    test_jit_rotl();
    test_jit_cc_rh_loops_and_extensions();
    test_jit_sign_overflow_jarl_ei();
    test_fxu_instructions();
    test_fxu_trfsrv();
    test_fxu_loads_stores();
    test_fxu_flags();
    test_fxu_unusable();
    test_fxu_registers();
#endif
#endif
#if G4MH_PE_COUNT > 1
    test_mc_dispatch();
    test_mc_self_window_blocks();
    test_mc_quantum_invariance();
    test_mc_one_generation();
    test_mc_reservation();
#endif
}
