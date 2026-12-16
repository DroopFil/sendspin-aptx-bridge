/*
 * Coexistence policy's pure logic: the receive tap's counting per window
 * and the TCP parser and tracker. The Wi-Fi receive hook calls
 * cxp_tap_frame, cxp_tcp_parse_eth and cxp_tcp_rx for every frame: this file
 * keeps them and their helpers in one unit; see coex_policy_logic.h.
 */

#include "coex_policy_logic_int.h"

#include <string.h>

/* --- Receive tap -------------------------------------------------------------- */

static void tap_close(const cxp_tap_win_t *w, cxp_tap_cnt_t *c, uint32_t sat_from_us)
{
    if (w->n == 0) {
        return;
    }
    c->windows++;
    if (sat_from_us != UINT32_MAX && w->last_us >= sat_from_us) {
        c->sat++;
    }
    if (w->n >= 2) {
        c->burst_n++;
        c->burst_first_us += w->first_us;
        c->burst_frames += w->n;
        c->burst_us += w->last_us - w->first_us;
    }
}

static void tap_open(cxp_tap_win_t *w, uint32_t seq)
{
    w->valid = true;
    w->seq = seq;
    w->n = 0;
    w->first_us = w->last_us = 0;
}

void cxp_tap_frame(cxp_tap_win_t *w, cxp_tap_cnt_t *c, uint32_t seq, uint32_t since_us, uint32_t sat_from_us)
{
    if (!w->valid) {
        tap_open(w, seq);
    } else if (seq != w->seq) {
        tap_close(w, c, sat_from_us);
        tap_open(w, seq);
    }
    if (w->n == 0) {
        w->first_us = since_us;
    }
    if (since_us > w->last_us || w->n == 0) {
        w->last_us = since_us;
    }
    w->n++;
}

void cxp_tap_flush(cxp_tap_win_t *w, cxp_tap_cnt_t *c, uint32_t seq, uint32_t sat_from_us)
{
    if (w->valid && seq == w->seq) {
        return;
    }
    if (w->valid) {
        tap_close(w, c, sat_from_us);
    }
    tap_open(w, seq);
}

/* --- TCP ---------------------------------------------------------------------- */

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

bool cxp_tcp_parse_eth(const uint8_t *f, size_t len, cxp_tcp_seg_t *s)
{
    const size_t eth = 14;
    if (f == NULL || len < eth + 20 || be16(f + 12) != 0x0800) {
        return false;
    }
    const uint8_t *ip = f + eth;
    unsigned ihl = (ip[0] & 0x0fu) * 4u;
    if ((ip[0] >> 4) != 4 || ihl < 20 || ip[9] != 6 || (be16(ip + 6) & 0x3fffu) != 0) {
        return false;
    }
    uint16_t tot = be16(ip + 2);
    if (tot < ihl + 20 || len < eth + ihl + 20) {
        return false;
    }
    const uint8_t *t = ip + ihl;
    unsigned doff = (t[12] >> 4) * 4u;
    if (doff < 20 || tot < ihl + doff) {
        return false;
    }
    memcpy(&s->saddr, ip + 12, 4);
    memcpy(&s->daddr, ip + 16, 4);
    s->sport = be16(t);
    s->dport = be16(t + 2);
    s->seq = be32(t + 4);
    s->ack = be32(t + 8);
    s->flags = t[13];
    s->payload = (uint16_t)(tot - ihl - doff);
    return true;
}

static bool seq_lt(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) < 0;
}

void cxp_tcp_rx(cxp_tcp_flow_t *f, cxp_tcp_cnt_t *c, const cxp_tcp_seg_t *s)
{
    uint32_t span = s->payload + ((s->flags & CXP_TCP_SYN) ? 1u : 0u) + ((s->flags & CXP_TCP_FIN) ? 1u : 0u);
    bool same = f->valid && f->peer == s->saddr && f->peer_port == s->sport;
    if (f->want_set && (s->saddr != f->want_peer || s->sport != f->want_port)) {
        c->other++;
        return;
    }
    if ((s->flags & CXP_TCP_SYN) || !f->valid || (f->want_set && !same)) {
        f->valid = true;
        f->peer = s->saddr;
        f->peer_port = s->sport;
        f->next = s->seq + span;
        c->flows++;
        if (s->payload > 0) {
            c->segs++;
            c->octets += s->payload;
        }
        return;
    }
    if (!same) {
        c->other++;
        return;
    }
    if (s->payload > 0) {
        c->segs++;
        c->octets += s->payload;
    }
    if (span == 0) {
        return;
    }
    uint32_t end = s->seq + span;
    if (seq_lt(s->seq, f->next)) {
        c->retx++;
        c->retx_octets += seq_lt(end, f->next) ? span : f->next - s->seq;
    } else if (s->seq != f->next) {
        c->holes++;
        c->hole_octets += s->seq - f->next;
    }
    if (seq_lt(f->next, end)) {
        f->next = end;
    }
}

void cxp_tcp_want(cxp_tcp_flow_t *f, uint32_t peer, uint16_t port)
{
    bool set = port != 0;
    if (set == f->want_set && (!set || (peer == f->want_peer && port == f->want_port))) {
        return;
    }
    f->want_set = set;
    f->want_peer = set ? peer : 0u;
    f->want_port = set ? port : 0u;
    if (set && f->valid && (f->peer != peer || f->peer_port != port)) {
        f->valid = false; /* the next segment of the named peer starts the flow */
    }
}
