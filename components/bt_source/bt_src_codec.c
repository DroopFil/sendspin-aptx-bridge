/*
 * Codec selection: the preference's ranking, the stream endpoints, the
 * codec of a live link (bts_apply_pref_on_link()) and the speaker's stored
 * codec record.
 *
 * Part of the bt_source task (bt_source.c); shared state in bt_source_int.h.
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_a2dp_api.h"
#include "esp_log.h"

#include "codec_sbc_tune.h"
#include "bt_source_int.h"

static const char *TAG = "bt_source";

/* Stored values and the codec layer's values are the same (append only). */
_Static_assert((int)BT_SOURCE_CODEC_PREF_AUTO == (int)CODEC_PREF_AUTO &&
               (int)BT_SOURCE_CODEC_PREF_APTX == (int)CODEC_PREF_APTX &&
               (int)BT_SOURCE_CODEC_PREF_SBC == (int)CODEC_PREF_SBC &&
               (int)BT_SOURCE_CODEC_PREF_APTX_HD == (int)CODEC_PREF_APTX_HD &&
               (int)BT_SOURCE_CODEC_PREF_LDAC == (int)CODEC_PREF_LDAC,
               "bt_source_codec_pref_t and codec_pref_t differ");

void bts_mcc_hex(const esp_a2d_mcc_t *mcc, char *out, size_t cap)
{
    const uint8_t *b = (const uint8_t *)mcc;
    size_t len = 1 + ESP_A2D_CIE_LEN_SBC;
    if (mcc->type == ESP_A2D_MCT_NON_A2DP) {
        uint8_t vl = mcc->cie.vendor_info.value_len;
        if (vl > ESP_A2D_CIE_VENDOR_VALUE_LEN_MAX) {
            vl = ESP_A2D_CIE_VENDOR_VALUE_LEN_MAX;
        }
        len = 1 + 7 + vl;
    } else if (mcc->type == ESP_A2D_MCT_M24) {
        len = 1 + ESP_A2D_CIE_LEN_M24;
    } else if (mcc->type == ESP_A2D_MCT_ATRAC) {
        len = 1 + ESP_A2D_CIE_LEN_ATRAC;
    }
    size_t o = 0;
    out[0] = '\0';
    for (size_t i = 0; i < len && o + 4 < cap; i++) {
        o += (size_t)snprintf(out + o, cap - o, "%s%02X", i ? " " : "", b[i]);
    }
}

bt_source_codec_t bts_codec_of_ops(const codec_ops_t *ops)
{
    if (ops == NULL) {
        return BT_SOURCE_CODEC_NONE;
    }
    if (ops == &codec_aptx_ops) {
        return BT_SOURCE_CODEC_APTX;
    }
#if CODEC_APTX_HD_ENABLED
    if (ops == &codec_aptx_hd_ops) {
        return BT_SOURCE_CODEC_APTX_HD;
    }
#endif
#if CODEC_LDAC_ENABLED
    if (ops == &codec_ldac_ops) {
        return BT_SOURCE_CODEC_LDAC;
    }
#endif
#if CODEC_AAC_ENABLED
    if (ops == &codec_aac_ops) {
        return BT_SOURCE_CODEC_AAC;
    }
#endif
    if (ops == &codec_sbc_ops) {
        return BT_SOURCE_CODEC_SBC;
    }
    return BT_SOURCE_CODEC_NONE;
}

codec_id_t bts_id_of_ops(const codec_ops_t *ops)
{
    for (unsigned id = 0; id < CODEC_ID_COUNT; id++) {
        if (ops != NULL && codec_ops_of_id((codec_id_t)id) == ops) {
            return (codec_id_t)id;
        }
    }
    return CODEC_ID_COUNT;
}

uint8_t bts_id_bit(codec_id_t id)
{
    return id < CODEC_ID_COUNT ? CODEC_ID_BIT(id) : 0;
}

bt_source_codec_t bts_codec_of(const esp_a2d_mcc_t *mcc)
{
    return bts_codec_of_ops(codec_for_mcc(mcc));
}

/*
 * The vendor codecs a preference allows in this build, best first; SBC is
 * always the last resort and not listed. Returns the count.
 */
static unsigned pref_ranking(bt_source_codec_pref_t pref, codec_id_t out[CODEC_ID_COUNT])
{
    return codec_pref_ranking((unsigned)pref, AUTO_LDAC_RANK, out);
}

/* What is known of the speaker at addr, at the current rate; NULL: nothing. */
const codec_peer_caps_t *bts_caps_of(const uint8_t addr[6])
{
    return bts.rec_valid && codec_caps_record_valid(&bts.rec, addr, bts.rate) ? &bts.rec.caps : NULL;
}

/* Codecs of the endpoints registered (those the current link was opened with). */
uint8_t bts_offered_mask(void)
{
    uint8_t mask = 0;
    for (unsigned i = 0; i < ESP_A2D_MAX_SEPS; i++) {
        if (bts.seps[i] != NULL) {
            mask |= bts_id_bit(bts_id_of_ops(codec_for_mcc(bts.seps[i])));
        }
    }
    return mask;
}

void bts_forget_caps(const char *why)
{
    bool had = bts.rec_valid;
    portENTER_CRITICAL(&bts.lock);
    bts.rec_valid = false;
    memset(&bts.rec, 0, sizeof(bts.rec));
    portEXIT_CRITICAL(&bts.lock);
    bts.probe_tried = 0;
    bt_nvs_forget_caps();
    if (had) {
        ESP_LOGI(TAG, "speaker's codec record cleared (%s)", why);
    }
}

/* The single-valued SBC configuration we ask for when switching a live link to SBC. */
static void sbc_pref_mcc(esp_a2d_mcc_t *mcc)
{
    memset(mcc, 0, sizeof(*mcc));
    mcc->type = ESP_A2D_MCT_SBC;
    mcc->cie.sbc_info.samp_freq = bts.rate == CODEC_RATE_48K ? ESP_A2D_SBC_CIE_SF_48K : ESP_A2D_SBC_CIE_SF_44K;
    mcc->cie.sbc_info.ch_mode = ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO;
    mcc->cie.sbc_info.block_len = ESP_A2D_SBC_CIE_BLOCK_LEN_16;
    mcc->cie.sbc_info.num_subbands = ESP_A2D_SBC_CIE_NUM_SUBBANDS_8;
    mcc->cie.sbc_info.alloc_mthd = ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS;
    mcc->cie.sbc_info.min_bitpool = codec_sbc_ops.local_caps->cie.sbc_info.min_bitpool;
    mcc->cie.sbc_info.max_bitpool = codec_sbc_ops.local_caps->cie.sbc_info.max_bitpool;
}

/*
 * The configuration the SBC settings ask for on the running SBC link, into
 * mcc; false when there is nothing to change: the settings are the default
 * (the stack's own choice stays, as without them), the speaker's capability
 * is not known yet, this link was already reconfigured once (no second try,
 * whatever the speaker made of it), or the speaker refused it before.
 */
static bool sbc_tune_mcc(esp_a2d_mcc_t *mcc)
{
    if (codec_sbc_tune_is_default(&bts.sbc_tune) || bts.cfg_mcc.type != ESP_A2D_MCT_SBC || !bts.sbc_peer_valid ||
        bts.sbc_tune_tried || bts.sbc_tune_refused) {
        return false;
    }
    esp_a2d_cie_sbc_t want;
    unsigned r = codec_sbc_tune_want(&bts.cfg_mcc.cie.sbc_info, &bts.sbc_peer, &bts.sbc_tune, &want);
    if (r & CODEC_SBC_TUNE_MODE_FB) {
        ESP_LOGW(TAG, "SBC: the speaker does not list %s; joint stereo", codec_sbc_mode_name(bts.sbc_tune.mode));
    }
    if (r & CODEC_SBC_TUNE_ALLOC_FB) {
        ESP_LOGW(TAG, "SBC: the speaker does not list SNR allocation; loudness");
    }
    if (r & CODEC_SBC_TUNE_BP_RAISED) {
        ESP_LOGW(TAG, "SBC: bitpool limit %u is below the speaker's minimum %u; %u", bts.sbc_tune.bp_max,
                 want.min_bitpool, want.max_bitpool);
    }
    bts.sbc_tune_tried = true;
    if (!(r & CODEC_SBC_TUNE_CHANGED)) {
        return false;
    }
    memset(mcc, 0, sizeof(*mcc));
    mcc->type = ESP_A2D_MCT_SBC;
    mcc->cie.sbc_info = want;
    bts.sbc_tune_inflight = true;
    ESP_LOGI(TAG, "SBC settings: asking for %s, %s, bitpool %u..%u", codec_sbc_cie_mode_name(want.ch_mode),
             want.alloc_mthd == ESP_A2D_SBC_CIE_ALLOC_MTHD_SNR ? "snr" : "loudness", want.min_bitpool,
             want.max_bitpool);
    return true;
}

/* --- endpoints ---------------------------------------------------------------------- */

/*
 * Endpoint set for a preference and the speaker to connect to: the vendor
 * codecs codec_select_endpoints() picks from the ranking and what is known
 * of the speaker, best first on the lowest SEIDs, SBC on all others. The
 * highest SEID always carries SBC, so A2DP's mandatory SBC endpoint is
 * there whatever the preference.
 */
static void seps_for_pref(bt_source_codec_pref_t pref, const esp_a2d_mcc_t *out[ESP_A2D_MAX_SEPS])
{
    codec_id_t rank[CODEC_ID_COUNT], sel[CODEC_ID_COUNT];
    unsigned n = pref_ranking(pref, rank);
    uint8_t a[6];
    const codec_peer_caps_t *caps = bts_current_target(a) ? bts_caps_of(a) : NULL;
    unsigned k = codec_select_endpoints(rank, n, caps, ESP_A2D_MAX_SEPS - 1, sel, NULL);
    codec_id_t ids[ESP_A2D_MAX_SEPS];
    for (unsigned i = 0; i < ESP_A2D_MAX_SEPS; i++) {
        ids[i] = i < k ? sel[i] : CODEC_ID_SBC;
    }
    if (bt_probe_seps(ids, bts.rate, out)) {
        return;   /* the capability probe's set */
    }
    for (unsigned i = 0; i < ESP_A2D_MAX_SEPS; i++) {
        const codec_ops_t *ops = codec_ops_of_id(ids[i]);
        out[i] = codec_local_caps(ops != NULL ? ops : &codec_sbc_ops, bts.rate);
    }
}

static const char *caps_name(const esp_a2d_mcc_t *caps)
{
    return bt_source_codec_name(bts_codec_of(caps));
}

void bts_register_seps(void)
{
    const esp_a2d_mcc_t *want[ESP_A2D_MAX_SEPS];
    seps_for_pref(bts.pref, want);
    /*
     * The SBC endpoints first, highest SEID first, then the others: the
     * stack refuses a registration that would replace the last SBC
     * endpoint, and the set before may have had SBC on other SEIDs only
     * (the normal sets keep SBC on the highest SEIDs; a probe set may put
     * it anywhere).
     */
    int done = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = ESP_A2D_MAX_SEPS - 1; i >= 0; i--) {
            if ((want[i]->type == ESP_A2D_MCT_SBC) != (pass == 0)) {
                continue;
            }
            esp_err_t e = esp_a2d_source_register_stream_endpoint((uint8_t)i, want[i]);
            if (e != ESP_OK) {
                ESP_LOGE(TAG, "endpoint registration SEID %d not accepted: %s", i, esp_err_to_name(e));
                bts.seps_pending = done;
                bts.seps_dirty = true;
                return;
            }
            done++;
        }
    }
    bts.seps_pending = ESP_A2D_MAX_SEPS;
    memcpy(bts.seps, want, sizeof(bts.seps));
    bt_probe_registered();
    char txt[64];
    size_t o = 0;
    txt[0] = '\0';
    for (unsigned i = 0; i < ESP_A2D_MAX_SEPS && o + 16 < sizeof(txt); i++) {
        o += (size_t)snprintf(txt + o, sizeof(txt) - o, "%sSEID %u %s", i ? ", " : "", i, caps_name(want[i]));
    }
    ESP_LOGI(TAG, "registering endpoints at %" PRIu32 " Hz: %s", bts.rate, txt);
}

/* Whether the registered endpoints are the set of the preference and the speaker (auto and aptxhd share one). */
bool bts_seps_match_pref(void)
{
    const esp_a2d_mcc_t *want[ESP_A2D_MAX_SEPS];
    seps_for_pref(bts.pref, want);
    return memcmp(want, bts.seps, sizeof(want)) == 0;
}

void bts_do_codec_switch(void)
{
    bts.switch_pending = false;
    char hex[64];
    bts_mcc_hex(&bts.switch_mcc, hex, sizeof(hex));
    esp_err_t err = esp_a2d_source_set_pref_mcc(bts.conn, &bts.switch_mcc);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "set_pref_mcc(%s) failed: %s; reconnecting instead", hex, esp_err_to_name(err));
        bts.fast_retry = true;
        esp_a2d_source_disconnect_by_handle(bts.conn);
        bts.m = M_DISCONNECTING;
        return;
    }
    bts.reconfig_pending = true;
    ESP_LOGI(TAG, "reconfiguring the link to %s", hex);
}

/*
 * Bring the running link in line with the preference: the best codec of the
 * preference's ranking the speaker has, else SBC (codec_link_target()). A
 * codec the link cannot reach (its endpoint was not registered, or the
 * speaker's endpoints were never reported for it) is reached by one
 * reconnect with the next endpoint selection; a link we opened waits for the
 * speaker's report first (CAPS_WAIT_MS).
 */
void bts_apply_pref_on_link(void)
{
    if (bts.m != M_CONNECTED || !bts.cfg_valid || bt_probe_active()) {
        return;
    }
    codec_id_t rank[CODEC_ID_COUNT];
    unsigned n = pref_ranking(bts.pref, rank);
    const codec_peer_caps_t *caps = bts_caps_of(bts.peer);
    uint8_t offered = bts_offered_mask();
    codec_id_t cur = bts_id_of_ops(codec_for_mcc(&bts.cfg_mcc));
    codec_id_t target;
    bts.probe_waiting = false;
    for (;;) {
        codec_id_t again;
        target = codec_link_target(rank, n, caps, offered, cur, bts.link_skip, bts.probe_tried, &again);
        if (again != CODEC_ID_COUNT) {
            if (!bts.link_reported && bts_now_us() < bts.caps_wait_until_us) {
                bts.probe_waiting = true;
                return;   /* tick() asks again when the report is in or the wait is over */
            }
            ESP_LOGI(TAG, "%s %s; reconnecting", codec_ops_of_id(again)->name,
                     (offered & bts_id_bit(again)) ? "not reported by the speaker on this link"
                                               : "wanted on a link opened without it");
            bts.probe_tried |= bts_id_bit(again);
            bts_reconnect_now();
            return;
        }
        if (target == cur) {
            if (cur == CODEC_ID_SBC && sbc_tune_mcc(&bts.switch_mcc)) {
                break;
            }
            return;
        }
        if (target == CODEC_ID_SBC) {
            sbc_pref_mcc(&bts.switch_mcc);
            break;
        }
        const esp_a2d_mcc_t *peer = NULL;
#if CODEC_AAC_ENABLED
        esp_a2d_mcc_t aac_peer;
        if (target == CODEC_ID_AAC && caps != NULL && (caps->has & CODEC_ID_BIT(CODEC_ID_AAC))) {
            codec_aac_peer_mcc(caps->aac_value, &aac_peer);
            peer = &aac_peer;
        }
#endif
#if CODEC_LDAC_ENABLED
        esp_a2d_mcc_t ldac_peer;
        if (target == CODEC_ID_LDAC && caps != NULL && (caps->has & CODEC_ID_BIT(CODEC_ID_LDAC))) {
            codec_ldac_peer_mcc(caps->ldac_value, &ldac_peer);
            peer = &ldac_peer;
        }
#endif
#if CODEC_LDAC_ENABLED
        /* LDAC at the rate new LDAC links start at, when the speaker has it. */
        if (target == CODEC_ID_LDAC && bts.ldac_want_hz != 0 && bts.ldac_want_hz != bts.rate &&
            codec_switch_cfg(codec_ops_of_id(target), bts.ldac_want_hz, peer, &bts.switch_mcc)) {
            break;
        }
#endif
        if (codec_switch_cfg(codec_ops_of_id(target), bts.rate, peer, &bts.switch_mcc)) {
            break;
        }
        ESP_LOGW(TAG, "no %s configuration for this speaker at %" PRIu32 " Hz; next codec",
                 codec_ops_of_id(target)->name, bts.rate);
        bts.link_skip |= bts_id_bit(target);
    }
    bts.switch_pending = true;
    if (bts.media == MEDIA_STARTED || bts.media == MEDIA_STARTING) {
        bts_request_media_suspend();
    } else if (bts.media == MEDIA_IDLE) {
        bts_do_codec_switch();
    }
}

/*
 * The speaker reported its endpoints for the link being opened: the vendor
 * codecs whose endpoint we registered are now known (present and usable at
 * our rate, or absent); what earlier links showed of the others is kept.
 */
void bts_note_sink_caps(const msg_t *msg)
{
    bts.link_reported = true;
    if (bt_probe_active()) {
        /* A probe link's endpoint set is not the normal one: nothing is learned from it. */
        bt_probe_report(msg->caps.n_eps);
        return;
    }
    if (!bts.peer_valid) {
        return;
    }
    uint8_t registered = (uint8_t)(bts_offered_mask() & ~CODEC_ID_BIT(CODEC_ID_SBC));
    if (bts.link_incoming) {
        /*
         * On a link the speaker opened and configured itself, the stack
         * runs no discovery: the report holds only the endpoint the speaker
         * chose. It shows what is present, never what is absent.
         */
        registered &= msg->caps.reported;
    }
    codec_caps_record_t rec = bts.rec;
    bool fresh = bts_caps_of(bts.peer) == NULL;
    if (fresh) {
        codec_caps_record_init(&rec, bts.peer, bts.rate);
    }
    bool changed = codec_peer_caps_note(&rec.caps, registered, msg->caps.reported, msg->caps.ldac_value);
#if CODEC_AAC_ENABLED
    /* A link the speaker configured itself shows only its chosen endpoint: absence is not learned there. */
    if (msg->caps.aac_present || !bts.link_incoming) {
        changed = codec_peer_caps_note_aac(&rec.caps, msg->caps.aac_present ? msg->caps.aac_value : NULL, bts.rate) ||
                  changed;
    }
#endif
    if (!fresh && !changed) {
        return;
    }
    portENTER_CRITICAL(&bts.lock);
    bts.rec = rec;
    bts.rec_valid = true;
    portEXIT_CRITICAL(&bts.lock);
    bt_nvs_store_caps(&rec);
    ESP_LOGI(TAG, "speaker's codecs at %" PRIu32 " Hz: probed 0x%02x, present 0x%02x (bits: 1 aptX, 2 aptX HD, "
                  "3 LDAC, 4 AAC)", bts.rate, rec.caps.probed, rec.caps.has);
}

#if CONFIG_BT_SOURCE_CAPPROBE
unsigned bt_source_probe_ranking(codec_id_t out[CODEC_ID_COUNT])
{
    return pref_ranking(bts.pref, out);
}
#endif

unsigned bt_source_pref_ranking(bt_source_codec_t out[], unsigned max)
{
    codec_id_t ids[CODEC_ID_COUNT];
    const unsigned n = pref_ranking(bts.pref, ids);
    unsigned k = 0;
    for (unsigned i = 0; i < n && k < max; i++) {
        bt_source_codec_t c = bts_codec_of_ops(codec_ops_of_id(ids[i]));
        if (c != BT_SOURCE_CODEC_NONE) {
            out[k++] = c;
        }
    }
    return k;
}

bool bt_source_pref_allows_24bit(bt_source_codec_pref_t pref)
{
    codec_id_t rank[CODEC_ID_COUNT];
    unsigned n = pref_ranking(pref, rank);
    for (unsigned i = 0; i < n; i++) {
        if (rank[i] == CODEC_ID_APTX_HD || rank[i] == CODEC_ID_LDAC) {
            return true;
        }
    }
    return false;
}

/* CODEC_ID_BIT() mask of the codec record to the BT_SOURCE_CODEC_BIT() mask of the API. */
static uint8_t api_codec_mask(uint8_t id_mask)
{
    uint8_t out = 0;
    for (unsigned id = 0; id < CODEC_ID_COUNT; id++) {
        if (id_mask & CODEC_ID_BIT(id)) {
            bt_source_codec_t c = bts_codec_of_ops(codec_ops_of_id((codec_id_t)id));
            if (c != BT_SOURCE_CODEC_NONE) {
                out |= BT_SOURCE_CODEC_BIT(c);
            }
        }
    }
    return out;
}

void bt_source_get_peer_caps(bt_source_peer_caps_t *out)
{
    memset(out, 0, sizeof(*out));
    uint8_t build = codec_build_mask();
    uint8_t probed = 0, has = 0;
    portENTER_CRITICAL(&bts.lock);
    if (bts.rec_valid) {
        out->valid = true;
        memcpy(out->addr, bts.rec.addr, 6);
        out->rate_hz = bts.rec.rate_hz;
        probed = bts.rec.caps.probed;
        has = bts.rec.caps.has;
        memcpy(out->ldac_value, bts.rec.caps.ldac_value, 2);
        memcpy(out->aac_value, bts.rec.caps.aac_value, 6);
        out->valid = bts.rec.build_mask == build;
    }
    portEXIT_CRITICAL(&bts.lock);
#if CODEC_LDAC_ENABLED
    out->ldac_endpoint_sf = codec_ldac_local_rates(bts.rate);
#endif
    out->probed = api_codec_mask(probed);
    out->has = api_codec_mask(has);
    out->build = api_codec_mask(build);
}

esp_err_t bt_source_clear_peer_caps(void)
{
    if (bts.q == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return bts_post_simple(MSG_CAPS_CLEAR, 0, false);
}

const char *bt_source_state_name(bt_source_state_t s)
{
    switch (s) {
    case BT_SOURCE_STATE_IDLE:       return "idle";
    case BT_SOURCE_STATE_SCANNING:   return "scanning";
    case BT_SOURCE_STATE_CONNECTING: return "connecting";
    case BT_SOURCE_STATE_CONNECTED:  return "connected";
    case BT_SOURCE_STATE_STREAMING:  return "streaming";
    }
    return "?";
}

const char *bt_source_codec_name(bt_source_codec_t c)
{
    switch (c) {
    case BT_SOURCE_CODEC_NONE: return "none";
    case BT_SOURCE_CODEC_SBC:  return "SBC";
    case BT_SOURCE_CODEC_APTX: return "aptX";
    case BT_SOURCE_CODEC_APTX_HD: return "aptX-HD";
    case BT_SOURCE_CODEC_LDAC: return "LDAC";
    case BT_SOURCE_CODEC_AAC: return "AAC";
    }
    return "?";
}

const char *bt_source_codec_pref_name(bt_source_codec_pref_t p)
{
    switch (p) {
    case BT_SOURCE_CODEC_PREF_AUTO: return "auto";
    case BT_SOURCE_CODEC_PREF_APTX: return "aptx";
    case BT_SOURCE_CODEC_PREF_SBC:  return "sbc";
    case BT_SOURCE_CODEC_PREF_APTX_HD: return "aptxhd";
    case BT_SOURCE_CODEC_PREF_LDAC: return "ldac";
    case BT_SOURCE_CODEC_PREF_AAC: return "aac";
    }
    return "?";
}
