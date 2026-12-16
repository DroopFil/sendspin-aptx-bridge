/*
 * Link policy glue (CONFIG_BT_SOURCE_LINK_POLICY): page scan and page
 * length around pages, the speaker's record, the role reconnect of a
 * connected link and the radio facts; the decisions are in
 * bt_conn_policy.c.
 *
 * Part of the bt_source task (bt_source.c); shared state in bt_source_int.h.
 */

#include <inttypes.h>
#include <string.h>

#include "esp_gap_bt_api.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "bt_conn_policy.h"
#include "bt_source_int.h"

static const char *TAG = "bt_source";

/* --- link policy: small helpers (state in bt_source.c, decisions in bt_conn_policy.c) --- */

uint32_t bts_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static bool lp_pairing_open(void)
{
    return bts.discoverable_until_us > bts_now_us();
}

/* Page scan back on (connectable), after a page or for a wait. */
void bts_lp_scan_on(void)
{
    if (!bts_lp.scan_off) {
        return;
    }
    bts_lp.scan_off = false;
    esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE,
                             lp_pairing_open() ? ESP_BT_GENERAL_DISCOVERABLE : ESP_BT_NON_DISCOVERABLE);
}

/* Page scan off while the target is paged, where the policy says so. */
void bts_lp_scan_for_page(void)
{
    bt_source_link_cfg_t lc;
    bt_link_get_cfg(&lc);
    if (bcp_page_scan_off(true, bts_role_reconnect && lc.master, lp_pairing_open())) {
        bts_lp.scan_off = true;
        esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
    }
}

void bts_lp_sink_seen(void)
{
    bcp_page_sink_seen(&bts_lp.page, bts_now_ms());
}

/* The record's role outcome for the speaker of the current link. */
uint8_t bts_lp_rec_outcome(void)
{
    if (!bts_lp.rec_valid || !bts.peer_valid || memcmp(bts_lp.rec.addr, bts.peer, 6) != 0) {
        return BCP_OUTCOME_UNTRIED;
    }
    return bts_lp.rec.role_outcome;
}

/* Store rec as the speaker's record if it differs from the one kept. */
void bts_lp_store_record(const bcp_record_t *rec)
{
    if (bts_lp.rec_valid && bcp_record_equal(&bts_lp.rec, rec)) {
        return;
    }
    uint8_t blob[BCP_RECORD_LEN];
    bcp_record_pack(rec, blob);
    portENTER_CRITICAL(&bts.lock);
    bts_lp.rec = *rec;
    bts_lp.rec_valid = true;
    portEXIT_CRITICAL(&bts.lock);
    bt_nvs_store_radio(blob, sizeof(blob));
}

/* The record of the current speaker to change: the kept one, or a fresh one. */
void bts_lp_record_for_peer(bcp_record_t *out)
{
    if (bts_lp.rec_valid && memcmp(bts_lp.rec.addr, bts.peer, 6) == 0) {
        *out = bts_lp.rec;
    } else {
        bcp_record_clear(out, bts.peer);
    }
}

/* Apply a role event (bcp_record_role()) to the current speaker's record;
 * stored only when it changed. Returns the record's outcome after it. */
uint8_t bts_lp_role_event(uint8_t event)
{
    if (!bts.peer_valid) {
        return BCP_OUTCOME_UNTRIED;
    }
    bcp_record_t r;
    bts_lp_record_for_peer(&r);
    uint8_t before = r.role_outcome;
    if (event == BCP_REC_LINK_MASTER && r.role_outcome != BCP_OUTCOME_NO) {
        return r.role_outcome;   /* nothing to lift; no write for an ordinary link */
    }
    if (bcp_record_role(&r, event)) {
        bts_lp_store_record(&r);
    }
    if (before == BCP_OUTCOME_NO && r.role_outcome != BCP_OUTCOME_NO) {
        ESP_LOGI(TAG, "role reconnects for this speaker allowed again (%s)",
                 event == BCP_REC_LINK_UP ? "retried after a number of links"
                 : event == BCP_REC_FORGET ? "on request"
                                           : "a link came up with the bridge as master");
    }
    return r.role_outcome;
}

static void lp_note_outcome(uint8_t outcome)
{
    uint8_t now = bts_lp_role_event(outcome == BCP_OUTCOME_MASTER ? BCP_REC_PAGE_MASTER : BCP_REC_PAGE_SLAVE);
    if (outcome == BCP_OUTCOME_MASTER) {
        ESP_LOGI(TAG, "role reconnect: the page gave master");
    } else if (now == BCP_OUTCOME_NO) {
        ESP_LOGI(TAG, "role reconnect: the page gave slave again; the link is kept and no role reconnect is "
                      "made for this speaker for its next %u links (bt role forget allows it at once)",
                 BCP_ROLE_RETRY_LINKS);
    } else {
        ESP_LOGI(TAG, "role reconnect: the page gave slave again; the link is kept, a later link may try again");
    }
}

void bts_lp_forget_record(void)
{
    portENTER_CRITICAL(&bts.lock);
    bts_lp.rec_valid = false;
    portEXIT_CRITICAL(&bts.lock);
    bt_nvs_forget_radio();
}

uint32_t bts_backoff_max_ms(void)
{
    return bcp_backoff_max_ms(&bts_lp.page, bts_now_ms());
}

/* Radio facts of the current link for bt_source_get_radio_link(). */
void bts_lp_radio_refresh(void)
{
    bt_source_radio_link_t r;
    memset(&r, 0, sizeof(r));
    r.role = 0xff;
    r.level = 0xff;
    r.level_best = 0xff;
    r.level_worst = 0xff;
    r.acl_links = bts_lp.acl_links;
    if (STANDIN_ON() && bts.ops != NULL && bts.enc != NULL) {
        /* The stand-in link: one more ACL link, the bridge master, a sink
         * address of zeros that no stored record matches. */
        r.valid = true;
        r.acl_links++;
        r.codec = bts_codec_of_ops(bts.ops);
        r.rate_hz = bts.plan.rate_hz;
        r.role = 0;
#if CONFIG_BT_SOURCE_STANDIN
        r.max_bb = STANDIN_MAX_BB;
#endif
    } else if (bts.m == M_CONNECTED && bts.ops != NULL && bts.enc != NULL && bts.peer_valid) {
        r.valid = true;
        memcpy(r.sink, bts.peer, 6);
        r.incoming = bts.link_incoming;
        r.codec = bts_codec_of_ops(bts.ops);
        r.rate_hz = bts.plan.rate_hz;
        r.role = bt_link_role(bts.peer);
        r.max_bb = bt_link_max_bb(bts.peer);
    }
    if (r.valid) {
        /* RTP header where the codec sends one, SBC's header octet, L2CAP header */
        uint32_t hdr = BCP_L2CAP_HDR + (bts.ops->uses_rtp_header ? BCP_RTP_HDR : 0u) +
                       (bts.enc_mcc.type == ESP_A2D_MCT_SBC ? 1u : 0u);
#if CODEC_LDAC_ENABLED
        if (bts.ops == &codec_ldac_ops) {
            bt_source_stats_t ss;
            bt_stream_get_stats(&ss, false);
            unsigned best = bts_ldac_user_level();
            if (best < bts.ldac_ceil) {
                best = bts.ldac_ceil;
            }
            r.levels = CODEC_LDAC_LEVELS;
            r.level = bt_stream_running() ? ss.ldac_level : 0xff;
            r.level_best = (uint8_t)best;
            r.level_worst = CODEC_LDAC_LEVELS - 1;
            for (unsigned l = 0; l < CODEC_LDAC_LEVELS && l < BT_SOURCE_RADIO_LEVELS; l++) {
                uint16_t frames, payload;
                if (codec_ldac_level_packet(bts.enc, l, &frames, &payload) && r.rate_hz != 0) {
                    r.packet_us[l] = (uint32_t)(((uint64_t)frames * 1000000u) / r.rate_hz);
                    r.packet_octets[l] = (uint16_t)(payload + hdr);
                    r.slots[l] = bcp_exchange_slots(r.packet_octets[l], r.max_bb);
                }
            }
        } else
#endif
        {
            uint32_t sum = 0;
            for (unsigned i = 0; i < bts.plan.len; i++) {
                sum += bts.plan.pattern[i];
            }
            if (bts.plan.len != 0 && r.rate_hz != 0) {
                r.packet_us[0] = (uint32_t)(((uint64_t)sum * 1000000u) / ((uint64_t)bts.plan.len * r.rate_hz));
            }
            r.packet_octets[0] = (uint16_t)(bts.plan.max_payload + hdr);
            r.slots[0] = bcp_exchange_slots(r.packet_octets[0], r.max_bb);
        }
    }
    portENTER_CRITICAL(&bts.lock);
    bts_lp.radio = r;
    portEXIT_CRITICAL(&bts.lock);
}

/*
 * The connected link, every tick: the role reconnect (held start, the check
 * after it, the repair of a breaking stream) and, once per second, the
 * "Bluetooth short" judgement and the radio facts. Returns false when the
 * link is being dropped.
 */
bool bts_lp_connected(int64_t now)
{
    bool second = now >= bts_lp.next_second_us;
    if (second) {
        bts_lp.next_second_us = now + 1000000;
        bt_source_stats_t ss;
        memset(&ss, 0, sizeof(ss));
        bt_stream_get_stats(&ss, false);
        bt_logtap_get(&ss, false);
        bcp_short_feed(&bts_lp.shrt, bts_now_ms(), ss.packets_sent,
                       ss.send_fail_full + ss.txq_overflow + ss.media_drop);
        bts_lp_radio_refresh();
    }
    bt_source_link_cfg_t lc;
    bt_link_get_cfg(&lc);
    /* No role reconnect of its own during the capability probe: the probe drops and pages itself. */
    bcp_role_set_enabled(&bts_lp.role, bts_role_reconnect && lc.master && !bt_probe_active());
    uint32_t t = bts_now_ms();
    bool streaming = bts.media == MEDIA_STARTED || bts.media == MEDIA_STARTING;
    bcp_role_out_t out;
    bcp_role_step(&bts_lp.role, t, bt_link_role(bts.peer), streaming, bcp_short_ms(&bts_lp.shrt, t), bts_lp_rec_outcome(),
                  &out);
    if (out.outcome != BCP_OUTCOME_UNTRIED) {
        lp_note_outcome(out.outcome);
    } else if (out.link_master) {
        bts_lp_role_event(BCP_REC_LINK_MASTER);
    }
    if (bts_lp.hold && !out.hold && !out.reconnect) {
        ESP_LOGI(TAG, "role judged; stream start released");
    }
    bts_lp.hold = out.hold;
    if (out.reconnect) {
        bts_lp.role_reconnects++;
        bts_lp.role_page = true;
        bts_lp.role_drop_ms = bts_now_ms();
        ESP_LOGI(TAG, "the speaker opened this link and keeps the bridge slave%s; dropping it and paging the "
                      "speaker for the master role", streaming ? " while its stream is short of air" : "");
        bts_lp_scan_for_page();
        bts_reconnect_now();
        return false;
    }
    return true;
}

void bt_source_get_radio_link(bt_source_radio_link_t *out)
{
    portENTER_CRITICAL(&bts.lock);
    *out = bts_lp.radio;
    portEXIT_CRITICAL(&bts.lock);
}

void bt_source_set_page_gate(bt_source_page_gate_t fn, void *ctx)
{
    portENTER_CRITICAL(&bts.lock);
    bts_lp.gate = fn;
    bts_lp.gate_ctx = ctx;
    portEXIT_CRITICAL(&bts.lock);
}

void bt_source_set_role_reconnect(bool on)
{
    bts_role_reconnect = on;
}

bool bt_source_role_reconnect(void)
{
    return bts_role_reconnect;
}

void bt_source_get_sink_record(bt_source_sink_record_t *out)
{
    memset(out, 0, sizeof(*out));
    portENTER_CRITICAL(&bts.lock);
    bcp_record_t r = bts_lp.rec;
    bool valid = bts_lp.rec_valid && bts.peer_valid && memcmp(r.addr, bts.peer, 6) == 0;
    portEXIT_CRITICAL(&bts.lock);
    out->level = 0xff;
    if (!valid) {
        return;
    }
    out->valid = true;
    memcpy(out->addr, r.addr, 6);
    out->cap_c10 = r.cap_c10;
    out->cap_exact = r.cap_exact;
    out->level = r.level;
    out->mode = r.mode;
    out->period = r.period;
    out->rate_hz = r.rate_hz;
    out->gap_max_us = r.gap_max_us;
    out->top_fails = r.top_fails;
    out->role_outcome = r.role_outcome;
}

esp_err_t bt_source_set_sink_record(const bt_source_sink_record_t *rec)
{
    if (rec == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (bts.q == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    msg_t msg = { .type = MSG_SINK_RECORD };
    bcp_record_clear(&msg.rec, NULL);
    msg.rec.cap_c10 = rec->cap_c10;
    msg.rec.cap_exact = rec->cap_exact;
    msg.rec.level = rec->level;
    msg.rec.mode = rec->mode;
    msg.rec.period = rec->period;
    msg.rec.rate_hz = rec->rate_hz;
    msg.rec.gap_max_us = rec->gap_max_us;
    msg.rec.top_fails = rec->top_fails;
    bts_post(&msg);
    return ESP_OK;
}

esp_err_t bt_source_role_forget(void)
{
    if (bts.q == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return bts_post_simple(MSG_ROLE_FORGET, 0, false);
}
