/*
 * Pacing of the bridge's own TCP transmissions on the audio connection
 * (SENDSPIN_PLAYER_TCP_PACING); the decisions are in ss_tcp_pace.h.
 *
 * Link-time wrappers of three lwIP entry points:
 *   tcp_input()  marks that the tcpip thread is taking in a segment, so the
 *                output that follows is known to be its ACK;
 *   tcp_output() may hold back the immediate ACK lwIP asks for on the
 *                audio connection, marking it delayed instead and arming
 *                a timer that sends it after hold_ms at the latest;
 *   tcp_recved() sends a window update by the paced threshold and the
 *                low-window guard instead of lwIP's threshold;
 *   ip_chksum_pseudo() (SENDSPIN_PLAYER_TCP_RX_NO_CHECKSUM) reports the
 *                checksum of a segment taken in on the audio connection
 *                as valid instead of computing it.
 * --wrap redirects only references between object files; the calls taken
 * here (ip4_input -> tcp_input, tcp_input -> tcp_output, the socket layer
 * -> tcp_recved) all cross files in lwIP, and the build-time checks below
 * fail when the fields and functions relied on change.
 *
 * The audio connection is the established pcb whose local port is the one
 * the library's WebSocket server listens on (ss_tcp_pace_set_port(), from
 * the httpd_start() wrapper in ss_threads.c) and whose remote address and
 * port are the audio WebSocket session's peer (ss_audio_is_peer()): the
 * same server also answers page requests (web_ui), whose connections are
 * not paced and whose segments are checked as usual. Every other
 * connection, and this one in any other state, goes straight to lwIP. Everything here runs
 * in the tcpip thread; the console only writes the settings.
 */
#include "sdkconfig.h"

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#include "lwip/inet_chksum.h"
#include "lwip/init.h"
#include "lwip/opt.h"
#include "lwip/priv/tcp_priv.h"
#include "lwip/tcp.h"
#include "lwip/timeouts.h"
#include "ss_threads.h"

#include "sendspin_player.h"
#include "ss_tcp_pace.h"

/* --- Build-time checks of what the wrappers rely on --------------------- */

#if LWIP_VERSION_MAJOR != 2 || LWIP_VERSION_MINOR != 2
#error "ss_tcp_pace.c was written against lwIP 2.2: check tcp_input/tcp_output/tcp_recved and the pcb fields used here, then update this check"
#endif
#if !LWIP_TCP
#error "ss_tcp_pace.c needs lwIP's TCP"
#endif
#ifndef TF_ACK_NOW
#error "lwIP no longer has TF_ACK_NOW"
#endif
#ifndef TF_ACK_DELAY
#error "lwIP no longer has TF_ACK_DELAY"
#endif
#ifndef TF_FIN
#error "lwIP no longer has TF_FIN"
#endif
#ifndef TCP_WND_UPDATE_THRESHOLD
#error "lwIP no longer has TCP_WND_UPDATE_THRESHOLD"
#endif

#define SAME_TYPE(a, b) __builtin_types_compatible_p(__typeof__(a), b)
_Static_assert(SAME_TYPE(&tcp_input, void (*)(struct pbuf *, struct netif *)), "tcp_input() changed");
_Static_assert(SAME_TYPE(&tcp_output, err_t (*)(struct tcp_pcb *)), "tcp_output() changed");
_Static_assert(SAME_TYPE(&tcp_recved, void (*)(struct tcp_pcb *, u16_t)), "tcp_recved() changed");
_Static_assert(SAME_TYPE(&tcp_update_rcv_ann_wnd, u32_t (*)(struct tcp_pcb *)), "tcp_update_rcv_ann_wnd() changed");
_Static_assert(SAME_TYPE(tcp_input_pcb, struct tcp_pcb *), "tcp_input_pcb changed");
_Static_assert(SAME_TYPE(tcp_active_pcbs, struct tcp_pcb *), "tcp_active_pcbs changed");
_Static_assert(SAME_TYPE(((struct tcp_pcb *)0)->rcv_nxt, u32_t), "tcp_pcb.rcv_nxt changed");
_Static_assert(SAME_TYPE(((struct tcp_pcb *)0)->rcv_wnd, tcpwnd_size_t), "tcp_pcb.rcv_wnd changed");
_Static_assert(SAME_TYPE(((struct tcp_pcb *)0)->rcv_ann_wnd, tcpwnd_size_t), "tcp_pcb.rcv_ann_wnd changed");
_Static_assert(SAME_TYPE(((struct tcp_pcb *)0)->local_port, u16_t), "tcp_pcb.local_port changed");
_Static_assert(SAME_TYPE(((struct tcp_pcb *)0)->unsent, struct tcp_seg *), "tcp_pcb.unsent changed");
_Static_assert(SAME_TYPE(((struct tcp_pcb *)0)->flags, tcpflags_t), "tcp_pcb.flags changed");
#if TCP_QUEUE_OOSEQ
_Static_assert(SAME_TYPE(((struct tcp_pcb *)0)->ooseq, struct tcp_seg *), "tcp_pcb.ooseq changed");
#endif

/* --- State ---------------------------------------------------------------- */

/* Written by the console, read by the tcpip thread as a whole copy; every
 * field is valid on its own, so a copy taken during a change is usable. */
static ss_tcp_pace_cfg_t s_cfg = {
    .ack_every = CONFIG_SENDSPIN_PLAYER_TCP_ACK_EVERY,
    .hold_ms = CONFIG_SENDSPIN_PLAYER_TCP_ACK_HOLD_MS,
    .wnd_update = CONFIG_SENDSPIN_PLAYER_TCP_WND_UPDATE,
    .wnd_low = CONFIG_SENDSPIN_PLAYER_TCP_WND_LOW,
};
static _Atomic uint32_t s_port; /* 0 until the server starts */

static bool s_in_input;          /* tcp_input() is running */
static struct tcp_pcb *s_pcb;    /* the audio connection the state below belongs to */
static u32_t s_seen_nxt;
static int s_segs;               /* in-order segments since the last ACK sent */
static bool s_armed;             /* the hold timer is pending */

static _Atomic uint32_t s_held, s_timer_acks, s_wnd_updates, s_wnd_low, s_wnd_skipped;

/* Receive window of the audio connection as our transmissions offer it,
 * since the last read ("sendspin tcpwnd"). */
static _Atomic uint32_t s_wnd_min = UINT32_MAX, s_wnd_lt16k, s_wnd_samples, s_acks_out;

void ss_tcp_pace_wnd_stats(uint32_t *wmax, uint32_t *min, uint32_t *lt16k, uint32_t *samples, uint32_t *acks)
{
    *wmax = (uint32_t)TCP_WND;
    *min = atomic_exchange(&s_wnd_min, UINT32_MAX);
    *lt16k = atomic_exchange(&s_wnd_lt16k, 0);
    *samples = atomic_exchange(&s_wnd_samples, 0);
    *acks = atomic_exchange(&s_acks_out, 0);
}

void ss_tcp_pace_set_port(uint16_t port)
{
    atomic_store(&s_port, port);
}

/* The server's port also serves other pages: the peer tells the audio
 * connection apart (ss_audio_is_peer(): address and port, none while no session holds it). */
static bool is_audio(const struct tcp_pcb *pcb)
{
    const uint32_t port = atomic_load(&s_port);
    return pcb->state == ESTABLISHED &&
           ss_audio_is_peer((uint16_t)port, pcb->local_port, &pcb->remote_ip, pcb->remote_port);
}

static void follow(struct tcp_pcb *pcb)
{
    if (pcb != s_pcb) {
        s_pcb = pcb;
        s_seen_nxt = pcb->rcv_nxt;
        s_segs = 0;
    }
}

/* --- tcp_input ------------------------------------------------------------ */

void __real_tcp_input(struct pbuf *p, struct netif *inp);

#if CONFIG_SENDSPIN_PLAYER_TCP_RX_NO_CHECKSUM
/* Set while tcp_input() runs, until its first pseudo-header checksum: that
 * first computation is the check of the received segment (tcp_in.c); any
 * later one inside the same call is for a segment lwIP sends. */
static bool s_rx_check_pending;

u16_t __real_ip_chksum_pseudo(struct pbuf *p, u8_t proto, u16_t proto_len, const ip_addr_t *src,
                              const ip_addr_t *dest);

u16_t __wrap_ip_chksum_pseudo(struct pbuf *p, u8_t proto, u16_t proto_len, const ip_addr_t *src, const ip_addr_t *dest)
{
    if (s_rx_check_pending) {
        s_rx_check_pending = false;
        const uint32_t port = atomic_load(&s_port);
        if (proto == IP_PROTO_TCP && port != 0 && p->len >= sizeof(struct tcp_hdr)) {
            const struct tcp_hdr *th = (const struct tcp_hdr *)p->payload;
            if (ss_audio_is_peer((uint16_t)port, lwip_ntohs(th->dest), src, lwip_ntohs(th->src))) {
                return 0; /* the value of a valid segment */
            }
        }
    }
    return __real_ip_chksum_pseudo(p, proto, proto_len, src, dest);
}
#endif

void __wrap_tcp_input(struct pbuf *p, struct netif *inp)
{
    s_in_input = true;
#if CONFIG_SENDSPIN_PLAYER_TCP_RX_NO_CHECKSUM
    s_rx_check_pending = true;
#endif
    __real_tcp_input(p, inp);
#if CONFIG_SENDSPIN_PLAYER_TCP_RX_NO_CHECKSUM
    s_rx_check_pending = false;
#endif
    s_in_input = false;
}

/* --- tcp_output ----------------------------------------------------------- */

err_t __real_tcp_output(struct tcp_pcb *pcb);

static void hold_expired(void *arg)
{
    (void)arg;
    s_armed = false;
    for (struct tcp_pcb *p = tcp_active_pcbs; p != NULL; p = p->next) {
        if (p == s_pcb) {
            if (p->flags & TF_ACK_DELAY) {
                tcp_ack_now(p);
                __real_tcp_output(p);
                if (!(p->flags & (TF_ACK_NOW | TF_ACK_DELAY))) {
                    s_segs = 0;
                    atomic_fetch_add(&s_timer_acks, 1);
                }
            }
            return;
        }
    }
}

err_t __wrap_tcp_output(struct tcp_pcb *pcb)
{
    // tcp_input_pcb == pcb: lwIP returns at once and sends at the end of
    // the input processing, which comes back here.
    if (pcb == NULL || tcp_input_pcb == pcb || !is_audio(pcb)) {
        return __real_tcp_output(pcb);
    }
    follow(pcb);
    {
        const uint32_t w = pcb->rcv_wnd;
        atomic_fetch_add(&s_wnd_samples, 1);
        if (w < 16384u) {
            atomic_fetch_add(&s_wnd_lt16k, 1);
        }
        uint32_t m = atomic_load(&s_wnd_min);
        while (w < m && !atomic_compare_exchange_weak(&s_wnd_min, &m, w)) {
        }
    }
    if (s_in_input) {
        const bool advanced = pcb->rcv_nxt != s_seen_nxt;
        s_seen_nxt = pcb->rcv_nxt;
        if (advanced) {
            s_segs++;
        }
        const ss_tcp_pace_seg_t seg = {
            .advanced = advanced,
            .ack_now = (pcb->flags & TF_ACK_NOW) != 0,
            .has_unsent = pcb->unsent != NULL,
#if TCP_QUEUE_OOSEQ
            .out_of_order = pcb->ooseq != NULL,
#else
            .out_of_order = false,
#endif
            .fin = (pcb->flags & TF_FIN) != 0,
            .rcv_wnd = pcb->rcv_wnd,
            .segs = s_segs,
        };
        const ss_tcp_pace_cfg_t cfg = s_cfg;
        if (ss_tcp_pace_hold_ack(&cfg, &seg)) {
            tcp_clear_flags(pcb, TF_ACK_NOW);
            tcp_set_flags(pcb, TF_ACK_DELAY);
            atomic_fetch_add(&s_held, 1);
            if (!s_armed) {
                s_armed = true;
                sys_timeout((u32_t)cfg.hold_ms, hold_expired, NULL);
            }
            return ERR_OK;
        }
    }
    const bool had_ack = (pcb->flags & (TF_ACK_NOW | TF_ACK_DELAY)) != 0;
    const err_t e = __real_tcp_output(pcb);
    if (had_ack && !(pcb->flags & (TF_ACK_NOW | TF_ACK_DELAY))) {
        s_segs = 0;
        atomic_fetch_add(&s_acks_out, 1);
    }
    return e;
}

/* --- tcp_recved ----------------------------------------------------------- */

void __real_tcp_recved(struct tcp_pcb *pcb, u16_t len);

void __wrap_tcp_recved(struct tcp_pcb *pcb, u16_t len)
{
    const ss_tcp_pace_cfg_t cfg = s_cfg;
    if (pcb == NULL || !ss_tcp_pace_on(&cfg) || !is_audio(pcb)) {
        __real_tcp_recved(pcb, len);
        return;
    }
    LWIP_ASSERT_CORE_LOCKED();
    // lwIP's tcp_recved() up to its threshold test.
    const tcpwnd_size_t ann_before = pcb->rcv_ann_wnd;
    const tcpwnd_size_t rcv_wnd = (tcpwnd_size_t)(pcb->rcv_wnd + len);
    if (rcv_wnd > TCP_WND_MAX(pcb) || rcv_wnd < pcb->rcv_wnd) {
        pcb->rcv_wnd = TCP_WND_MAX(pcb);
    } else {
        pcb->rcv_wnd = rcv_wnd;
    }
    const u32_t inflation = tcp_update_rcv_ann_wnd(pcb);
    if (ss_tcp_pace_window_update(&cfg, ann_before, inflation, TCP_WND_UPDATE_THRESHOLD)) {
        const uint32_t thr = cfg.wnd_update != 0 ? cfg.wnd_update : TCP_WND_UPDATE_THRESHOLD;
        atomic_fetch_add(inflation >= thr ? &s_wnd_updates : &s_wnd_low, 1);
        tcp_ack_now(pcb);
        tcp_output(pcb);
    } else if (inflation >= TCP_WND_UPDATE_THRESHOLD) {
        atomic_fetch_add(&s_wnd_skipped, 1);
    }
}

/* --- Settings and counters ------------------------------------------------- */

bool ss_tcp_pace_set(const ss_tcp_pace_cfg_t *cfg)
{
    if (!ss_tcp_pace_cfg_valid(cfg)) {
        return false;
    }
    s_cfg = *cfg;
    return true;
}

void ss_tcp_pace_get(ss_tcp_pace_cfg_t *cfg)
{
    *cfg = s_cfg;
}

void sendspin_player_get_tcp_pace(sendspin_player_tcp_pace_t *out)
{
    out->on = ss_tcp_pace_on(&s_cfg);
    out->held = atomic_load(&s_held);
    out->timer_acks = atomic_load(&s_timer_acks);
    out->wnd_updates = atomic_load(&s_wnd_updates);
    out->wnd_low = atomic_load(&s_wnd_low);
    out->wnd_skipped = atomic_load(&s_wnd_skipped);
}
