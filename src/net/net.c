/* SPDX-License-Identifier: Apache-2.0 */
/*
 * net.c - the stack, its clock, and the handover of the UART.
 *
 * lwIP with NO_SYS=1 is a library, not a thread: it advances only when
 * something calls into it. Everything that would be a task elsewhere is
 * a call from emu_net_poll(), which the run loop makes between guest
 * slices. That is the whole scheduling model, and it is why nothing in
 * src/net/ needs a lock -- the only interrupt in the picture fills the
 * UART receive ring in board.c and touches nothing here.
 */

#include "emu_net.h"

#include "lwip/init.h"
#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/timeouts.h"
#if EMU_NET_ETHER
#include "emu_ether.h"
#include "lwip/dhcp.h"
#include "net_dhcpd.h"
#include "netif/ethernet.h"
#elif EMU_NET_LINK_PPP
#include "lwip/sio.h"
#include "netif/ppp/pppos.h"
#include "netif/ppp/ppp.h"
#else
#include "netif/slipif.h"
#endif

#include "board.h"

#include <string.h>

/*
 * The two ends of the wire. A SLIP link is point to point and carries no
 * addressing of its own, so these are pure convention -- they only have
 * to match what the host end is configured with, which is what
 * scripts/slip-up.sh passes to slattach.
 *
 * **The two link layers use the same addresses, so only one may be
 * configured on the host at a time.** rvslip0 (slip-tun.py's persistent
 * TUN) and ppp0 both come up as 192.168.7.1 peer 192.168.7.2, and the
 * kernel routes to whichever was created first -- so a leftover rvslip0,
 * *down and carrierless*, silently wins and PPP negotiates perfectly
 * while carrying nothing. `ip route get 192.168.7.2` names the winner
 * and `ip -s link show ppp0` shows TX not moving, which is what
 * distinguishes this from a board fault. `sudo ip link set rvslip0 down`
 * is the fix.
 *
 * 192.168.7.0/24 rather than the more usual 192.168.1.0/24 because the
 * host almost certainly has that one already, and a route collision
 * presents as traffic silently going out of the wrong interface.
 */
#ifndef EMU_NET_ADDR
#define EMU_NET_ADDR "192.168.7.2"
#endif
#ifndef EMU_NET_PEER
#define EMU_NET_PEER "192.168.7.1"
#endif
#ifndef EMU_NET_MASK
#define EMU_NET_MASK "255.255.255.0"
#endif

static struct netif g_netif;

#if EMU_NET_ETHER
/* ------------------------------------------------------------------ */
/* A link with others on it                                            */
/* ------------------------------------------------------------------ */

/*
 * There an address is given by somebody, and asked for each time that the
 * cable is put in. Nobody answers on a cable to a PC that has nothing of the
 * kind, and then it is EMU_NET_ADDR, as on a serial link -- while DHCP goes on
 * asking, now and then, and is believed once it is answered.
 *
 * Over USB there is one other, and this end is who gives: it has EMU_NET_ADDR
 * always, and the PC that asks is given EMU_NET_PEER.
 */
#define LINK_POLL_MS 250u
#define DHCP_PATIENCE_MS 6000u

#if LWIP_DHCP
static struct dhcp g_dhcp;
#endif
static char g_name[sizeof("emu-000000")];
static emu_ether_link_t g_link;
static uint32_t g_link_since, g_link_asked;
static bool g_link_told; /* that there is no cable */
static uint32_t g_link_seq; /* counts what emu_net_link_news would say */

static void link_poll(uint32_t now)
{
    if ((now - g_link_asked) >= LINK_POLL_MS) {
        const emu_ether_link_t l = board_ether.link();

        g_link_asked = now;
        if (l.up != g_link.up) {
            g_link = l;
            g_link_seq++;
            g_link_told = true;
            g_link_since = now;
            if (l.up) {
                netif_set_link_up(&g_netif); /* and DHCP asks again */
            } else {
                netif_set_link_down(&g_netif);
#if LWIP_DHCP
                netif_set_addr(&g_netif, IP4_ADDR_ANY4, IP4_ADDR_ANY4,
                               IP4_ADDR_ANY4);
#endif
            }
        }
    }
    /* The two ends take two or three seconds to agree, and until then it is
     * no news that they have not. */
    if (!g_link_told && (now - g_link_since) >= DHCP_PATIENCE_MS) {
        g_link_told = true;
        g_link_seq++;
    }
    if (g_link.up && ip4_addr_isany(netif_ip4_addr(&g_netif)) &&
        (now - g_link_since) >= DHCP_PATIENCE_MS) {
        ip4_addr_t addr, mask, peer;

        (void)ip4addr_aton(EMU_NET_ADDR, &addr);
        (void)ip4addr_aton(EMU_NET_MASK, &mask);
        (void)ip4addr_aton(EMU_NET_PEER, &peer);
        netif_set_addr(&g_netif, &addr, &mask, &peer);
    }
}

/* lwIP's word that the address is another, whoever gave it. */
static void addr_changed(struct netif *netif)
{
    (void)netif;
    if (g_link.up) {
        g_link_seq++;
    }
}

static bool link_init(const char **why)
{
    static const char hex[] = "0123456789abcdef";
    uint8_t mac[ETH_HWADDR_LEN];

    board_ether_mac(mac);
    if (!board_ether.init(mac, why)) {
        return false;
    }
    emu_net_ether_start(mac);
    ip4_addr_t *at = NULL;
    ip4_addr_t *peer = NULL;
    ip4_addr_t *mask = NULL;
#if !LWIP_DHCP
    ip4_addr_t given[3];

    if (!ip4addr_aton(EMU_NET_ADDR, &given[0]) ||
        !ip4addr_aton(EMU_NET_MASK, &given[1]) ||
        !ip4addr_aton(EMU_NET_PEER, &given[2])) {
        *why = "EMU_NET_ADDR, _MASK or _PEER is no address";
        return false;
    }
    at = &given[0];
    mask = &given[1];
    peer = &given[2];
#endif
    if (netif_add(&g_netif, at, mask, peer, NULL, emu_net_ether_init,
                  netif_input) == NULL) {
        *why = "lwIP takes no interface";
        return false;
    }
    SMEMCPY(g_netif.hwaddr, mac, ETH_HWADDR_LEN);

    /* The name in the DHCP server's list, which is where to look for it. */
    SMEMCPY(g_name, "emu-", 4u);
    for (unsigned k = 0u; k < 6u; k++) {
        g_name[4u + k] = hex[(mac[3u + k / 2u] >> ((k & 1u) ? 0u : 4u)) & 0xFu];
    }
    netif_set_hostname(&g_netif, g_name);
    netif_set_status_callback(&g_netif, addr_changed);

    netif_set_default(&g_netif);
    netif_set_up(&g_netif);
#if LWIP_DHCP
    dhcp_set_struct(&g_netif, &g_dhcp);
    return dhcp_start(&g_netif) == ERR_OK;
#else
    return emu_net_dhcpd_init(EMU_NET_PEER);
#endif
}
#endif /* EMU_NET_ETHER */

#if EMU_NET_LINK_PPP
static ppp_pcb *g_ppp;
static sio_fd_t g_sio;

/*
 * PPP hands bytes back rather than taking the sio interface: pppos_output
 * is a callback, so the stack never learns what a UART is. Returning
 * short would make pppos drop the frame, and board_console_putc blocks
 * until the byte is gone, so the whole buffer always goes.
 */
static u32_t ppp_output(ppp_pcb *pcb, const void *data, u32_t len, void *ctx)
{
    const uint8_t *const p = (const uint8_t *)data;

    (void)pcb;
    (void)ctx;
    for (u32_t i = 0; i < len; i++) {
        sio_send(p[i], g_sio);
    }
    return len;
}

/*
 * Phase changes, and the reason this is not optional.
 *
 * A SLIP link has no state: the addresses are compiled in on both ends
 * and frames either arrive or do not. PPP negotiates, so the interface
 * is *not usable* until IPCP has finished, and lwIP will accept and
 * silently drop everything queued before that. Bringing telnet and TFTP
 * up on this callback rather than at init is what makes the difference
 * between "the link came up" and "the link exists".
 *
 * PPPERR_NONE means connected. Anything else has torn the session down,
 * and ppp_connect re-arms it -- a serial line has no carrier, so nothing
 * else will ever try again.
 */
static void ppp_status(ppp_pcb *pcb, int err, void *ctx)
{
    (void)pcb;
    (void)ctx;

    if (err == PPPERR_NONE) {
        return;
    }
    /* 0 = connect immediately; there is no modem to wait for. */
    ppp_connect(g_ppp, 0);
}
#endif /* EMU_NET_LINK_PPP */
static bool g_active;

/* ------------------------------------------------------------------ */
/* The clock lwIP's timers run on                                      */
/* ------------------------------------------------------------------ */

/*
 * board_cycles() is a free-running 32-bit counter at the core clock, so
 * at 216 MHz it wraps every 19.9 seconds. The subtraction below is
 * wrap-correct in unsigned arithmetic and therefore right for any gap
 * shorter than one wrap -- but only for that, so sys_now() has to be
 * reached more often than every 20 seconds. It is: emu_net_poll() calls
 * it once per guest slice, which is a few hundred microseconds.
 *
 * The remainder is carried rather than discarded. Dropping it would lose
 * up to a millisecond per call, which at this call rate is a clock that
 * runs at a small fraction of real time -- and lwIP's retransmission
 * timers would stretch with it, so a lost packet would look like a dead
 * link rather than a slow one.
 */
static uint32_t g_last_cycles;
static uint32_t g_cycle_rem;
static uint32_t g_ms;

u32_t sys_now(void)
{
    const uint32_t per_ms = board_clock_hz() / 1000u;
    const uint32_t now = board_cycles();
    const uint32_t delta = (now - g_last_cycles) + g_cycle_rem;

    g_last_cycles = now;
    g_ms += delta / per_ms;
    g_cycle_rem = delta % per_ms;
    return g_ms;
}

#if EMU_NET_LINK_PPP
/*
 * PPP's magic-number generator wants a free-running tick, and NO_SYS
 * ports do not get one for free -- lwIP declares sys_jiffies() and
 * supplies it only with an OS.
 *
 * It is *not* sys_now(): that one advances the millisecond counter as a
 * side effect of being called, which is fine for a timer wheel polled
 * once per guest slice and wrong for something magic.c may call twice in
 * a row. This reads the cycle counter and nothing else, which is also
 * the stronger source -- magic numbers exist to make a replayed frame
 * from a previous session detectable, and a millisecond count that
 * starts at zero every reset cannot do that.
 */
u32_t sys_jiffies(void)
{
    return (u32_t)board_cycles();
}
#endif

uint32_t emu_net_rand(void)
{
    /*
     * Used for TCP initial sequence numbers and the TFTP transfer id.
     * The cycle counter is genuinely unpredictable across resets in a way
     * a seeded PRNG on deterministic firmware is not, and mixing in the
     * millisecond count keeps two calls in the same instant apart.
     */
    return board_cycles() * 2654435761u + g_ms;
}

void emu_net_assert_fail(const char *msg, const char *file, int line)
{
    /*
     * An assertion inside the stack is a bug in this port. Stopping
     * leaves the state intact for a debugger, which is the same choice
     * the fault handlers make; printing first means the message reaches
     * whichever console is live, which by now is telnet -- so the poll
     * below is what actually gets it out of the door before halting.
     */
    (void)file;
    (void)line;

    for (const char *p = msg; *p != '\0'; p++) {
        emu_net_console_putc((uint8_t)*p);
        if (EMU_NET_ETHER) {
            board_console_putc((uint8_t)*p);
        }
    }
    emu_net_console_putc('\n');
    emu_net_telnet_poll();

    for (;;) {
    }
}

/* ------------------------------------------------------------------ */

bool emu_net_active(void)
{
    return g_active;
}

const char *emu_net_addr_str(void)
{
#if EMU_NET_ETHER
    static char text[IP4ADDR_STRLEN_MAX];

    return ip4addr_ntoa_r(netif_ip4_addr(&g_netif), text, sizeof(text));
#else
    return EMU_NET_ADDR;
#endif
}

const char *emu_net_link_name(void)
{
#if EMU_NET_ETHER
    return board_ether.name;
#elif EMU_NET_LINK_PPP
    return "PPP";
#else
    return "SLIP";
#endif
}

uint32_t emu_net_rx_drops(void)
{
#if EMU_NET_ETHER
    return board_ether.dropped();
#else
    return board_console_rx_overruns();
#endif
}

bool emu_net_link_news(uint32_t *seen, emu_net_link_t *l)
{
#if EMU_NET_ETHER
    if (*seen == g_link_seq) {
        return false;
    }
    *seen = g_link_seq;
    l->up = g_link.up;
    l->full = g_link.full;
    l->mbps = g_link.mbps;
    l->addr = ip4_addr_isany(netif_ip4_addr(&g_netif)) ? NULL
                                                       : emu_net_addr_str();
#if LWIP_DHCP
    l->given = dhcp_supplied_address(&g_netif) != 0u;
    l->theirs = NULL;
#else
    l->given = false;
    l->theirs = EMU_NET_PEER;
#endif
    return true;
#else
    (void)seen;
    (void)l;
    return false;
#endif
}

bool emu_net_init(const char **why)
{
    *why = "the stack does not start";

    /* Seed the clock before anything can ask it the time. */
    g_last_cycles = board_cycles();

    lwip_init();

#if EMU_NET_ETHER
    if (!link_init(why)) {
        return false;
    }
#else
    ip4_addr_t addr, mask, peer;

    if (!ip4addr_aton(EMU_NET_ADDR, &addr) ||
        !ip4addr_aton(EMU_NET_MASK, &mask) ||
        !ip4addr_aton(EMU_NET_PEER, &peer)) {
        return false;
    }

    /*
     * netif->state carries the serial device number for slipif_init,
     * which is why it is a cast integer and not a pointer to anything.
     * Device 0 is the console UART; net_sio.c refuses any other.
     *
     * netif_input rather than ip_input: SLIP has no link layer to strip,
     * but netif_input is the documented entry point and is what keeps
     * the loopback and IPv6 paths correct if either is ever turned on.
     */
#if EMU_NET_LINK_PPP
    /*
     * PPP owns the netif, so the addresses are *not* set here: IPCP
     * negotiates them and writes them in when it completes. What the
     * compiled-in values become is the address this end asks for, which
     * ppp_set_ipcp_ourip states below -- so the two ends still agree
     * without the host having to be told, which is the point of PPP over
     * SLIP.
     */
    /*
     * pppos_create does not open the serial device -- output is the
     * callback above and input is pushed in -- so the receive interrupt
     * has to be armed here. slipif_init did it for the SLIP build.
     */
    g_sio = sio_open(0u);
    if (g_sio == NULL) {
        return false;
    }

    g_ppp = pppos_create(&g_netif, ppp_output, ppp_status, NULL);
    if (g_ppp == NULL) {
        return false;
    }

    ppp_set_ipcp_ouraddr(g_ppp, &addr);
    ppp_set_ipcp_hisaddr(g_ppp, &peer);
    (void)mask; /* a point-to-point link has no netmask */

    /*
     * Take the default route and *keep* it: without this the peer's
     * route replaces ours when IPCP completes, which is right for a
     * dial-up client and wrong for a board whose only link this is.
     */
    ppp_set_default(g_ppp);
    /* No ppp_set_usepeerdns: it is behind LWIP_DNS, which is off. */

    if (ppp_connect(g_ppp, 0) != ERR_OK) {
        return false;
    }
#else
    if (netif_add(&g_netif, &addr, &mask, &peer, (void *)0, slipif_init,
                  netif_input) == NULL) {
        return false;
    }

    netif_set_default(&g_netif);
    netif_set_up(&g_netif);
    /*
     * A serial line has no carrier to detect, so nothing will ever raise
     * this on its own -- and with it down, lwIP silently discards
     * everything queued for output.
     */
    netif_set_link_up(&g_netif);
#endif
#endif /* EMU_NET_ETHER */

    if (!emu_net_telnet_init()) {
        return false;
    }
    if (!emu_net_tftp_init()) {
        return false;
    }

    /*
     * Last, and only once everything above has succeeded: from here a
     * serial link has the UART and the console is telnet. A failure before this
     * point leaves the caller with a working serial console to report it
     * on, which is the only reason the flag is not set at the top.
     */
    g_active = true;
    return true;
}

/*
 * When the stack next needs a turn with nothing arriving: the cycle
 * count at the end of the last poll, and how long after it lwIP's next
 * timer is due. Written by the poll on the stack's task, read by
 * emu_net_wants_poll() on the run loop's, never at the same time.
 */
static uint32_t g_poll_cycles;
static uint32_t g_sleep_cycles;

/*
 * At least once a second whatever the timers say: the TFTP watchdog and
 * sys_now()'s wrap-correct accumulation both want a regular turn, and
 * 216 MHz times a second still fits the 32-bit difference.
 */
#if EMU_NET_ETHER
#define EMU_NET_MAX_SLEEP_MS LINK_POLL_MS
#else
#define EMU_NET_MAX_SLEEP_MS 1000u
#endif

bool emu_net_wants_poll(void)
{
#if EMU_NET_ETHER
    const bool arrived = emu_net_ether_ready();
#else
    const bool arrived = board_console_rx_ready();
#endif

    return arrived || emu_net_telnet_pending() ||
           emu_net_gdb_pending() ||
           (board_cycles() - g_poll_cycles) >= g_sleep_cycles;
}

void emu_net_poll(void)
{
    static uint32_t last_ms;

    /*
     * Draining the receive ring is the part that cannot be deferred --
     * it is 2 KiB deep and the wire fills it in 22 ms -- so it happens
     * every call.
     */
#if EMU_NET_ETHER
    emu_net_ether_poll(&g_netif);
#elif EMU_NET_LINK_PPP
    /*
     * pppos has no poll of its own: it is fed. Draining the ring here is
     * the same requirement SLIP had -- 2 KiB deep, filled by the wire in
     * 22 ms -- and pppos_input does the unframing and the FCS.
     */
    {
        u8_t buf[128];
        u32_t n;

        while ((n = sio_tryread(g_sio, buf, (u32_t)sizeof(buf))) != 0u) {
            pppos_input(g_ppp, buf, (int)n);
        }
    }
#else
    slipif_poll(&g_netif);
#endif
    emu_net_telnet_poll();
    emu_net_gdb_poll();

    /*
     * The timer wheel is not. sys_check_timeouts() walks a list and is
     * cheap, but "cheap" is still paid once per guest slice, and a slice
     * is 4096 instructions -- the same reasoning that keeps the JIT's
     * generation check off the dispatch path. A millisecond is finer
     * than any timeout lwIP schedules.
     */
    const uint32_t now = sys_now();

    if (now != last_ms) {
        last_ms = now;
        sys_check_timeouts();
        emu_net_tftp_poll();
#if EMU_NET_ETHER
        link_poll(now);
#endif
    }

    u32_t sleep_ms = sys_timeouts_sleeptime();

    if (sleep_ms > EMU_NET_MAX_SLEEP_MS) {
        sleep_ms = EMU_NET_MAX_SLEEP_MS;
    }
    g_poll_cycles = board_cycles();
    g_sleep_cycles = sleep_ms * (board_clock_hz() / 1000u);
}
