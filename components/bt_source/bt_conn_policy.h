/*
 * Pure decisions of bt_source's link policy: the master role on the audio
 * link, the paging of an absent speaker, and the facts and record of the
 * link the coexistence policy uses.
 *
 *   - Role: a link the speaker opened that stays slave is dropped and paged
 *     again, because a link the bridge pages comes up with the bridge as
 *     master. Only before the stream starts (the start is held meanwhile)
 *     or while the audio is already breaking up, never in clean playback,
 *     and at most twice per speaker within ten minutes.
 *   - Paging: page scan off while the bridge pages its target, so a page of
 *     the speaker cannot collide with it; shorter pages and a longer
 *     back-off while the speaker stays away; and a gate the application
 *     answers, so that no page runs across a time-sync burst of the Wi-Fi
 *     stream.
 *   - Radio facts: the slots one media packet occupies on the air.
 *   - Record of the speaker: what the coexistence policy learned (link
 *     capacity, the level and table that held) and whether paging gave the
 *     master role, packed into a versioned blob.
 *
 * No ESP-IDF include and no clock: times are milliseconds of a monotonic
 * clock, passed in, and may wrap. Built by the firmware with
 * CONFIG_BT_SOURCE_LINK_POLICY and by the host tests (test/host/bt_source).
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* --- Parameters of the role and paging rules ------------------------------ */

#define BCP_ROLE_CHECK_MS      1500u    /* role judged this long after the link came up */
#define BCP_ROLE_WAIT_MAX_MS   3000u    /* role still unknown: release the stream start */
#define BCP_ROLE_SHORT_MS      10000u   /* Bluetooth short this long: the audio is breaking up */
#define BCP_ROLE_WINDOW_MS     600000u  /* role reconnects counted per speaker over this time */
#define BCP_ROLE_PER_WINDOW    2u
#define BCP_ROLE_NO_FAILS      2u       /* role reconnect pages that gave slave before "no" */
#define BCP_ROLE_RETRY_LINKS   8u       /* links of the speaker after which "no" is tried again */

#define BCP_PAGE_FULL_FIRST    3u       /* attempts with the full page length after a loss or start */
#define BCP_PAGE_FULL_EVERY    4u       /* later: every fourth attempt full, the others half */
#define BCP_BACKOFF_MAX_MS     30000u   /* back-off ceiling while the speaker was seen recently */
#define BCP_BACKOFF_MAX2_MS    60000u   /* ... after BCP_ABSENT2_MS without it */
#define BCP_BACKOFF_MAX3_MS    120000u  /* ... after BCP_ABSENT3_MS without it */
#define BCP_ABSENT2_MS         300000u
#define BCP_ABSENT3_MS         1800000u
#define BCP_GATE_MARGIN_MS     1000u    /* a page must end this long before a time-sync burst */
#define BCP_GATE_MAX_MS        15000u   /* a page is never deferred longer than this in a row */

#define BCP_SHORT_SECONDS      3u       /* refused packets in this many of the last five seconds */
#define BCP_SHORT_PCT          5u       /* or more than this share of one second's packets */

/* Role outcome of the record: what paging the speaker gave. */
#define BCP_OUTCOME_UNTRIED    0u
#define BCP_OUTCOME_MASTER     1u
#define BCP_OUTCOME_NO         2u       /* the paged link was slave again */

#define BCP_ROLE_MASTER        0u
#define BCP_ROLE_SLAVE         1u
#define BCP_ROLE_UNKNOWN       0xffu

/* --- Bluetooth short (kept by bt_source, read by the coexistence policy) --- */

typedef struct {
    bool have_prev;
    uint32_t prev_pkts, prev_refused;
    uint8_t refused_bits;      /* last five seconds, bit 0 the latest */
    bool is_short;
    uint32_t short_since_ms;
} bcp_short_t;

void bcp_short_reset(bcp_short_t *s);
/* Once per second: counters since boot (they may wrap). Returns whether short. */
bool bcp_short_feed(bcp_short_t *s, uint32_t now_ms, uint32_t pkts_total, uint32_t refused_total);
/* How long the link has been short without a break; 0 when it is not. */
uint32_t bcp_short_ms(const bcp_short_t *s, uint32_t now_ms);

/* --- Role ----------------------------------------------------------------- */

typedef struct {
    bool enabled;              /* the setting asks for master and allows the reconnect */
    /* per speaker */
    uint32_t recon_ms[BCP_ROLE_PER_WINDOW]; /* times of the latest reconnects, [0] the latest */
    uint8_t recon_n;
    /* per link */
    bool up;
    bool incoming;             /* the speaker opened it */
    bool from_reconnect;       /* the page of a role reconnect opened it */
    bool holding;              /* the stream start is held */
    bool judged;               /* the check after BCP_ROLE_CHECK_MS was made */
    bool master_noted;         /* link_master was returned for this link */
    bool page_pending;         /* a reconnect dropped the link; its page follows */
    uint32_t up_ms;
} bcp_role_t;

typedef struct {
    bool hold;                 /* hold the stream start */
    bool reconnect;            /* drop the link, page scan off, page at once */
    uint8_t outcome;           /* != BCP_OUTCOME_UNTRIED: note it in the speaker's record */
    bool link_master;          /* this link is master at the check time (once per link) */
} bcp_role_out_t;

void bcp_role_init(bcp_role_t *r, bool enabled);
void bcp_role_set_enabled(bcp_role_t *r, bool enabled);
/* Another target: the reconnect count starts again. */
void bcp_role_new_sink(bcp_role_t *r);
/*
 * The link is up. rec_outcome: the record's role outcome. Returns whether
 * the stream start is to be held until the role is judged.
 */
bool bcp_role_link_up(bcp_role_t *r, uint32_t now_ms, bool incoming, uint8_t rec_outcome);
/*
 * While the link is up, every tick: role now (BCP_ROLE_*), whether a stream
 * runs, how long Bluetooth has been short (bcp_short_ms()). A returned
 * reconnect is counted at once.
 */
void bcp_role_step(bcp_role_t *r, uint32_t now_ms, uint8_t role, bool streaming, uint32_t short_ms,
                   uint8_t rec_outcome, bcp_role_out_t *out);
void bcp_role_link_down(bcp_role_t *r);
/* The page that followed a reconnect ended without a link. */
void bcp_role_page_failed(bcp_role_t *r);
/* Whether a role reconnect would be allowed now (the limits and the record only). */
bool bcp_role_quota(const bcp_role_t *r, uint32_t now_ms, uint8_t rec_outcome);

/*
 * The page of a role reconnect waits until the speaker's ACL link is down:
 * paged while it is still up, the stack reuses that link (the speaker's,
 * with the bridge slave) instead of opening a new one. acl_up: the
 * speaker's ACL link is still up; since_ms: when the link was dropped.
 * Returns how long to wait before looking again (0: page now); after
 * BCP_ROLE_ACL_WAIT_MS it pages anyway and sets *late. The stack keeps an
 * ACL link without channels for its idle timeout (4 s) after the last one
 * closed; the bound leaves room for that.
 */
#define BCP_ROLE_ACL_WAIT_MS 8000u
#define BCP_ROLE_ACL_POLL_MS 100u
uint32_t bcp_role_page_wait(bool acl_up, uint32_t now_ms, uint32_t since_ms, bool *late);

/*
 * Whether the bridge's own page lets the speaker take the master role at
 * the connection (Create_Connection's Allow_Role_Switch): not for the page
 * of a role reconnect, whose purpose is the master role; for other pages
 * as the stack has it.
 */
bool bcp_page_allow_switch(bool role_page);

/* --- Paging an absent speaker --------------------------------------------- */

typedef struct {
    uint32_t attempts;         /* pages since a link loss, the start or a sign of the speaker */
    uint32_t seen_ms;          /* last sign of the speaker (or the start) */
    bool deferring;
    uint32_t defer_since_ms;
} bcp_page_t;

void bcp_page_init(bcp_page_t *p, uint32_t now_ms);
/* A sign of the speaker: an incoming attempt, a link, an inquiry hit, a user command. */
void bcp_page_sink_seen(bcp_page_t *p, uint32_t now_ms);
/* Whether the next page uses the stack's full page timeout (else half of it). */
bool bcp_page_full(const bcp_page_t *p);
/* A page was issued. */
void bcp_page_attempt(bcp_page_t *p);
/* Ceiling of the connection manager's back-off now. */
uint32_t bcp_backoff_max_ms(const bcp_page_t *p, uint32_t now_ms);
/*
 * The gate: wait_ms is the application's answer (0: no burst near). Returns
 * 0 to page now, else how long to defer it; the deferral ends after
 * BCP_GATE_MAX_MS in a row whatever the answer.
 */
uint32_t bcp_page_gate(bcp_page_t *p, uint32_t now_ms, uint32_t wait_ms);
/* Page timeout in slots of 0.625 ms for an attempt: full or half of `full`. */
uint16_t bcp_page_timeout(uint16_t full, bool use_full);

/*
 * Page scan while paging: off only while the bridge pages a known target,
 * the setting asks for master, and no pairing window is open.
 */
bool bcp_page_scan_off(bool paging_target, bool enabled, bool pairing_open);

/* --- Radio facts ---------------------------------------------------------- */

#define BCP_L2CAP_HDR  4u
#define BCP_RTP_HDR    12u

/*
 * Slots one media packet of `octets` (with its L2CAP header) occupies on
 * the air, the return slot included: a 5-slot packet 6, a 3-slot one 4, a
 * 1-slot one 2. max_bb is the largest baseband payload the link's packet
 * types allow (0: unknown, taken as 6 slots). The packet family (basic
 * rate, 2 or 3 Mbit/s) is the one of that largest type; a packet larger
 * than it is sent in several baseband packets, whose slots add up.
 */
uint8_t bcp_exchange_slots(uint32_t octets, uint16_t max_bb);

/* --- Record of the speaker ------------------------------------------------ */

#define BCP_RECORD_VERSION 2u
#define BCP_RECORD_LEN     25u
#define BCP_RECORD_LEN_V1  24u   /* version 1, without the top level's failures: still read */

typedef struct {
    uint8_t addr[6];
    uint16_t cap_c10;          /* link capacity, tenths of exchanges per second; 0: none */
    bool cap_exact;            /* exact, else a lower bound */
    uint8_t level;             /* best level that held for a whole stream; 0xff: none */
    uint8_t mode;              /* table mode it ran at (the policy's code) */
    uint8_t period;            /* period of the own table; 0 with the library's table */
    uint8_t role_outcome;      /* BCP_OUTCOME_* */
    uint8_t role_fails;        /* role reconnect pages that gave slave since the last master */
    uint8_t role_wait;         /* links of the speaker since the outcome became "no" */
    uint32_t rate_hz;          /* sampling rate it ran at */
    uint32_t gap_max_us;       /* longest Bluetooth pause that held; 0: the default */
    uint8_t top_fails;         /* recent streams in which the top level failed (the policy's count) */
} bcp_record_t;

void bcp_record_clear(bcp_record_t *r, const uint8_t addr[6]);
void bcp_record_pack(const bcp_record_t *r, uint8_t out[BCP_RECORD_LEN]);
/* Reads version 2 (BCP_RECORD_LEN) and version 1 (BCP_RECORD_LEN_V1, no
 * failure count: 0). false: wrong length or version; *r is then cleared
 * (no address). */
bool bcp_record_unpack(const uint8_t *in, size_t len, bcp_record_t *r);
/* Same content (the address included). */
bool bcp_record_equal(const bcp_record_t *a, const bcp_record_t *b);

/*
 * The role part of the record. A page may lose the race
 * against the speaker's own connection, or a speaker may refuse the role
 * once and accept it later, so one slave page is not final:
 *   BCP_REC_PAGE_SLAVE   a role reconnect page gave slave: counted; the
 *                        BCP_ROLE_NO_FAILS-th makes the outcome "no"
 *   BCP_REC_PAGE_MASTER  it gave master: outcome master, counts cleared
 *   BCP_REC_LINK_MASTER  any link of the speaker where the bridge is master:
 *                        "no" becomes untried with one try left; a count
 *                        below BCP_ROLE_NO_FAILS stays
 *   BCP_REC_LINK_UP      a link of the speaker came up: while "no", counted;
 *                        after BCP_ROLE_RETRY_LINKS links the outcome is
 *                        untried again with one try left
 *   BCP_REC_FORGET       `bt role forget`: untried, counts cleared
 * Returns whether the record changed (and is to be stored).
 */
#define BCP_REC_PAGE_SLAVE  1u
#define BCP_REC_PAGE_MASTER 2u
#define BCP_REC_LINK_MASTER 3u
#define BCP_REC_LINK_UP     4u
#define BCP_REC_FORGET      5u
bool bcp_record_role(bcp_record_t *r, uint8_t event);

#ifdef __cplusplus
}
#endif
