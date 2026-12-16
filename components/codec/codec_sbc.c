/*
 * SBC back end: configuration parsing, bitpool choice, frame length and
 * packet plan. The encoder library itself is behind codec_sbc_lib_*()
 * (codec_sbc_esp.c on the target).
 *
 * Packets: as many whole SBC frames as fit the payload limit, at most 15.
 * The stack writes the 1-octet SBC payload header and the RTP header; the
 * payload handed to it is only the concatenated SBC frames.
 */

#include <stdlib.h>
#include <string.h>

#include "codec_priv.h"
#include "codec_sbc_tune.h"

struct codec_enc {
    codec_sbc_params_t p;
    void *lib;
};

/*
 * Capability registered as the SBC stream endpoint. The stack refuses an SBC
 * source endpoint that lacks the capabilities A2DP makes mandatory for a
 * source (mono besides a stereo mode, all four block lengths, 8 subbands,
 * loudness) and then keeps its own default endpoint, which also offers
 * configurations this encoder does not implement. So everything the encoder
 * can do is listed, plus mono because it is mandatory. When it configures the
 * stream itself the stack prefers 44.1 kHz joint stereo, 16 blocks, 8
 * subbands, loudness; only a sink that supports nothing but mono would end up
 * with a configuration open() refuses.
 */
#define SBC_CAPS(sf) {                                                                       \
    .type = ESP_A2D_MCT_SBC,                                                                 \
    .cie.sbc_info = {                                                                        \
        .samp_freq = (sf),                                                                   \
        .ch_mode = ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO | ESP_A2D_SBC_CIE_CH_MODE_STEREO |   \
                   ESP_A2D_SBC_CIE_CH_MODE_DUAL_CHANNEL | ESP_A2D_SBC_CIE_CH_MODE_MONO,      \
        .block_len = ESP_A2D_SBC_CIE_BLOCK_LEN_16 | ESP_A2D_SBC_CIE_BLOCK_LEN_12 |           \
                     ESP_A2D_SBC_CIE_BLOCK_LEN_8 | ESP_A2D_SBC_CIE_BLOCK_LEN_4,              \
        .num_subbands = ESP_A2D_SBC_CIE_NUM_SUBBANDS_8 | ESP_A2D_SBC_CIE_NUM_SUBBANDS_4,     \
        .alloc_mthd = ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS | ESP_A2D_SBC_CIE_ALLOC_MTHD_SNR,  \
        .min_bitpool = CODEC_SBC_MIN_BITPOOL,                                                \
        .max_bitpool = CODEC_SBC_MAX_BITPOOL,                                                \
    },                                                                                       \
}

/* One rate per capability: the pipeline produces one rate at a time, and
 * A2DP lets a source offer either 44.1 or 48 kHz alone. */
static const esp_a2d_mcc_t s_sbc_caps = SBC_CAPS(ESP_A2D_SBC_CIE_SF_44K);
static const esp_a2d_mcc_t s_sbc_caps_48k = SBC_CAPS(ESP_A2D_SBC_CIE_SF_48K);

uint16_t codec_sbc_frame_len(uint8_t ch_mode, uint8_t blocks, uint8_t subbands, uint8_t bitpool)
{
    unsigned nch = (ch_mode == ESP_A2D_SBC_CIE_CH_MODE_MONO) ? 1 : 2;
    unsigned len = 4 + (4 * subbands * nch) / 8;

    switch (ch_mode) {
    case ESP_A2D_SBC_CIE_CH_MODE_MONO:
    case ESP_A2D_SBC_CIE_CH_MODE_DUAL_CHANNEL:
        len += (blocks * nch * bitpool + 7) / 8;
        break;
    case ESP_A2D_SBC_CIE_CH_MODE_STEREO:
        len += (blocks * bitpool + 7) / 8;
        break;
    default: /* joint stereo */
        len += (subbands + blocks * bitpool + 7) / 8;
        break;
    }
    return (uint16_t)len;
}

esp_err_t codec_sbc_params_from_cie(const esp_a2d_cie_sbc_t *cie, codec_sbc_params_t *p)
{
    memset(p, 0, sizeof(*p));

    switch (cie->samp_freq) {
    case ESP_A2D_SBC_CIE_SF_44K: p->rate_hz = CODEC_RATE_44K; break;
    case ESP_A2D_SBC_CIE_SF_48K: p->rate_hz = CODEC_RATE_48K; break;
    default: return ESP_ERR_NOT_SUPPORTED;
    }

    switch (cie->ch_mode) {
    case ESP_A2D_SBC_CIE_CH_MODE_DUAL_CHANNEL:
    case ESP_A2D_SBC_CIE_CH_MODE_STEREO:
    case ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO:
        p->ch_mode = cie->ch_mode;
        p->channels = 2;
        break;
    default: /* mono, or not single-valued */
        return ESP_ERR_NOT_SUPPORTED;
    }

    switch (cie->block_len) {
    case ESP_A2D_SBC_CIE_BLOCK_LEN_4:  p->blocks = 4;  break;
    case ESP_A2D_SBC_CIE_BLOCK_LEN_8:  p->blocks = 8;  break;
    case ESP_A2D_SBC_CIE_BLOCK_LEN_12: p->blocks = 12; break;
    case ESP_A2D_SBC_CIE_BLOCK_LEN_16: p->blocks = 16; break;
    default: return ESP_ERR_NOT_SUPPORTED;
    }

    switch (cie->num_subbands) {
    case ESP_A2D_SBC_CIE_NUM_SUBBANDS_4: p->subbands = 4; break;
    case ESP_A2D_SBC_CIE_NUM_SUBBANDS_8: p->subbands = 8; break;
    default: return ESP_ERR_NOT_SUPPORTED;
    }

    switch (cie->alloc_mthd) {
    case ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS: p->loudness = 1; break;
    case ESP_A2D_SBC_CIE_ALLOC_MTHD_SNR:      p->loudness = 0; break;
    default: return ESP_ERR_NOT_SUPPORTED;
    }

    /* Highest quality the configuration allows, capped at our advertised 53. */
    unsigned bp = cie->max_bitpool < CODEC_SBC_MAX_BITPOOL ? cie->max_bitpool : CODEC_SBC_MAX_BITPOOL;
    if (bp < CODEC_SBC_MIN_BITPOOL || bp < cie->min_bitpool) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    p->bitpool = (uint8_t)bp;
    p->frame_samples = (uint16_t)(p->blocks * p->subbands);
    p->frame_len = codec_sbc_frame_len(p->ch_mode, p->blocks, p->subbands, p->bitpool);
    return ESP_OK;
}

static esp_err_t sbc_open(const esp_a2d_mcc_t *cfg, codec_enc_t **out)
{
    if (out == NULL || cfg == NULL || cfg->type != ESP_A2D_MCT_SBC) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;

    codec_sbc_params_t p;
    esp_err_t err = codec_sbc_params_from_cie(&cfg->cie.sbc_info, &p);
    if (err != ESP_OK) {
        return err;
    }
    codec_enc_t *enc = calloc(1, sizeof(*enc));
    if (enc == NULL) {
        return ESP_ERR_NO_MEM;
    }
    enc->p = p;
    err = codec_sbc_lib_open(&enc->p, &enc->lib);
    if (err != ESP_OK) {
        free(enc);
        return err;
    }
    *out = enc;
    return ESP_OK;
}

static esp_err_t sbc_packet_plan(codec_enc_t *enc, uint16_t payload_max, codec_plan_t *plan)
{
    unsigned n = payload_max / enc->p.frame_len;

    if (n == 0) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (n > CODEC_SBC_MAX_FRAMES_PKT) {
        n = CODEC_SBC_MAX_FRAMES_PKT;
    }
    memset(plan, 0, sizeof(*plan));
    plan->rate_hz = enc->p.rate_hz;
    plan->pattern[0] = (uint16_t)(n * enc->p.frame_samples);
    plan->len = 1;
    plan->max_frames = plan->pattern[0];
    plan->max_payload = (uint16_t)(n * enc->p.frame_len);
    return ESP_OK;
}

static int sbc_encode(codec_enc_t *enc, const int16_t *pcm, uint32_t frames,
                      uint8_t *out, size_t out_cap,
                      uint32_t *frames_consumed, uint16_t *number_frame)
{
    uint32_t n = frames / enc->p.frame_samples;
    uint32_t fit = (uint32_t)(out_cap / enc->p.frame_len);

    if (n > fit) {
        n = fit;
    }
    if (n > CODEC_SBC_MAX_FRAMES_PKT) {
        n = CODEC_SBC_MAX_FRAMES_PKT;
    }
    *frames_consumed = 0;
    *number_frame = 0;
    if (n == 0) {
        return 0;
    }
    int len = codec_sbc_lib_encode(enc->lib, &enc->p, pcm, n, out, out_cap);
    if (len != (int)(n * enc->p.frame_len)) {
        return -1;
    }
    *frames_consumed = n * enc->p.frame_samples;
    *number_frame = (uint16_t)n;
    return len;
}

static void sbc_reset(codec_enc_t *enc)
{
    codec_sbc_lib_reset(enc->lib);
}

static void sbc_close(codec_enc_t *enc)
{
    if (enc != NULL) {
        codec_sbc_lib_close(enc->lib);
        free(enc);
    }
}

/* --- settings (codec_sbc_tune.h) ------------------------------------------------- */

bool codec_sbc_tune_is_default(const codec_sbc_tune_t *t)
{
    return t->mode == CODEC_SBC_MODE_JOINT && t->snr == 0 && t->bp_max == 0;
}

const char *codec_sbc_mode_name(uint8_t mode)
{
    switch (mode) {
    case CODEC_SBC_MODE_JOINT:  return "joint";
    case CODEC_SBC_MODE_STEREO: return "stereo";
    case CODEC_SBC_MODE_DUAL:   return "dual";
    default:                    return NULL;
    }
}

const char *codec_sbc_cie_mode_name(uint8_t ch_mode)
{
    switch (ch_mode) {
    case ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO: return "joint";
    case ESP_A2D_SBC_CIE_CH_MODE_STEREO:       return "stereo";
    case ESP_A2D_SBC_CIE_CH_MODE_DUAL_CHANNEL: return "dual";
    case ESP_A2D_SBC_CIE_CH_MODE_MONO:         return "mono";
    default:                                   return "?";
    }
}

static uint8_t mode_bit(uint8_t mode)
{
    switch (mode) {
    case CODEC_SBC_MODE_STEREO: return ESP_A2D_SBC_CIE_CH_MODE_STEREO;
    case CODEC_SBC_MODE_DUAL:   return ESP_A2D_SBC_CIE_CH_MODE_DUAL_CHANNEL;
    default:                    return ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO;
    }
}

unsigned codec_sbc_tune_want(const esp_a2d_cie_sbc_t *cur, const esp_a2d_cie_sbc_t *peer,
                             const codec_sbc_tune_t *t, esp_a2d_cie_sbc_t *want)
{
    unsigned r = 0;
    *want = *cur;

    uint8_t m = mode_bit(t->mode);
    if (!(peer->ch_mode & m)) {
        if (t->mode != CODEC_SBC_MODE_JOINT) {
            r |= CODEC_SBC_TUNE_MODE_FB;
        }
        m = ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO;
    }
    if (peer->ch_mode & m) {
        want->ch_mode = m;
    }

    uint8_t a = t->snr ? ESP_A2D_SBC_CIE_ALLOC_MTHD_SNR : ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS;
    if (!(peer->alloc_mthd & a)) {
        if (t->snr) {
            r |= CODEC_SBC_TUNE_ALLOC_FB;
        }
        a = ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS;
    }
    if (peer->alloc_mthd & a) {
        want->alloc_mthd = a;
    }

    /* The stack's rule for the bitpool range: the larger minimum, the smaller maximum. */
    unsigned lo = peer->min_bitpool > CODEC_SBC_MIN_BITPOOL ? peer->min_bitpool : CODEC_SBC_MIN_BITPOOL;
    unsigned hi = peer->max_bitpool < CODEC_SBC_MAX_BITPOOL ? peer->max_bitpool : CODEC_SBC_MAX_BITPOOL;
    if (t->bp_max != 0 && t->bp_max < hi) {
        hi = t->bp_max;
    }
    if (hi < lo) {
        hi = lo;
        r |= CODEC_SBC_TUNE_BP_RAISED;
    }
    want->min_bitpool = (uint8_t)lo;
    want->max_bitpool = (uint8_t)hi;

    if (want->ch_mode != cur->ch_mode || want->alloc_mthd != cur->alloc_mthd ||
        want->max_bitpool != cur->max_bitpool) {
        r |= CODEC_SBC_TUNE_CHANGED;
    }
    return r;
}

uint32_t codec_sbc_bitrate(const esp_a2d_cie_sbc_t *cfg, uint8_t bitpool)
{
    esp_a2d_cie_sbc_t c = *cfg;
    c.min_bitpool = CODEC_SBC_MIN_BITPOOL;
    c.max_bitpool = bitpool;
    codec_sbc_params_t p;
    if (codec_sbc_params_from_cie(&c, &p) != ESP_OK || p.frame_samples == 0) {
        return 0;
    }
    return (uint32_t)(((uint64_t)p.frame_len * 8u * p.rate_hz) / p.frame_samples);
}

const codec_ops_t codec_sbc_ops = {
    .name = "SBC",
    .local_caps = &s_sbc_caps,
    .local_caps_48k = &s_sbc_caps_48k,
    .uses_rtp_header = true,
    .audio_mtu_extra = 0,
    .open = sbc_open,
    .packet_plan = sbc_packet_plan,
    .encode = sbc_encode,
    .encode_s24 = NULL,  /* SBC is fed 16-bit samples */
    .reset = sbc_reset,
    .close = sbc_close,
};
