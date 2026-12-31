/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv8m_tz_scs.c - the System Control Space with the Security Extension.
 *
 * Each state sees its own registers at 0xE000E000, and the Secure one sees
 * the other's at 0xE002E000 -- where the Non-secure one sees nothing. **So
 * an access is made as the state whose registers they are**: the two banks
 * are exchanged around it if the core is in the other, and armv7m_nvic.c,
 * which knows of one bank, answers for whatever is wholly banked. What is
 * here is the rest: a register the states share, or share by the bit, or
 * that is the Secure state's alone, which the other reads as zero and
 * writes to no effect.
 */

#include "armv7m_mp.h"
#include "armv8m_tz.h"

#define SYST_CSR 0x010u
#define NVIC_ISER 0x100u
#define NVIC_ICER 0x180u
#define NVIC_ISPR 0x200u
#define NVIC_ICPR 0x280u
#define NVIC_IABR 0x300u
#define NVIC_ITNS 0x380u
#define NVIC_IPR 0x400u
#define SCB_ICSR 0xD04u
#define SCB_AIRCR 0xD0Cu
#define SCB_DEMCR 0xDFCu
#define SCB_SCR 0xD10u
#define SCB_CCR 0xD14u
#define SCB_SHPR1 0xD18u
#define SCB_SHCSR 0xD24u
#define SCB_CFSR 0xD28u
#define SCB_HFSR 0xD2Cu
#define SCB_MMFAR 0xD34u
#define SCB_BFAR 0xD38u
#define ID_PFR1 0xD44u
#define SCB_NSACR 0xD8Cu
#define SAU_CTRL 0xDD0u
#define SAU_TYPE 0xDD4u
#define SAU_RNR 0xDD8u
#define SAU_RBAR 0xDDCu
#define SAU_RLAR 0xDE0u
#define SAU_SFSR 0xDE4u
#define SAU_SFAR 0xDE8u
#define NVIC_STIR 0xF00u
#define FP_FPCCR 0xF34u

#define SCR_SLEEPDEEP (1u << 2)
#define SCR_SLEEPDEEPS (1u << 3)

#define CCR_USERSETMPEND (1u << 1)

#define LEN(a) ((uint32_t)(sizeof(a) / sizeof((a)[0])))
#define NIRQ(c) (armv7m_is_v81(c) ? ARMV81M_NIRQ_IMPL : ARMV8M_NIRQ_IMPL)

/* Who is looking: the state whose bank is in use, and whether through the
 * alias, which only the Secure state has. */
typedef struct {
    armv7m_cpu_t *c;
    bool alias;
} view_t;

/* The faults that belong to one state or the other as BFHFNMINS says. */
static bool sees_bf(const armv7m_cpu_t *c)
{
    return c->secure || TZ_BFHFNMINS(c);
}

/* ------------------------------------------------------------------ */
/* Pending and active                                                  */
/* ------------------------------------------------------------------ */

/* SHCSR's bits, and the exceptions they speak of. NMI's, a HardFault's
 * active bit and DebugMonitor's are apart. */
static const struct {
    uint8_t bit;
    uint8_t exc;
    bool pending;
} k_shcsr[] = {
    {0u, ARMV7M_EXC_MEMMANAGE, false}, {1u, ARMV7M_EXC_BUSFAULT, false},
    {3u, ARMV7M_EXC_USAGEFAULT, false}, {4u, ARMV8M_EXC_SECUREFAULT, false},
    {7u, ARMV7M_EXC_SVCALL, false},    {8u, ARMV7M_EXC_DEBUGMON, false},
    {10u, ARMV7M_EXC_PENDSV, false},   {11u, ARMV7M_EXC_SYSTICK, false},
    {12u, ARMV7M_EXC_USAGEFAULT, true}, {13u, ARMV7M_EXC_MEMMANAGE, true},
    {14u, ARMV7M_EXC_BUSFAULT, true},  {15u, ARMV7M_EXC_SVCALL, true},
    {20u, ARMV8M_EXC_SECUREFAULT, true}, {21u, ARMV7M_EXC_HARDFAULT, true},
};

/* The instance of `exc` this state has, or 0 if it sees none. */
static uint32_t mine(const armv7m_cpu_t *c, uint32_t exc)
{
    if (c->secure) {
        return exc;
    }
    if (exc == ARMV7M_EXC_BUSFAULT || exc == ARMV7M_EXC_NMI) {
        return TZ_BFHFNMINS(c) ? exc : 0u;
    }
    if (exc == ARMV7M_EXC_HARDFAULT && !TZ_BFHFNMINS(c)) {
        return 0u;
    }
    return tz_banked(exc) ? exc | ARMV8M_EXC_NS : 0u;
}

/* An instance's bit itself, which tz_active_get's answer is not where an
 * exception there is one of is asked about by the state it is not for. */
static bool active_bit(const armv7m_cpu_t *c, uint32_t excn)
{
    const uint32_t exc = excn & 0x1FFu;

    return (excn & ARMV8M_EXC_NS) != 0u ? ((c->active_ns >> exc) & 1u) != 0u
                                        : bit_get(c->active, exc);
}

static uint32_t shcsr_read(const armv7m_cpu_t *c)
{
    const uint32_t hf = mine(c, ARMV7M_EXC_HARDFAULT);
    const uint32_t nmi = mine(c, ARMV7M_EXC_NMI);
    uint32_t v = c->shcsr;

    for (uint32_t i = 0u; i < LEN(k_shcsr); i++) {
        const uint32_t e = mine(c, k_shcsr[i].exc);

        if (e != 0u &&
            (k_shcsr[i].pending ? tz_pending_get(c, e) : active_bit(c, e))) {
            v |= 1u << k_shcsr[i].bit;
        }
    }
    v |= (hf != 0u && active_bit(c, hf)) ? 1u << 2 : 0u;
    v |= (nmi != 0u && active_bit(c, nmi)) ? 1u << 5 : 0u;
    if (c->secure) {
        v |= c->tz_shcsr;
    } else if (TZ_BFHFNMINS(c)) {
        v |= c->tz_shcsr & SHCSR_BUSFAULTENA;
    }
    return v;
}

static void shcsr_write(const view_t *w, uint32_t v)
{
    armv7m_cpu_t *const c = w->c;
    const uint32_t shared =
        c->secure ? SHCSR_BUSFAULTENA | SHCSR_SECUREFAULTENA
        : TZ_BFHFNMINS(c) ? SHCSR_BUSFAULTENA
                          : 0u;

    c->shcsr = v & (SHCSR_MEMFAULTENA | SHCSR_USGFAULTENA);
    c->tz_shcsr = (c->tz_shcsr & ~shared) | (v & shared);
    for (uint32_t i = 0u; i < LEN(k_shcsr); i++) {
        const uint32_t e = mine(c, k_shcsr[i].exc);
        const bool on = ((v >> k_shcsr[i].bit) & 1u) != 0u;

        if (e != 0u && k_shcsr[i].pending) {
            tz_pend(c, e, on);
        } else if (e != 0u) {
            tz_active_put(c, e, on);
        }
    }
    /* A HardFault's and the NMI's go away, and only from here: how a
     * Secure handler ends one that was the Non-secure state's. */
    if (w->alias && TZ_BFHFNMINS(c)) {
        if ((v & (1u << 2)) == 0u) {
            tz_active_put(c, ARMV7M_EXC_HARDFAULT | ARMV8M_EXC_NS, false);
        }
        if ((v & (1u << 5)) == 0u) {
            tz_active_put(c, ARMV7M_EXC_NMI, false);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Bytes: the priorities and the fault status register                 */
/* ------------------------------------------------------------------ */

/* Whose interrupt is it: may this state see it at all? */
static uint32_t irq_mask(const armv7m_cpu_t *c, uint32_t bank)
{
    const uint32_t first = 32u * bank;
    const uint32_t impl =
        first >= NIRQ(c)          ? 0u
        : NIRQ(c) - first >= 32u ? 0xFFFFFFFFu
                                 : (1u << (NIRQ(c) - first)) - 1u;

    if (impl == 0u) {
        return 0u;
    }
    return c->secure ? impl : impl & c->itns[bank];
}

/* The priority byte at an offset, NULL for a register that has none, and
 * `*out` set to a byte that reads as zero for one this state is not shown. */
static uint8_t *prio_at(armv7m_cpu_t *c, uint32_t off, bool *hidden)
{
    uint32_t exc;

    *hidden = false;
    if (off >= NVIC_IPR && off < NVIC_IPR + NIRQ(c)) {
        const uint32_t irq = off - NVIC_IPR;

        *hidden = ((irq_mask(c, irq >> 5) >> (irq & 31u)) & 1u) == 0u;
        return &c->prio[ARMV7M_EXC_EXTERNAL + irq];
    }
    if (off < SCB_SHPR1 || off >= SCB_SHPR1 + 12u) {
        return NULL;
    }
    exc = 4u + (off - SCB_SHPR1);
    if (tz_banked(exc)) {
        return c->secure ? &c->prio[exc] : &c->prio_ns[exc];
    }
    *hidden = !((exc == ARMV7M_EXC_BUSFAULT && sees_bf(c)) ||
                (c->secure && (exc == ARMV8M_EXC_SECUREFAULT ||
                               exc == ARMV7M_EXC_DEBUGMON)));
    return &c->prio[exc];
}

static bool byte_read(armv7m_cpu_t *c, uint32_t off, uint8_t *out)
{
    bool hidden;
    const uint8_t *const p = prio_at(c, off, &hidden);

    if (p != NULL) {
        *out = hidden ? 0u : *p;
        return true;
    }
    if (off >= SCB_CFSR && off < SCB_CFSR + 4u) {
        const uint32_t v =
            (c->cfsr & ~0xFF00u) | (sees_bf(c) ? c->tz_bfsr : 0u);

        *out = (uint8_t)(v >> (8u * (off - SCB_CFSR)));
        return true;
    }
    return false;
}

static bool byte_write(armv7m_cpu_t *c, uint32_t off, uint8_t v)
{
    bool hidden;
    uint8_t *const p = prio_at(c, off, &hidden);

    if (p != NULL) {
        if (!hidden) {
            *p = v & ARMV7M_PRIO_MASK;
        }
        return true;
    }
    if (off >= SCB_CFSR && off < SCB_CFSR + 4u) {
        const uint32_t clear = (uint32_t)v << (8u * (off - SCB_CFSR));

        c->cfsr &= ~clear;
        if (sees_bf(c)) {
            c->tz_bfsr &= ~clear;
        }
        return true;
    }
    return false;
}

static bool byte_reg(uint32_t r)
{
    return (r >= NVIC_IPR && r < NVIC_IPR + 0x1F0u) ||
           (r >= SCB_SHPR1 && r < SCB_SHPR1 + 12u) || r == SCB_CFSR;
}

/* ------------------------------------------------------------------ */
/* Words                                                               */
/* ------------------------------------------------------------------ */

/* The NVIC's banks of a bit an interrupt, ITNS after them. */
static bool irq_reg(uint32_t r)
{
    return r >= NVIC_ISER && r < NVIC_ITNS;
}

/* What of FPCCR a state can see and change beside its own bits. */
static uint32_t fpccr_shared(const armv7m_cpu_t *c, bool write)
{
    uint32_t m = TZ_BFHFNMINS(c) ? FPCCR_BFRDY | FPCCR_HFRDY : 0u;

    if (c->secure) {
        return FPCCR_LSPEN | FPCCR_LSPENS | FPCCR_CLRONRET | FPCCR_CLRONRETS |
               FPCCR_TS | FPCCR_MONRDY | FPCCR_SFRDY | FPCCR_BFRDY |
               FPCCR_HFRDY | FPCCR_S;
    }
    m |= (write && (c->tz_fpccr & FPCCR_LSPENS) != 0u) ? 0u : FPCCR_LSPEN;
    m |= (write && (c->tz_fpccr & FPCCR_CLRONRETS) != 0u) ? 0u
                                                          : FPCCR_CLRONRET;
    return m;
}

/* SCR's SLEEPDEEP is one, and SLEEPDEEPS says whether it is shared. */
static uint32_t scr_shared(const armv7m_cpu_t *c)
{
    return c->secure ? SCR_SLEEPDEEP | SCR_SLEEPDEEPS
           : (c->tz_scr & SCR_SLEEPDEEPS) != 0u ? 0u
                                                : SCR_SLEEPDEEP;
}

/* The registers only the Secure state has. */
static bool secure_reg(armv7m_cpu_t *c, uint32_t r, uint32_t *out)
{
    switch (r) {
    case SCB_NSACR:
        *out = c->nsacr;
        break;
    case SAU_CTRL:
        *out = c->sau_ctrl;
        break;
    case SAU_TYPE:
        *out = ARMV8M_TZ_SAU_REGIONS;
        break;
    case SAU_RNR:
        *out = c->sau_rnr;
        break;
    case SAU_RBAR:
        *out = c->sau_rbar[c->sau_rnr];
        break;
    case SAU_RLAR:
        *out = c->sau_rlar[c->sau_rnr];
        break;
    case SAU_SFSR:
        *out = c->sfsr;
        break;
    case SAU_SFAR:
        *out = tz_fault_addr(c, true, ARMV7M_SCS_BASE + r);
        break;
    default:
        if (r >= NVIC_ITNS && r < NVIC_ITNS + 0x40u) {
            const uint32_t bank = (r - NVIC_ITNS) >> 2;

            *out = bank < LEN(c->itns) ? c->itns[bank] : 0u;
            break;
        }
        return false;
    }
    if (!c->secure) {
        *out = 0u;
    }
    return true;
}

static void secure_write(armv7m_cpu_t *c, uint32_t r, uint32_t v)
{
    switch (r) {
    case SCB_NSACR: /* CP10's bit is CP11's, whatever is written there */
        c->nsacr = (v & NSACR_CP10) != 0u ? 0xC00u : 0u;
        return;
    case SAU_CTRL:
        c->sau_ctrl = v & 3u;
        break;
    case SAU_RNR:
        c->sau_rnr = v & (ARMV8M_TZ_SAU_REGIONS - 1u);
        return;
    case SAU_RBAR:
        c->sau_rbar[c->sau_rnr] = v & ~0x1Fu;
        break;
    case SAU_RLAR:
        c->sau_rlar[c->sau_rnr] = v & ~0x1Cu;
        break;
    case SAU_SFSR:
        c->sfsr &= ~v;
        return;
    case SAU_SFAR:
        TZ_BK(c, true, far) = v;
        return;
    default:
        if (r >= NVIC_ITNS && r < NVIC_ITNS + 0x40u &&
            irq_mask(c, (r - NVIC_ITNS) >> 2) != 0u) {
            c->itns[(r - NVIC_ITNS) >> 2] =
                v & irq_mask(c, (r - NVIC_ITNS) >> 2);
        }
        return;
    }
    /* What memory is whose: the windows and every block were made of it. */
    tz_windows_drop(c);
    ARMV7M_CODE_MOVED(c);
}

static void word_read(const view_t *w, uint32_t r, uint32_t *out)
{
    armv7m_cpu_t *const c = w->c;
    const uint32_t base = w->alias ? ARMV8M_SCS_NS_BASE : ARMV7M_SCS_BASE;

    if (secure_reg(c, r, out)) {
        return;
    }
    if (byte_reg(r)) {
        uint32_t v = 0u;

        for (uint32_t i = 0u; i < 4u; i++) {
            uint8_t b = 0u;

            (void)byte_read(c, r + i, &b);
            v |= (uint32_t)b << (8u * i);
        }
        *out = v;
        return;
    }
    (void)scs_word_read(c, r, out);
    if (irq_reg(r)) {
        *out &= irq_mask(c, (r & 0x7Fu) >> 2 & 15u);
        return;
    }
    switch (r) {
    case SCB_ICSR:
        if (!sees_bf(c)) {
            *out &= ~(1u << 31);
        }
        if (!c->secure) { /* ISRPENDING: of the interrupts it is shown */
            uint32_t any = 0u;

            for (uint32_t i = 0u; i < LEN(c->itns); i++) {
                any |= irq_mask(c, i) &
                       ((c->pending[i] >> 16) | (c->pending[i + 1u] << 16));
            }
            *out = (*out & ~(1u << 22)) | (any != 0u ? 1u << 22 : 0u);
            if (armv7m_is_v81(c)) { /* VECTPENDING: one it is not shown */
                bool preempts;
                const uint32_t e = tz_pending_exc(c, &preempts);

                if (e != 0u && (e & ARMV8M_EXC_NS) == 0u) {
                    *out = (*out & ~(0x1FFu << 12)) | (1u << 12);
                }
            }
        }
        return;
    case SCB_AIRCR:
        *out = 0xFA050000u | (c->prigroup << 8) |
               (c->tz_aircr & (c->secure ? AIRCR_PRIS | AIRCR_BFHFNMINS |
                                               AIRCR_SYSRESETREQS
                                         : AIRCR_BFHFNMINS));
        return;
    case SCB_SCR:
        *out |= c->tz_scr & scr_shared(c);
        return;
    case SCB_CCR:
        *out |= c->tz_ccr; /* the other state's to read, if not to write */
        return;
    case SCB_SHCSR:
        *out = shcsr_read(c);
        return;
    case SCB_HFSR:
        *out = sees_bf(c) ? *out : 0u;
        return;
    case SCB_MMFAR:
        *out = tz_fault_addr(c, c->secure, base + r);
        return;
    case SCB_BFAR:
        *out = sees_bf(c) ? tz_fault_addr(c, !TZ_BFHFNMINS(c), base + r) : 0u;
        return;
    case ID_PFR1:
        *out |= 0x10u; /* the Security Extension */
        return;
    case FP_FPCCR:
        *out |= c->tz_fpccr & fpccr_shared(c, false);
        return;
    default:
        return;
    }
}

static void word_write(const view_t *w, uint32_t r, uint32_t v)
{
    armv7m_cpu_t *const c = w->c;
    uint32_t was;

    if (secure_reg(c, r, &was)) {
        if (c->secure) {
            secure_write(c, r, v);
        }
        return;
    }
    if (byte_reg(r)) {
        for (uint32_t i = 0u; i < 4u; i++) {
            (void)byte_write(c, r + i, (uint8_t)(v >> (8u * i)));
        }
        return;
    }
    if (irq_reg(r)) {
        v &= irq_mask(c, (r & 0x7Fu) >> 2 & 15u);
    }
    switch (r) {
    case SCB_ICSR:
        if (!sees_bf(c)) {
            v &= ~(3u << 30);
        }
        break;
    case SCB_AIRCR:
        if ((v >> 16) != 0x05FAu) {
            return;
        }
        if (c->secure) {
            c->tz_aircr =
                v & (AIRCR_PRIS | AIRCR_BFHFNMINS | AIRCR_SYSRESETREQS);
        } else if ((c->tz_aircr & AIRCR_SYSRESETREQS) != 0u) {
            v &= ~(1u << 2); /* a reset is the Secure state's to ask for */
        }
        break;
    case SCB_SCR:
        was = scr_shared(c);
        c->tz_scr = (c->tz_scr & ~was) | (v & was);
        v &= ~(SCR_SLEEPDEEP | SCR_SLEEPDEEPS);
        break;
    case SCB_CCR:
        if (sees_bf(c)) {
            c->tz_ccr = v & CCR_BFHFNMIGN;
        }
        v &= ~CCR_BFHFNMIGN;
        (void)scs_word_write(c, r, v);
        if (c->secure && armv7m_is_v81(c)) {
            c->ccr |= v & CCR_TRD;
        }
        return;
    case SCB_SHCSR:
        shcsr_write(w, v);
        return;
    case SCB_BFAR:
        if (sees_bf(c)) {
            TZ_BK(c, !TZ_BFHFNMINS(c), far) = v;
        }
        return;
    case SCB_HFSR:
        if (!sees_bf(c)) {
            return;
        }
        break;
    case NVIC_STIR: {
        const uint32_t irq = v & 0x1FFu;

        if (irq >= NIRQ(c) ||
            ((irq_mask(c, irq >> 5) >> (irq & 31u)) & 1u) == 0u) {
            return;
        }
        break;
    }
    case FP_FPCCR:
        was = fpccr_shared(c, true);
        c->tz_fpccr = (c->tz_fpccr & ~was) | (v & was);
        c->fpccr = v & FPCCR_BANKED;
        c->smc_stop = armv7m_is_v81(c); /* ARMV81M_CTX_FP */
        return;
    default:
        break;
    }
    (void)scs_word_write(c, r, v);
}

/* ------------------------------------------------------------------ */
/* The device, twice                                                   */
/* ------------------------------------------------------------------ */

static emu_fault_t access(const view_t *w, uint32_t off, uint32_t size,
                          uint32_t *v, bool write)
{
    armv7m_cpu_t *const c = w->c;
    const emu_fault_t fault = write ? EMU_FAULT_STORE : EMU_FAULT_LOAD;

    ARMV7M_READ_MAIL(c);
    if (write) {
        c->irq_maybe = true; /* see armv7m_nvic.c */
        c->pending_any = true;
    }
    /* STIR: any part of it (tz.c `tz-user-narrow`), but the M55's first. */
    if (!c->access_priv &&
        !(write && (armv7m_is_v81(c) ? off : off & ~3u) == NVIC_STIR &&
                             (c->ccr & CCR_USERSETMPEND) != 0u)) {
        return fault;
    }
#if ARMV7M_TU
    if (write && (off & ~3u) == SCB_DEMCR && armv7m_tu_waits(c)) {
        return fault;
    }
#endif
    if (size == 4u) {
        if (write) {
            word_write(w, off & ~3u, *v);
        } else {
            word_read(w, off & ~3u, v);
        }
        return EMU_FAULT_NONE;
    }
    if (!byte_reg(off & ~3u)) { /* a part of a word: scs_part() */
        const uint32_t r = off & ~3u;
        uint32_t was = c->systick_ctrl; /* not read: that clears a flag */

        if (!write || r != SYST_CSR) {
            word_read(w, r, &was);
        }
        if (write) {
            word_write(w, r, scs_part(c, off, size, *v, was));
        } else {
            *v = (was >> (8u * (off & 3u))) & (size == 1u ? 0xFFu : 0xFFFFu);
        }
        return EMU_FAULT_NONE;
    }
    if (!write) {
        *v = 0u;
    }
    for (uint32_t i = 0u; i < size; i++) {
        uint8_t b = 0u;

        if (write) {
            (void)byte_write(c, off + i, (uint8_t)(*v >> (8u * i)));
        } else {
            (void)byte_read(c, off + i, &b);
            *v |= (uint32_t)b << (8u * i);
        }
    }
    return EMU_FAULT_NONE;
}

static emu_fault_t own_read(void *ctx, uint32_t off, uint32_t size,
                            uint32_t *out)
{
    const view_t w = {(armv7m_cpu_t *)ctx, false};

    return access(&w, off, size, out, false);
}

static emu_fault_t own_write(void *ctx, uint32_t off, uint32_t size,
                             uint32_t val)
{
    const view_t w = {(armv7m_cpu_t *)ctx, false};
    const emu_fault_t f = access(&w, off, size, &val, true);

    armv7m_scs_wrote(w.c);
    return f;
}

const struct emu_dev_ops armv8m_tz_scs_ops = {
    .read = own_read,
    .write = own_write,
};

static emu_fault_t other(armv7m_cpu_t *c, uint32_t off, uint32_t size,
                         uint32_t *v, bool write)
{
    const view_t w = {c, true};
    emu_fault_t f;

    if (!c->secure) { /* nothing, to privileged code that has no alias */
        if (!write) {
            *v = 0u;
        }
        return c->access_priv ? EMU_FAULT_NONE
               : write        ? EMU_FAULT_STORE
                              : EMU_FAULT_LOAD;
    }
    tz_bank_swap(c);
    f = access(&w, off, size, v, write);
    tz_bank_swap(c);
    if (write) {
        armv7m_scs_wrote(c);
    }
    return f;
}

static emu_fault_t ns_read(void *ctx, uint32_t off, uint32_t size,
                           uint32_t *out)
{
    return other((armv7m_cpu_t *)ctx, off, size, out, false);
}

static emu_fault_t ns_write(void *ctx, uint32_t off, uint32_t size,
                            uint32_t val)
{
    return other((armv7m_cpu_t *)ctx, off, size, &val, true);
}

const struct emu_dev_ops armv8m_tz_scs_ns_ops = {
    .read = ns_read,
    .write = ns_write,
};

/* ------------------------------------------------------------------ */
/* The other SysTick                                                   */
/* ------------------------------------------------------------------ */

/* Both count, whichever state the core is in. */
void tz_systick_tick(armv7m_cpu_t *c, uint32_t insns)
{
    armv7m_systick_tick(c, insns);
    if ((c->o.systick_value & ARMV7M_SYSTICK_ON) != 0u) {
        tz_bank_swap(c);
        armv7m_systick_tick(c, insns);
        tz_bank_swap(c);
    }
}
