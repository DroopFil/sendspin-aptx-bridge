/*
 * Back-end lookup and the generic packet pacer.
 */

#include <stdint.h>
#include <string.h>

#include "codec_priv.h"

const codec_ops_t *codec_for_mcc(const esp_a2d_mcc_t *mcc)
{
    if (mcc == NULL) {
        return NULL;
    }
    if (mcc->type == ESP_A2D_MCT_SBC) {
        return &codec_sbc_ops;
    }
    if (codec_aptx_is_aptx(mcc)) {
        return &codec_aptx_ops;
    }
#if CODEC_APTX_HD_ENABLED
    if (codec_aptx_hd_is_aptx_hd(mcc)) {
        return &codec_aptx_hd_ops;
    }
#endif
#if CODEC_LDAC_ENABLED
    if (codec_ldac_is_ldac(mcc)) {
        return &codec_ldac_ops;
    }
#endif
#if CODEC_AAC_ENABLED
    if (mcc->type == ESP_A2D_MCT_M24) {
        return &codec_aac_ops;
    }
#endif
    return NULL;
}

uint32_t codec_plan_next(codec_plan_t *plan, uint32_t *deadline_inc_us)
{
    uint32_t frames = plan->pattern[plan->pos];

    if (++plan->pos >= plan->len) {
        plan->pos = 0;
    }

    /*
     * Time covered by `frames` at rate_hz, in microseconds, with the
     * fractional part carried to the next packet: the running sum of the
     * increments never drifts from frames_sent / rate_hz.
     */
    uint64_t num = (uint64_t)frames * 1000000u + plan->us_rem;
    *deadline_inc_us = (uint32_t)(num / plan->rate_hz);
    plan->us_rem = (uint32_t)(num % plan->rate_hz);
    return frames;
}

void codec_plan_restart(codec_plan_t *plan)
{
    plan->pos = 0;
    plan->us_rem = 0;
}

uint32_t codec_cfg_rate(const esp_a2d_mcc_t *cfg)
{
    if (cfg == NULL) {
        return 0;
    }
    if (cfg->type == ESP_A2D_MCT_SBC) {
        switch (cfg->cie.sbc_info.samp_freq) {
        case ESP_A2D_SBC_CIE_SF_44K: return CODEC_RATE_44K;
        case ESP_A2D_SBC_CIE_SF_48K: return CODEC_RATE_48K;
        default: return 0;
        }
    }
#if CODEC_AAC_ENABLED
    if (cfg->type == ESP_A2D_MCT_M24) {
        /* One rate: 44.1 kHz in octet 1, 48 kHz in the upper half of octet 2, nothing else. */
        const uint8_t *v = (const uint8_t *)&cfg->cie.m24_info;
        uint8_t sf1 = v[1], sf2 = (uint8_t)(v[2] & 0xF0u);
        if (sf1 == 0x01u && sf2 == 0) {
            return CODEC_RATE_44K;
        }
        if (sf1 == 0 && sf2 == 0x80u) {
            return CODEC_RATE_48K;
        }
        return 0;
    }
#endif
#if CODEC_LDAC_ENABLED
    if (codec_ldac_is_ldac(cfg)) {
        switch (cfg->cie.vendor_info.value[0] & CODEC_LDAC_SF_MASK) {
        case CODEC_LDAC_SF_44100: return CODEC_RATE_44K;
        case CODEC_LDAC_SF_48000: return CODEC_RATE_48K;
        case CODEC_LDAC_SF_88200: return CODEC_RATE_88K;
        case CODEC_LDAC_SF_96000: return CODEC_RATE_96K;
        default: return 0;
        }
    }
#endif
    bool aptx = codec_aptx_is_aptx(cfg);
#if CODEC_APTX_HD_ENABLED
    aptx = aptx || codec_aptx_hd_is_aptx_hd(cfg);
#endif
    if (!aptx) {
        return 0;
    }
    switch (cfg->cie.vendor_info.value[0] & CODEC_APTX_SF_MASK) {
    case CODEC_APTX_SF_44100: return CODEC_RATE_44K;
    case CODEC_APTX_SF_48000: return CODEC_RATE_48K;
    default: return 0;
    }
}

void codec_pcm_s24_to_s16(void *buf, size_t samples)
{
    /* Front to back: sample i is written at byte 2i after it was read from 4i. */
    const int32_t *in = (const int32_t *)buf;
    int16_t *out = (int16_t *)buf;
    for (size_t i = 0; i < samples; i++) {
        int32_t v = (in[i] + 128) >> 8;
        out[i] = (int16_t)(v > INT16_MAX ? INT16_MAX : v);
    }
}
