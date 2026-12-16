/*
 * Endpoint selection; see include/codec_select.h.
 */

#include <string.h>

#include "codec_priv.h"
#include "codec_offer.h"
#include "codec_select.h"

const codec_ops_t *codec_ops_of_id(codec_id_t id)
{
    switch (id) {
    case CODEC_ID_SBC: return &codec_sbc_ops;
    case CODEC_ID_APTX: return &codec_aptx_ops;
#if CODEC_APTX_HD_ENABLED
    case CODEC_ID_APTX_HD: return &codec_aptx_hd_ops;
#endif
#if CODEC_LDAC_ENABLED
    case CODEC_ID_LDAC: return &codec_ldac_ops;
#endif
#if CODEC_AAC_ENABLED
    case CODEC_ID_AAC: return &codec_aac_ops;
#endif
    default: return NULL;
    }
}

unsigned codec_pref_ranking(unsigned pref, unsigned auto_ldac_rank, codec_id_t out[CODEC_ID_COUNT])
{
    codec_id_t full[CODEC_ID_COUNT];
    unsigned m = 0;

    if (pref == CODEC_PREF_AAC) {
        /* AAC first, then the best of the rest: the "ldac" ranking where the
           build has LDAC ("auto" may leave LDAC out), else that of "auto". */
        full[m++] = CODEC_ID_AAC;
        pref = codec_ops_of_id(CODEC_ID_LDAC) != NULL ? CODEC_PREF_LDAC : CODEC_PREF_AUTO;
    }
    switch (pref) {
    case CODEC_PREF_SBC:
        break;
    case CODEC_PREF_APTX:
        full[m++] = CODEC_ID_APTX;
        break;
    case CODEC_PREF_APTX_HD:
        full[m++] = CODEC_ID_APTX_HD;
        full[m++] = CODEC_ID_APTX;
        break;
    case CODEC_PREF_LDAC:
        full[m++] = CODEC_ID_LDAC;
        full[m++] = CODEC_ID_APTX_HD;
        full[m++] = CODEC_ID_APTX;
        break;
    case CODEC_PREF_AUTO:
    default:
        if (auto_ldac_rank == CODEC_AUTO_LDAC_FIRST) {
            full[m++] = CODEC_ID_LDAC;
        }
        full[m++] = CODEC_ID_APTX_HD;
        if (auto_ldac_rank == CODEC_AUTO_LDAC_AFTER_APTX_HD) {
            full[m++] = CODEC_ID_LDAC;
        }
        full[m++] = CODEC_ID_APTX;
        break;
    }

    /* Leave out what this build does not have (a build without LDAC: "ldac" ranks as "aptxhd"). */
    unsigned n = 0;
    for (unsigned i = 0; i < m; i++) {
        if (codec_ops_of_id(full[i]) != NULL) {
            out[n++] = full[i];
        }
    }
    return n;
}

bool codec_peer_known_absent(const codec_peer_caps_t *caps, codec_id_t id)
{
    const uint8_t bit = CODEC_ID_BIT(id);
    return caps != NULL && (caps->probed & bit) != 0 && (caps->has & bit) == 0;
}

unsigned codec_select_endpoints(const codec_id_t *ranking, unsigned n, const codec_peer_caps_t *caps,
                                unsigned max_vendor, codec_id_t *out, bool *more_to_probe)
{
    unsigned count = 0;
    bool more = false;

    for (unsigned i = 0; i < n; i++) {
        bool probed = caps != NULL && (caps->probed & CODEC_ID_BIT(ranking[i])) != 0;
        if (codec_peer_known_absent(caps, ranking[i])) {
            continue;
        }
        if (count < max_vendor) {
            out[count++] = ranking[i];
        } else if (!probed) {
            more = true;   /* unknown, and no endpoint left for it */
        }
    }
    if (more_to_probe != NULL) {
        *more_to_probe = more;
    }
    return count;
}

bool codec_switch_cfg(const codec_ops_t *target, uint32_t rate_hz, const esp_a2d_mcc_t *peer, esp_a2d_mcc_t *cfg)
{
    if (target == NULL || cfg == NULL) {
        return false;
    }
#if CODEC_AAC_ENABLED
    if (target == &codec_aac_ops) {
        uint8_t pv[6];
        if (peer == NULL || peer->type != ESP_A2D_MCT_M24) {
            return false;
        }
        codec_aac_mcc_octets(peer, pv);
        return codec_aac_switch_cfg(rate_hz, pv, cfg);
    }
#endif
    const esp_a2d_mcc_t *local = codec_local_caps(target, rate_hz);
#if CODEC_LDAC_ENABLED
    if (target == &codec_ldac_ops) {
        local = codec_ldac_local_caps_at(rate_hz);
    }
#endif
    if (local == NULL || local->type != ESP_A2D_MCT_NON_A2DP) {
        return false;   /* unsupported rate, or SBC: the caller builds that configuration */
    }
    if (codec_ldac_is_ldac(local)) {
        /*
         * Not single-valued: the configuration comes from the speaker's
         * capability. The requested rate goes in as the cfg input, which
         * select_cfg keeps when both sides have it; any other result is
         * not the configuration asked for.
         */
        if (peer == NULL) {
            return false;
        }
        esp_a2d_mcc_t want = *local;
        want.cie.vendor_info.value[0] = codec_rate_mask_to_ldac(codec_rate_bit(rate_hz));
        want.cie.vendor_info.value[1] = CODEC_LDAC_CH_STEREO;
        if (!codec_vendor_select_cfg(local, peer, &want) || codec_cfg_rate(&want) != rate_hz) {
            return false;
        }
        *cfg = want;
        return true;
    }
    /* aptX, aptX HD: the local capability is the one configuration used. */
    *cfg = *local;
    return true;
}

bool codec_cfg_rate_usable(const esp_a2d_mcc_t *cfg, uint32_t base_rate_hz)
{
    uint32_t rate = codec_cfg_rate(cfg);
    if (rate == 0) {
        return false;
    }
    if (rate == base_rate_hz) {
        return true;
    }
#if CODEC_AAC_ENABLED
    if (cfg->type == ESP_A2D_MCT_M24) {
        return true;   /* both rates are in either endpoint's capability, and each source plays at its own */
    }
#endif
#if CODEC_LDAC_ENABLED
    if (codec_ldac_is_ldac(cfg)) {
        uint8_t sf = codec_rate_mask_to_ldac(codec_rate_bit(rate));
        return sf != 0 && (codec_ldac_local_rates(base_rate_hz) & sf) != 0;
    }
#endif
    return false;
}

uint8_t codec_build_mask(void)
{
    uint8_t mask = 0;
    for (unsigned id = 0; id < CODEC_ID_COUNT; id++) {
        if (codec_ops_of_id((codec_id_t)id) != NULL) {
            mask |= CODEC_ID_BIT(id);
        }
    }
    return mask;
}

bool codec_peer_caps_note(codec_peer_caps_t *caps, uint8_t registered, uint8_t reported,
                          const uint8_t ldac_value[2])
{
    codec_peer_caps_t before = *caps;
    reported &= registered;
    caps->probed |= registered;
    caps->has = (uint8_t)((caps->has & ~registered) | reported);
    if (reported & CODEC_ID_BIT(CODEC_ID_LDAC)) {
        caps->ldac_value[0] = ldac_value != NULL ? ldac_value[0] : 0;
        caps->ldac_value[1] = ldac_value != NULL ? ldac_value[1] : 0;
    } else if (registered & CODEC_ID_BIT(CODEC_ID_LDAC)) {
        caps->ldac_value[0] = 0;
        caps->ldac_value[1] = 0;
    }
    return memcmp(&before, caps, sizeof(before)) != 0;
}

bool codec_peer_caps_note_aac(codec_peer_caps_t *caps, const uint8_t value[6], uint32_t rate_hz)
{
#if CODEC_AAC_ENABLED
    codec_peer_caps_t before = *caps;
    const uint8_t bit = CODEC_ID_BIT(CODEC_ID_AAC);
    caps->probed |= bit;
    if (value != NULL && codec_aac_peer_usable(value, rate_hz)) {
        caps->has |= bit;
        memcpy(caps->aac_value, value, sizeof(caps->aac_value));
    } else {
        caps->has &= (uint8_t)~bit;
        memset(caps->aac_value, 0, sizeof(caps->aac_value));
    }
    return memcmp(&before, caps, sizeof(before)) != 0;
#else
    (void)caps;
    (void)value;
    (void)rate_hz;
    return false;
#endif
}

codec_id_t codec_link_target(const codec_id_t *ranking, unsigned n, const codec_peer_caps_t *caps, uint8_t offered,
                             codec_id_t current, uint8_t skip, uint8_t tried, codec_id_t *reconnect_for)
{
    *reconnect_for = CODEC_ID_COUNT;
    for (unsigned i = 0; i < n; i++) {
        codec_id_t id = ranking[i];
        uint8_t bit = CODEC_ID_BIT(id);
        bool probed = caps != NULL && (caps->probed & bit) != 0;
        bool has = caps != NULL && (caps->has & bit) != 0;
        if (skip & bit) {
            continue;
        }
        if (id == current) {
            return id;
        }
        if (has && (offered & bit)) {
            return id;
        }
        if ((probed && !has) || (tried & bit)) {
            continue;   /* known to be absent, or a reconnect for it was made already */
        }
        /*
         * Present but not offered on this link, or unknown (never reported:
         * the speaker opened the link and configured it itself): only a
         * link opened by us with its endpoint registered can use or show it.
         */
        *reconnect_for = id;
        return current;
    }
    return CODEC_ID_SBC;
}

void codec_caps_record_init(codec_caps_record_t *r, const uint8_t addr[6], uint32_t rate_hz)
{
    memset(r, 0, sizeof(*r));
    r->version = CODEC_CAPS_RECORD_VERSION;
    memcpy(r->addr, addr, sizeof(r->addr));
    r->build_mask = codec_build_mask();
    r->rate_hz = rate_hz;
}

bool codec_caps_record_valid(const codec_caps_record_t *r, const uint8_t addr[6], uint32_t rate_hz)
{
    return r->version == CODEC_CAPS_RECORD_VERSION && memcmp(r->addr, addr, sizeof(r->addr)) == 0 &&
           r->build_mask == codec_build_mask() && r->rate_hz == rate_hz;
}
