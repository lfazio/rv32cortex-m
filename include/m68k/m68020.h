/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68020.h - what a 68020, a 68030 and a 68040 have that a 68000 has not.
 *
 * They are the same m68k_cpu_t, with this beside it: the registers MOVEC
 * and PMOVE reach, a third stack pointer, the memory management unit, the
 * coprocessor on the same F-line, and where code was last found. The
 * instructions are m68020_interp.c's, and the 68000's interpreter and its
 * translator know nothing of any of it.
 *
 * On a 68020 and a 68030 an access that is refused undoes the instruction.
 * The parts stack what they were in the middle of and go on from there; here
 * RTE runs the instruction again from its start, which a program can tell
 * only by what a device saw twice. What a handler can do with the frame --
 * answer the access itself and clear DF -- it can do here (m68020_cpu.c).
 *
 * A 68040 does run it again, when it was reading. A write that is refused is
 * the handler's to make: the instruction is over, and what it was to write is
 * in the frame (m68040.c).
 */
#ifndef M68020_H
#define M68020_H

#include "emu/emu_cpu.h"

#include "m68k_fpu.h"
#include "m68k_types.h"

#ifdef __cplusplus
extern "C" {
#endif

struct m68k_cpu;
struct m68k_insn;

typedef enum {
    M68K_MODEL_68000 = 0,
    M68K_MODEL_68020,
    M68K_MODEL_68EC020, /* 24 address lines, as an Amiga 1200's */
    M68K_MODEL_68030,
    M68K_MODEL_68040,
} m68k_model_t;

/* The status register has two trace bits and the master bit as well. */
#define M68020_SR_T1 0x8000u
#define M68020_SR_T0 0x4000u
#define M68020_SR_M 0x1000u
#define M68020_SR_SYS (M68020_SR_T1 | M68020_SR_T0 | M68K_SR_S | M68020_SR_M | M68K_SR_I)

/* Vectors a 68000 has not. */
#define M68K_VEC_COPROCESSOR 13u /* protocol violation */
#define M68K_VEC_FORMAT_ERROR 14u
#define M68K_VEC_MMU_CONFIG 56u

/* The stack frames, by the format in the word after the pc. */
#define M68020_FRAME_FOUR 0u
#define M68020_FRAME_THROWAWAY 1u
#define M68020_FRAME_SIX 2u
#define M68040_FRAME_POST 3u /* of a 68040's floating-point store */
#define M68040_FRAME_ACCESS 7u
#define M68020_FRAME_MID 9u
#define M68020_FRAME_SHORT_FAULT 10u
#define M68020_FRAME_LONG_FAULT 11u

/* The special status word of a fault's frame (68030 UM figure 8-9). */
#define M68020_SSW_FC 0x8000u
#define M68020_SSW_FB 0x4000u
#define M68020_SSW_RC 0x2000u
#define M68020_SSW_RB 0x1000u
#define M68020_SSW_DF 0x0100u
#define M68020_SSW_RM 0x0080u
#define M68020_SSW_READ 0x0040u

/* The 68030's translation control register, and a translation's status. */
#define M68030_TC_E 0x80000000u
#define M68030_TC_SRE 0x02000000u
#define M68030_TC_FCL 0x01000000u
#define M68030_MMUSR_B 0x8000u
#define M68030_MMUSR_L 0x4000u
#define M68030_MMUSR_S 0x2000u
#define M68030_MMUSR_W 0x0800u
#define M68030_MMUSR_I 0x0400u
#define M68030_MMUSR_M 0x0200u
#define M68030_MMUSR_T 0x0040u

/* The 68040's: of its frame, its translation control register, a transparent
 * translation register, a page's descriptor and MMUSR, which has the
 * descriptor's bits where they were. */
#define M68040_SSW_CP 0x8000u
#define M68040_SSW_CU 0x4000u
#define M68040_SSW_CT 0x2000u
#define M68040_SSW_CM 0x1000u
#define M68040_SSW_MA 0x0800u
#define M68040_SSW_ATC 0x0400u
#define M68040_SSW_LK 0x0200u
#define M68040_SSW_RW 0x0100u
#define M68040_WB_V 0x80u
#define M68040_TC_E 0x8000u
#define M68040_TC_P 0x4000u
#define M68040_TT_E 0x8000u
#define M68040_PAGE_W 0x004u
#define M68040_PAGE_U 0x008u
#define M68040_PAGE_M 0x010u
#define M68040_PAGE_S 0x080u
#define M68040_PAGE_G 0x400u
#define M68040_MMUSR_B 0x800u
#define M68040_MMUSR_T 0x002u
#define M68040_MMUSR_R 0x001u

/*
 * The address translation cache. The 68030's has 22 entries, any address in
 * any of them, and which goes when a 23rd comes is its own affair; the
 * 68040 has two of 64, four to a set. This one is indexed by the address, so
 * a program that changes a table and does not flush can find the old
 * translation where the part had lost it, and the other way about.
 */
#define M68030_ATC_BITS 7u
#define M68030_ATC_SIZE (1u << M68030_ATC_BITS)
#define M68030_ATC_NONE 0xFFFFFFFFu
typedef struct {
    uint32_t page; /* the logical address less its offset; NONE       */
    uint32_t phys; /* its frame's                                      */
    uint8_t fc;
    bool refused; /* the B bit: no translation, or not for this space  */
    bool guarded : 1; /* WP                                            */
    bool global : 1;  /* a 68040's, which some of its flushes leave    */
    bool modified;
} m68030_atc_t;

typedef struct {
    uint64_t crp, srp;
    uint32_t tc, tt0, tt1;
    uint16_t mmusr;
    /* what TC says, worked out as it is written */
    uint8_t shift; /* of a page: 8 to 15 */
    uint32_t offset; /* a page's size less one */
    m68030_atc_t atc[M68030_ATC_SIZE];
    uint64_t searches; /* counted for the report */
} m68030_mmu_t;

/* What a 68040 has for the 68030's registers; the cache of translations and
 * the page's size are in the one above. */
typedef struct {
    uint32_t urp, srp, mmusr;
    uint32_t dtt[2], itt[2]; /* for data, and for the program */
    uint16_t tc;
} m68040_mmu_t;

/* A bus cycle that was not made: what the frame is written from. */
typedef enum {
    M68020_FAULT_NONE = 0,
    M68020_FAULT_DATA,
    M68020_FAULT_FETCH,
    M68020_FAULT_ODD, /* a jump to an odd address */
} m68020_fault_kind_t;

typedef struct {
    uint8_t kind;
    uint8_t size;
    uint8_t fc;
    bool write;
    bool locked; /* of a read-modify-write */
    uint32_t addr;
    uint32_t value; /* what was to be written */
    uint32_t part;  /* which bus cycle of the instruction's: M68020_PART */
    /* a 68040's, of a whole access: no translation, or one that nobody
     * answered at; and if it was for the second of two pages */
    bool atc;
    bool second;
} m68020_fault_t;

/* The writes that a 68040's instruction can leave to the handler of their
 * fault: a bit field over five bytes has two, nothing that is done so has
 * more. */
#define M68040_POSTED_MAX 2u

/*
 * A bus cycle's name: the instruction's `nth` access to data, from 1, its
 * first page's part (0) or the next one's (1), and how many bytes come after
 * the part's. 0 is a cycle that is not named, a fetch or an exception's.
 */
#define M68020_PART(nth, second, after) ((nth) | ((second) << 8) | ((after) << 12))

/*
 * Four accesses are enough: a pointer, and the three long words of an
 * extended operand. MOVEM and FMOVEM have their progress beside.
 */
#define M68020_REDO_MAX 4u
typedef struct {
    uint8_t n; /* of `was` */
    uint8_t moved;
    uint16_t written; /* bit 2 * nth + second: of the first seven, writes */
    uint32_t ea;
    struct {
        uint8_t nth;
        uint8_t parts; /* bit 0 the first, 1 the second */
        uint32_t value;
    } was[M68020_REDO_MAX];
} m68020_redo_t;

static inline bool m68020_redoing(const m68020_redo_t *r)
{
    return (r->n | r->moved | r->written) != 0u;
}

typedef struct {
    uint8_t model; /* m68k_model_t */
    bool mapped; /* the MMU is on: an address is a logical one */
    /* An access is a move and no more: nothing of the above, and nothing
     * to do again. The interpreter's, kept by m68020_directly. */
    bool direct;
    bool flow; /* the last instruction changed the flow, for T0 */
    uint32_t addr_mask;

    /*
     * Where code was last found: the logical addresses from `code_from`
     * where an instruction of any length is whole in host memory, and where
     * that is. A span of 0 is none. What says otherwise empties it
     * (m68020_code_moved).
     */
    uint32_t code_from;
    uint32_t code_span;
    const uint8_t *code_host;
    uint32_t bus_epoch;

    /*
     * The pointer M has put aside: of the interrupt stack's and the master's
     * the one that is not the supervisor's now. other_sp is what it is on a
     * 68000, the other mode's.
     */
    uint32_t third_sp;
    uint32_t vbr, cacr, caar;
    uint8_t sfc, dfc;
    /* The function code of the bus cycle a device is asked in, which is not
     * the mode's where MOVES or a table search makes it. */
    uint8_t bus_fc;
    /* TC's E changes nothing: the machine is one without the MMU's work, as
     * a program of the 68000's time expects. Its machine's to say. */
    bool mmu_off;

    m68020_fault_t fault;
    /*
     * What the instruction need not do again when it is run again: the
     * accesses that a handler made in its place, by their number; what its
     * own reads were given; and of a MOVEM or FMOVEM how many registers it
     * had moved, and from where.
     */
    m68020_redo_t redo;
    uint32_t brief[M68020_REDO_MAX]; /* what `direct` reads were given, by nth */
    /* a 68040's: writes that were refused, of an instruction that goes on */
    m68020_fault_t posted[M68040_POSTED_MAX];
    uint8_t posted_n;
    uint32_t line[4]; /* what MOVE16 was to write */

    m68030_mmu_t mmu;
    m68040_mmu_t mmu40;
    m68k_fpu_t fpu; /* model NONE: the F-line is refused */
    /* What to say when it stops for want of a page to stack a fault on,
     * where the machine knows of a reason; or NULL. */
    const char *lost_why;
} m68020_t;

/* ------------------------------------------------------------------ */
/* The core outside an instruction (m68020_cpu.c)                      */
/* ------------------------------------------------------------------ */

/* Which part it is; before the first reset. */
void m68020_set_model(struct m68k_cpu *c, m68k_model_t model, m68k_fpu_model_t fpu);
/* What a reset does beside the 68000's. */
void m68020_reset(struct m68k_cpu *c);

/* The stack pointers after a write to the system byte (m68k_set_sys), and
 * the two that have names of their own. */
void m68020_sp_follow(struct m68k_cpu *c, uint32_t was, uint32_t now);
uint32_t m68020_get_msp(const struct m68k_cpu *c);
uint32_t m68020_get_isp(const struct m68k_cpu *c);
void m68020_set_msp(struct m68k_cpu *c, uint32_t v);
void m68020_set_isp(struct m68k_cpu *c, uint32_t v);

/* Whatever says where code is has moved: S, the MMU, the bus. The second is
 * what every translated block was made under too (m68020_remapped). */
static inline void m68020_code_moved(m68020_t *e)
{
    e->code_span = 0u;
}

void m68020_remapped(struct m68k_cpu *c);
/* A 68040's tables may say something else of any page, of one, or are another
 * user's: `what` is an m68k_tables_t. */
void m68020_tables(struct m68k_cpu *c, uint32_t what, uint32_t page);

static inline void m68020_directly(m68020_t *e)
{
    e->direct = !e->mapped && !m68020_redoing(&e->redo);
}

/*
 * One access of an instruction, in the space `fc`, of 1, 2 or 4 bytes at any
 * address. False when it was refused, and then `fault` says what. `nth` is
 * the instruction's count of them.
 */
bool m68020_read(struct m68k_cpu *c, uint32_t addr, uint32_t size, uint32_t fc,
                 bool locked, uint32_t nth, uint32_t *out);
bool m68020_write(struct m68k_cpu *c, uint32_t addr, uint32_t size, uint32_t fc,
                  bool locked, uint32_t nth, uint32_t val);
/* That the instruction's nth access was a read, and of what: for one that has
 * been made without these. */
void m68020_was_read(struct m68k_cpu *c, uint32_t nth, uint32_t value);
/* The same at a physical address, of 1 to 4 bytes, for whom has translated
 * it: false when nothing answered. */
bool m68020_phys_read(struct m68k_cpu *c, uint32_t addr, uint32_t size, uint32_t fc,
                      uint32_t *out);
bool m68020_phys_write(struct m68k_cpu *c, uint32_t addr, uint32_t size, uint32_t fc,
                       uint32_t v);
/* A word of the program; and the window it is in, if it has one. */
bool m68020_fetch(struct m68k_cpu *c, uint32_t addr, uint16_t *out);
void m68020_find_code(struct m68k_cpu *c, uint32_t pc);

/*
 * An exception: `ret_pc` in the frame, and `insn_pc` after it in one that
 * has more than four words. False when the stack or the vector refused, and `fault` has it.
 */
bool m68020_exception(struct m68k_cpu *c, uint32_t vector, uint32_t ret_pc,
                      uint32_t format, uint32_t insn_pc);
/* An interrupt acknowledged with `vector`, at the instruction to come. */
void m68020_interrupt(struct m68k_cpu *c, uint32_t level, uint32_t vector);
/* The fault that is waiting, of the instruction at `pc`. */
void m68020_take_fault(struct m68k_cpu *c, uint32_t pc);
/* RTE, the instruction. False when it was refused: `fault`; or, where that
 * is NONE, its frame was none and that exception has been taken. */
bool m68020_rte(struct m68k_cpu *c, uint32_t pc);

/* ------------------------------------------------------------------ */
/* The 68030's memory management unit (m68030_mmu.c)                   */
/* ------------------------------------------------------------------ */

void m68030_mmu_reset(struct m68k_cpu *c);
void m68030_mmu_flush(m68030_mmu_t *m);
/* The physical address of a logical one; false when there is none, or none
 * for a write, which each cycle of a locked access counts as. */
bool m68030_translate(struct m68k_cpu *c, uint32_t addr, uint32_t fc, bool write,
                      bool locked, uint32_t *phys);
/* PMOVE, PFLUSH, PLOAD and PTEST, by their extension word. False when it is
 * none of them. `size` is a register's, for PMOVE; 0 for the others. */
typedef enum {
    M68030_MMU_BAD,
    M68030_MMU_PMOVE,
    M68030_MMU_PFLUSH,
    M68030_MMU_PFLUSHA,
    M68030_MMU_PLOAD,
    M68030_MMU_PTEST,
} m68030_mmu_op_t;
m68030_mmu_op_t m68030_mmu_decode(uint32_t ext, uint32_t *size);
/* The entry an address would have. */
static inline m68030_atc_t *m68030_atc_at(m68030_mmu_t *m, uint32_t page, uint32_t fc)
{
    const uint32_t n = page >> m->shift;

    return &m->atc[(n ^ (n >> M68030_ATC_BITS) ^ (fc << 4)) & (M68030_ATC_SIZE - 1u)];
}
uint64_t m68030_mmu_get(const struct m68k_cpu *c, uint32_t ext);
/* False for an MMU configuration exception, the register written all the
 * same. */
bool m68030_mmu_set(struct m68k_cpu *c, uint32_t ext, uint64_t v);
void m68030_pflush(struct m68k_cpu *c, uint32_t ext, uint32_t fc, uint32_t addr);
void m68030_pload(struct m68k_cpu *c, uint32_t ext, uint32_t fc, uint32_t addr);
/* The address of the last descriptor it read. */
uint32_t m68030_ptest(struct m68k_cpu *c, uint32_t ext, uint32_t fc, uint32_t addr);

/* ------------------------------------------------------------------ */
/* The 68040's memory and its faults (m68040.c)                        */
/* ------------------------------------------------------------------ */

/* A reset, which leaves the cache of translations and the page's size; and
 * the state of a part that has just been put in. */
void m68040_mmu_reset(struct m68k_cpu *c);
void m68040_mmu_start(struct m68k_cpu *c);
/* As m68030_translate, for a write or not: a read-modify-write is one. */
bool m68040_translate(struct m68k_cpu *c, uint32_t addr, uint32_t fc, bool write,
                      uint32_t *phys);
/* Whether a page of the program's, the supervisor's or the user's, is still at
 * `phys`, by the tables as they are: a search that writes nothing, and is false
 * where a real one would have something to write. */
bool m68040_still(struct m68k_cpu *c, uint32_t page, bool super, uint32_t phys);
/* m68020_read, m68020_write and m68020_fetch for this model. */
bool m68040_read(struct m68k_cpu *c, uint32_t addr, uint32_t size, uint32_t fc,
                 bool locked, uint32_t *out);
bool m68040_write(struct m68k_cpu *c, uint32_t addr, uint32_t size, uint32_t fc,
                  bool locked, uint32_t val);
bool m68040_fetch(struct m68k_cpu *c, uint32_t addr, uint16_t *out);
/* The write that has just been refused is left to the handler, and the
 * instruction goes on; false when there is no room for it. */
bool m68040_post(struct m68k_cpu *c);
/* The fault of the instruction at `pc`, which is to be run again; and one
 * that comes after the instruction at `insn_pc`: of the writes it has left,
 * or of the frame of its trace, which is to follow if it is `traced`. */
void m68040_take_fault(struct m68k_cpu *c, uint32_t pc);
void m68040_take_late(struct m68k_cpu *c, uint32_t insn_pc, bool traced);
/* MOVE16, of the lines that two addresses are in. */
bool m68040_move16(struct m68k_cpu *c, uint32_t from, uint32_t to);
/* The registers of MOVEC that are the unit's; false for any other number. */
bool m68040_mmu_get(const struct m68k_cpu *c, uint32_t n, uint32_t *v);
bool m68040_mmu_set(struct m68k_cpu *c, uint32_t n, uint32_t v);
/* PFLUSH, by its two bits, and PTEST. */
void m68040_pflush(struct m68k_cpu *c, uint32_t how, uint32_t addr);
void m68040_ptest(struct m68k_cpu *c, uint32_t addr, bool write);

/* ------------------------------------------------------------------ */
/* Decode and execution                                                */
/* ------------------------------------------------------------------ */

/* As m68k_decode, for `model`; `words` is what the operation word shows and
 * no more, since an index's extension words have a length of their own. */
void m68020_decode(uint16_t raw, m68k_model_t model, struct m68k_insn *d);
/* The whole instruction's length in words, 1 to 11, from its words. */
uint32_t m68020_length(const struct m68k_insn *d, const uint16_t *w);

/* The run loops, of a bare board and of a machine with a deadline. */
emu_run_reason_t m68020_run(struct m68k_cpu *c, uint32_t budget, uint32_t *retired);
emu_run_reason_t m68020_run_until(struct m68k_cpu *c, uint32_t budget,
                                  uint32_t *retired);

#ifdef __cplusplus
}
#endif

#endif /* M68020_H */
