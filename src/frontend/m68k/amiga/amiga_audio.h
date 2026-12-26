/* SPDX-License-Identifier: Apache-2.0 */
/*
 * amiga_audio.h - Paula's four voices: each a machine of eight states that
 * takes a word when it has said the last one, from DMA or from a program.
 *
 * Time is in colour clocks, the machine's bus slots, which is what a period
 * counts.
 */
#ifndef AMIGA_AUDIO_H
#define AMIGA_AUDIO_H

#include <stdbool.h>
#include <stdint.h>

#define AMIGA_VOICES 4u
#define AMIGA_AUDIO_NEVER UINT64_MAX
#define AMIGA_AUDIO_OUT 512u /* pairs given over at a time */

/* The figure's names: sq2, sq1, sq0. The other three lead to IDLE. */
enum {
    AMIGA_VOICE_IDLE = 0, /* 000 */
    AMIGA_VOICE_FIRST = 1, /* 001: DMA is on, and the word to throw away is due */
    AMIGA_VOICE_HIGH = 2, /* 010: a word's high byte is heard */
    AMIGA_VOICE_LOW = 3, /* 011 */
    AMIGA_VOICE_SECOND = 5, /* 101: the first that counts is due */
};

typedef struct {
    /* registers */
    uint32_t location; /* AUDxLC */
    uint16_t length;
    uint16_t period;
    uint8_t volume; /* 0 to 64 */
    uint16_t data;

    uint8_t state;
    bool on;       /* its DMA is */
    bool request;  /* a word, at its next slot */
    bool restart;  /* and after it from the beginning */
    bool say;      /* intreq2: an interrupt when the word is begun */
    uint32_t left; /* words, 1 being the last */
    uint32_t pointer; /* Agnus's */
    uint16_t word;    /* that is heard */
    uint64_t until;   /* its byte is; or NEVER */
} amiga_voice_t;

typedef struct {
    /* --- the machine's --- */
    /* Voice n asks for its interrupt, and whether it still has: AUDxIP. */
    void (*irq)(void *ctx, uint32_t voice);
    bool (*pending)(void *ctx, uint32_t voice);
    void (*out)(void *ctx, const int16_t *pairs, uint32_t n); /* or NULL */
    void *ctx;
    uint32_t clock_hz; /* colour clocks a second */
    uint32_t out_hz;   /* samples a second, 0 for none */

    amiga_voice_t voice[AMIGA_VOICES];
    uint8_t attached; /* ADKCON: 0-3 the next one's volume, 4-7 its period */
    bool filter;      /* the low-pass filter, which the power light tells of */

    uint64_t at; /* everything before it is done */
    /* what is heard, and on its way out */
    int32_t level[2]; /* left, right: now */
    int64_t sum[2];   /* since the last sample */
    uint32_t phase;
    int32_t low[2][2]; /* the filter's two capacitors a side, in 256ths */
    int64_t held[2];   /* and the one before the plug, 1024 times that */
    uint32_t have;
    int16_t pairs[2u * AMIGA_AUDIO_OUT];
} amiga_audio_t;

void amiga_audio_reset(amiga_audio_t *a, uint64_t now);

/* Up to `now`. Everything below is at the time it was last called with. */
void amiga_audio_run(amiga_audio_t *a, uint64_t now);

/* AUDxLCH, LCL, LEN, PER, VOL and DAT of a voice, by their offset in it. */
void amiga_audio_write(amiga_audio_t *a, uint32_t voice, uint32_t reg, uint16_t v);
/* The four enables of DMACON, with the master one. */
void amiga_audio_dma(amiga_audio_t *a, uint32_t on);
/* The voice's slot of a line. If it wants a word, the address; and then the
 * word. */
bool amiga_audio_wants(amiga_audio_t *a, uint32_t voice, uint32_t *addr);
void amiga_audio_word(amiga_audio_t *a, uint32_t voice, uint16_t v);

/* The first time at which it may ask for an interrupt, of the words it has. */
uint64_t amiga_audio_next(const amiga_audio_t *a);
/* The word that this voice waits for may bring one, or say when it is. */
bool amiga_audio_turns(const amiga_audio_t *a, uint32_t voice);

/* What was made is handed over. */
void amiga_audio_flush(amiga_audio_t *a);

#endif /* AMIGA_AUDIO_H */
