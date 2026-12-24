/* SPDX-License-Identifier: Apache-2.0 */
/*
 * host_msa.c - unpacking a .MSA (host_msa.h).
 *
 * Five words, most significant byte first: 0E0F, sectors a track, sides
 * less one, first track, last. Then the tracks, side 0 and side 1 of each
 * in turn: a word, how many bytes follow, and those. As many as a track
 * has are the track; fewer are packed, E5 being a mark: a byte and how
 * many times, in a word.
 */

#include "host_msa.h"

#include <string.h>

#define HEADER 10u
#define SECTOR 512u
#define MARK 0xE5u

static uint32_t be16(const uint8_t *p)
{
    return ((uint32_t)p[0] << 8) | p[1];
}

uint32_t host_msa_size(const uint8_t *in, size_t n, const char **why)
{
    if (n < HEADER || be16(in) != 0x0E0Fu) {
        *why = "not a .MSA";
        return 0u;
    }
    /* 255 of each is more than any drive has, and is no overflow. */
    if (be16(in + 2) - 1u >= 255u || be16(in + 4) > 1u || be16(in + 8) > 255u ||
        be16(in + 6) > be16(in + 8)) {
        *why = "its header describes no disk";
        return 0u;
    }
    if (be16(in + 6) != 0u) {
        *why = "it has the end of a disk, whose start is in another file";
        return 0u;
    }
    return (be16(in + 8) + 1u) * (be16(in + 4) + 1u) * be16(in + 2) * SECTOR;
}

/* One packed track, from `in` to `end`. */
static const char *unpack_track(const uint8_t *in, const uint8_t *end,
                                uint8_t *out, uint32_t room)
{
    while (in != end) {
        uint32_t run = 1u;
        uint8_t v = *in++;

        if (v == MARK) {
            if (end - in < 3) {
                return "a run is cut short";
            }
            v = in[0];
            run = be16(in + 1);
            in += 3;
        }
        if (run > room) {
            return "a track is longer than the others";
        }
        memset(out, v, run);
        out += run;
        room -= run;
    }
    return (room == 0u) ? NULL : "a track is shorter than the others";
}

const char *host_msa_unpack(const uint8_t *in, size_t n, uint8_t *out)
{
    const char *why = NULL;
    uint32_t left = host_msa_size(in, n, &why);
    const uint32_t track = (left != 0u) ? be16(in + 2) * SECTOR : 0u;
    size_t at = HEADER;

    for (; left != 0u && why == NULL; left -= track, out += track) {
        uint32_t len;

        if (n - at < 2u) {
            return "it ends before the disk does";
        }
        len = be16(in + at);
        at += 2u;
        if (len > n - at) {
            return "it ends before the disk does";
        }
        if (len == track) {
            memcpy(out, in + at, track);
        } else {
            why = unpack_track(in + at, in + at + len, out, track);
        }
        at += len;
    }
    return why;
}
