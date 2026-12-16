/*
 * Host tests of the glue core of the coexistence policy
 * (components/coex_policy/coex_policy_core.c) with the real radio part
 * against stub library symbols (radio_stubs.c) and a fake clock: the order
 * of events, the actions executed on the radio and the application, and
 * the guards on the way. Each second of the simulation runs the scheme's
 * restarts at the period of the table in force and feeds the receive tap
 * with segments of the Sendspin connection. The radio file keeps its state
 * in statics, so every case runs in its own process.
 *
 *   test_coex_core <case>
 *
 * Built twice: with coex_policy_radio.c (test_coex_core) and with
 * coex_policy_radio_none.c (test_coex_core_none, case "none" only).
 */

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "coex_policy_core.h"
#include "coex_policy_show.h"
#include "coex_policy_text.h"
#ifndef CORE_NONE
#include "radio_stubs.h"
#endif

#define BI 102400u

static cxg_t g;

/* What the application side saw. */
static struct {
    unsigned levels;
    uint8_t level;
    coex_reason_t why;
    unsigned caps;
    bool have_rec;
    cxp_record_t rec_in;
    unsigned loads, stores;
    cxp_record_t rec_out;
} io;

/* What the fake application reports. */
static struct {
    uint32_t pkts;
    uint32_t bursts;
    uint32_t starts;
    uint8_t acl;
    bool stream;
    uint32_t refused;
} fk;

static char lines[32768];
static size_t lines_len;
static unsigned warns;

static void out_line(bool warn, const char *line)
{
    size_t n = strlen(line);
    if (lines_len + n + 2 < sizeof(lines)) {
        memcpy(lines + lines_len, line, n);
        lines_len += n;
        lines[lines_len++] = '\n';
        lines[lines_len] = 0;
    }
    if (warn) {
        warns++;
    }
    if (getenv("CXG_VERBOSE") != NULL) {
        printf("%s %s\n", warn ? "W" : "I", line);
    }
}

/* The test is the reader: notes formatted as the policy's readers do. */
static void note_cb(const cxg_note_t *n, void *ctx)
{
    (void)ctx;
    char line[256];
    cxg_note_text(n, line, sizeof(line));
    out_line(cxg_note_warn(n), line);
}

/* The trace's records, made into lines as the policy's readers do. */
static cxt_rec_t trace_store[256];
static cxt_ring_t trace_ring;

static void flush_trace(void);

static cxt_ring_t *ring(void)
{
    if (trace_ring.rec != NULL) {
        flush_trace();
    }
    cxt_ring_init(&trace_ring, trace_store, sizeof(trace_store) / sizeof(trace_store[0]));
    return &trace_ring;
}

static void flush_trace(void)
{
    cxt_rec_t r;
    uint32_t lost = 0;
    char line[CXT_LINE_MAX];
    while (cxt_ring_take(&trace_ring, &r, &lost)) {
        CHECK_EQ(lost, 0);
        cxt_rec_text(&r, line, sizeof(line));
        out_line(false, line);
    }
}

/* The text a reader makes of the core's state. */
__attribute__((unused)) static void guard_text(char *buf, size_t len)
{
    cxg_guard_text(&g.guard, buf, len);
}

static void status_text(char *buf, size_t len)
{
    cxg_snap_t s;
    cxg_snapshot(&g, &s, false);
    cxg_status_text(&s, buf, len);
}

static void cx_text(char *buf, size_t len, bool period)
{
    cxg_snap_t s;
    cxg_snapshot(&g, &s, period);
    cxg_cx_text(&s, buf, len);
}

__attribute__((unused)) static cxg_detail_t detail(void)
{
    cxg_detail_t d;
    cxg_detail(&g, &d);
    return d;
}

static coex_link_t link_hq(void)
{
    coex_link_t l;
    memset(&l, 0, sizeof(l));
    for (int i = 0; i < 6; i++) {
        l.sink[i] = (uint8_t)(0x10 + i);
    }
    l.role = COEX_ROLE_MASTER;
    l.codec_has_levels = 1;
    l.level_best = 0;
    l.level_worst = 4;
    l.packet_us[0] = 5333;
    l.packet_us[1] = 8000;
    l.packet_us[2] = 10667;
    l.packet_us[3] = 13333;
    l.packet_us[4] = 16000;
    l.packet_octets = 671;
    l.slots = 6;
    l.rate_hz = 48000;
    return l;
}

static void sample_cb(coex_sample_t *s, void *ctx)
{
    (void)ctx;
    s->bt_packets = fk.pkts;
    s->bt_send_full = fk.refused;
    s->pipe_min_fill_ms = 180;
    s->pipe_nominal_ms = 200;
    s->ss_stream = fk.stream;
    s->ss_synced = true;
    s->ss_counting = true;
    s->ss_bursts = fk.bursts;
    s->ss_starts = fk.starts;
    s->src_codec = COEX_SRC_LOSSLESS;
    s->src_bits = 24;
    s->src_rate_hz = 48000;
    s->acl_links = fk.acl;
}

static void level_cb(uint8_t level, coex_reason_t why, void *ctx)
{
    (void)ctx;
    io.levels++;
    io.level = level;
    io.why = why;
}

static bool load_cb(const uint8_t sink[6], cxp_record_t *out, void *ctx)
{
    (void)ctx;
    (void)sink;
    io.loads++;
    if (!io.have_rec) {
        return false;
    }
    *out = io.rec_in;
    return true;
}

static void store_cb(const uint8_t sink[6], const cxp_record_t *rec, void *ctx)
{
    (void)ctx;
    (void)sink;
    io.stores++;
    io.rec_out = *rec;
}

static const coex_policy_io_t s_io = {
    .sample = sample_cb,
    .apply_level_limit = level_cb,
    .load_record = load_cb,
    .store_record = store_cb,
    .ctx = NULL,
};

#ifndef CORE_NONE

/* Bluetooth packets of the coming seconds, one value each, instead of the
 * plan's rate of the level in force (pps_seq_n 0: the plan's rate). */
static const uint32_t *pps_seq;
static unsigned pps_seq_n, pps_seq_i;

static uint64_t next_rst;
static uint32_t tcp_seq = 1000;
static unsigned netif_calls;

static esp_err_t netif_rx(void *buffer, uint16_t len, void *eb)
{
    (void)buffer;
    (void)len;
    (void)eb;
    netif_calls++;
    return ESP_OK;
}

/* A TCP segment from the Sendspin server's port to the bridge. */
static void segment(uint16_t payload)
{
    static uint8_t f[54 + 1460];
    memset(f, 0, 54);
    f[12] = 0x08;
    uint8_t *ip = f + 14;
    ip[0] = 0x45;
    uint16_t tot = (uint16_t)(40 + payload);
    ip[2] = (uint8_t)(tot >> 8);
    ip[3] = (uint8_t)tot;
    ip[6] = 0x40;
    ip[9] = 6;
    ip[12] = 192;
    ip[15] = 7;
    uint8_t *t = ip + 20;
    t[0] = 0x9a; /* source port 39500 */
    t[1] = 0x4c;
    t[2] = 0x22; /* destination port 8928 */
    t[3] = 0xe0;
    t[4] = (uint8_t)(tcp_seq >> 24);
    t[5] = (uint8_t)(tcp_seq >> 16);
    t[6] = (uint8_t)(tcp_seq >> 8);
    t[7] = (uint8_t)tcp_seq;
    t[12] = 5 << 4;
    t[13] = 0x10;
    tcp_seq += payload;
    stub_rxcb(f, (uint16_t)(54 + payload), (void *)1);
}

static uint32_t now(void)
{
    return (uint32_t)(stub_now_us / 1000);
}

/* One second: the scheme's restarts at the period of the table in force,
 * after each a window's frames (enough that the stream is not idle), the
 * packets of the level in force, a time-sync burst every nine seconds,
 * then the policy's tick. */
static void second(void)
{
    static unsigned s;
    int64_t end = stub_now_us + 1000000;
    if (next_rst == 0) {
        next_rst = (uint64_t)stub_now_us + 1000u;
    }
    while ((int64_t)next_rst <= end) {
        stub_now_us = (int64_t)next_rst;
        __wrap_coex_schm_process_restart();
        const uint8_t *t = coex_schm_env.table;
        unsigned n = (t != NULL && t[1] >= 1) ? t[1] : 1;
        /* First frame after the default delay, then at the default burst
         * goodput, so the measured values equal the defaults. */
        stub_now_us += CXP_T_FIRST_DEFAULT_US;
        for (unsigned k = 0; k < 10u * n; k++) {
            segment(1400);
            stub_now_us += 1000000 / CXP_G_DEFAULT_FPS;
        }
        next_rst += (uint64_t)n * BI;
    }
    stub_now_us = end;
    coex_link_t l = link_hq();
    uint8_t lvl = io.levels ? io.level : 0;
    if (fk.stream) {
        if (pps_seq_i < pps_seq_n) {
            fk.pkts += pps_seq[pps_seq_i++];
        } else {
            fk.pkts += 1000000u / l.packet_us[lvl < 5 ? lvl : 0];
        }
    }
    if (++s % 9 == 0) {
        fk.bursts++;
    }
    cxg_tick(&g, now());
    flush_trace();
}

static void seconds(unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        second();
    }
}

static cxg_cfg_t cfg_default(void)
{
    cxg_cfg_t c = {
        .mss = 1440,
        .wnd = 98304,
        .table_cfg = true,
        .lead_cfg = true,
        .stock = false,
    };
    return c;
}

/* Scheme running, the station associated with an address, a few seconds. */
static void boot_with(const cxg_cfg_t *c)
{
    stub_now_us = 1000000;
    stub_assoc();
    __wrap_esp_wifi_internal_reg_rxcb(WIFI_IF_STA, netif_rx);
    fk.acl = 1;
    cxg_init(&g, c, &s_io, note_cb, NULL, ring());
    cxg_start(&g, now());
    CHECK(g.ready);
    cxg_wifi_assoc(&g, now());
    seconds(1);
    cxg_wifi_ip(&g, now());
    seconds(CXG_HOOKS_S + 1);
    CHECK_EQ(warns, 0);
    CHECK(g.guard.kind == CXG_GUARD_NONE);
}

static void boot(void)
{
    cxg_cfg_t c = cfg_default();
    boot_with(&c);
}

static void start(void)
{
    fk.stream = true;
    coex_link_t l = link_hq();
    cxg_stream_started(&g, now(), &l);
}

/* Stream started and settled into the own table (the decision as it is,
 * HQ on period 3). */
static void start_window(void)
{
    start();
    seconds(CXP_SETTLE_S + 1);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN);
    /* Past the behaviour check. */
    seconds(CXP_BEHAV_S + CXG_BEHAV_EXTRA_S + 1);
    CHECK(!g.behav);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);
}

/* --- Cases ------------------------------------------------------------------------------ */

/* Stream events before the scheme has a table are kept and handed on once
 * the table part of the self-check has run. */
static void test_start_order(void)
{
    stub_now_us = 1000000;
    cxg_cfg_t c = cfg_default();
    stub_assoc();
    const uint8_t *stream_table = coex_schm_env.table;
    coex_schm_env.table = NULL; /* the scheme has not started */
    cxg_init(&g, &c, &s_io, note_cb, NULL, ring());
    cxg_start(&g, now());
    CHECK(!g.ready); /* no table yet */
    cxg_wifi_assoc(&g, now());
    cxg_wifi_ip(&g, now());
    fk.stream = true;
    coex_link_t l = link_hq();
    cxg_stream_started(&g, now(), &l);
    CHECK_EQ(io.levels, 0);
    CHECK_EQ(io.loads, 0);
    stub_now_us += 1000000;
    cxg_tick(&g, now());
    CHECK(!g.ready);
    coex_schm_env.table = stream_table;
    __wrap_esp_wifi_internal_reg_rxcb(WIFI_IF_STA, netif_rx);
    fk.acl = 1;
    second();
    CHECK(g.ready);
    CHECK_EQ(io.loads, 1);
    /* Within the wait after the association: suspended at the level the
     * library's table carries, then it settles. */
    CHECK_EQ(g.p.st, CXP_ST_SUSPEND);
    CHECK_EQ(io.level, 1);
    CHECK_EQ(io.why, COEX_R_BUSY);
    for (unsigned i = 0; i < CXP_ASSOC_WAIT_S + 1u && g.p.st == CXP_ST_SUSPEND; i++) {
        seconds(1);
    }
    CHECK_EQ(g.p.st, CXP_ST_SETTLE);
    CHECK_EQ(io.why, COEX_R_SETTLE);
    CHECK(strstr(lines, "self-check of the scheme table passed; library table 40/60") != NULL);
}

/* The life cycle of one stream: settle on the library's table, the own
 * table installed with the level raised after it, the behaviour check
 * passed, removed first at the stop. */
static void test_window_cycle(void)
{
    boot();
    start();
    CHECK_EQ(g.p.st, CXP_ST_SETTLE);
    CHECK_EQ(io.level, 1);
    seconds(CXP_SETTLE_S - 1);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    seconds(2);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN);
    CHECK_EQ(coex_schm_env.table[1], 3);
    CHECK_EQ(io.level, 0);
    CHECK_EQ(io.why, COEX_R_NONE);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), CXP_LEAD_SHORT_US);
    /* Behaviour check: restarts once per three beacon intervals. */
    seconds(CXP_BEHAV_S + CXG_BEHAV_EXTRA_S + 1);
    CHECK(!g.behav);
    CHECK_EQ(warns, 0);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);
    char st[64];
    status_text(st, sizeof(st));
    CHECK(strncmp(st, "window/3/", 9) == 0);
    CHECK(strstr(st, " ldac=") != NULL);
    /* Stop: the library's table and lead back. */
    fk.stream = false;
    cxg_stream_stopped(&g, now());
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    CHECK_EQ(g.p.st, CXP_ST_IDLE);
    CHECK_EQ(io.stores, 0); /* a short stream changes no record */
    seconds(3);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    CHECK_EQ(warns, 0);
}

/* Every event that ends an own table removes it at once, and the
 * table comes back after it. */
static void test_events_remove(void)
{
    boot();
    start_window();
    /* Wi-Fi lost: removed, suspended; back after the address and settle. */
    cxg_wifi_lost(&g, now());
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    CHECK_EQ(g.p.st, CXP_ST_SUSPEND);
    CHECK_EQ(io.why, COEX_R_BUSY);
    seconds(2);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    cxg_wifi_assoc(&g, now());
    cxg_wifi_ip(&g, now());
    seconds(CXP_ASSOC_WAIT_S + CXP_SETTLE_S + 2);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN);

    /* A second ACL link: removed while it is up and 5 s after. */
    fk.acl = 2;
    second();
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    CHECK_EQ(g.p.st, CXP_ST_SUSPEND);
    seconds(3);
    fk.acl = 1;
    seconds(CXP_ACL_WAIT_S + CXP_SETTLE_S + 2);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN);

    /* Setting coex=stock: removed at once, the level the library's table
     * carries with reason "off"; auto settles again. */
    cxg_set_stock(&g, now(), true);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    CHECK_EQ(g.p.st, CXP_ST_OFF);
    CHECK_EQ(io.level, 1);
    CHECK_EQ(io.why, COEX_R_OFF);
    char st[64];
    status_text(st, sizeof(st));
    CHECK(strncmp(st, "off(off)", 8) == 0);
    seconds(CXP_SETTLE_S + 2);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    cxg_set_stock(&g, now(), false);
    seconds(CXP_SETTLE_S + 2);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);

    /* The role turns slave: removed, SQ with reason role. */
    coex_link_t l = link_hq();
    l.role = COEX_ROLE_SLAVE;
    cxg_plan_changed(&g, now(), &l);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    CHECK_EQ(io.level, 1);
    CHECK_EQ(io.why, COEX_R_ROLE);
    l.role = COEX_ROLE_MASTER;
    cxg_plan_changed(&g, now(), &l);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);

    /* Link down: removed, idle; nothing stays without a stream. */
    fk.stream = false;
    cxg_link_down(&g, now());
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    CHECK_EQ(g.p.st, CXP_ST_IDLE);
    seconds(3);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    CHECK_EQ(warns, 0);
}

/* The library has another table in force when the installation comes
 * (paging): not installed, the level not raised; tried again each second;
 * installed with the level after it once the library is back. */
static void test_busy_retry(void)
{
    boot();
    start();
    seconds(CXP_SETTLE_S - 1);
    coex_schm_env.table = coex_schm_bt_page_wifi_conn;
    stub_lib_choice = coex_schm_bt_page_wifi_conn;
    second();
    CHECK(g.pend);
    CHECK_EQ(io.level, 1); /* the raise waits for the table */
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_OTHER);
    coex_schm_env.table = CXR_STREAM_TABLE;
    stub_lib_choice = CXR_STREAM_TABLE;
    second();
    CHECK(!g.pend);
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN);
    CHECK_EQ(io.level, 0);
    CHECK_EQ(warns, 0);

    /* Busy for good (lock never obtained): given up for the stream. */
    fk.stream = false;
    cxg_stream_stopped(&g, now());
    start();
    seconds(CXP_SETTLE_S - 1);
    stub_lock_fail = true;
    seconds(CXG_PENDING_MAX_S + 2);
    stub_lock_fail = false;
    CHECK(!g.pend);
    CHECK_EQ(g.p.st, CXP_ST_OFF);
    CHECK(g.p.guard_stream);
    CHECK_EQ(io.why, COEX_R_GUARD);
    {
        char gt[32];
        guard_text(gt, sizeof(gt));
        CHECK(strcmp(gt, "install:busy") == 0);
    }
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    /* The next stream may try again. */
    fk.stream = false;
    cxg_stream_stopped(&g, now());
    start_window();
}

/* A read-back that differs: the library's table, the own table off for the
 * boot, the level the library's table carries with reason guard. */
static void test_readback_guard(void)
{
    boot();
    start();
    seconds(CXP_SETTLE_S - 1);
    stub_getter_lie = 1;
    seconds(2);
    stub_getter_lie = 0;
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    CHECK_EQ(g.p.st, CXP_ST_OFF);
    CHECK(g.p.guard_boot);
    CHECK_EQ(io.level, 1);
    CHECK_EQ(io.why, COEX_R_GUARD);
    CHECK(warns > 0);
    char st[64];
    status_text(st, sizeof(st));
    CHECK(strncmp(st, "off(guard:install:readback)", 27) == 0);
    /* Stays off for the next stream. */
    fk.stream = false;
    cxg_stream_stopped(&g, now());
    start();
    seconds(CXP_SETTLE_S + 2);
    CHECK_EQ(g.p.st, CXP_ST_OFF);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    CHECK(cxg_hold(&g, now(), 3, 12, 60, CXP_HOLD_LEVEL_KEEP) != CXG_HOLD_OK);
}

/* Restarts not once per N beacon intervals: removed, hold; after the hold
 * the decision again. */
static void test_behaviour(void)
{
    boot();
    CHECK(cxr_test_force(CXR_FORCE_BEHAVIOUR, true));
    start();
    seconds(CXP_SETTLE_S + 1);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);
    seconds(CXP_BEHAV_S + CXG_BEHAV_EXTRA_S);
    CHECK_EQ(g.p.st, CXP_ST_HOLD);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    CHECK_EQ(io.why, COEX_R_HOLD);
    CHECK_EQ(g.behav_fails, 1);
    {
        char gt[32];
        guard_text(gt, sizeof(gt));
        CHECK(strncmp(gt, "behaviour:", 10) == 0);
    }
    cxr_test_force(CXR_FORCE_BEHAVIOUR, false);
    seconds(CXP_HOLD_S + 1);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN);
}

/* A change of the table alone on a dense stream at SQ (`coex hold` without
 * a level): the accepted packets of single seconds vary by several
 * percent on an unchanged table. A second below the one before is not a
 * failure; the mean over the span against what the new table carries
 * decides. A table that clearly starves Bluetooth still fails, and that
 * failure counts for the stream, not for the boot. */
/* A track change within the span of the Bluetooth part: the source
 * pauses and catches up, the packets of those seconds fall well below what
 * the table carries. The span starts again after the restart's grace; the
 * table is not judged on them. */
static void test_behaviour_bt_restart(void)
{
    boot();
    fk.stream = true;
    coex_link_t l = link_hq();
    l.level_best = 1; /* setting sq */
    cxg_stream_started(&g, now(), &l);
    seconds(CXP_SETTLE_S + 2);
    CHECK_EQ(g.p.st, CXP_ST_STOCK);
    static const uint32_t dip[] = { 125, 125, 20, 30, 60, 125, 125, 125, 125, 125, 125, 125, 125, 125, 125 };
    pps_seq = dip;
    pps_seq_n = sizeof(dip) / sizeof(dip[0]);
    pps_seq_i = 0;
    CHECK(cxg_hold(&g, now(), 3, 12, 60, CXP_HOLD_LEVEL_KEEP) == CXG_HOLD_OK);
    seconds(2);
    fk.starts++;
    seconds(13);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN);
    CHECK(!g.behav);
    CHECK_EQ(g.behav_fails, 0);
    CHECK(g.guard.kind == CXG_GUARD_NONE);
    pps_seq = NULL;
    pps_seq_n = 0;
}

static void test_behaviour_bt_jitter(void)
{
    boot();
    fk.stream = true;
    coex_link_t l = link_hq();
    l.level_best = 1; /* setting sq */
    cxg_stream_started(&g, now(), &l);
    seconds(CXP_SETTLE_S + 2);
    CHECK_EQ(g.p.st, CXP_ST_STOCK);
    CHECK_EQ(io.level, 1);
    static const uint32_t jitter[] = { 118, 118, 121, 130, 113, 124, 125, 119, 127, 122 };
    pps_seq = jitter;
    pps_seq_n = sizeof(jitter) / sizeof(jitter[0]);
    pps_seq_i = 0;
    CHECK(cxg_hold(&g, now(), 3, 12, 60, CXP_HOLD_LEVEL_KEEP) == CXG_HOLD_OK);
    seconds(12);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN);
    CHECK(!g.behav);
    CHECK_EQ(g.behav_fails, 0);
    CHECK_EQ(warns, 0);
    CHECK(g.guard.kind == CXG_GUARD_NONE);

    /* Another table, under which Bluetooth gets half its rate. */
    static const uint32_t starved[] = { 62, 62, 62, 62, 62, 62, 62, 62, 62, 62 };
    pps_seq = starved;
    pps_seq_n = sizeof(starved) / sizeof(starved[0]);
    pps_seq_i = 0;
    CHECK(cxg_hold(&g, now(), 4, 12, 60, CXP_HOLD_LEVEL_KEEP) == CXG_HOLD_OK);
    seconds(CXP_BEHAV_BT_SKIP_S + CXP_BEHAV_BT_S + 1);
    CHECK_EQ(g.p.st, CXP_ST_HOLD);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    CHECK_EQ(g.behav_fails, 1);
    {
        char gt[32];
        guard_text(gt, sizeof(gt));
        CHECK(strcmp(gt, "behaviour:bt") == 0);
    }
    CHECK_EQ(g.p.behav_fails, 0); /* not toward the boot */
    CHECK_EQ(g.p.behav_bt_fails, 1);
    CHECK(!g.p.guard_boot);
    CHECK(strstr(lines, "counted for this stream only") != NULL);
}

/* The streaming table back without the wrapper seeing it: put in again
 * once, the second time the own table goes off for the boot. */
static void test_watch(void)
{
    boot();
    start_window();
    const uint8_t *own = coex_schm_env.table;
    coex_schm_env.table = CXR_STREAM_TABLE;
    second();
    CHECK(coex_schm_env.table == own);
    CHECK_EQ(warns, 0);
    coex_schm_env.table = CXR_STREAM_TABLE;
    second();
    coex_schm_env.table = CXR_STREAM_TABLE;
    second();
    CHECK_EQ(g.p.st, CXP_ST_OFF);
    CHECK(g.p.guard_boot);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    {
        char gt[32];
        guard_text(gt, sizeof(gt));
        CHECK(strncmp(gt, "watch:", 6) == 0);
    }

    /* Outside window an own buffer in force is a failure too. */
    fk.stream = false;
    cxg_stream_stopped(&g, now());
    CHECK(cxr_disabled() & CXP_DIS_TABLE);
}

/* What the network task's raised priority follows: an own table in force,
 * not one waiting for the library, not the library's table at any state. */
static void test_own_in_force(void)
{
    boot();
    CHECK(!cxg_own_in_force(&g));
    start();
    CHECK(!cxg_own_in_force(&g)); /* settle */
    seconds(CXP_SETTLE_S - 1);
    coex_schm_env.table = coex_schm_bt_page_wifi_conn;
    stub_lib_choice = coex_schm_bt_page_wifi_conn;
    second();
    CHECK(g.pend);
    CHECK(!cxg_own_in_force(&g)); /* waiting for the library */
    coex_schm_env.table = CXR_STREAM_TABLE;
    stub_lib_choice = CXR_STREAM_TABLE;
    second();
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN);
    CHECK(cxg_own_in_force(&g));
    cxg_wifi_lost(&g, now());
    CHECK(!cxg_own_in_force(&g));
    cxg_wifi_assoc(&g, now());
    cxg_wifi_ip(&g, now());
    seconds(CXP_ASSOC_WAIT_S + CXP_SETTLE_S + 2);
    CHECK(cxg_own_in_force(&g));
    fk.stream = false;
    cxg_stream_stopped(&g, now());
    CHECK(!cxg_own_in_force(&g));
}

/* `coex hold`: refused without a stream; with one, the table as asked,
 * kept; ended by hand it settles again. */
static void test_hold(void)
{
    boot();
    CHECK(cxg_hold(&g, now(), 3, 12, 60, CXP_HOLD_LEVEL_KEEP) != CXG_HOLD_OK);
    start_window();
    CHECK(cxg_hold(&g, now(), 4, 10, 30, CXP_HOLD_LEVEL_KEEP) == CXG_HOLD_OK);
    CHECK_EQ(coex_schm_env.table[1], 4);
    CHECK_EQ(coex_schm_env.table[2], 10);
    CHECK(g.p.diag_hold);
    seconds(10);
    CHECK_EQ(coex_schm_env.table[1], 4);
    CHECK(cxg_hold(&g, now(), 0, 0, 0, CXP_HOLD_LEVEL_KEEP) == CXG_HOLD_OK);
    CHECK_EQ(g.p.st, CXP_ST_SETTLE);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    seconds(CXP_SETTLE_S + 1);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);
    CHECK_EQ(coex_schm_env.table[1], 3);
    /* Runs out by itself. */
    CHECK(cxg_hold(&g, now(), 2, 14, 5, CXP_HOLD_LEVEL_KEEP) == CXG_HOLD_OK);
    seconds(6);
    CHECK_EQ(g.p.st, CXP_ST_SETTLE);
    /* The lead switched off: the library's lead at once. */
    seconds(CXP_SETTLE_S + 1);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), CXP_LEAD_SHORT_US);
    cxg_set_lead(&g, now(), false);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN);
    cxg_set_lead(&g, now(), true);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), CXP_LEAD_SHORT_US);
    CHECK_EQ(warns, 0);
}

/* `coex hold N PCT LEVEL`: the level forced with the table, the
 * application told; a long stream with a hold stores no record. */
static void test_hold_level(void)
{
    boot();
    io.have_rec = true;
    cxp_record_clear(&io.rec_in);
    io.rec_in.c10 = 1890;
    io.rec_in.c_exact = 1;
    io.rec_in.top_fails = 1; /* the exact value counts after a failure */
    start();
    seconds(CXP_SETTLE_S + 2);
    CHECK(io.level >= 1);
    CHECK(cxg_hold(&g, now(), 3, 12, 600, 0) == CXG_HOLD_OK);
    CHECK_EQ(coex_schm_env.table[1], 3);
    CHECK_EQ(coex_schm_env.table[2], 12);
    CHECK_EQ(io.level, 0);
    CHECK_EQ(io.why, COEX_R_NONE);
    seconds(CXP_RECORD_HELD_S + 10);
    CHECK_EQ(io.level, 0);
    CHECK(g.p.diag_hold);
    fk.stream = false;
    cxg_stream_stopped(&g, now());
    CHECK_EQ(io.stores, 0);
    CHECK_EQ(warns, 0);

    /* The setting at SQ: a hold at HQ is refused with the reason, not
     * applied at SQ in silence; within the setting it is accepted. */
    fk.stream = true;
    coex_link_t l = link_hq();
    l.level_best = 1;
    cxg_stream_started(&g, now(), &l);
    seconds(CXP_SETTLE_S + 2);
    unsigned inst = g.p.installs;
    cxg_hold_res_t res = cxg_hold(&g, now(), 3, 12, 60, 0);
    CHECK(res != CXG_HOLD_OK);
    char why[128];
    cxg_snap_t snap;
    cxg_snapshot(&g, &snap, false);
    cxg_hold_text(res, &snap, 0, why, sizeof(why));
    CHECK(strstr(why, "HQ is above what the ldac setting and the link allow (SQ)") != NULL);
    CHECK(!g.p.diag_hold);
    CHECK_EQ(g.p.installs, inst);
    CHECK(cxg_hold(&g, now(), 3, 12, 60, 1) == CXG_HOLD_OK);
    CHECK(g.p.diag_hold);
    CHECK_EQ(io.level, 1);
}

static void to_inquiry(void)
{
    coex_schm_env.table = coex_schm_bt_inq_wifi_conn;
    stub_lib_choice = coex_schm_bt_inq_wifi_conn;
}

/* `coex lead` while the library swaps tables under the installation: the
 * installation waits like any other, the own table is not lost. */
static void test_lead_busy(void)
{
    boot();
    start_window();
    stub_in_getter = to_inquiry;
    cxg_set_lead(&g, now(), false);
    stub_in_getter = NULL;
    CHECK(g.pend);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_OTHER);
    coex_schm_env.table = CXR_STREAM_TABLE;
    stub_lib_choice = CXR_STREAM_TABLE;
    seconds(4);
    CHECK(!g.pend);
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);
    CHECK_EQ(cxr_disabled(), 0);
    CHECK_EQ(warns, 0);
}

/* `coex recheck` with an own table in force: the checks judge the
 * library's state and pass; the own table is in force again after them.
 * A forced failure names the guard that was forced. */
static void test_recheck_own(void)
{
    boot();
    start_window();
    cxg_recheck(&g, now());
    seconds(2);
    CHECK_EQ(warns, 0);
    CHECK_EQ(cxr_disabled(), 0);
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), CXP_LEAD_SHORT_US);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);
    CHECK(cxr_test_force(CXR_FORCE_GETTERS, true));
    cxg_recheck(&g, now());
    cxr_test_force(CXR_FORCE_NONE, false);
    {
        char gt[32];
        guard_text(gt, sizeof(gt));
        CHECK(strcmp(gt, "check:getters") == 0);
    }
    CHECK(cxr_disabled() & CXP_DIS_TABLE);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
}

/* Record: loaded at the start, stored at the end of a stream that held its
 * level long enough. */
static void test_record(void)
{
    boot();
    io.have_rec = true;
    cxp_record_clear(&io.rec_in);
    io.rec_in.version = CXP_RECORD_VERSION;
    io.rec_in.level = 0;
    io.rec_in.mode = COEX_WINDOW;
    io.rec_in.period = 3;
    io.rec_in.rate_hz = 48000;
    io.rec_in.c10 = 2220;
    io.rec_in.c_exact = 1;
    start();
    CHECK_EQ(io.loads, 1);
    seconds(CXP_SETTLE_KNOWN_S + CXP_CATCHUP_S + 1);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);
    seconds(CXP_RECORD_HELD_S + 5);
    fk.stream = false;
    cxg_stream_stopped(&g, now());
    /* The record said the same: nothing to store. */
    CHECK_EQ(io.stores, 0);

    /* Without a record: stored after a long stream. */
    io.have_rec = false;
    start_window();
    seconds(CXP_RECORD_HELD_S + 5);
    fk.stream = false;
    cxg_link_down(&g, now());
    CHECK_EQ(io.stores, 1);
    CHECK_EQ(io.rec_out.version, CXP_RECORD_VERSION);
    CHECK_EQ(io.rec_out.level, 0);
    CHECK_EQ(io.rec_out.mode, COEX_WINDOW);
    CHECK_EQ(io.rec_out.period, 3);
    char line[160];
    {
        cxg_detail_t d = detail();
        cxg_record_line(&d, line, sizeof(line));
    }
    CHECK(strncmp(line, "rec ", 4) == 0);
}

/* A self-check that fails at start: the own table off for the boot, named
 * in the status; the stream plays the level the library's table carries. */
static void test_selfcheck_fail(void)
{
    stub_now_us = 1000000;
    stub_assoc();
    stub_version = "9.9.9";
    __wrap_esp_wifi_internal_reg_rxcb(WIFI_IF_STA, netif_rx);
    fk.acl = 1;
    cxg_cfg_t c = cfg_default();
    cxg_init(&g, &c, &s_io, note_cb, NULL, ring());
    cxg_start(&g, now());
    CHECK(g.ready);
    CHECK(warns > 0);
    CHECK_EQ(g.p.st, CXP_ST_OFF);
    cxg_wifi_ip(&g, now());
    start();
    seconds(CXP_SETTLE_S + 2);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    CHECK_EQ(io.level, 1);
    CHECK_EQ(io.why, COEX_R_GUARD);
    char st[64];
    status_text(st, sizeof(st));
    /* The version check carries the name "libs". */
    CHECK(strncmp(st, "off(guard:check:libs)", 21) == 0);
}

/* Hooks dead (no receive tap registered): off for the boot after the
 * hooks check. */
static void test_hooks_dead(void)
{
    stub_now_us = 1000000;
    stub_assoc();
    fk.acl = 1;
    cxg_cfg_t c = cfg_default();
    cxg_init(&g, &c, &s_io, note_cb, NULL, ring());
    cxg_start(&g, now());
    cxg_wifi_ip(&g, now());
    /* No frames reach a tap: stub_rxcb is not set, so the seconds run
     * without frames. */
    for (unsigned i = 0; i < CXG_HOOKS_S + 1; i++) {
        stub_now_us += 1000000;
        __wrap_coex_schm_process_restart();
        cxg_tick(&g, now());
    }
    CHECK_EQ(g.p.st, CXP_ST_OFF);
    {
        char gt[32];
        guard_text(gt, sizeof(gt));
        CHECK(strcmp(gt, "check:hook-rx") == 0 || strncmp(gt, "check:", 6) == 0);
    }
    CHECK(cxr_disabled() & CXP_DIS_TABLE);
}

/* Trace lines: CXE events and one CXT per second, readable by the replay. */
static void test_trace(void)
{
    boot();
    cxg_set_trace(&g, true);
    flush_trace();
    CHECK(strstr(lines, "CXE t=") != NULL && strstr(lines, " ev=cfg ") != NULL);
    CHECK(strstr(lines, " ev=wifi_up bi=102400 dtim=2") != NULL);
    start_window();
    CHECK(strstr(lines, " ev=start role=0 levels=1 best=0 worst=4 pus=5333,8000,10667,13333,16000") != NULL);
    const char *t = strstr(lines, "CXT ");
    CHECK(t != NULL);
    if (t != NULL) {
        coex_sample_t s;
        uint32_t ms = 0;
        CHECK(cxp_parse_sample(t + 4, &ms, &s));
        CHECK(ms > 0);
        CHECK(s.acl_links == 1);
    }
    CHECK(strstr(lines, " st=window rule=") != NULL);
    /* The change at the end of settle: its rule, inputs and actions. */
    const char *ch = strstr(lines, " rule=settle in=w:");
    CHECK(ch != NULL);
    if (ch != NULL) {
        const char *eol = strchr(ch, '\n');
        const char *act = strstr(ch, " act=");
        CHECK(act != NULL && (eol == NULL || act < eol));
    }
    fk.stream = false;
    cxg_stream_stopped(&g, now());
    flush_trace();
    CHECK(strstr(lines, " ev=stop") != NULL);
}

/* Trace from the start (CONFIG_BRIDGE_COEX_POLICY_TRACE_BOOT): the
 * configuration at init, the association and the stream's events without
 * any `coex trace on`. */
static void test_trace_boot(void)
{
    cxg_cfg_t c = cfg_default();
    c.trace = true;
    lines[0] = 0;
    lines_len = 0;
    boot_with(&c);
    CHECK(strstr(lines, " ev=cfg ") != NULL);
    CHECK(strstr(lines, " ev=wifi_up bi=102400 dtim=2") != NULL);
    start_window();
    CHECK(strstr(lines, " ev=start role=0 ") != NULL);
    CHECK(strstr(lines, "CXT t=") != NULL);
    cxg_set_trace(&g, false);
    lines[0] = 0;
    lines_len = 0;
    seconds(2);
    CHECK(strstr(lines, "CXT ") == NULL);
}

/* The CX line: every field, the period counters reset by the periodic
 * call. */
static void test_cx_line(void)
{
    boot();
    start_window();
    seconds(10);
    char line[512];
    cx_text(line, sizeof(line), true);
    static const char *const keys[] = { "st=window ", " n=3 ", " w=", "ms ", " fl=", " mx=", " lead=2500 ",
                                        " sat=", " ts=", " lost=0 ", " loss=0 ", " cap=", " need=", " src=",
                                        " g=", " tf=", " bi=102400 ", " dtim=2 ", " lim=HQ/- ",
                                        " chg=", " fail=0 ", " inst=", " guard=ok ", " rule=" };
    for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        if (strstr(line, keys[i]) == NULL) {
            fprintf(stderr, "missing %s in: %s\n", keys[i], line);
            CHECK(0);
        }
    }
    CHECK(strstr(line, " ts=1/1 ") == NULL); /* nothing unanswered */
    cx_text(line, sizeof(line), false);
    CHECK(strstr(line, " sat=0/0 ") != NULL);
    cxg_detail_t d = detail();
    for (unsigned i = 0; i < CXP_N_MAX; i++) {
        CHECK(cxg_cand_line(&d, i, line, sizeof(line)) > 0);
        CHECK(strncmp(line, "cand HQ N=", 10) == 0);
    }
    CHECK_EQ(cxg_cand_line(&d, CXP_N_MAX, line, sizeof(line)), 0);
    /* At the best level nothing was refused: only the level in force. */
    CHECK_EQ(cxg_refused_levels(&d), 0);
    CHECK(cxg_level_line(&d, 0, -1, line, sizeof(line)) > 0);
    CHECK(strcmp(line, "level HQ window in force") == 0);
    CHECK_EQ(cxg_level_line(&d, 1, -1, line, sizeof(line)), 0);
}

/* A level the decision refused is shown with its reason, the inputs the
 * decision was taken with and its candidates, above the level in force:
 * here HQ at a packet interval the link cannot carry even with the
 * smallest window. */
static void test_cand_levels(void)
{
    boot();
    fk.stream = true;
    coex_link_t l = link_hq();
    l.packet_us[0] = 4000;
    cxg_stream_started(&g, now(), &l);
    seconds(CXP_SETTLE_S + 2);
    CHECK_EQ(g.p.st, CXP_ST_STOCK);
    CHECK_EQ(io.level, 1);
    cxg_detail_t d = detail();
    CHECK_EQ(cxg_refused_levels(&d), 1);
    char line[512];
    CHECK(cxg_level_line(&d, 0, -1, line, sizeof(line)) > 0);
    CHECK(strncmp(line, "level HQ none(link) need=", 25) == 0);
    if (strstr(line, " r=1977 g=1.6 tf=3.0 c=221") == NULL) {
        fprintf(stderr, "%s\n", line);
        CHECK(0);
    }
    for (int i = 0; i < (int)CXP_N_MAX; i++) {
        CHECK(cxg_level_line(&d, 0, i, line, sizeof(line)) > 0);
        CHECK(strncmp(line, "cand HQ N=", 10) == 0);
        CHECK(strstr(line, " ok ") == NULL);
    }
    CHECK_EQ(cxg_level_line(&d, 0, (int)CXP_N_MAX, line, sizeof(line)), 0);
    CHECK(cxg_level_line(&d, 1, -1, line, sizeof(line)) > 0);
    CHECK(strcmp(line, "level SQ stock in force, reason link") == 0);
    CHECK(cxg_level_line(&d, 1, 0, line, sizeof(line)) > 0);
    CHECK(strncmp(line, "cand SQ N=1 ", 12) == 0);
    CHECK_EQ(cxg_level_line(&d, 2, -1, line, sizeof(line)), 0);
}

/* HQ with three frames per packet (a sink with 3 Mbit/s packets and a large
 * MTU): the packet interval of the plan in force, 8 ms, is what the
 * decision and the CX line take, not the 5.33 ms of two frames per packet.
 * 125 packets per second need 56 % of the air: HQ on the stock table, as
 * SQ with three frames per packet (the two-frame HQ plan of the same link
 * needs 84 % and an own table: start_window(), decide_worked_example). */
static void test_hq_large_packets(void)
{
    boot();
    fk.stream = true;
    coex_link_t l = link_hq();
    l.packet_us[0] = 8000;
    l.packet_octets = 1007;
    cxg_stream_started(&g, now(), &l);
    seconds(CXP_SETTLE_S + 2);
    CHECK_EQ(g.p.st, CXP_ST_STOCK);
    CHECK_EQ(io.level, 0);
    char line[512];
    cx_text(line, sizeof(line), true);
    if (strstr(line, "st=stock ") == NULL || strstr(line, " need=56 ") == NULL || strstr(line, " lim=HQ/- ") == NULL) {
        fprintf(stderr, "%s\n", line);
        CHECK(0);
    }
    cxg_detail_t d = detail();
    CHECK_EQ(cxg_refused_levels(&d), 0);
    CHECK(cxg_level_line(&d, 0, -1, line, sizeof(line)) > 0);
    CHECK(strcmp(line, "level HQ stock in force") == 0);
}

/* A record whose top level failed in recent streams: the stream still
 * starts at the decided level (HQ) and keeps it. */
static void test_record_top_failed(void)
{
    boot();
    cxp_record_clear(&io.rec_in);
    io.rec_in.rate_hz = 48000;
    io.rec_in.top_fails = CXP_TOP_FAILS_MAX;
    io.have_rec = true;
    start();
    seconds(CXP_SETTLE_S + 1);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);
    CHECK_EQ(io.level, 0);
    seconds(300);
    CHECK_EQ(g.p.st, CXP_ST_WINDOW);
    CHECK_EQ(io.level, 0);
}

#else /* CORE_NONE */

/* Without the radio part: ready at once, off with reason guard and the
 * build's reason; with an address the level the library's table carries
 * (pinned shares, usual beacon interval) is applied with reason guard. */
static void test_none(void)
{
    cxg_cfg_t c = { .mss = 1440, .wnd = 98304, .table_cfg = true, .lead_cfg = true };
    cxg_init(&g, &c, &s_io, note_cb, NULL, ring());
    cxg_start(&g, 1000);
    CHECK(g.ready);
    CHECK_EQ(g.p.st, CXP_ST_OFF);
    CHECK(strstr(lines, "own table not in this build (libs)") != NULL);
    cxg_wifi_assoc(&g, 2000);
    cxg_wifi_ip(&g, 2000);
    CHECK(g.bi_guessed);
    CHECK_EQ(g.p.bi_us, CXG_BI_FALLBACK_US);
    fk.stream = true;
    fk.acl = 1;
    coex_link_t l = link_hq();
    cxg_stream_started(&g, 3000, &l);
    CHECK_EQ(io.level, 1);
    CHECK_EQ(io.why, COEX_R_GUARD);
    for (uint32_t t = 4000; t < 20000; t += 1000) {
        fk.pkts += 125;
        cxg_tick(&g, t);
    }
    CHECK_EQ(g.p.st, CXP_ST_OFF);
    CHECK_EQ(io.level, 1);
    char st[64];
    status_text(st, sizeof(st));
    CHECK(strncmp(st, "off(guard:libs) ldac=", 21) == 0);
    CHECK(cxg_hold(&g, 20000, 3, 12, 60, CXP_HOLD_LEVEL_KEEP) != CXG_HOLD_OK);
    char line[512];
    cx_text(line, sizeof(line), true);
    CHECK(strstr(line, "bi=102400? ") != NULL);
    CHECK(strstr(line, " guard=libs ") != NULL);
}

#endif

typedef struct {
    const char *name;
    void (*fn)(void);
} tcase_t;

/* The trace's ring: oldest first, the oldest overwritten and counted when
 * it is full, the count handed to the next reader once; a tick record
 * gives back the sample it was made from. */
__attribute__((unused)) static void test_trace_ring(void)
{
    cxt_rec_t st[3];
    cxt_ring_t r;
    cxt_ring_init(&r, st, 3);
    for (uint32_t t = 1; t <= 5; t++) {
        CHECK(cxt_ring_put(&r, CXT_REC_STOP, t) != NULL);
    }
    cxt_rec_t x;
    uint32_t lost = 0;
    CHECK(cxt_ring_take(&r, &x, &lost));
    CHECK_EQ(lost, 2);
    CHECK_EQ(x.t, 3);
    CHECK(cxt_ring_take(&r, &x, &lost));
    CHECK_EQ(lost, 0);
    CHECK_EQ(x.t, 4);
    CHECK(cxt_ring_take(&r, &x, &lost));
    CHECK_EQ(x.t, 5);
    CHECK(!cxt_ring_take(&r, &x, &lost));
    cxt_ring_t none;
    cxt_ring_init(&none, NULL, 8);
    CHECK(cxt_ring_put(&none, CXT_REC_STOP, 1) == NULL);

    coex_sample_t s, back;
    memset(&s, 0, sizeof(s));
    s.bt_packets = 123456;
    s.burst_us = 77;
    s.restarts = 3;
    s.src_codec = 2;
    s.acl_links = 1;
    s.ss_synced = true;
    s.lib_other_table = true;
    cxp_t p;
    memset(&p, 0, sizeof(p));
    cxt_rec_t *k = cxt_ring_put(&r, CXT_REC_TICK, 9000);
    cxt_fill_tick(k, &s, &p, NULL);
    cxt_tick_sample(k, &back);
    CHECK(memcmp(&s, &back, sizeof(s)) == 0);
    char line[CXT_LINE_MAX], want[CXT_LINE_MAX];
    cxt_rec_text(k, line, sizeof(line));
    size_t o = (size_t)snprintf(want, sizeof(want), "CXT ");
    o += cxp_fmt_sample(want + o, sizeof(want) - o, 9000, &s);
    snprintf(want + o, sizeof(want) - o, " st=%s rule=%s", cxp_state_name(p.st), cxp_rule_name(p.last_rule));
    CHECK(strcmp(line, want) == 0);
}

static const tcase_t cases[] = {
#ifndef CORE_NONE
    { "trace_ring", test_trace_ring },
    { "start_order", test_start_order },
    { "window_cycle", test_window_cycle },
    { "events_remove", test_events_remove },
    { "busy_retry", test_busy_retry },
    { "readback_guard", test_readback_guard },
    { "behaviour", test_behaviour },
    { "behaviour_bt_jitter", test_behaviour_bt_jitter },
    { "behaviour_bt_restart", test_behaviour_bt_restart },
    { "watch", test_watch },
    { "own_in_force", test_own_in_force },
    { "hold", test_hold },
    { "lead_busy", test_lead_busy },
    { "recheck_own", test_recheck_own },
    { "record", test_record },
    { "hold_level", test_hold_level },
    { "selfcheck_fail", test_selfcheck_fail },
    { "hooks_dead", test_hooks_dead },
    { "trace", test_trace },
    { "trace_boot", test_trace_boot },
    { "cx_line", test_cx_line },
    { "cand_levels", test_cand_levels },
    { "hq_large_packets", test_hq_large_packets },
    { "record_top_failed", test_record_top_failed },
#else
    { "none", test_none },
#endif
};

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <case>\n", argv[0]);
        return 2;
    }
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        if (strcmp(argv[1], cases[i].name) == 0) {
            cases[i].fn();
            if (trace_ring.rec != NULL) {
                flush_trace();
            }
            return check_result(argv[1]);
        }
    }
    fprintf(stderr, "unknown case %s\n", argv[1]);
    return 2;
}
