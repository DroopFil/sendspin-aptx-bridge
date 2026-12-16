/*
 * The application's side of the coexistence policy; see app_coex.h.
 */

#include "app_coex.h"

#if CONFIG_BRIDGE_COEX_POLICY

#if !CONFIG_BT_SOURCE_LINK_POLICY
#error "the coexistence policy needs bt_source's link policy (CONFIG_BT_SOURCE_LINK_POLICY)"
#endif

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "coex_policy.h"
#include "sendspin_player.h"

static const char *TAG = "bridge";

/* Guards the pipe pointer against its replacement, and the link last
 * reported against the two tasks that compare it. */
static SemaphoreHandle_t s_mx;
static audio_pipe_t *s_pipe;
static uint32_t s_ring_ms;
/* Underruns of the pipes replaced so far, so the count only grows. */
static uint32_t s_under_base;
static uint32_t s_under_last;
static bool s_streaming;
static coex_link_t s_link;

static uint8_t level_name_idx(uint8_t l)
{
    return l < COEX_LEVELS_MAX ? l : 0;
}

/* The policy's view of the link from bt_source's radio facts. */
static void to_link(const bt_source_radio_link_t *r, coex_link_t *l)
{
    memset(l, 0, sizeof(*l));
    memcpy(l->sink, r->sink, sizeof(l->sink));
    l->role = r->role;
    l->codec_has_levels = r->levels > 0 ? 1 : 0;
    l->rate_hz = r->rate_hz;
    if (l->codec_has_levels) {
        /* Not known yet (the facts predate the stream): shown as "-" until
         * the next sample has it, not as the best level. */
        l->level = r->level < COEX_LEVELS_MAX ? r->level : 0xffu;
        l->level_best = level_name_idx(r->level_best);
        l->level_worst = r->level_worst < COEX_LEVELS_MAX ? r->level_worst : COEX_LEVELS_MAX - 1u;
        for (unsigned i = 0; i < COEX_LEVELS_MAX && i < BT_SOURCE_RADIO_LEVELS; i++) {
            l->packet_us[i] = r->packet_us[i];
        }
        /* The decision is about the best level: its packet and slots. */
        l->packet_octets = r->packet_octets[l->level_best];
        l->slots = r->slots[l->level_best];
    } else {
        l->packet_us[0] = r->packet_us[0];
        l->packet_octets = r->packet_octets[0];
        l->slots = r->slots[0];
    }
}

/* --- Sample --------------------------------------------------------------------------- */

static uint8_t src_codec(uint8_t ss_codec)
{
    switch (ss_codec) {
    case 1: /* flac */
        return COEX_SRC_LOSSLESS;
    case 2: /* pcm */
        return COEX_SRC_PCM;
    case 3: /* opus */
        return COEX_SRC_LOSSY;
    default:
        return COEX_SRC_NONE;
    }
}

/* The proven table of a high-rate stream: the player announces a larger
 * start lead, so the first chunks of a start or track change arrive in time
 * through its narrow Wi-Fi window. */
static void apply_start_lead(bool high, void *ctx)
{
    (void)ctx;
    sendspin_player_set_start_lead_high(high);
}

static void sample(coex_sample_t *s, void *ctx)
{
    (void)ctx;
    bt_source_stats_t st;
    bt_source_get_stats(&st, false);
    s->bt_packets = st.packets_sent;
    s->bt_send_full = st.send_fail_full;
    /* The stack prints a queue-overflow line for every refused attempt,
     * the retries of a held packet included: not among the refusals (the
     * dropped packets are send_fail_full), only the tight state's trigger. */
    s->bt_txq_overflow = 0;
    s->bt_txq_lines = st.txq_overflow;
    s->bt_media_drop = st.media_drop;

    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (s_pipe != NULL) {
        audio_pipe_stats_t ps;
        audio_pipe_get_stats(s_pipe, &ps, false);
        if (ps.underruns < s_under_last) {
            s_under_base += s_under_last; /* a new pipe counts from zero */
        }
        s_under_last = ps.underruns;
        s->pipe_underruns = s_under_base + ps.underruns;
        uint32_t frames = 0;
        uint32_t rate = audio_pipe_rate(s_pipe);
        s->pipe_nominal_ms = s_ring_ms;
        if (audio_pipe_take_low_water(s_pipe, &frames) && rate > 0) {
            s->pipe_min_fill_ms = (uint32_t)((uint64_t)frames * 1000u / rate);
        } else {
            s->pipe_min_fill_ms = s_ring_ms; /* no read with audio flowing: nothing to judge */
        }
    }
    xSemaphoreGive(s_mx);

    sendspin_player_stats_t ss;
    sendspin_player_get_stats(&ss);
    uint32_t peer = 0;
    uint16_t peer_port = 0;
    if (!sendspin_player_audio_peer_v4(&peer, &peer_port)) {
        peer = 0;
        peer_port = 0;
    }
    coex_policy_audio_peer(peer, peer_port);
    s->ss_stream = ss.streaming;
    s->ss_starts = ss.stream_starts;
    s->ss_synced = ss.time_synced;
    s->src_codec = src_codec(ss.stream_codec);
    s->src_bits = ss.stream_bits;
    s->src_rate_hz = ss.stream_rate;
    sendspin_player_sync_counters_t sc;
    sendspin_player_get_sync_counters(&sc);
    s->ss_counting = sc.counting;
    s->ss_bursts = sc.bursts;
    s->ss_unanswered = sc.unanswered;
    s->ss_lost_sync = sc.lost_sync;
    s->ss_clock_fed = sc.clock_fed;
    s->ss_lead_valid = sendspin_player_get_lead_ms(&s->ss_lead_ms);
    s->ss_start_valid = sendspin_player_get_start_ms(&s->ss_to_play_ms);

    bt_source_radio_link_t r;
    bt_source_get_radio_link(&r);
    s->acl_links = r.acl_links;

    /* A plan change of the running stream (level in force, best level,
     * role, packet plan): handed on once. */
    if (r.valid) {
        coex_link_t l;
        to_link(&r, &l);
        bool changed = false;
        xSemaphoreTake(s_mx, portMAX_DELAY);
        if (s_streaming && memcmp(&l, &s_link, sizeof(l)) != 0) {
            s_link = l;
            changed = true;
        }
        xSemaphoreGive(s_mx);
        if (changed) {
            coex_policy_plan_changed(&l);
        }
    }
}

/* --- Effects ------------------------------------------------------------------------- */

static void apply_level_limit(uint8_t level, coex_reason_t why, void *ctx)
{
    (void)ctx;
    esp_err_t err = bt_source_set_ldac_limit(level, (uint8_t)why);
    if (err != ESP_OK && err != ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW(TAG, "LDAC limit: %s", esp_err_to_name(err));
    }
}

static bool load_record(const uint8_t sink[6], cxp_record_t *out, void *ctx)
{
    (void)ctx;
    bt_source_sink_record_t r;
    bt_source_get_sink_record(&r);
    if (!r.valid || memcmp(r.addr, sink, 6) != 0) {
        return false;
    }
    cxp_record_clear(out);
    out->version = CXP_RECORD_VERSION;
    out->c_exact = r.cap_exact ? 1 : 0;
    out->c10 = r.cap_c10;
    out->level = r.level;
    out->mode = r.mode;
    out->period = r.period;
    out->role_outcome = r.role_outcome;
    out->rate_hz = r.rate_hz;
    out->gap_max_us = r.gap_max_us;
    out->top_fails = r.top_fails;
    return true;
}

static void store_record(const uint8_t sink[6], const cxp_record_t *rec, void *ctx)
{
    (void)ctx;
    bt_source_sink_record_t r;
    bt_source_get_sink_record(&r);
    if (r.valid && memcmp(r.addr, sink, 6) != 0) {
        return; /* the link is to another speaker by now */
    }
    r.cap_c10 = rec->c10;
    r.cap_exact = rec->c_exact != 0;
    r.level = rec->level;
    r.mode = rec->mode;
    r.period = rec->period;
    r.rate_hz = rec->rate_hz;
    r.gap_max_us = rec->gap_max_us;
    r.top_fails = rec->top_fails;
    esp_err_t err = bt_source_set_sink_record(&r);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "speaker record: %s", esp_err_to_name(err));
    }
}

/* bt_source asks before every page of the speaker: a time-sync burst of the
 * Wi-Fi stream that runs or comes due within the page keeps it waiting. */
static uint32_t page_gate(uint32_t page_ms, void *ctx)
{
    (void)ctx;
    return sendspin_player_burst_wait_ms(page_ms);
}

/* --- Interface ------------------------------------------------------------------------- */

void app_coex_set_pipe(audio_pipe_t *pipe, uint32_t ring_ms)
{
    if (s_mx == NULL) {
        s_pipe = pipe;
        s_ring_ms = ring_ms;
        return;
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_pipe = pipe;
    s_ring_ms = ring_ms;
    xSemaphoreGive(s_mx);
}

void app_coex_bt_event(const bt_source_event_t *evt)
{
    if (evt->id != BT_SOURCE_EVT_STATE || s_mx == NULL) {
        return;
    }
    if (evt->state == BT_SOURCE_STATE_STREAMING) {
        bt_source_radio_link_t r;
        bt_source_get_radio_link(&r);
        coex_link_t l;
        to_link(&r, &l);
        xSemaphoreTake(s_mx, portMAX_DELAY);
        s_streaming = true;
        s_link = l;
        xSemaphoreGive(s_mx);
        coex_policy_stream_started(&l);
        return;
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool was = s_streaming;
    s_streaming = false;
    xSemaphoreGive(s_mx);
    if (evt->state == BT_SOURCE_STATE_CONNECTED) {
        if (was) {
            coex_policy_stream_stopped();
        }
    } else {
        coex_policy_link_down();
    }
}

void app_coex_bt_fields(const bt_source_stats_t *st, char *buf, size_t len)
{
    if (len == 0) {
        return;
    }
    int o = 0;
    if (st->ldac_ceil != 0xff) {
        o = snprintf(buf, len, " lim=%s/%s", app_ldac_level_name(st->ldac_limit),
                     st->ldac_limit_reason ? coex_policy_reason_name((coex_reason_t)st->ldac_limit_reason) : "-");
        if (o < 0 || (size_t)o >= len) {
            return;
        }
    }
    /* The link policy's counters since boot, for every codec. */
    snprintf(buf + o, len - (size_t)o, " rrc=%" PRIu32 " pg=%" PRIu32 "/%" PRIu32, st->role_reconnects, st->pages,
             st->pages_deferred);
}

void app_coex_stats_line(void)
{
    coex_policy_log_stats();
}

void app_coex_start(audio_pipe_t *pipe, uint32_t ring_ms)
{
    s_pipe = pipe;
    s_ring_ms = ring_ms;
    s_mx = xSemaphoreCreateMutex();
    if (s_mx == NULL) {
        ESP_LOGE(TAG, "coex: no memory; the policy does not run");
        return;
    }
    coex_policy_io_t io = {
        .sample = sample,
        .apply_level_limit = apply_level_limit,
        .load_record = load_record,
        .store_record = store_record,
        .apply_start_lead = apply_start_lead,
        .ctx = NULL,
    };
    esp_err_t err = coex_policy_init(&io);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "coexistence policy: %s", esp_err_to_name(err));
        return;
    }
    bt_source_set_page_gate(page_gate, NULL);
}

#endif /* CONFIG_BRIDGE_COEX_POLICY */
