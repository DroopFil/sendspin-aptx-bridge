/*
 * Pure decisions of bt_source's link policy; see bt_conn_policy.h.
 */

#include "bt_conn_policy.h"

#include <string.h>

/* --- Bluetooth short ------------------------------------------------------------ */

static unsigned popcount5(uint8_t v)
{
    unsigned n = 0;
    for (unsigned i = 0; i < 5; i++) {
        n += (v >> i) & 1u;
    }
    return n;
}

void bcp_short_reset(bcp_short_t *s)
{
    memset(s, 0, sizeof(*s));
}

bool bcp_short_feed(bcp_short_t *s, uint32_t now_ms, uint32_t pkts_total, uint32_t refused_total)
{
    if (!s->have_prev) {
        s->have_prev = true;
        s->prev_pkts = pkts_total;
        s->prev_refused = refused_total;
        return s->is_short;
    }
    uint32_t dp = pkts_total - s->prev_pkts;
    uint32_t dr = refused_total - s->prev_refused;
    s->prev_pkts = pkts_total;
    s->prev_refused = refused_total;
    s->refused_bits = (uint8_t)(((s->refused_bits << 1) | (dr > 0 ? 1u : 0u)) & 0x1fu);
    bool sh = popcount5(s->refused_bits) >= BCP_SHORT_SECONDS ||
              (dr > 0 && (uint64_t)dr * 100u > (uint64_t)BCP_SHORT_PCT * dp);
    if (sh && !s->is_short) {
        s->short_since_ms = now_ms;
    }
    s->is_short = sh;
    return sh;
}

uint32_t bcp_short_ms(const bcp_short_t *s, uint32_t now_ms)
{
    return s->is_short ? now_ms - s->short_since_ms : 0;
}

/* --- Role ---------------------------------------------------------------------------- */

void bcp_role_init(bcp_role_t *r, bool enabled)
{
    memset(r, 0, sizeof(*r));
    r->enabled = enabled;
}

void bcp_role_set_enabled(bcp_role_t *r, bool enabled)
{
    r->enabled = enabled;
    if (!enabled) {
        r->holding = false;
    }
}

void bcp_role_new_sink(bcp_role_t *r)
{
    r->recon_n = 0;
    memset(r->recon_ms, 0, sizeof(r->recon_ms));
}

bool bcp_role_quota(const bcp_role_t *r, uint32_t now_ms, uint8_t rec_outcome)
{
    if (!r->enabled || rec_outcome == BCP_OUTCOME_NO) {
        return false;
    }
    unsigned recent = 0;
    for (unsigned i = 0; i < r->recon_n && i < BCP_ROLE_PER_WINDOW; i++) {
        if (now_ms - r->recon_ms[i] < BCP_ROLE_WINDOW_MS) {
            recent++;
        }
    }
    return recent < BCP_ROLE_PER_WINDOW;
}

bool bcp_role_link_up(bcp_role_t *r, uint32_t now_ms, bool incoming, uint8_t rec_outcome)
{
    r->up = true;
    r->incoming = incoming;
    r->from_reconnect = r->page_pending && !incoming;
    r->page_pending = false;
    r->judged = false;
    r->master_noted = false;
    r->up_ms = now_ms;
    r->holding = incoming && bcp_role_quota(r, now_ms, rec_outcome);
    return r->holding;
}

static void count_reconnect(bcp_role_t *r, uint32_t now_ms)
{
    for (unsigned i = BCP_ROLE_PER_WINDOW - 1; i > 0; i--) {
        r->recon_ms[i] = r->recon_ms[i - 1];
    }
    r->recon_ms[0] = now_ms;
    if (r->recon_n < BCP_ROLE_PER_WINDOW) {
        r->recon_n++;
    }
    r->page_pending = true;
}

void bcp_role_step(bcp_role_t *r, uint32_t now_ms, uint8_t role, bool streaming, uint32_t short_ms,
                   uint8_t rec_outcome, bcp_role_out_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!r->up) {
        return;
    }
    uint32_t el = now_ms - r->up_ms;
    if (!r->master_noted && role == BCP_ROLE_MASTER && el >= BCP_ROLE_CHECK_MS) {
        r->master_noted = true;
        out->link_master = true;
    }

    if (r->from_reconnect) {
        /* The page of a role reconnect opened this link: note what it gave. */
        if (!r->judged && role != BCP_ROLE_UNKNOWN && el >= BCP_ROLE_CHECK_MS) {
            r->judged = true;
            out->outcome = role == BCP_ROLE_MASTER ? BCP_OUTCOME_MASTER : BCP_OUTCOME_NO;
        } else if (!r->judged && el >= BCP_ROLE_WAIT_MAX_MS) {
            r->judged = true;
        }
        return;   /* the link is kept whatever its role */
    }
    if (!r->incoming || r->page_pending) {
        out->hold = r->holding;
        return;
    }

    if (r->holding) {
        if (role == BCP_ROLE_MASTER) {
            r->holding = false;
            r->judged = true;
        } else if (el < BCP_ROLE_CHECK_MS) {
            out->hold = true;
        } else if (role == BCP_ROLE_SLAVE) {
            r->judged = true;
            if (bcp_role_quota(r, now_ms, rec_outcome)) {
                count_reconnect(r, now_ms);
                out->reconnect = true;
                out->hold = true;   /* until the link is down */
            } else {
                r->holding = false;
            }
        } else if (el < BCP_ROLE_WAIT_MAX_MS) {
            out->hold = true;
        } else {
            r->holding = false;
            r->judged = true;
        }
        return;
    }

    /* The link was kept. A slave link is reconnected once no stream runs,
     * or as the repair of a stream that is already breaking up. */
    if (role == BCP_ROLE_SLAVE && el >= BCP_ROLE_CHECK_MS && bcp_role_quota(r, now_ms, rec_outcome) &&
        (!streaming || short_ms >= BCP_ROLE_SHORT_MS)) {
        count_reconnect(r, now_ms);
        out->reconnect = true;
        out->hold = true;
        r->holding = true;
    }
}

void bcp_role_link_down(bcp_role_t *r)
{
    r->up = false;
    r->incoming = false;
    r->from_reconnect = false;
    r->holding = false;
    r->judged = false;
    r->master_noted = false;
}

void bcp_role_page_failed(bcp_role_t *r)
{
    r->page_pending = false;
}

/* --- Paging ------------------------------------------------------------------------------ */

void bcp_page_init(bcp_page_t *p, uint32_t now_ms)
{
    memset(p, 0, sizeof(*p));
    p->seen_ms = now_ms;
}

void bcp_page_sink_seen(bcp_page_t *p, uint32_t now_ms)
{
    p->attempts = 0;
    p->seen_ms = now_ms;
}

bool bcp_page_full(const bcp_page_t *p)
{
    if (p->attempts < BCP_PAGE_FULL_FIRST) {
        return true;
    }
    return (p->attempts - BCP_PAGE_FULL_FIRST) % BCP_PAGE_FULL_EVERY == BCP_PAGE_FULL_EVERY - 1;
}

void bcp_page_attempt(bcp_page_t *p)
{
    p->attempts++;
    p->deferring = false;
}

uint32_t bcp_backoff_max_ms(const bcp_page_t *p, uint32_t now_ms)
{
    uint32_t absent = now_ms - p->seen_ms;
    if (absent >= BCP_ABSENT3_MS) {
        return BCP_BACKOFF_MAX3_MS;
    }
    if (absent >= BCP_ABSENT2_MS) {
        return BCP_BACKOFF_MAX2_MS;
    }
    return BCP_BACKOFF_MAX_MS;
}

uint32_t bcp_page_gate(bcp_page_t *p, uint32_t now_ms, uint32_t wait_ms)
{
    if (wait_ms == 0) {
        p->deferring = false;
        return 0;
    }
    if (!p->deferring) {
        p->deferring = true;
        p->defer_since_ms = now_ms;
    }
    uint32_t el = now_ms - p->defer_since_ms;
    if (el >= BCP_GATE_MAX_MS) {
        p->deferring = false;
        return 0;
    }
    uint32_t rem = BCP_GATE_MAX_MS - el;
    return wait_ms < rem ? wait_ms : rem;
}

uint16_t bcp_page_timeout(uint16_t full, bool use_full)
{
    if (use_full) {
        return full;
    }
    uint16_t half = (uint16_t)(full / 2u);
    return half < 0x16u ? 0x16u : half;   /* the controller's smallest page timeout */
}

bool bcp_page_scan_off(bool paging_target, bool enabled, bool pairing_open)
{
    return paging_target && enabled && !pairing_open;
}

uint32_t bcp_role_page_wait(bool acl_up, uint32_t now_ms, uint32_t since_ms, bool *late)
{
    *late = false;
    if (!acl_up) {
        return 0;
    }
    uint32_t el = now_ms - since_ms;
    if (el >= BCP_ROLE_ACL_WAIT_MS) {
        *late = true;
        return 0;
    }
    uint32_t left = BCP_ROLE_ACL_WAIT_MS - el;
    return left < BCP_ROLE_ACL_POLL_MS ? left : BCP_ROLE_ACL_POLL_MS;
}

bool bcp_page_allow_switch(bool role_page)
{
    return !role_page;
}

/* --- Radio facts ------------------------------------------------------------------------- */

typedef struct {
    uint16_t payload;          /* largest ACL payload of the type */
    uint8_t slots;
    uint8_t family;            /* 0 basic rate DM, 1 basic rate DH, 2 2 Mbit/s, 3 3 Mbit/s */
} bb_type_t;

static const bb_type_t s_bb[] = {
    { 17, 1, 0 },  { 121, 3, 0 }, { 224, 5, 0 },     /* DM1, DM3, DM5 */
    { 27, 1, 1 },  { 183, 3, 1 }, { 339, 5, 1 },     /* DH1, DH3, DH5 */
    { 54, 1, 2 },  { 367, 3, 2 }, { 679, 5, 2 },     /* 2-DH1, 2-DH3, 2-DH5 */
    { 83, 1, 3 },  { 552, 3, 3 }, { 1021, 5, 3 },    /* 3-DH1, 3-DH3, 3-DH5 */
};
#define BB_N (sizeof(s_bb) / sizeof(s_bb[0]))

uint8_t bcp_exchange_slots(uint32_t octets, uint16_t max_bb)
{
    if (max_bb == 0 || octets == 0) {
        return 6;
    }
    /* The largest type the link allows: an exact match, else the largest below. */
    const bb_type_t *top = NULL;
    for (unsigned i = 0; i < BB_N; i++) {
        if (s_bb[i].payload == max_bb) {
            top = &s_bb[i];
            break;
        }
    }
    if (top == NULL) {
        for (unsigned i = 0; i < BB_N; i++) {
            if (s_bb[i].payload <= max_bb && (top == NULL || s_bb[i].payload > top->payload)) {
                top = &s_bb[i];
            }
        }
    }
    if (top == NULL) {
        return 6;
    }
    if (octets > top->payload) {
        uint32_t n = (octets + top->payload - 1u) / top->payload;
        uint32_t s = n * (top->slots + 1u);
        return (uint8_t)(s > 255u ? 255u : s);
    }
    uint8_t best = (uint8_t)(top->slots + 1u);
    for (unsigned i = 0; i < BB_N; i++) {
        if (s_bb[i].family == top->family && s_bb[i].slots <= top->slots && s_bb[i].payload >= octets &&
            s_bb[i].slots + 1u < best) {
            best = (uint8_t)(s_bb[i].slots + 1u);
        }
    }
    return best;
}

/* --- Record ---------------------------------------------------------------------------------- */

void bcp_record_clear(bcp_record_t *r, const uint8_t addr[6])
{
    memset(r, 0, sizeof(*r));
    if (addr != NULL) {
        memcpy(r->addr, addr, 6);
    }
    r->level = 0xff;
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/*
 * Layout, version 2, little endian (version 1 ends after byte 23):
 *   0 version, 1..6 address, 7 flags (bit 0: capacity exact), 8..9 capacity,
 *   10 level, 11 mode, 12 period, 13 role outcome, 14..17 rate,
 *   18..21 longest pause, 22 role reconnect pages that gave slave,
 *   23 links since the role outcome became "no". Builds that left 22..23
 *   zero read as no count, which is what they meant. 24 streams in which
 *   the top level failed.
 */
void bcp_record_pack(const bcp_record_t *r, uint8_t out[BCP_RECORD_LEN])
{
    memset(out, 0, BCP_RECORD_LEN);
    out[0] = BCP_RECORD_VERSION;
    memcpy(out + 1, r->addr, 6);
    out[7] = r->cap_exact ? 1u : 0u;
    put16(out + 8, r->cap_c10);
    out[10] = r->level;
    out[11] = r->mode;
    out[12] = r->period;
    out[13] = r->role_outcome;
    put32(out + 14, r->rate_hz);
    put32(out + 18, r->gap_max_us);
    out[22] = r->role_fails;
    out[23] = r->role_wait;
    out[24] = r->top_fails;
}

bool bcp_record_unpack(const uint8_t *in, size_t len, bcp_record_t *r)
{
    bcp_record_clear(r, NULL);
    if (in == NULL || !((len == BCP_RECORD_LEN && in[0] == BCP_RECORD_VERSION) ||
                        (len == BCP_RECORD_LEN_V1 && in[0] == 1u))) {
        return false;
    }
    memcpy(r->addr, in + 1, 6);
    r->cap_exact = (in[7] & 1u) != 0;
    r->cap_c10 = get16(in + 8);
    r->level = in[10];
    r->mode = in[11];
    r->period = in[12];
    r->role_outcome = in[13] <= BCP_OUTCOME_NO ? in[13] : BCP_OUTCOME_UNTRIED;
    r->rate_hz = get32(in + 14);
    r->gap_max_us = get32(in + 18);
    r->role_fails = in[22];
    r->role_wait = in[23];
    r->top_fails = len > BCP_RECORD_LEN_V1 ? in[24] : 0u;
    return true;
}

bool bcp_record_role(bcp_record_t *r, uint8_t event)
{
    uint8_t o = r->role_outcome, f = r->role_fails, w = r->role_wait;
    switch (event) {
    case BCP_REC_PAGE_SLAVE:
        if (r->role_fails < 255u) {
            r->role_fails++;
        }
        if (r->role_fails >= BCP_ROLE_NO_FAILS) {
            r->role_outcome = BCP_OUTCOME_NO;
            r->role_wait = 0;
        }
        break;
    case BCP_REC_PAGE_MASTER:
        r->role_outcome = BCP_OUTCOME_MASTER;
        r->role_fails = 0;
        r->role_wait = 0;
        break;
    case BCP_REC_LINK_MASTER:
        /* A link the bridge paged in the normal way says nothing about a
         * role reconnect page, which races the speaker's own connection:
         * it lifts "no" for one more try, and leaves the count of slave
         * pages below that as it is. */
        if (r->role_outcome == BCP_OUTCOME_NO) {
            r->role_outcome = BCP_OUTCOME_UNTRIED;
            r->role_fails = BCP_ROLE_NO_FAILS - 1u;
            r->role_wait = 0;
        }
        break;
    case BCP_REC_LINK_UP:
        if (r->role_outcome == BCP_OUTCOME_NO && ++r->role_wait >= BCP_ROLE_RETRY_LINKS) {
            r->role_outcome = BCP_OUTCOME_UNTRIED;
            r->role_fails = BCP_ROLE_NO_FAILS - 1u;
            r->role_wait = 0;
        }
        break;
    case BCP_REC_FORGET:
        r->role_outcome = BCP_OUTCOME_UNTRIED;
        r->role_fails = 0;
        r->role_wait = 0;
        break;
    default:
        break;
    }
    return o != r->role_outcome || f != r->role_fails || w != r->role_wait;
}

bool bcp_record_equal(const bcp_record_t *a, const bcp_record_t *b)
{
    uint8_t pa[BCP_RECORD_LEN], pb[BCP_RECORD_LEN];
    bcp_record_pack(a, pa);
    bcp_record_pack(b, pb);
    return memcmp(pa, pb, sizeof(pa)) == 0;
}
