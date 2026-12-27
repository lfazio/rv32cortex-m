/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv6m.h - what armv6m.c gives the frontend. The core is in
 * armv7m/armv7m_cpu.h with the others, and which instructions it has in
 * armv7m/armv7m_decode.h.
 */
#ifndef ARMV6M_H
#define ARMV6M_H

#include "armv7m/armv7m_cpu.h"

#if ARMV6M_ANY
extern const struct emu_dev_ops armv6m_scs_ops;
#endif

#endif /* ARMV6M_H */
