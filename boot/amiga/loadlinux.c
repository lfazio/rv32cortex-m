/* SPDX-License-Identifier: Apache-2.0 */
/*
 * loadlinux.c - a ROM for an Amiga 4000 with a 68040 that starts Linux from
 * the first partition of its hard disk (scripts/run-linux-m68k.sh). Nothing in
 * it is Commodore's, and no Kickstart is needed.
 *
 * **There is no device tree.** Linux for the 68000's family is older than
 * those: what loads the kernel leaves a list of records right behind it in
 * memory, each a tag, its length and its data -- the machine, its processor,
 * where there is memory, the command line. The tags are the kernel's interface
 * (arch/m68k/include/uapi/asm/bootinfo*.h). No device is in the list: an A4000
 * has an A4000's, where an A4000 has them, and the drivers know.
 *
 * What goes in the list is what this finds by asking the machine, as its
 * Kickstart would. The partition is boot/amiga/mkdisk.py's: a block that says
 * how long the kernel is and has the command line, then its ELF.
 */

#include <stdbool.h>
#include <stdint.h>

#define MB 0x100000u

#define CUSTOM(r) (*(volatile uint16_t *)(0xDFF000u + (r)))
#define SERDATR CUSTOM(0x018)
#define SERDAT CUSTOM(0x030)
#define SERPER CUSTOM(0x032)
#define VPOSR CUSTOM(0x004)

/* Fat Gary's flag of a machine that has just been switched on. Its bit is set
 * by the power alone, and cleared by whoever has seen it. */
#define COLD (*(volatile uint8_t *)0xDE0002u)

/* The IDE port: a register each four bytes, in the upper half of the second
 * word; the data as whole words. */
#define IDE(r) (*(volatile uint8_t *)(0xDD2022u + 4u * (r)))
#define IDE_DATA (*(volatile uint16_t *)0xDD2020u)
enum { IDE_ERROR = 1, IDE_COUNT, IDE_LBA0, IDE_LBA8, IDE_LBA16, IDE_DRIVE,
       IDE_COMMAND };
#define IDE_BUSY 0x80u
#define IDE_DRQ 0x08u
#define IDE_ERR 0x21u /* ERR and DF */
#define BLOCK 512u

/* Memory of the board itself ends here, as much as there is of it. */
#define BOARD_RAM_END 0x08000000u

enum {
    BI_LAST = 0x0000,
    BI_MACHTYPE = 0x0001,
    BI_CPUTYPE = 0x0002,
    BI_FPUTYPE = 0x0003,
    BI_MMUTYPE = 0x0004,
    BI_MEMCHUNK = 0x0005,
    BI_COMMAND_LINE = 0x0007,
    BI_AMIGA_MODEL = 0x8000,
    BI_AMIGA_CHIP_SIZE = 0x8002,
    BI_AMIGA_VBLANK = 0x8003,
    BI_AMIGA_PSFREQ = 0x8004,
    BI_AMIGA_ECLOCK = 0x8005,
    BI_AMIGA_CHIPSET = 0x8006,
    BI_AMIGA_SERPER = 0x8007,
};
#define MACH_AMIGA 1u
#define IS_68040 (1u << 2) /* the processor, its FPU and its MMU alike */
#define AMI_4000 11u
#define CS_AGA 3u

typedef struct {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version, entry, phoff, shoff, flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} elf_t;

typedef struct {
    uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
} segment_t;

/* The first block of the partition, and of the disk: what is read of a rigid
 * disk block, and of a partition's. */
typedef union {
    uint32_t l[BLOCK / 4u];
    uint8_t b[BLOCK];
} block_t;

void park(void) __attribute__((noreturn));
void enter(uint32_t entry) __attribute__((noreturn));
void unexpected(uint32_t vector, uint32_t sr, uint32_t pc);
int main(void);

/* ------------------------------------------------------------------ */
/* What is said                                                        */
/* ------------------------------------------------------------------ */

static void putch(char c)
{
    while ((SERDATR & 0x2000u) == 0u) {
    }
    SERDAT = (uint16_t)(0x100u | (uint8_t)c);
}

static void say(const char *s)
{
    for (; *s != '\0'; s++) {
        if (*s == '\n') {
            putch('\r');
        }
        putch(*s);
    }
}

static void hex(uint32_t v)
{
    say("0x");
    for (int i = 28; i >= 0; i -= 4) {
        putch("0123456789abcdef"[(v >> i) & 15u]);
    }
}

static void number(uint32_t v)
{
    if (v >= 10u) {
        number(v / 10u);
    }
    putch((char)('0' + v % 10u));
}

/* The last word, out of the transmitter as well. */
static void stop(const char *why)
{
    say("loadlinux: ");
    say(why);
    say("\n");
    while ((SERDATR & 0x1000u) == 0u) {
    }
    park();
}

void unexpected(uint32_t vector, uint32_t sr, uint32_t pc)
{
    say("\nloadlinux: exception ");
    number(vector);
    say(", sr ");
    hex(sr);
    say(", pc ");
    hex(pc);
    stop("");
}

/* ------------------------------------------------------------------ */
/* The memory                                                          */
/* ------------------------------------------------------------------ */

static bool holds(volatile uint32_t *at, uint32_t v)
{
    *at = v;
    at[1] = ~v; /* what was last on the bus is not an answer */
    return *at == v;
}

/* From its end down, a megabyte at a time, each with a word of its own: so
 * what is seen again further down is not counted twice. */
static uint32_t board_ram(void)
{
    uint32_t n = 0u;

    while (n < 16u &&
           holds((volatile uint32_t *)(BOARD_RAM_END - (n + 1u) * MB), 0x4C4E5800u + n)) {
        n++;
    }
    for (uint32_t i = 0u; i < n; i++) {
        if (*(volatile uint32_t *)(BOARD_RAM_END - (i + 1u) * MB) != 0x4C4E5800u + i) {
            return i;
        }
    }
    return n;
}

/* Chip memory is seen again from where it ends. */
static uint32_t chip_ram(void)
{
    volatile uint32_t *const zero = (volatile uint32_t *)0x3F0u; /* a vector */
    uint32_t size = MB / 2u;

    for (; size < 2u * MB; size += MB / 2u) {
        *zero = 0u;
        if (!holds((volatile uint32_t *)(0x3F0u + size), 0x43484950u) || *zero != 0u) {
            break;
        }
    }
    return size;
}

/* ------------------------------------------------------------------ */
/* The disk                                                            */
/* ------------------------------------------------------------------ */

static void ide_wait(uint8_t want)
{
    uint32_t turns = 0u;
    uint8_t s;

    do {
        s = IDE(IDE_COMMAND);
        if ((s & IDE_BUSY) == 0u && (s & IDE_ERR) != 0u) {
            stop("the hard disk refuses to read");
        }
        if (++turns == 20000000u) {
            stop("the hard disk does not answer");
        }
    } while ((s & IDE_BUSY) != 0u || (s & want) != want);
}

/* `count` blocks, of which the last is of no more than `bytes`. */
static void read_blocks(uint32_t lba, uint32_t count, uint16_t *to)
{
    while (count != 0u) {
        const uint32_t n = (count < 256u) ? count : 256u;

        ide_wait(0u);
        IDE(IDE_DRIVE) = (uint8_t)(0xE0u | (lba >> 24 & 15u));
        IDE(IDE_COUNT) = (uint8_t)n;
        IDE(IDE_LBA0) = (uint8_t)lba;
        IDE(IDE_LBA8) = (uint8_t)(lba >> 8);
        IDE(IDE_LBA16) = (uint8_t)(lba >> 16);
        IDE(IDE_COMMAND) = 0x20u; /* read sectors */
        for (uint32_t i = 0u; i < n; i++) {
            ide_wait(IDE_DRQ);
            for (uint32_t w = 0u; w < BLOCK / 2u; w++) {
                *to++ = IDE_DATA;
            }
        }
        lba += n;
        count -= n;
    }
}

/* Where the first partition begins: the rigid disk block is one of the first
 * sixteen, and names the first of a list. */
static uint32_t first_partition(void)
{
    static block_t b;

    for (uint32_t i = 0u; i < 16u; i++) {
        read_blocks(i, 1u, (uint16_t *)(void *)&b);
        if (b.l[0] == 0x5244534Bu /* RDSK */ && b.l[7] != UINT32_MAX) {
            read_blocks(b.l[7], 1u, (uint16_t *)(void *)&b);
            if (b.l[0] == 0x50415254u /* PART */) {
                /* its environment: surfaces, blocks a track, lowest cylinder */
                return b.l[32 + 3] * b.l[32 + 5] * b.l[32 + 9];
            }
        }
    }
    stop("the hard disk has no partition");
    return 0u;
}

/* ------------------------------------------------------------------ */
/* The kernel, and what it is told                                     */
/* ------------------------------------------------------------------ */

static uint16_t *g_bi;

static void record(uint16_t tag, const uint32_t *data, uint32_t longs)
{
    *g_bi++ = tag;
    *g_bi++ = (uint16_t)(4u + 4u * longs);
    for (uint32_t i = 0u; i < longs; i++) {
        *g_bi++ = (uint16_t)(data[i] >> 16);
        *g_bi++ = (uint16_t)data[i];
    }
}

static void told(uint16_t tag, uint32_t v)
{
    record(tag, &v, 1u);
}

/* A record whose data is less than a long word: it is the first of one. */
static void told_byte(uint16_t tag, uint8_t v)
{
    told(tag, (uint32_t)v << 24);
}

/*
 * The ELF is read where no segment reaches, at the end of the memory, and each
 * segment put as far from `base` as its address says. Where the last of them
 * ends, with what the file has no bytes for.
 */
static uint32_t place(const uint8_t *file, uint32_t base, uint32_t limit,
                      uint32_t *entry)
{
    const elf_t *const e = (const elf_t *)(const void *)file;
    uint32_t end = 0u;

    if (e->ident[0] != 0x7Fu || e->ident[1] != 'E' || e->ident[2] != 'L' ||
        e->ident[3] != 'F' || e->machine != 4u /* EM_68K */) {
        stop("what is on the disk is no kernel for this processor");
    }
    for (uint32_t i = 0u; i < e->phnum; i++) {
        const segment_t *const s =
            (const segment_t *)(const void *)(file + e->phoff + i * e->phentsize);
        const uint32_t *from = (const uint32_t *)(const void *)(file + s->offset);
        uint32_t *to = (uint32_t *)(base + s->vaddr);
        uint32_t *const full = (uint32_t *)(base + s->vaddr + s->filesz);
        uint32_t *const all = (uint32_t *)(base + s->vaddr + s->memsz);

        if (s->type != 1u /* PT_LOAD */ || s->memsz == 0u) {
            continue;
        }
        if (s->vaddr > limit || s->memsz > limit - s->vaddr) {
            stop("there is not the memory for this kernel");
        }
        while (to < full) {
            *to++ = *from++;
        }
        /* and the bytes past the file's end that its last long word brought */
        for (uint8_t *b = (uint8_t *)full; b < (uint8_t *)to && b < (uint8_t *)all; b++) {
            *b = 0u;
        }
        while (to < all) {
            *to++ = 0u;
        }
        end = (s->vaddr + s->memsz > end) ? s->vaddr + s->memsz : end;
    }
    *entry = e->entry;
    return end;
}

int main(void)
{
    static block_t head;
    uint32_t ram, chip, base, at, blocks, end, entry;
    uint8_t *file;
    bool pal;

    SERPER = 30u; /* 115,200 bits a second */
    say("\n");
    if ((COLD & 0x80u) == 0u) {
        /* A 4000 has no switch that a program can reach. */
        stop("the machine was started again, and stops here");
    }
    COLD = 0u;

    chip = chip_ram();
    ram = board_ram();
    base = BOARD_RAM_END - ram * MB;
    pal = (VPOSR & 0x1000u) == 0u;
    say("loadlinux: ");
    number(chip / 1024u);
    say(" KB of chip memory, ");
    number(ram);
    say(pal ? " MB on the board, PAL\n" : " MB on the board, NTSC\n");

    at = first_partition();
    read_blocks(at, 1u, (uint16_t *)(void *)&head);
    if (head.l[0] != 0x4C4E5836u /* LNX6 */ || head.l[1] == 0u) {
        stop("the first partition has no kernel in it");
    }
    blocks = (head.l[1] + BLOCK - 1u) / BLOCK;
    if (blocks * BLOCK >= ram * MB) {
        stop("there is not the memory for this kernel");
    }
    head.b[BLOCK - 1u] = '\0';
    say("loadlinux: a kernel of ");
    number(head.l[1]);
    say(" bytes, ");
    say((const char *)&head.b[8]);
    say("\n");
    file = (uint8_t *)(BOARD_RAM_END - blocks * BLOCK);
    read_blocks(at + 1u, blocks, (uint16_t *)(void *)file);

    /* The list is where the kernel ends, and 2 KB are enough for it. */
    end = place(file, base, ram * MB - blocks * BLOCK - 2048u, &entry);
    g_bi = (uint16_t *)(base + ((end + 1u) & ~1u));
    told(BI_MACHTYPE, MACH_AMIGA);
    told(BI_CPUTYPE, IS_68040);
    told(BI_FPUTYPE, IS_68040);
    told(BI_MMUTYPE, IS_68040);
    told(BI_AMIGA_MODEL, AMI_4000);
    told(BI_AMIGA_CHIPSET, CS_AGA);
    told(BI_AMIGA_CHIP_SIZE, chip);
    told_byte(BI_AMIGA_VBLANK, pal ? 50u : 60u);
    told_byte(BI_AMIGA_PSFREQ, pal ? 50u : 60u);
    told(BI_AMIGA_ECLOCK, pal ? 709379u : 715909u);
    told(BI_AMIGA_SERPER, 30u << 16);
    {
        const uint32_t chunk[2] = {base, ram * MB};

        record(BI_MEMCHUNK, chunk, 2u);
    }
    record(BI_COMMAND_LINE, &head.l[2], BLOCK / 4u - 2u);
    *g_bi++ = BI_LAST;
    *g_bi++ = 0u;

    say("loadlinux: entered at ");
    hex(base + entry);
    say("\n");
    while ((SERDATR & 0x1000u) == 0u) {
    }
    enter(base + entry);
}
