/*
 * Vendor codec operations for the Bluetooth stack
 * (esp_a2d_source_register_vendor_codec_ops()): one set serves every vendor
 * endpoint and dispatches on the vendor codec descriptors the back ends
 * contribute (codec_priv.h). A capability or configuration of a codec that
 * is not in this build, or of an unknown vendor codec, matches no
 * descriptor and is refused.
 */

#include <string.h>

#include "codec_priv.h"

static const codec_vendor_desc_t *const s_descs[] = {
    &codec_aptx_vendor_desc,
#if CODEC_APTX_HD_ENABLED
    &codec_aptx_hd_vendor_desc,
#endif
#if CODEC_LDAC_ENABLED
    &codec_ldac_vendor_desc,
#endif
};

/* The descriptor whose codec mcc is, or NULL. */
static const codec_vendor_desc_t *desc_of(const esp_a2d_mcc_t *mcc)
{
    for (size_t i = 0; i < sizeof(s_descs) / sizeof(s_descs[0]); i++) {
        if (s_descs[i]->is(mcc)) {
            return s_descs[i];
        }
    }
    return NULL;
}

bool codec_ldac_is_ldac(const esp_a2d_mcc_t *mcc)
{
    static const uint8_t vid[4] = CODEC_LDAC_VENDOR_ID;
    static const uint8_t cid[2] = CODEC_LDAC_CODEC_ID;

    return mcc != NULL && mcc->type == ESP_A2D_MCT_NON_A2DP &&
           memcmp(mcc->cie.vendor_info.vendor_id, vid, sizeof(vid)) == 0 &&
           memcmp(mcc->cie.vendor_info.codec_id, cid, sizeof(cid)) == 0 &&
           mcc->cie.vendor_info.value_len >= 1 &&
           mcc->cie.vendor_info.value_len <= CONFIG_BT_A2DP_CODEC_VENDOR_VALUE_LEN_MAX;
}

bool codec_vendor_select_cfg(const esp_a2d_mcc_t *local_caps, const esp_a2d_mcc_t *peer_caps,
                             esp_a2d_mcc_t *cfg)
{
    const codec_vendor_desc_t *d = desc_of(local_caps);

    if (cfg == NULL || d == NULL || !d->is(peer_caps)) {
        return false;
    }
    return d->select_cfg(local_caps, peer_caps, cfg);
}

bool codec_vendor_cfg_in_caps(const esp_a2d_mcc_t *local_caps, const esp_a2d_mcc_t *cfg)
{
    const codec_vendor_desc_t *d = desc_of(local_caps);

    if (d == NULL || !d->is(cfg)) {
        return false;
    }
    return d->cfg_in_caps(local_caps, cfg);
}

bool codec_vendor_no_rtp_hdr(const esp_a2d_mcc_t *cfg)
{
    const codec_vendor_desc_t *d = desc_of(cfg);

    return d != NULL && d->no_rtp_hdr;
}

const esp_a2d_vendor_codec_ops_t codec_vendor_ops = {
    .select_cfg = codec_vendor_select_cfg,
    .cfg_in_caps = codec_vendor_cfg_in_caps,
    .no_rtp_hdr = codec_vendor_no_rtp_hdr,
};
