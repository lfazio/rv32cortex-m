/* SPDX-License-Identifier: Apache-2.0 */
/*
 * host_msa.h - the disk in a .MSA file.
 *
 * What the Magic Shadow Archiver made of an Atari's disk: its sectors in
 * the order of a .ST, each track packed by itself. The format is as Damien
 * Burke described it in 1997 (MSA-to-ST); its author published none.
 */
#ifndef HOST_MSA_H
#define HOST_MSA_H

#include <stddef.h>
#include <stdint.h>

/* The bytes of the disk in these `n`, or 0 and why there is none. */
uint32_t host_msa_size(const uint8_t *in, size_t n, const char **why);

/* That disk, in `out`, which has room for it. NULL, or what is wrong. */
const char *host_msa_unpack(const uint8_t *in, size_t n, uint8_t *out);

#endif /* HOST_MSA_H */
