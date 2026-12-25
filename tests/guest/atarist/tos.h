/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tos.h - what a program on the disk calls of the operating system. The
 * numbers are GEMDOS's, the BIOS's and the XBIOS's own.
 */
#ifndef TOS_H
#define TOS_H

#include <stdint.h>

long trap_call(long number, const uint16_t *words, long count);
void park(void) __attribute__((noreturn));

#define W(x) ((uint16_t)(x))
#define L(x) W((uint32_t)(x) >> 16), W((uint32_t)(x))
#define CALL(trap, ...)                                          \
    ({                                                           \
        const uint16_t words_[] = {__VA_ARGS__};                 \
        trap_call(trap, words_, sizeof(words_) / sizeof(words_[0])); \
    })
#define GEMDOS(...) CALL(1, __VA_ARGS__)
#define BIOS(...) CALL(13, __VA_ARGS__)
#define XBIOS(...) CALL(14, __VA_ARGS__)

#define Super(sp) GEMDOS(W(0x20), L(sp))
#define Fsetdta(p) GEMDOS(W(0x1A), L(p))
#define Fcreate(name, attr) GEMDOS(W(0x3C), L(name), W(attr))
#define Fopen(name, mode) GEMDOS(W(0x3D), L(name), W(mode))
#define Fclose(h) GEMDOS(W(0x3E), W(h))
#define Fread(h, n, p) GEMDOS(W(0x3F), W(h), L(n), L(p))
#define Fwrite(h, n, p) GEMDOS(W(0x40), W(h), L(n), L(p))
#define Fdelete(name) GEMDOS(W(0x41), L(name))
#define Fseek(off, h, mode) GEMDOS(W(0x42), L(off), W(h), W(mode))
#define Fsfirst(name, attr) GEMDOS(W(0x4E), L(name), W(attr))
#define Fsnext() GEMDOS(W(0x4F))
#define Dfree(p, drive) GEMDOS(W(0x36), L(p), W(drive))

#define Bconout(dev, c) BIOS(W(3), W(dev), W(c))
#define Drvmap() BIOS(W(10))
#define Setexc(vector, p) BIOS(W(5), W(vector), L(p))

#define Physbase() XBIOS(W(2))
#define Getrez() XBIOS(W(4))
#define Setcolor(n, c) XBIOS(W(7), W(n), W(c))
#define Floprd(p, dev, sector, track, side, n) \
    XBIOS(W(8), L(p), L(0), W(dev), W(sector), W(track), W(side), W(n))
#define Flopwr(p, dev, sector, track, side, n) \
    XBIOS(W(9), L(p), L(0), W(dev), W(sector), W(track), W(side), W(n))
#define Flopfmt(p, dev, spt, track, side, fill)                             \
    XBIOS(W(10), L(p), L(0), W(dev), W(spt), W(track), W(side), W(1),       \
          L(0x87654321u), W(fill))
#define Settime(t) XBIOS(W(22), L(t))
#define Gettime() XBIOS(W(23))
#define Xbtimer(timer, control, data, p) \
    XBIOS(W(31), W(timer), W(control), W(data), L(p))
#define Vsync() XBIOS(W(37))
#define Supexec(f) XBIOS(W(38), L(f))

#endif /* TOS_H */
