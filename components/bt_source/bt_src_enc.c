/*
 * Encoder and stream: opening and closing the encoder of the negotiated
 * configuration, starting and stopping the stream task, the pipe, the
 * base rate, the LDAC endpoint rates and levels, and rate requests.
 *
 * Part of the bt_source task (bt_source.c); shared state in bt_source_int.h.
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_a2dp_api.h"
#include "esp_coexist.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "bt_enc_mem.h"
#include "bt_source_int.h"

static const char *TAG = "bt_source";

#if CONFIG_BT_SOURCE_LINK_POLICY
/* bt_source_set_ldac_limit(): best level the radio policy allows; 0: no limit */
volatile uint8_t bts_ldac_limit;
volatile uint8_t bts_ldac_limit_reason;
#endif

#if CODEC_LDAC_ENABLED
static volatile int s_ldac_hold = -1;   /* bt ldaclvl; -1: the stored quality */
static volatile bt_source_ldac_quality_t s_ldac_q = BT_SOURCE_LDAC_Q_SQ;

/* Level of the user's quality or the diagnostic hold (the encoder lowers it to the link ceiling). */
unsigned bts_ldac_user_level(void)
{
    int hold = s_ldac_hold;
    if (hold >= 0 && hold < (int)CODEC_LDAC_LEVELS) {
        return (unsigned)hold;
    }
    switch (s_ldac_q) {
    case BT_SOURCE_LDAC_Q_HQ: return CODEC_LDAC_LEVEL_HQ;
    case BT_SOURCE_LDAC_Q_MQ: return CODEC_LDAC_LEVEL_MQ;
    case BT_SOURCE_LDAC_Q_SQ: return CODEC_LDAC_LEVEL_SQ;
    case BT_SOURCE_LDAC_Q_AUTO:
    default:
        /* The rate control starts here. Without the log signals it learns of
         * congestion only from a full queue, so it starts one level lower. */
        return bt_source_log_signals() ? CODEC_LDAC_LEVEL_SQ : CODEC_LDAC_LEVEL_Q0;
    }
}

/*
 * Level a new LDAC stream starts at and a running one follows: the user's
 * (or the hold's), or the radio policy's limit where that is worse.
 */
unsigned bts_ldac_wanted_level(void)
{
    unsigned l = bts_ldac_user_level();
#if CONFIG_BT_SOURCE_LINK_POLICY
    unsigned lim = bts_ldac_limit;
    if (lim > l) {
        l = lim;
    }
#endif
    return l;
}
#endif

/* --- encoder ---------------------------------------------------------------------- */

/*
 * Tell the Wi-Fi/Bluetooth coexistence scheduler whether A2DP audio is
 * flowing. With the hint the radio arbitration favours the audio link while
 * Wi-Fi is active, which shortens the stalls that Wi-Fi activity causes on
 * the link; without it the scheduler treats the link as ordinary traffic.
 *
 * The coexistence preference stays balanced, the ESP-IDF default, while
 * streaming as well: shifting air time towards either side does not remove
 * the congestion an active Wi-Fi link causes on the audio link.
 */
static void coex_hint(bool streaming)
{
    if (streaming) {
        esp_coex_status_bit_clear(ESP_COEX_ST_TYPE_BT, ESP_COEX_BT_ST_A2DP_PAUSED);
        esp_coex_status_bit_set(ESP_COEX_ST_TYPE_BT, ESP_COEX_BT_ST_A2DP_STREAMING);
    } else {
        esp_coex_status_bit_clear(ESP_COEX_ST_TYPE_BT, ESP_COEX_BT_ST_A2DP_STREAMING);
        esp_coex_status_bit_set(ESP_COEX_ST_TYPE_BT, ESP_COEX_BT_ST_A2DP_PAUSED);
    }
    esp_coex_preference_set(ESP_COEX_PREFER_BALANCE);
}

void bts_stop_stream_task(void)
{
    bt_stream_stop();
    coex_hint(false);
    bts_stream_scan(false);
}

/* Internal octets of the encoder's table copies (LDAC only), 0 for others. */
static size_t enc_tables_held(const codec_ops_t *ops)
{
#if CODEC_LDAC_ENABLED
    if (ops == &codec_ldac_ops) {
        return codec_ldac_tables_held();
    }
#endif
    (void)ops;
    return 0;
}

/*
 * PCM frames of the largest packet the stream task's buffer must hold: for
 * a codec with levels the packet of the level in force (that of the running
 * stream, else the one the plan starts at), for the others the plan's
 * largest packet.
 */
static uint32_t plan_frames_wanted(const codec_ops_t *ops, const codec_plan_t *plan)
{
    if (ops != NULL && ops->levels != NULL) {
        unsigned fpp = bt_stream_cur_fpp();
        return fpp != 0 ? fpp : plan->pattern[0];
    }
    return plan->max_frames;
}

void bts_close_encoder(void)
{
    if (bts.enc != NULL) {
        uint32_t f = plan_frames_wanted(bts.ops, &bts.plan);   /* before the stream task stops */
        portENTER_CRITICAL(&bts.lock);
        bts.enc_last.frames = f;
        portEXIT_CRITICAL(&bts.lock);
    }
    bts_stop_stream_task();
    /*
     * The statistics getters dereference bts.enc under the lock from other
     * tasks: the pointer is cleared under the lock first and the encoder
     * closed after, so no reader can reach freed memory.
     */
    portENTER_CRITICAL(&bts.lock);
    codec_enc_t *enc = bts.enc;
    const codec_ops_t *ops = bts.ops;
    bts.enc = NULL;
    bts.ops = NULL;
    bts.payload_max = 0;
    bts.sbc_bitpool = 0;
    bts.ldac_ceil = 0xff;
    portEXIT_CRITICAL(&bts.lock);
    if (enc != NULL) {
        ops->close(enc);
    }
}

/* BT_SOURCE_EVT_CODEC for the open encoder, with the frames per packet in force. */
static void emit_codec_evt(unsigned fpp)
{
    if (bts.ops == NULL || fpp == 0) {
        return;
    }
    uint32_t us = (uint32_t)(((uint64_t)fpp * 1000000u) / bts.plan.rate_hz);
    bt_source_event_t evt = { .id = BT_SOURCE_EVT_CODEC };
    evt.codec.codec = bts_codec_of_ops(bts.ops);
    evt.codec.audio_mtu = bts.mtu;
    evt.codec.payload_max = bts.payload_max;
    evt.codec.frames_per_packet = (uint16_t)fpp;
    evt.codec.packet_us = us;
    evt.codec.sbc_bitpool = bts.sbc_bitpool;
    evt.codec.rate_hz = bts.plan.rate_hz;
    evt.codec.enc_bits = (uint8_t)bt_stream_enc_bits(bts.ops, bts.pipe_bits);
    bt_source_stats_t ss;
    bt_stream_get_stats(&ss, false);
    evt.codec.ldac_level = bts.ops->levels != NULL ? ss.ldac_level : 0xff;
    evt.codec.ldac_ceil = bts.ldac_ceil;
    bts.evt_fpp = fpp;
    bts.evt_at_us = bts_now_us();
    bts_emit(&evt);
}

/*
 * End of a rate request: BT_SOURCE_EVT_RATE with the rate the link runs now
 * (ok when it is the one asked for), and new LDAC links start at the
 * configured rate again.
 */
void bts_end_rate_request(uint32_t link_hz)
{
    uint32_t req = bts.rate_req;
    bts.rate_req = 0;
#if CODEC_LDAC_ENABLED
    codec_ldac_set_want_rate(bts.ldac_want_hz);
#endif
    bt_source_event_t evt = { .id = BT_SOURCE_EVT_RATE };
    evt.rate.requested_hz = req;
    evt.rate.rate_hz = link_hz;
    evt.rate.ok = link_hz == req;
    if (!evt.rate.ok) {
        ESP_LOGW(TAG, "rate request %" PRIu32 " Hz: the link runs at %" PRIu32 " Hz", req, link_hz);
    }
    bts_emit(&evt);
}

#if CODEC_LDAC_ENABLED || CODEC_AAC_ENABLED
/* The peer's EDR packet features for a codec's packet size choice; false while not known. */
static bool peer_edr(bool *edr3, bool *edr_5slot, uint16_t *max_bb)
{
#if CONFIG_BT_SOURCE_STANDIN
    if (STANDIN_ON()) {
        *edr3 = true;
        *edr_5slot = true;
        *max_bb = STANDIN_MAX_BB;
        return true;
    }
#endif
    return bts.peer_valid && bt_link_peer_edr(bts.peer, edr3, edr_5slot, max_bb);
}
#endif

/*
 * Encoder for the negotiated configuration. false: none could be opened for
 * it; *unusable then says whether the codec should be left for the next one
 * of the ranking on this link (the encoder or its packet plan failed), as
 * opposed to a configuration that no encoder of this build implements.
 */
bool bts_open_encoder(bool *unusable)
{
    *unusable = false;
    if (!bts.cfg_valid || bts.mtu == 0 || bt_probe_active()) {
        return false;   /* the capability probe opens links only to look at them */
    }
    if (bts.enc != NULL && memcmp(&bts.enc_mcc, &bts.cfg_mcc, sizeof(bts.cfg_mcc)) == 0) {
        return true;
    }
    bts_close_encoder();

    char hex[64];
    bts_mcc_hex(&bts.cfg_mcc, hex, sizeof(hex));
    const codec_ops_t *ops = codec_for_mcc(&bts.cfg_mcc);
    if (ops == NULL) {
        ESP_LOGE(TAG, "negotiated configuration has no encoder: %s", hex);
        return false;
    }
#if CODEC_LDAC_ENABLED
    if (ops != &codec_ldac_ops && codec_ldac_reserved_bytes() != 0) {
        /* Another codec on this link: its memory back before that encoder opens. */
        ESP_LOGI(TAG, "LDAC encoder block given back (%" PRIu32 " B): %s on this link", codec_ldac_reserved_bytes(),
                 ops->name);
        codec_ldac_reserve_release();
    }
#endif
    uint32_t cfg_rate = codec_cfg_rate(&bts.cfg_mcc);
    if (!codec_cfg_rate_usable(&bts.cfg_mcc, bts.rate)) {
        ESP_LOGE(TAG, "negotiated configuration %s is at %u Hz, the endpoints at %u Hz: not used", hex,
                 (unsigned)cfg_rate, (unsigned)bts.rate);
        return false;
    }
#if CODEC_LDAC_ENABLED
    if (ops == &codec_ldac_ops) {
        /* What the packet size choice needs of the link (codec_ldac_pkt_choose()). */
        codec_ldac_link_t lk;
        memset(&lk, 0, sizeof(lk));
        lk.known = peer_edr(&lk.peer_edr3, &lk.peer_edr_5slot, &lk.max_bb);
        codec_ldac_set_link(&lk);
    }
#endif
#if CODEC_AAC_ENABLED
    if (ops == &codec_aac_ops) {
        /* What the bit rate rule needs of the link (codec_aac_rate_choose()), and the stream's sample width. */
        codec_aac_link_t lk;
        memset(&lk, 0, sizeof(lk));
        lk.known = peer_edr(&lk.peer_edr3, &lk.peer_edr_5slot, &lk.max_bb);
        codec_aac_set_link(&lk);
        codec_aac_set_input_bits(bt_stream_enc_bits(ops, bts.pipe_bits));
    }
#endif
    codec_enc_t *enc = NULL;
    const size_t int_free0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const size_t tables0 = enc_tables_held(ops);
    esp_err_t err = ops->open(&bts.cfg_mcc, &enc);
    if (err == ESP_ERR_NO_MEM) {
        /* Once more after giving back what a finished stream still holds. */
        const size_t freed = bt_stream_pcm_release();
        if (freed != 0) {
            ESP_LOGW(TAG, "%s encoder: no memory; released the idle PCM buffer (%u B) and retrying", ops->name,
                     (unsigned)freed);
            err = ops->open(&bts.cfg_mcc, &enc);
        }
    }
    const size_t int_free1 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const size_t tables1 = enc_tables_held(ops);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s encoder open failed for %s: %s", ops->name, hex, esp_err_to_name(err));
        *unusable = true;
        return false;
    }
    uint16_t pmax = codec_payload_max(ops, bts.mtu);
    codec_plan_t plan;
    err = ops->packet_plan(enc, pmax, &plan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s packet plan failed for payload limit %u: %s", ops->name, pmax, esp_err_to_name(err));
        ops->close(enc);
        *unusable = true;
        return false;
    }

    uint8_t bitpool = 0;
    if (bts.cfg_mcc.type == ESP_A2D_MCT_SBC) {
        bitpool = bts.cfg_mcc.cie.sbc_info.max_bitpool;
        if (bitpool > codec_sbc_ops.local_caps->cie.sbc_info.max_bitpool) {
            bitpool = codec_sbc_ops.local_caps->cie.sbc_info.max_bitpool;
        }
    }
    uint8_t ceil = 0xff;
#if CODEC_LDAC_ENABLED
    if (ops == &codec_ldac_ops) {
        ceil = (uint8_t)codec_ldac_link_ceiling(enc);
    }
#endif

    /* Taken by the opening, without the table copies (counted on their own);
       other tasks allocate meanwhile, so this is an estimate. */
    size_t ctx = int_free0 > int_free1 ? int_free0 - int_free1 : 0;
    const size_t tables_taken = tables1 > tables0 ? tables1 - tables0 : 0;
    ctx = ctx > tables_taken ? ctx - tables_taken : 0;
    portENTER_CRITICAL(&bts.lock);
    bts.ops = ops;
    bts.enc = enc;
    bts.plan = plan;
    bts.enc_last.rate_hz = plan.rate_hz;
    bts.enc_last.frames = plan_frames_wanted(ops, &plan);
    bts.enc_last.ctx_bytes = ctx;
#if CODEC_LDAC_ENABLED
    bts.enc_last.ldac = ops == &codec_ldac_ops;
#else
    bts.enc_last.ldac = false;
#endif
    bts.enc_mcc = bts.cfg_mcc;
    bts.payload_max = pmax;
    bts.sbc_bitpool = bitpool;
    bts.ldac_ceil = ceil;
    portEXIT_CRITICAL(&bts.lock);

    char pat[96];
    size_t o = 0;
    pat[0] = '\0';
    for (unsigned i = 0; i < plan.len && o + 8 < sizeof(pat); i++) {
        o += (size_t)snprintf(pat + o, sizeof(pat) - o, "%s%u", i ? "," : "", plan.pattern[i]);
    }
    uint32_t us0 = (uint32_t)(((uint64_t)plan.pattern[0] * 1000000u) / plan.rate_hz);
    ESP_LOGI(TAG, "encoder %s (%s): %" PRIu32 " Hz, %u-bit input, audio_mtu %u, payload limit %u, "
                  "plan frames/packet [%s], max payload %u, max frames %u, %" PRIu32 " us per %u-frame packet",
             ops->name, hex, plan.rate_hz, bt_stream_enc_bits(ops, bts.pipe_bits), bts.mtu, pmax, pat,
             plan.max_payload, plan.max_frames, us0, plan.pattern[0]);
    if (bitpool) {
        ESP_LOGI(TAG, "SBC %s, %s, bitpool %u (configured range %u..%u), %" PRIu32 " kbit/s",
                 codec_sbc_cie_mode_name(bts.cfg_mcc.cie.sbc_info.ch_mode),
                 bts.cfg_mcc.cie.sbc_info.alloc_mthd == ESP_A2D_SBC_CIE_ALLOC_MTHD_SNR ? "snr" : "loudness", bitpool,
                 bts.cfg_mcc.cie.sbc_info.min_bitpool, bts.cfg_mcc.cie.sbc_info.max_bitpool,
                 codec_sbc_bitrate(&bts.cfg_mcc.cie.sbc_info, bitpool) / 1000u);
    }
#if CODEC_LDAC_ENABLED
    if (ops == &codec_ldac_ops) {
        uint32_t want = 0;
        const codec_ldac_mem_t mm = codec_ldac_last_mem(&want);
        static const char *const mm_names[] = { "none", "one internal block", "parts from the heap",
                                                "the block held between links" };
        if (mm == CODEC_LDAC_MEM_BLOCK || mm == CODEC_LDAC_MEM_RESERVED) {
            ESP_LOGI(TAG, "LDAC encoder memory: %s of %" PRIu32 " B", mm_names[mm], want);
        } else {
            ESP_LOGW(TAG, "LDAC encoder memory: %s; no internal block of %" PRIu32 " B (largest now %u B)",
                     mm_names[mm < sizeof(mm_names) / sizeof(mm_names[0]) ? mm : 0], want,
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        }
    }
#endif
    if (ceil != 0xff) {
        ESP_LOGI(TAG, "LDAC link ceiling: level %u (0 = HQ .. 4 = MQ)", ceil);
#if CODEC_LDAC_ENABLED
        /* The packet size HQ gets on this link and why, whatever level the stream starts at. */
        codec_ldac_link_t lk;
        memset(&lk, 0, sizeof(lk));
        lk.known = peer_edr(&lk.peer_edr3, &lk.peer_edr_5slot, &lk.max_bb);
        codec_ldac_pkt_reason_t why;
        uint16_t setting = codec_ldac_set_packet_octets(UINT16_MAX); /* reads the setting */
        uint16_t pkt_hq = codec_ldac_pkt_choose(CODEC_LDAC_LEVEL_HQ, pmax, &lk, setting, &why);
        uint16_t frames_hq = 0, payload_hq = 0;
        bool have_hq = codec_ldac_level_packet(enc, CODEC_LDAC_LEVEL_HQ, &frames_hq, &payload_hq);
        ESP_LOGI(TAG, "LDAC packets at HQ: %u frame octets (%s), %u PCM frames, payload %u; payload limit %u, "
                      "peer %s, largest baseband payload %u",
                 pkt_hq, codec_ldac_pkt_reason_name(why), have_hq ? frames_hq : 0u, have_hq ? payload_hq : 0u, pmax,
                 !lk.known ? "features unknown"
                 : lk.peer_edr3 ? (lk.peer_edr_5slot ? "3M 5slotEDR" : "3M no-5slotEDR")
                                : (lk.peer_edr_5slot ? "no-3M 5slotEDR" : "no-3M no-5slotEDR"),
                 lk.max_bb);
#endif
    }
#if CODEC_AAC_ENABLED
    codec_aac_rate_t ar;
    if (ops == &codec_aac_ops && codec_aac_rate_in_force(enc, &ar)) {
        codec_aac_mem_t am;
        bool mem = codec_aac_mem(enc, &am);
        ESP_LOGI(TAG, "AAC %s: average %" PRIu32 " bit/s, ceiling %" PRIu32 " bit/s, access units up to %u octets, "
                      "carrier %s, limited by %s; working state %s, tables %s",
                 bts.cfg_mcc.cie.m24_info.vbr ? "average rate" : "constant rate", ar.avg_bps, ar.peak_bps, ar.au_max,
                 ar.carrier == CODEC_AAC_CARRIER_3DH5   ? "3-DH5"
                 : ar.carrier == CODEC_AAC_CARRIER_2DH5 ? "2-DH5"
                                                        : "any",
                 codec_aac_rate_reason_name(ar.why),
                 !mem          ? "?"
                 : am.w_in_area ? "in the work area"
                 : am.w_internal ? "internal heap"
                 : am.w_short    ? "external RAM (internal RAM short)"
                                 : "external RAM",
                 !mem ? "?" : am.t_internal ? "internal" : "external");
    }
#endif
#if CONFIG_BT_SOURCE_LINK_POLICY
    bts_lp.next_second_us = 0;   /* radio facts of the new encoder at the next tick */
#endif
    if (bts.enc_rate_last != 0 && plan.rate_hz != bts.enc_rate_last) {
        bts.rate_switches++;
    }
    bts.enc_rate_last = plan.rate_hz;
    emit_codec_evt(plan.pattern[0]);
    if (bts.rate_req != 0) {
        bts_end_rate_request(plan.rate_hz);
    }
    return true;
}

/*
 * Before every stream start: the level a codec with levels starts at, then
 * fresh encoder state. false: the encoder is unusable (closed).
 */
bool bts_prepare_encoder_for_stream(void)
{
    if (bts.ops->renew == NULL) {
        return true;
    }
#if CODEC_LDAC_ENABLED
    if (bts.ops->set_level != NULL) {
        bts.ops->set_level(bts.enc, bts_ldac_wanted_level());
    }
#endif
#if CODEC_AAC_ENABLED
    if (bts.ops == &codec_aac_ops) {
        codec_aac_set_input_bits(bt_stream_enc_bits(bts.ops, bts.pipe_bits));
    }
#endif
    esp_err_t err = bts.ops->renew(bts.enc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s encoder renew failed: %s", bts.ops->name, esp_err_to_name(err));
        bts.link_skip |= bts_id_bit(bts_id_of_ops(bts.ops));
        bts_close_encoder();
        return false;
    }
    return true;
}

void bts_start_stream_task(void)
{
    bt_stream_params_t sp = {
        .ops = bts.ops,
        .enc = bts.enc,
        .plan = bts.plan,
        .conn = bts.conn,
#if CONFIG_BT_SOURCE_STANDIN
        .standin = STANDIN_ON(),
#endif
    };
    bt_stream_start(&sp);
    coex_hint(true);
    bts_disc_list_end(BT_DISC_WHY_INTERRUPTED, true);   /* the inquiry would take air time from the stream */
#if CONFIG_BT_SOURCE_STANDIN
    bts_stream_scan(!sp.standin);   /* a stand-in stream has no link: stay connectable */
#else
    bts_stream_scan(true);
#endif
}

/* Codecs with levels: the codec event again when the frames per packet follow the level of a running stream. */
void bts_follow_fpp(int64_t now)
{
    if (bts.ops != NULL && bts.ops->levels != NULL) {
        unsigned fpp = bt_stream_cur_fpp();
        if (fpp != 0 && fpp != bts.evt_fpp && now - bts.evt_at_us >= (int64_t)CODEC_EVT_MIN_MS * 1000) {
            emit_codec_evt(fpp);
        }
    }
}

/*
 * A new pipe (bt_source task). The stream task is stopped first, so it no
 * longer reads the old pipe when the caller frees it, and restarts at once
 * with the new pipe (a new sample width only changes what the encoder is
 * fed). The pipe's rate changes nothing on the link: a pipe at another
 * rate than the link's is sent as silence until it runs at the link's rate
 * (bt_stream.c); the base rate has its own call, bts_set_base_rate().
 */
void bts_set_pipe(audio_pipe_t *pipe)
{
    bool was_running = bt_stream_running();
    bts_stop_stream_task();
    bt_stream_set_pipe(pipe);
    uint32_t rate = pipe != NULL ? audio_pipe_rate(pipe) : bts.rate;
    portENTER_CRITICAL(&bts.lock);
    bts.pipe_bits = pipe != NULL ? audio_pipe_bits(pipe) : 16;
    portEXIT_CRITICAL(&bts.lock);
    if (was_running && bts.media == MEDIA_STARTED && bts.enc != NULL && bts.want_stream && !bts.switch_pending) {
        if (bts_prepare_encoder_for_stream()) {
            bts_start_stream_task();
        } else {
            bts_apply_pref_on_link();
            if (bts.m == M_CONNECTED && bts.media == MEDIA_STARTED) {
                bts_request_media_suspend();
            }
        }
    }
    ESP_LOGI(TAG, "pipe replaced: %" PRIu32 " Hz, %u-bit", rate, bts.pipe_bits);
}

/* A new base rate: new endpoints, which the stack takes only without a link. */
void bts_set_base_rate(uint32_t rate)
{
    if (rate == bts.rate) {
        return;
    }
    ESP_LOGI(TAG, "base rate now %" PRIu32 " Hz (was %" PRIu32 " Hz)", rate, bts.rate);
    portENTER_CRITICAL(&bts.lock);
    bts.rate = rate;
    portEXIT_CRITICAL(&bts.lock);
    bts_forget_caps("new sampling rate");
    bts.seps_dirty = true;
    if (bts.m == M_CONNECTED) {
        ESP_LOGI(TAG, "reconnecting with endpoints at %" PRIu32 " Hz", rate);
        bts_reconnect_now();
    }
}

#if CODEC_LDAC_ENABLED
/* LDAC rate bits the speaker has; all four when nothing is known of it. */
static uint8_t peer_ldac_sf(void)
{
    const codec_peer_caps_t *caps = bts.peer_valid ? bts_caps_of(bts.peer) : NULL;
    if (caps != NULL && (caps->has & CODEC_ID_BIT(CODEC_ID_LDAC))) {
        return codec_rate_mask_to_ldac(codec_rate_mask_from_ldac(caps->ldac_value[0]));
    }
    return codec_rate_mask_to_ldac(CODEC_RATE_BITS_ALL);
}
#endif

/*
 * The LDAC endpoint rates waiting to be applied, at a moment without a link
 * (the stack reads the capability during a link). The endpoints are
 * registered again before the next page.
 */
void bts_apply_ldac_rates_now(void)
{
#if CODEC_LDAC_ENABLED
    if (!bts.ldac_rates_pending) {
        return;
    }
    codec_ldac_set_local_rates(bts.ldac_sf, bts.ldac_want_hz);
    bts.ldac_rates_pending = false;
    bts.seps_dirty = true;
    ESP_LOGI(TAG, "LDAC endpoint rates 0x%02x (at %" PRIu32 " Hz: 0x%02x), new links start at %" PRIu32 " Hz",
             bts.ldac_sf, bts.rate, codec_ldac_local_rates(bts.rate), bts.ldac_want_hz);
#endif
}

void bts_apply_ldac_rates_if_idle(void)
{
    if (bts.m != M_CONNECTED && bts.m != M_PAGING && bts.m != M_DISCONNECTING) {
        bts_apply_ldac_rates_now();
    }
}

void bts_set_ldac_rates(uint8_t sf, uint32_t want_hz)
{
#if CODEC_LDAC_ENABLED
    bool same = sf == bts.ldac_sf && want_hz == bts.ldac_want_hz;
    bts.ldac_sf = sf;
    bts.ldac_want_hz = want_hz;
    if (same) {
        return;
    }
    if (bts.rate_req == 0) {
        codec_ldac_set_want_rate(want_hz);   /* the capability itself waits for a moment without a link */
    }
    bts.ldac_rates_pending = true;
    if (bts.m == M_CONNECTED && bts.ops == &codec_ldac_ops) {
        /* The rates this speaker can run change only if the common rates do. */
        uint8_t peer = peer_ldac_sf();
        uint8_t now = (uint8_t)(codec_ldac_local_rates(bts.rate) & peer);
        uint8_t next = (uint8_t)(codec_ldac_endpoint_rates(sf, bts.rate) & peer);
        if (now != next) {
            ESP_LOGI(TAG, "LDAC endpoint rates change for this speaker (0x%02x -> 0x%02x); reconnecting", now, next);
            bts_reconnect_now();
            return;
        }
        ESP_LOGI(TAG, "LDAC endpoint rates: no change for this speaker; applied at the next disconnect");
        return;
    }
    bts_apply_ldac_rates_if_idle();
#else
    (void)sf;
    (void)want_hz;
#endif
}

/*
 * Rate request: the same codec (LDAC) at another rate on the live link,
 * through the codec switch path. Ends in BT_SOURCE_EVT_RATE: at once when
 * refused or already at the rate, else when the next encoder opens (in
 * place, or after the reconnect a refused reconfiguration leads to), or
 * after RATE_REQ_TIMEOUT_MS.
 */
void bts_request_rate(uint32_t hz)
{
    /* 0 while no link runs (for example a reconnect in progress): not a refusal of the rate. */
    uint32_t cur = bts.cfg_valid && (bts.m == M_CONNECTED || STANDIN_ON()) ? codec_cfg_rate(&bts.cfg_mcc) : 0;
    if (bts.rate_req != 0) {
        ESP_LOGW(TAG, "rate request %" PRIu32 " Hz: another one (%" PRIu32 " Hz) is in progress", hz, bts.rate_req);
        bt_source_event_t evt = { .id = BT_SOURCE_EVT_RATE };
        evt.rate.requested_hz = hz;
        evt.rate.rate_hz = cur;
        evt.rate.ok = false;
        bts_emit(&evt);
        return;
    }
    bts.rate_req = hz;
    bts.rate_req_until_us = bts_now_us() + (int64_t)RATE_REQ_TIMEOUT_MS * 1000;
    if (bt_probe_active()) {
        ESP_LOGW(TAG, "rate request %" PRIu32 " Hz: refused while the capability probe runs", hz);
        bts_end_rate_request(cur);
        return;
    }
    if ((bts.m == M_CONNECTED || STANDIN_ON()) && bts.enc != NULL && cur == hz) {
        bts_end_rate_request(cur);
        return;
    }
    bool ok = false;
#if CODEC_LDAC_ENABLED
    const codec_peer_caps_t *caps = bts_caps_of(bts.peer);
    if (bts.m == M_CONNECTED && bts.cfg_valid && codec_for_mcc(&bts.cfg_mcc) == &codec_ldac_ops && !bts.switch_pending &&
        !bts.reconfig_pending && caps != NULL && (caps->has & CODEC_ID_BIT(CODEC_ID_LDAC))) {
        esp_a2d_mcc_t peer;
        codec_ldac_peer_mcc(caps->ldac_value, &peer);
        ok = codec_switch_cfg(&codec_ldac_ops, hz, &peer, &bts.switch_mcc);
    }
#endif
#if CODEC_AAC_ENABLED
    const codec_peer_caps_t *acaps = bts_caps_of(bts.peer);
    if (!ok && bts.m == M_CONNECTED && bts.cfg_valid && codec_for_mcc(&bts.cfg_mcc) == &codec_aac_ops && !bts.switch_pending &&
        !bts.reconfig_pending && acaps != NULL && (acaps->has & CODEC_ID_BIT(CODEC_ID_AAC))) {
        esp_a2d_mcc_t peer;
        codec_aac_peer_mcc(acaps->aac_value, &peer);
        ok = codec_switch_cfg(&codec_aac_ops, hz, &peer, &bts.switch_mcc);
    }
#endif
    if (!ok) {
        ESP_LOGW(TAG, "rate request %" PRIu32 " Hz: not possible on this link", hz);
        bts_end_rate_request(cur);
        return;
    }
#if CODEC_LDAC_ENABLED
    codec_ldac_set_want_rate(hz);   /* a reconnect instead of the reconfiguration lands there too */
#endif
    ESP_LOGI(TAG, "link rate %" PRIu32 " -> %" PRIu32 " Hz", cur, hz);
    bts.switch_pending = true;
    if (bts.media == MEDIA_STARTED || bts.media == MEDIA_STARTING) {
        bts_request_media_suspend();
    } else if (bts.media == MEDIA_IDLE) {
        bts_do_codec_switch();
    }
}

bool bt_source_has_ldac(void)
{
    return CODEC_LDAC_ENABLED;
}

bool bt_source_has_aac(void)
{
    return CODEC_AAC_ENABLED;
}

esp_err_t bt_source_set_aac_bitrate(uint32_t bps)
{
#if CODEC_AAC_ENABLED
    if (bps != 0 && (bps < CODEC_AAC_BR_MIN || bps > CODEC_AAC_BR_DEFAULT)) {
        return ESP_ERR_INVALID_ARG;
    }
    codec_aac_set_bitrate(bps);
    return ESP_OK;
#else
    (void)bps;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t bt_source_set_aac_diag(int carrier, int tables_internal)
{
#if CODEC_AAC_ENABLED
    if (carrier > (int)CODEC_AAC_CARRIER_ANY) {
        return ESP_ERR_INVALID_ARG;
    }
    if (carrier >= 0) {
        codec_aac_set_carrier((codec_aac_carrier_t)carrier);
    }
    if (tables_internal >= 0) {
        codec_aac_set_tables_internal(tables_internal != 0);
    }
    return ESP_OK;
#else
    (void)carrier;
    (void)tables_internal;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

#if CODEC_LDAC_ENABLED
/* Tell a running LDAC encoder the level wanted now (bt_source task). */
static esp_err_t post_ldac_level(void)
{
    return bts.q != NULL ? bts_post_simple(MSG_LDAC_LEVEL, 0, false) : ESP_OK;
}
#endif

esp_err_t bt_source_set_ldac_quality(bt_source_ldac_quality_t q)
{
#if CODEC_LDAC_ENABLED
    codec_ldac_quality_t cq;
    switch (q) {
    case BT_SOURCE_LDAC_Q_AUTO: cq = CODEC_LDAC_Q_AUTO; break;
    case BT_SOURCE_LDAC_Q_HQ:   cq = CODEC_LDAC_Q_HQ; break;
    case BT_SOURCE_LDAC_Q_SQ:   cq = CODEC_LDAC_Q_SQ; break;
    case BT_SOURCE_LDAC_Q_MQ:   cq = CODEC_LDAC_Q_MQ; break;
    default:
        return ESP_ERR_INVALID_ARG;
    }
    s_ldac_q = q;
    codec_ldac_set_quality(cq);
    return post_ldac_level();
#else
    (void)q;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t bt_source_ldac_hold_level(int level)
{
#if CODEC_LDAC_ENABLED
    if (level >= (int)CODEC_LDAC_LEVELS) {
        return ESP_ERR_INVALID_ARG;
    }
    s_ldac_hold = level < 0 ? -1 : level;
    return post_ldac_level();
#else
    (void)level;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

#if CONFIG_BT_SOURCE_LINK_POLICY
esp_err_t bt_source_set_ldac_limit(uint8_t level, uint8_t reason)
{
#if CODEC_LDAC_ENABLED
    if (level >= CODEC_LDAC_LEVELS) {
        return ESP_ERR_INVALID_ARG;
    }
    bool changed = bts_ldac_limit != level;
    bts_ldac_limit_reason = reason;
    bts_ldac_limit = level;
    return changed ? post_ldac_level() : ESP_OK;
#else
    (void)level;
    (void)reason;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}
#endif

size_t bt_source_internal_need(uint32_t rate_hz, size_t *block)
{
    bt_enc_mem_t mem = { 0 };
    const codec_ops_t *ops;
    uint32_t frames_now = 0;
    portENTER_CRITICAL(&bts.lock);
    ops = bts.ops;
    mem.open = bts.ops != NULL && bts.enc != NULL;
    mem.rate_hz = bts.enc_last.rate_hz;
    mem.max_frames = bts.enc_last.frames;
    mem.ctx_bytes = bts.enc_last.ctx_bytes;
    mem.frame_bytes = audio_pipe_frame_bytes_for(bts.pipe_bits);
    const bool ldac = bts.enc_last.ldac;
    portEXIT_CRITICAL(&bts.lock);
    if (mem.open) {
        frames_now = plan_frames_wanted(ops, &bts.plan);
        if (frames_now != 0) {
            mem.max_frames = frames_now;
        }
    }
    mem.pcm_internal = true;
    mem.pcm_held = bt_stream_pcm_internal();
    size_t tables = 0;
#if CODEC_LDAC_ENABLED
    if (ldac) {
        mem.tables_held = codec_ldac_tables_held();
        tables = codec_ldac_tables_bytes(rate_hz);
    }
#endif
    (void)ldac;
    bt_enc_mem_need_t need = bt_enc_mem_extra(&mem, rate_hz, tables);
    if (block != NULL) {
        *block = need.block;
    }
    return need.bytes;
}
