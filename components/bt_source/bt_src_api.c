/*
 * Messages from the API to the bt_source task (bts_on_api()) and the API
 * functions that only post one, plus the statistics getter.
 *
 * Part of the bt_source task (bt_source.c); shared state in bt_source_int.h.
 */

#include <inttypes.h>
#include <string.h>

#include "esp_a2dp_api.h"
#include "esp_bt.h"
#include "esp_gap_bt_api.h"
#include "esp_log.h"

#include "bt_source_int.h"
#if CONFIG_BT_SOURCE_CAPPROBE
#include "bt_capwrap.h"
#endif

static const char *TAG = "bt_source";

static void drop_link_if_connected(void)
{
    if (bts.m == M_CONNECTED) {
        bts_stop_stream_task();
        esp_a2d_source_disconnect_by_handle(bts.conn);
        bts.m = M_DISCONNECTING;
    }
}

void bts_on_api(const msg_t *msg)
{
    switch (msg->type) {
    case MSG_SET_TARGET: {
        bts.target_addr_valid = msg->target.has_addr;
        if (msg->target.has_addr) {
            memcpy(bts.target_addr, msg->target.addr, 6);
        }
        strlcpy(bts.target_name, msg->target.name, sizeof(bts.target_name));
        bts.probe_tried = 0;
#if CONFIG_BT_SOURCE_LINK_POLICY
        bcp_role_new_sink(&bts_lp.role);
        if (bts_lp.role_page) {
            bts_lp.role_page = false;
            bcp_role_page_failed(&bts_lp.role);
        }
        bts_lp_sink_seen();
#endif
        if (!bts_seps_match_pref()) {
            bts.seps_dirty = true;   /* the endpoints follow what is known of the new target */
        }
        ESP_LOGI(TAG, "target: %s" BDA_FMT " name \"%s\"", msg->target.has_addr ? "" : "(no address) ",
                 BDA_ARG(msg->target.addr), bts.target_name);
        uint8_t t[6];
        bool have = bts_current_target(t);
        if ((bts.m == M_CONNECTED) && (!have || memcmp(t, bts.peer, 6) != 0)) {
            drop_link_if_connected();
        } else if (bts.m == M_INQUIRY) {
            esp_bt_gap_cancel_discovery();
            bts_schedule_retry(0);
        } else if (bts.m == M_IDLE || bts.m == M_WAIT) {
            bts_schedule_retry(0);
            bts.backoff_ms = BACKOFF_MIN_MS;
        }
        break;
    }
    case MSG_SCAN:
        bt_nvs_forget_peer();
        bts_forget_caps("searching for a speaker");
#if CONFIG_BT_SOURCE_LINK_POLICY
        bts_lp_forget_record();
        bcp_role_new_sink(&bts_lp.role);
        /* A role reconnect waiting for its page ends here: the search may
         * find a speaker, which gets an ordinary page, and the waits
         * before it keep page scan on. */
        if (bts_lp.role_page) {
            bts_lp.role_page = false;
            bcp_role_page_failed(&bts_lp.role);
        }
        bts_lp_sink_seen();
#endif
        bts.mem_valid = false;
        bts.found_valid = false;
        ESP_LOGI(TAG, "forgot the remembered address; searching by name");
        if (bts.m == M_CONNECTED && !bts.target_addr_valid) {
            drop_link_if_connected();
        } else if (bts.m == M_IDLE || bts.m == M_WAIT) {
            bts_schedule_retry(0);
        }
        break;
    case MSG_PSCAN:
        bts_ps_keep_on = msg->u32 == BT_SOURCE_PSCAN_ON;
        bts_stream_scan(bts_ps_streaming);
        break;
    case MSG_DISC_LIST:
        bts_on_disc_list(msg->b);
        break;
    case MSG_PAIRING:
        if (msg->u32 == 0) {
            bts.discoverable_until_us = 0;
            esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
            bts_ps_off = false;
            bts_stream_scan(bts_ps_streaming);
            ESP_LOGI(TAG, "pairing window closed");
        } else {
            bts.discoverable_until_us = bts_now_us() + (int64_t)msg->u32 * 1000000;
#if CONFIG_BT_SOURCE_LINK_POLICY
            bts_lp.scan_off = false;   /* page scan stays on during a pairing window */
#endif
            bts_ps_off = false;
            esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_GENERAL_DISCOVERABLE);
            ESP_LOGI(TAG, "discoverable as \"%s\" for %" PRIu32 " s", bts.device_name, msg->u32);
        }
        break;
    case MSG_DISCONNECT:
        if (bts.m == M_CONNECTED) {
            ESP_LOGI(TAG, "disconnecting on request");
            drop_link_if_connected();
        }
        break;
    case MSG_STREAM:
        bts.want_stream = msg->b;
        ESP_LOGI(TAG, "audio %s", msg->b ? "wanted" : "not wanted");
        if (msg->b) {
            bts.next_start_us = bts_now_us();
            bts.start_failures = 0;
        }
        break;
    case MSG_LINK_CFG:
        bt_link_apply_tx_power();
        bt_link_apply_afh();
        if (bts.m == M_CONNECTED) {
            bt_link_apply_pkt_types(bts.peer);
            bt_link_apply_role(bts.peer);
        }
        break;
    case MSG_LINK_INFO:
        if (bts.m == M_CONNECTED) {
            bt_link_log_info(bts.peer);
        } else {
            ESP_LOGI(TAG, "no link");
        }
        break;
    case MSG_PIPE:
        bts_set_pipe(msg->pipe);
        xSemaphoreGive(bts.pipe_done);
        break;
    case MSG_BASE_RATE:
        bts_set_base_rate(msg->u32);
        break;
    case MSG_LDAC_RATES:
        bts_set_ldac_rates((uint8_t)(msg->u32 & 0xFFu), msg->u32 >> 8);
        break;
    case MSG_RATE_REQ:
        bts_request_rate(msg->u32);
        break;
    case MSG_LDAC_LEVEL:
#if CODEC_LDAC_ENABLED
        if (bts.enc != NULL && bts.ops == &codec_ldac_ops) {
            bts.ops->set_level(bts.enc, bts_ldac_wanted_level());   /* the stream task applies it at the next packet */
        }
#endif
        break;
#if CONFIG_BT_SOURCE_CAPPROBE
    case MSG_PROBE:
        if (msg->u32 & BT_PROBE_OP_IDENT) {
            bt_probe_apply_ident(bts.device_name);
        }
        if (msg->u32 & BT_PROBE_OP_RECONNECT) {
            bts.seps_dirty = true;
#if CONFIG_BT_SOURCE_LINK_POLICY
            /* An ordinary page, not the one of a role reconnect (that waits for the speaker's ACL to go). */
            bts_lp.role_page = false;
#endif
            if (bts.m == M_CONNECTED) {
                /*
                 * The stream's close keeps AVRCP and the ACL, and a page
                 * over a live ACL can hang until the link supervision
                 * gives up. Close every channel, then page once the ACL is
                 * gone (on_acl()) or after PROBE_ACL_WAIT_MS.
                 */
                bts_reconnect_now();
                bt_capwrap_av_disconnect(bts.peer);
                bts.page_not_before_us = bts_now_us() + (int64_t)PROBE_ACL_WAIT_MS * 1000;
            } else if (bts.m == M_WAIT || bts.m == M_IDLE) {
                bts.fast_retry = false;
                bts_schedule_retry(0);
            }
        }
        break;
#endif
    case MSG_CAPS_CLEAR:
        bts_forget_caps("on request");
#if CONFIG_BT_SOURCE_LINK_POLICY
        bts_lp_forget_record();
#endif
        if (!bts_seps_match_pref()) {
            bts.seps_dirty = true;
        }
        break;
#if CONFIG_BT_SOURCE_LINK_POLICY
    case MSG_SINK_RECORD:
        if (bts.peer_valid) {
            bcp_record_t r;
            bts_lp_record_for_peer(&r);
            bcp_record_t n = msg->rec;
            memcpy(n.addr, bts.peer, 6);
            n.role_outcome = r.role_outcome;   /* bt_source's own part */
            n.role_fails = r.role_fails;
            n.role_wait = r.role_wait;
            bts_lp_store_record(&n);
        }
        break;
    case MSG_ROLE_FORGET:
        /* The speaker of the current link, else the one the record is of. */
        if (bts.peer_valid) {
            bts_lp_role_event(BCP_REC_FORGET);
        } else if (bts_lp.rec_valid) {
            bcp_record_t r = bts_lp.rec;
            if (bcp_record_role(&r, BCP_REC_FORGET)) {
                bts_lp_store_record(&r);
            }
        }
        bcp_role_new_sink(&bts_lp.role);
        ESP_LOGI(TAG, "role outcome of the speaker forgotten: role reconnects allowed again");
        break;
#endif
    case MSG_SBC_TUNE:
        bts.sbc_tune.mode = (uint8_t)(msg->u32 & 0xFu);
        bts.sbc_tune.snr = (uint8_t)((msg->u32 >> 4) & 1u);
        bts.sbc_tune.bp_max = (uint8_t)(msg->u32 >> 8);
        bts.sbc_tune_tried = false;
        bts.sbc_tune_refused = false;
        ESP_LOGI(TAG, "SBC settings: %s, %s, bitpool limit %u%s", codec_sbc_mode_name(bts.sbc_tune.mode),
                 bts.sbc_tune.snr ? "snr" : "loudness", bts.sbc_tune.bp_max, bts.sbc_tune.bp_max ? "" : " (none)");
        bts_apply_pref_on_link();
        break;
    case MSG_CODEC_PREF:
        bts.pref = (bt_source_codec_pref_t)msg->u32;
        bts.probe_tried = 0;
        ESP_LOGI(TAG, "codec preference: %s", bt_source_codec_pref_name(bts.pref));
        if (!bts_seps_match_pref()) {
            bts.seps_dirty = true;
        }
        bts_apply_pref_on_link();
        break;
#if CONFIG_BT_SOURCE_STANDIN
    case MSG_STANDIN:
        if (!msg->b) {
            bts_standin_want = false;
            if (STANDIN_ON()) {
                bts_standin_exit("switched off");
            }
        } else if (bts.m == M_CONNECTED || bts.m == M_DISCONNECTING) {
            ESP_LOGW(TAG, "stand-in refused: a speaker link is up");
        } else if (!bts_standin_want && !STANDIN_ON()) {
            bts_standin_want = true;   /* tick() brings the link up in M_IDLE or M_WAIT */
            ESP_LOGI(TAG, "stand-in wanted%s", bts.m == M_IDLE || bts.m == M_WAIT
                                                    ? ""
                                                    : ": starts when the connection attempt under way ends");
        }
        break;
#endif
    default:
        break;
    }
}

#if CONFIG_BT_SOURCE_CAPPROBE
void bt_source_probe_post(uint32_t ops)
{
    msg_t msg = { .type = MSG_PROBE, .u32 = ops };
    bts_post(&msg);
}
#endif

esp_err_t bt_source_set_target(const uint8_t *addr, const char *name)
{
    if (bts.q == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    msg_t msg = { .type = MSG_SET_TARGET };
    if (addr != NULL) {
        memcpy(msg.target.addr, addr, 6);
        msg.target.has_addr = true;
    }
    strlcpy(msg.target.name, name ? name : "", sizeof(msg.target.name));
    bts_post(&msg);
    return ESP_OK;
}

esp_err_t bt_source_set_pscan(bt_source_pscan_t mode)
{
    if (mode > BT_SOURCE_PSCAN_ON) {
        return ESP_ERR_INVALID_ARG;
    }
    return bts_post_simple(MSG_PSCAN, (uint32_t)mode, false);
}

void bt_source_pscan_info(bool *keep_on, bool *off)
{
    *keep_on = bts_ps_keep_on;
    *off = bts_ps_off;
}

esp_err_t bt_source_disconnect(void)
{
    return bts_post_simple(MSG_DISCONNECT, 0, false);
}

esp_err_t bt_source_set_pipe(audio_pipe_t *pipe)
{
    if (pipe != NULL && codec_rate_bit(audio_pipe_rate(pipe)) == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (bts.q == NULL) {
        bt_stream_set_pipe(pipe);
        return ESP_OK;
    }
    xSemaphoreTake(bts.pipe_done, 0);
    msg_t msg = { .type = MSG_PIPE, .pipe = pipe };
    bts_post(&msg);
    if (xSemaphoreTake(bts.pipe_done, pdMS_TO_TICKS(5000)) != pdTRUE) {
        ESP_LOGE(TAG, "the bt_source task did not take the new pipe");
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

esp_err_t bt_source_set_base_rate(uint32_t rate_hz)
{
    if (rate_hz != CODEC_RATE_44K && rate_hz != CODEC_RATE_48K) {
        return ESP_ERR_INVALID_ARG;
    }
    return bts_post_simple(MSG_BASE_RATE, rate_hz, false);
}

esp_err_t bt_source_set_ldac_rates(uint8_t ldac_sf, uint32_t start_rate_hz)
{
    if (!CODEC_LDAC_ENABLED) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (start_rate_hz != 0 && codec_rate_bit(start_rate_hz) == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    return bts_post_simple(MSG_LDAC_RATES, (start_rate_hz << 8) | ldac_sf, false);
}

esp_err_t bt_source_request_rate(uint32_t rate_hz)
{
    if (codec_rate_bit(rate_hz) == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    return bts_post_simple(MSG_RATE_REQ, rate_hz, false);
}

esp_err_t bt_source_stream_start(void)
{
    return bts_post_simple(MSG_STREAM, 0, true);
}

esp_err_t bt_source_stream_stop(void)
{
    return bts_post_simple(MSG_STREAM, 0, false);
}

esp_err_t bt_source_set_link_cfg(const bt_source_link_cfg_t *cfg)
{
    if (cfg == NULL || cfg->tx_power_min > ESP_PWR_LVL_P9 || cfg->tx_power_max > ESP_PWR_LVL_P9 ||
        (cfg->tx_power_min >= 0) != (cfg->tx_power_max >= 0) ||
        (cfg->tx_power_min >= 0 && cfg->tx_power_min > cfg->tx_power_max)) {
        return ESP_ERR_INVALID_ARG;
    }
    bt_link_set_cfg(cfg);
    /* Before bt_source_init() the settings are applied by it. */
    return bts.q == NULL ? ESP_OK : bts_post_simple(MSG_LINK_CFG, 0, false);
}

void bt_source_get_link_cfg(bt_source_link_cfg_t *cfg)
{
    bt_link_get_cfg(cfg);
}

void bt_source_get_link_info(bt_source_link_info_t *info)
{
    bt_link_get_info(info);
}

esp_err_t bt_source_log_link(void)
{
    return bts_post_simple(MSG_LINK_INFO, 0, false);
}

esp_err_t bt_source_set_codec_pref(bt_source_codec_pref_t pref)
{
    if ((unsigned)pref > BT_SOURCE_CODEC_PREF_AAC) {
        return ESP_ERR_INVALID_ARG;
    }
    return bts_post_simple(MSG_CODEC_PREF, (uint32_t)pref, false);
}

esp_err_t bt_source_set_sbc_tune(uint8_t mode, bool snr, uint8_t bp_max)
{
    if (mode > CODEC_SBC_MODE_DUAL || (bp_max != 0 && (bp_max < 2 || bp_max > 53))) {
        return ESP_ERR_INVALID_ARG;
    }
    if (bts.q == NULL) {
        /* before bt_source_init(): taken as it is, no link yet */
        bts.sbc_tune = (codec_sbc_tune_t){ .mode = mode, .snr = snr ? 1 : 0, .bp_max = bp_max };
        return ESP_OK;
    }
    return bts_post_simple(MSG_SBC_TUNE, (uint32_t)mode | ((snr ? 1u : 0u) << 4) | ((uint32_t)bp_max << 8), false);
}

void bt_source_set_progress_cb(bt_source_progress_cb_t cb, void *ctx)
{
    bt_stream_set_progress_cb(cb, ctx);
}

void bt_source_get_progress(bt_source_progress_t *p)
{
    bt_stream_get_progress(p);
}

void bt_source_get_stats(bt_source_stats_t *st, bool reset_window)
{
    memset(st, 0, sizeof(*st));
    bt_stream_get_stats(st, reset_window);
    bt_logtap_get(st, reset_window);
    portENTER_CRITICAL(&bts.lock);
    st->state = bts.reported;
    st->codec = bts_codec_of_ops(bts.ops);
    st->codec_pref = bts.pref;
    memcpy(st->peer_addr, bts.peer, 6);
    st->peer_valid = bts.peer_valid;
    st->audio_mtu = bts.mtu;
    st->payload_max = bts.payload_max;
    unsigned fpp = bts.ops ? bts.plan.pattern[0] : 0;
    if (bts.ops != NULL && bts.ops->levels != NULL && bt_stream_cur_fpp() != 0) {
        fpp = bt_stream_cur_fpp();   /* follows the level of the running stream */
    }
    st->frames_per_packet = (uint16_t)fpp;
    st->packet_us = bts.ops ? (uint32_t)(((uint64_t)fpp * 1000000u) / bts.plan.rate_hz) : 0;
    st->sbc_bitpool = bts.sbc_bitpool;
    st->rate_hz = bts.ops ? bts.plan.rate_hz : bts.rate;
    st->base_rate_hz = bts.rate;
    st->rate_switches = bts.rate_switches;
    st->pipe_bits = (uint8_t)bts.pipe_bits;
    st->enc_bits = bts.ops ? (uint8_t)bt_stream_enc_bits(bts.ops, bts.pipe_bits) : 0;
    st->cfg_valid = bts.cfg_valid;
    if (bts.cfg_valid) {
        st->cfg_mcc = bts.cfg_mcc;
    }
    st->abs_volume = bts.abs_vol;
    st->rssi_delta = bts.rssi;
    st->rssi_valid = bts.rssi_valid;
    st->connects = bts.connects;
    st->disconnects = bts.disconnects;
    st->connect_attempts = bts.connect_attempts;
    bool levels = bts.ops != NULL && bts.ops->levels != NULL;
    st->ldac_ceil = levels ? bts.ldac_ceil : 0xff;
#if CODEC_LDAC_ENABLED
    if (bts.ops == &codec_ldac_ops && bts.enc != NULL) {
        codec_ldac_pkt_reason_t why;
        st->ldac_pkt = codec_ldac_pkt_in_force(bts.enc, &why);
        st->ldac_pkt_why = (uint8_t)why;
    }
#endif
#if CODEC_AAC_ENABLED
    codec_aac_rate_t ar;
    if (bts.ops == &codec_aac_ops && bts.enc != NULL && codec_aac_rate_in_force(bts.enc, &ar)) {
        st->aac_avg_kbps = (uint16_t)(ar.avg_bps / 1000u);
        st->aac_peak_kbps = (uint16_t)(ar.peak_bps / 1000u);
        st->aac_au_max = ar.au_max;
        st->aac_carrier = (uint8_t)ar.carrier;
        st->aac_why = (uint8_t)ar.why;
        st->aac_cbr = bts.cfg_valid && !bts.cfg_mcc.cie.m24_info.vbr;
        codec_aac_mem_t am;
        if (codec_aac_mem(bts.enc, &am)) {
            st->aac_w_area = am.w_in_area;
            st->aac_w_short = am.w_short;
            st->aac_t_internal = am.t_internal;
        }
    }
#endif
#if CODEC_LDAC_ENABLED
    st->tables_flash = bts.ops == &codec_ldac_ops && bts.enc != NULL && !codec_ldac_tables_internal(bts.enc);
    st->enc_split = bts.ops == &codec_ldac_ops && bts.enc != NULL && codec_ldac_mem(bts.enc) != CODEC_LDAC_MEM_BLOCK &&
                    codec_ldac_mem(bts.enc) != CODEC_LDAC_MEM_RESERVED;
#endif
#if CODEC_LDAC_ENABLED
    st->ldac_mem = bts.ops == &codec_ldac_ops && bts.enc != NULL ? (uint8_t)codec_ldac_mem(bts.enc) : 0;
    st->ldac_reserved = codec_ldac_reserved_bytes();
#endif
    portEXIT_CRITICAL(&bts.lock);
    if (!levels) {
        st->ldac_level = 0xff;
        st->ldac_kbps = 0;
    }
    st->rate_log_signals = bt_source_log_signals();
#if CONFIG_BT_SOURCE_LINK_POLICY
    st->ldac_limit = bts_ldac_limit;
    st->ldac_limit_reason = bts_ldac_limit_reason;
    st->role_reconnects = bts_lp.role_reconnects;
    st->pages = bts_lp.pages;
    st->pages_deferred = bts_lp.pages_deferred;
#endif
}
