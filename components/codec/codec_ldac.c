/*
 * LDAC back end (components/ldac, frame-level wrapper around libldac) and
 * its vendor codec descriptor.
 *
 * Packets carry the RTP header (written by the stack), one LDAC media
 * payload header octet (written here: the number of frames, never
 * fragmented) and two to six whole LDAC frames of one level. Frames are 128
 * PCM frames at 44.1 and 48 kHz and 256 at 88.2 and 96 kHz, so a packet
 * lasts as long at 96 kHz as at 48 kHz; their length in octets is the level
 * (HQ 330, SQ 220, Q0 164, Q1 132, MQ 110, two channels, every rate).
 *
 * Packet plan. The frame budget of a packet at a level is the payload limit
 * minus the header octet, capped at the packet size of that level
 * (codec_ldac_pkt_choose()): 660 octets (one 2-DH5 baseband packet with the
 * L2CAP and RTP headers), or 990 (one 3-DH5 packet) for HQ on a link that
 * carries it. The size is chosen per level, so a level change on a running
 * stream changes the frames per packet with it. A level is usable on a link
 * only if two of its frames fit its budget: LDAC over A2DP never sends one
 * frame per packet. The best
 * usable level is the link ceiling. Frames per packet of a usable level =
 * budget / frame octets, at most six (768 PCM frames, 16 ms at 48 kHz;
 * 1536 at 96 kHz). The
 * plan holds one entry, the frames of the level in force; plan_refresh()
 * rewrites it when the level changes, and max_frames / max_payload cover
 * every level from the link ceiling down to MQ.
 *
 * Levels. The encoder holds three values: the level wanted (set_level(),
 * any task), the link ceiling (packet_plan(), bt_source task, before the
 * stream starts) and the level in force (the wrapper's, changed by the
 * stream task only, in plan_refresh()). The level used is the wanted one
 * lowered to the ceiling.
 */

#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif
#include "codec_offer.h"
#include "codec_priv.h"
#include "ldac_enc.h"

_Static_assert(CODEC_LDAC_LEVELS == LDAC_ENC_LEVELS, "level count");
_Static_assert(CODEC_LDAC_LEVEL_HQ == LDAC_ENC_LEVEL_HQ && CODEC_LDAC_LEVEL_SQ == LDAC_ENC_LEVEL_SQ &&
               CODEC_LDAC_LEVEL_Q0 == LDAC_ENC_LEVEL_Q0 && CODEC_LDAC_LEVEL_Q1 == LDAC_ENC_LEVEL_Q1 &&
               CODEC_LDAC_LEVEL_MQ == LDAC_ENC_LEVEL_MQ, "level values");
_Static_assert(CODEC_LDAC_FPP_MAX * LDAC_ENC_FRAME_SAMPLES_MAX <= UINT16_MAX, "plan entry");
_Static_assert(CODEC_LDAC_PKT_3DH5 / 110 >= CODEC_LDAC_FPP_MAX, "six MQ frames fit the large packet");

struct codec_enc {
    ldac_enc_t *e;
    void *block;                /* the encoder's block (ldac_enc_open_block()); NULL: parts from the heap */
    uint32_t rate_hz;
    uint16_t frame_samples;     /* PCM frames per LDAC frame at rate_hz */
    uint16_t pkt_setting;       /* codec_ldac_set_packet_octets(), captured at open */
    codec_ldac_link_t link;     /* codec_ldac_set_link(), captured at open */
    uint16_t payload_max;       /* payload limit of the link (packet_plan); 0 before it */
    uint8_t ceiling;            /* link ceiling (packet_plan); CODEC_LDAC_LEVELS before it */
    volatile uint8_t wanted;    /* level wanted (set_level, any task) */
    bool fresh;                 /* renew() ran; the next plan_refresh() reports */
};

/* --- capabilities and vendor descriptor ------------------------------------ */

#define LDAC_CAPS(sf)                                              \
    {                                                              \
        .type = ESP_A2D_MCT_NON_A2DP,                              \
        .cie.vendor_info = {                                       \
            .vendor_id = CODEC_LDAC_VENDOR_ID,                     \
            .codec_id = CODEC_LDAC_CODEC_ID,                       \
            .value_len = CODEC_LDAC_VALUE_LEN,                     \
            .value = { (sf), CODEC_LDAC_CH_STEREO | CODEC_LDAC_CH_DUAL }, \
        },                                                         \
    }

/*
 * Endpoint capability per base rate: its own rate, plus the further rates
 * of codec_ldac_set_local_rates() (rewritten only while no link exists),
 * stereo and dual channel. Not single-valued (two channel mode bits), so it
 * is never used as a configuration itself; every configuration comes out of
 * select_cfg. s_ldac_cfg_tmpl is the template of configurations and peer
 * capabilities.
 */
static const esp_a2d_mcc_t s_ldac_cfg_tmpl = LDAC_CAPS(CODEC_LDAC_SF_44100);
static esp_a2d_mcc_t s_ldac_caps = LDAC_CAPS(CODEC_LDAC_SF_44100);
static esp_a2d_mcc_t s_ldac_caps_48k = LDAC_CAPS(CODEC_LDAC_SF_48000);

/* Rate select_cfg picks for a new link when both sides have it (LDAC rate bit). */
static volatile uint8_t s_want_sf = CODEC_LDAC_SF_48000;

/* LDAC rate bits from the highest rate to the lowest. */
static const uint8_t s_sf_desc[] = { CODEC_LDAC_SF_96000, CODEC_LDAC_SF_88200, CODEC_LDAC_SF_48000,
                                     CODEC_LDAC_SF_44100 };

uint8_t codec_ldac_endpoint_rates(uint8_t sf_mask, uint32_t base_rate_hz)
{
    uint8_t own = base_rate_hz == CODEC_RATE_44K ? CODEC_LDAC_SF_44100
                : base_rate_hz == CODEC_RATE_48K ? CODEC_LDAC_SF_48000 : 0;
    sf_mask &= CODEC_LDAC_SF_44100 | CODEC_LDAC_SF_48000 | CODEC_LDAC_SF_88200 | CODEC_LDAC_SF_96000;
    bool multi = !codec_single_bit(sf_mask) && sf_mask != 0;
    return (multi && (sf_mask & own)) ? sf_mask : own;
}

void codec_ldac_set_local_rates(uint8_t sf_mask, uint32_t want_rate_hz)
{
    s_ldac_caps.cie.vendor_info.value[0] = codec_ldac_endpoint_rates(sf_mask, CODEC_RATE_44K);
    s_ldac_caps_48k.cie.vendor_info.value[0] = codec_ldac_endpoint_rates(sf_mask, CODEC_RATE_48K);
    uint8_t want = codec_rate_mask_to_ldac(codec_rate_bit(want_rate_hz));
    s_want_sf = want != 0 ? want : CODEC_LDAC_SF_48000;
}

void codec_ldac_set_want_rate(uint32_t want_rate_hz)
{
    uint8_t want = codec_rate_mask_to_ldac(codec_rate_bit(want_rate_hz));
    s_want_sf = want != 0 ? want : CODEC_LDAC_SF_48000;
}

uint8_t codec_ldac_local_rates(uint32_t base_rate_hz)
{
    const esp_a2d_mcc_t *c = codec_local_caps(&codec_ldac_ops, base_rate_hz);
    return c != NULL ? (uint8_t)(c->cie.vendor_info.value[0] & CODEC_LDAC_SF_MASK) : 0;
}

const esp_a2d_mcc_t *codec_ldac_local_caps_at(uint32_t rate_hz)
{
    if (rate_hz == CODEC_RATE_44K || rate_hz == CODEC_RATE_48K) {
        return codec_local_caps(&codec_ldac_ops, rate_hz);
    }
    uint8_t sf = codec_rate_mask_to_ldac(codec_rate_bit(rate_hz));
    if (sf == 0) {
        return NULL;
    }
    if (s_ldac_caps_48k.cie.vendor_info.value[0] & sf) {
        return &s_ldac_caps_48k;
    }
    if (s_ldac_caps.cie.vendor_info.value[0] & sf) {
        return &s_ldac_caps;
    }
    return NULL;
}

/*
 * Rate of a new configuration from the common rates: the rate of the cfg
 * input when it names exactly one common rate, else the wanted rate, else
 * the highest common rate below it, else the lowest common rate.
 */
static uint8_t pick_sf(uint8_t sf_common, const esp_a2d_mcc_t *in)
{
    if (in != NULL && codec_ldac_is_ldac(in) && in->cie.vendor_info.value_len == CODEC_LDAC_VALUE_LEN) {
        uint8_t sf = in->cie.vendor_info.value[0] & CODEC_LDAC_SF_MASK;
        if (codec_single_bit(sf) && (sf & sf_common)) {
            return sf;
        }
    }
    uint8_t want = s_want_sf;
    bool below = false;
    for (unsigned i = 0; i < sizeof(s_sf_desc); i++) {
        below = below || s_sf_desc[i] == want;
        if (below && (sf_common & s_sf_desc[i])) {
            return s_sf_desc[i];
        }
    }
    for (unsigned i = sizeof(s_sf_desc); i-- > 0;) {
        if (sf_common & s_sf_desc[i]) {
            return s_sf_desc[i];
        }
    }
    return 0;
}

static bool vd_ldac_select_cfg(const esp_a2d_mcc_t *local_caps, const esp_a2d_mcc_t *peer_caps, esp_a2d_mcc_t *cfg)
{
    if (local_caps->cie.vendor_info.value_len != CODEC_LDAC_VALUE_LEN ||
        peer_caps->cie.vendor_info.value_len != CODEC_LDAC_VALUE_LEN) {
        return false;
    }
    const uint8_t *l = local_caps->cie.vendor_info.value;
    const uint8_t *p = peer_caps->cie.vendor_info.value;
    uint8_t sf_common = (uint8_t)(l[0] & p[0] & CODEC_LDAC_SF_MASK);
    uint8_t ch_common = (uint8_t)(l[1] & p[1] & CODEC_LDAC_CH_MASK);
    uint8_t sf = pick_sf(sf_common, cfg);
    uint8_t ch = (ch_common & CODEC_LDAC_CH_STEREO) ? CODEC_LDAC_CH_STEREO
               : (ch_common & CODEC_LDAC_CH_DUAL) ? CODEC_LDAC_CH_DUAL : 0;
    if (sf == 0 || ch == 0) {
        return false;
    }
    *cfg = s_ldac_cfg_tmpl;
    cfg->cie.vendor_info.value[0] = sf;
    cfg->cie.vendor_info.value[1] = ch;
    return true;
}

static bool vd_ldac_cfg_in_caps(const esp_a2d_mcc_t *local_caps, const esp_a2d_mcc_t *cfg)
{
    if (cfg->cie.vendor_info.value_len != CODEC_LDAC_VALUE_LEN ||
        local_caps->cie.vendor_info.value_len != CODEC_LDAC_VALUE_LEN) {
        return false;
    }
    /* Reserved bits are ignored. */
    uint8_t sf = cfg->cie.vendor_info.value[0] & CODEC_LDAC_SF_MASK;
    uint8_t ch = cfg->cie.vendor_info.value[1] & CODEC_LDAC_CH_MASK;
    return codec_single_bit(sf) && codec_single_bit(ch) &&
           (sf & local_caps->cie.vendor_info.value[0]) != 0 &&
           (ch & local_caps->cie.vendor_info.value[1]) != 0;
}

/* LDAC carries the RTP header. */
const codec_vendor_desc_t codec_ldac_vendor_desc = {
    .is = codec_ldac_is_ldac,
    .select_cfg = vd_ldac_select_cfg,
    .cfg_in_caps = vd_ldac_cfg_in_caps,
    .no_rtp_hdr = false,
};

void codec_ldac_peer_mcc(const uint8_t value[2], esp_a2d_mcc_t *out)
{
    *out = s_ldac_cfg_tmpl;
    out->cie.vendor_info.value[0] = value[0];
    out->cie.vendor_info.value[1] = value[1];
}

/* --- settings for encoders opened from now on ------------------------------ */

static volatile codec_ldac_quality_t s_quality = CODEC_LDAC_Q_SQ;
static volatile uint16_t s_pkt_octets = CODEC_LDAC_PKT_AUTO;
static codec_ldac_link_t s_link;

void codec_ldac_set_quality(codec_ldac_quality_t q)
{
    if ((unsigned)q <= CODEC_LDAC_Q_MQ) {
        s_quality = q;
    }
}

codec_ldac_quality_t codec_ldac_quality(void)
{
    return s_quality;
}

unsigned codec_ldac_quality_level(codec_ldac_quality_t q)
{
    switch (q) {
    case CODEC_LDAC_Q_HQ: return CODEC_LDAC_LEVEL_HQ;
    case CODEC_LDAC_Q_MQ: return CODEC_LDAC_LEVEL_MQ;
    case CODEC_LDAC_Q_SQ:
    case CODEC_LDAC_Q_AUTO:
    default: return CODEC_LDAC_LEVEL_SQ;
    }
}

uint16_t codec_ldac_set_packet_octets(uint16_t octets)
{
    if (octets == CODEC_LDAC_PKT_AUTO || octets == CODEC_LDAC_PKT_SMALL || octets == CODEC_LDAC_PKT_LARGE) {
        s_pkt_octets = octets;
    }
    return s_pkt_octets;
}

void codec_ldac_set_link(const codec_ldac_link_t *link)
{
    if (link != NULL) {
        s_link = *link;
    } else {
        memset(&s_link, 0, sizeof(s_link));
    }
}

const char *codec_ldac_pkt_reason_name(codec_ldac_pkt_reason_t r)
{
    switch (r) {
    case CODEC_LDAC_PKT_R_OK: return "ok";
    case CODEC_LDAC_PKT_R_SET: return "set";
    case CODEC_LDAC_PKT_R_LEVEL: return "level";
    case CODEC_LDAC_PKT_R_MTU: return "mtu";
    case CODEC_LDAC_PKT_R_FEAT: return "feat?";
    case CODEC_LDAC_PKT_R_NO_EDR3: return "no3M";
    case CODEC_LDAC_PKT_R_NO_5SLOT: return "no5slotEDR";
    case CODEC_LDAC_PKT_R_TYPES: return "types";
    }
    return "?";
}

uint16_t codec_ldac_pkt_choose(unsigned level, uint16_t payload_max, const codec_ldac_link_t *link, uint16_t setting,
                               codec_ldac_pkt_reason_t *why)
{
    codec_ldac_pkt_reason_t r;
    uint16_t octets = CODEC_LDAC_PKT_SMALL;
    /* Three HQ frames with the payload header, and the packet on the baseband. */
    const unsigned large_payload = CODEC_LDAC_HDR_LEN + 3u * ldac_enc_level_frame_octets(LDAC_ENC_LEVEL_HQ);
    const unsigned large_bb = large_payload + (CODEC_LDAC_PKT_OVERHEAD - CODEC_LDAC_HDR_LEN);
    if (setting == CODEC_LDAC_PKT_SMALL || setting == CODEC_LDAC_PKT_LARGE) {
        octets = setting;
        r = CODEC_LDAC_PKT_R_SET;
    } else if (level != CODEC_LDAC_LEVEL_HQ) {
        r = CODEC_LDAC_PKT_R_LEVEL;
    } else if (payload_max < large_payload) {
        r = CODEC_LDAC_PKT_R_MTU;
    } else if (link == NULL || !link->known) {
        r = CODEC_LDAC_PKT_R_FEAT;
    } else if (!link->peer_edr3) {
        r = CODEC_LDAC_PKT_R_NO_EDR3;
    } else if (!link->peer_edr_5slot) {
        r = CODEC_LDAC_PKT_R_NO_5SLOT;
    } else if (link->max_bb != 0 && link->max_bb < large_bb) {
        r = CODEC_LDAC_PKT_R_TYPES;
    } else {
        octets = CODEC_LDAC_PKT_LARGE;
        r = CODEC_LDAC_PKT_R_OK;
    }
    if (why != NULL) {
        *why = r;
    }
    return octets;
}

/* --- encoder ---------------------------------------------------------------- */

/* Frames per packet of a level within a budget; 0 if the level is not usable (fewer than two fit). */
static unsigned frames_per_packet(unsigned budget, unsigned level)
{
    if (budget == 0) {
        return 0;
    }
    unsigned n = budget / ldac_enc_level_frame_octets((ldac_enc_level_t)level);
    if (n < CODEC_LDAC_FPP_MIN) {
        return 0;
    }
    return n > CODEC_LDAC_FPP_MAX ? CODEC_LDAC_FPP_MAX : n;
}

#ifdef ESP_PLATFORM
#define block_alloc(bytes) heap_caps_aligned_alloc(8, (bytes), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#define block_free(p) heap_caps_free(p)
#else
#define block_alloc(bytes) malloc(bytes)   /* at least 8-octet aligned on the host */
#define block_free(p) free(p)
#endif

static codec_ldac_mem_t s_last_mem;
static uint32_t s_last_block_bytes;

/* The block held between links (codec_ldac_reserve()). */
static struct {
    void *block;          /* held while no encoder uses it; NULL: none */
    uint32_t bytes;       /* its size, kept while an encoder uses it */
    bool keep;            /* reserve() in force: the close of its user keeps it */
    codec_enc_t *user;    /* the open encoder using it */
} s_res;

/* The block the highest local LDAC rate needs, in the larger channel mode. */
static size_t reserve_size(void)
{
    const uint8_t sf = (uint8_t)(s_ldac_caps.cie.vendor_info.value[0] | s_ldac_caps_48k.cie.vendor_info.value[0]);
    static const uint32_t hz[] = { CODEC_RATE_96K, CODEC_RATE_88K, CODEC_RATE_48K, CODEC_RATE_44K };
    for (unsigned i = 0; i < sizeof(s_sf_desc); i++) {
        if (sf & s_sf_desc[i]) {
            size_t a = ldac_enc_block_bytes(hz[i], LDAC_ENC_STEREO);
            size_t b = ldac_enc_block_bytes(hz[i], LDAC_ENC_DUAL_CHANNEL);
            return a > b ? a : b;
        }
    }
    return 0;
}

/* Gives the held block back, if any. */
static void res_drop(void)
{
    if (s_res.block != NULL) {
        block_free(s_res.block);
        s_res.block = NULL;
        s_res.bytes = 0;
    }
}

/*
 * The held block for an encoder that needs `need` octets; NULL when none
 * is held. One held at a smaller size is given back first, so that it and
 * the encoder's own block are never held at once.
 */
static void *res_take(size_t need)
{
    if (s_res.block != NULL && s_res.bytes < need) {
        res_drop();
    }
    return s_res.block;
}

/* At the close of enc: the reserved block it used is kept for the next link, or freed with enc's. */
static void res_close(codec_enc_t *enc)
{
    if (enc != s_res.user) {
        return;
    }
    s_res.user = NULL;
    if (s_res.keep && s_res.block == NULL) {
        s_res.block = enc->block;   /* s_res.bytes still holds its size */
        enc->block = NULL;
    } else {
        s_res.bytes = s_res.block != NULL ? s_res.bytes : 0;
    }
}

bool codec_ldac_reserve(void)
{
    s_res.keep = true;
    if (s_res.user != NULL) {
        return true;
    }
    const size_t want = reserve_size();
    if (s_res.block != NULL && s_res.bytes == want) {
        return true;
    }
    res_drop();   /* the local rates changed since: the size follows, up or down */
    if (want == 0) {
        return false;
    }
    s_res.block = block_alloc(want);
    s_res.bytes = s_res.block != NULL ? (uint32_t)want : 0;
    return s_res.block != NULL;
}

void codec_ldac_reserve_release(void)
{
    s_res.keep = false;
    res_drop();
}

uint32_t codec_ldac_reserved_bytes(void)
{
    return s_res.block != NULL ? s_res.bytes : 0;
}

codec_ldac_mem_t codec_ldac_last_mem(uint32_t *block_bytes)
{
    if (block_bytes != NULL) {
        *block_bytes = s_last_block_bytes;
    }
    return s_last_mem;
}

codec_ldac_mem_t codec_ldac_mem(const codec_enc_t *enc)
{
    return enc == NULL || enc->e == NULL ? CODEC_LDAC_MEM_NONE
         : enc == s_res.user             ? CODEC_LDAC_MEM_RESERVED
         : enc->block != NULL            ? CODEC_LDAC_MEM_BLOCK
                                         : CODEC_LDAC_MEM_PARTS;
}

static esp_err_t be_ldac_open(const esp_a2d_mcc_t *cfg, codec_enc_t **out)
{
    if (out == NULL || !codec_ldac_is_ldac(cfg)) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    uint32_t rate = codec_cfg_rate(cfg);
    uint8_t ch = cfg->cie.vendor_info.value[1] & CODEC_LDAC_CH_MASK;
    if (cfg->cie.vendor_info.value_len != CODEC_LDAC_VALUE_LEN || rate == 0 ||
        (ch != CODEC_LDAC_CH_STEREO && ch != CODEC_LDAC_CH_DUAL)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    codec_enc_t *enc = calloc(1, sizeof(*enc));
    if (enc == NULL) {
        return ESP_ERR_NO_MEM;
    }
    unsigned start = codec_ldac_quality_level(s_quality);
    ldac_enc_chmode_t mode = ch == CODEC_LDAC_CH_STEREO ? LDAC_ENC_STEREO : LDAC_ENC_DUAL_CHANNEL;
    /*
     * Everything the encoder holds while open in one internal block sized
     * for this rate: the block held between links when there is one, else
     * one taken now. One allocation that either succeeds whole or not at
     * all leaves nothing for later allocations to split. Without such a
     * block, the parts come from the heap one by one: the largest, the
     * library's state, is smaller than the block, so this can still
     * succeed on a fragmented heap (the table copies may then stay in
     * flash).
     */
    const size_t block_bytes = ldac_enc_block_bytes(rate, mode);
    void *held = res_take(block_bytes);
    if (held != NULL) {
        enc->e = ldac_enc_open_block(rate, mode, (ldac_enc_level_t)start, held, s_res.bytes);
        if (enc->e != NULL) {
            enc->block = held;
            s_res.block = NULL;
            s_res.user = enc;
        }
    }
    if (enc->e == NULL) {
        enc->block = block_alloc(block_bytes);
    }
    if (enc->e == NULL && enc->block != NULL) {
        enc->e = ldac_enc_open_block(rate, mode, (ldac_enc_level_t)start, enc->block, block_bytes);
        if (enc->e == NULL) {
            block_free(enc->block);
            enc->block = NULL;
        }
    }
    s_last_mem = enc->e == NULL ? CODEC_LDAC_MEM_PARTS : enc == s_res.user ? CODEC_LDAC_MEM_RESERVED : CODEC_LDAC_MEM_BLOCK;
    s_last_block_bytes = (uint32_t)block_bytes;
    if (enc->e == NULL) {
        enc->e = ldac_enc_open(rate, mode, (ldac_enc_level_t)start);
    }
    if (enc->e == NULL) {
        s_last_mem = CODEC_LDAC_MEM_NONE;
        free(enc);
        return ESP_ERR_NO_MEM;
    }
    enc->rate_hz = rate;
    enc->frame_samples = (uint16_t)ldac_enc_frame_samples(rate);
    enc->pkt_setting = s_pkt_octets;
    enc->link = s_link;
    enc->ceiling = CODEC_LDAC_LEVELS;
    enc->wanted = (uint8_t)start;
    *out = enc;
    return ESP_OK;
}

unsigned codec_ldac_link_ceiling(const codec_enc_t *enc)
{
    return enc != NULL ? enc->ceiling : CODEC_LDAC_LEVELS;
}

bool codec_ldac_tables_internal(const codec_enc_t *enc)
{
    return enc != NULL && ldac_enc_tables_internal(enc->e);
}

size_t codec_ldac_tables_bytes(uint32_t rate_hz)
{
    return ldac_enc_tables_bytes(rate_hz);
}

size_t codec_ldac_tables_held(void)
{
    return ldac_enc_tables_held();
}

/* Frame octets per packet of `level` on this encoder's link; 0 before packet_plan(). */
static unsigned level_budget(const codec_enc_t *enc, unsigned level, codec_ldac_pkt_reason_t *why)
{
    if (enc->payload_max <= CODEC_LDAC_HDR_LEN) {
        if (why != NULL) {
            *why = CODEC_LDAC_PKT_R_MTU;
        }
        return 0;
    }
    unsigned budget = enc->payload_max - CODEC_LDAC_HDR_LEN;
    unsigned octets = codec_ldac_pkt_choose(level, enc->payload_max, &enc->link, enc->pkt_setting, why);
    return budget < octets ? budget : octets;
}

uint16_t codec_ldac_pkt_in_force(const codec_enc_t *enc, codec_ldac_pkt_reason_t *why)
{
    if (enc == NULL || enc->payload_max == 0) {
        if (why != NULL) {
            *why = CODEC_LDAC_PKT_R_MTU;
        }
        return 0;
    }
    return (uint16_t)level_budget(enc, (unsigned)ldac_enc_level(enc->e), why);
}

bool codec_ldac_level_packet(const codec_enc_t *enc, unsigned level, uint16_t *frames, uint16_t *payload)
{
    if (enc == NULL || enc->ceiling >= CODEC_LDAC_LEVELS || level >= CODEC_LDAC_LEVELS) {
        return false;
    }
    unsigned n = frames_per_packet(level_budget(enc, level, NULL), level);
    if (n == 0) {
        return false;
    }
    if (frames != NULL) {
        *frames = (uint16_t)(n * enc->frame_samples);
    }
    if (payload != NULL) {
        *payload = (uint16_t)(CODEC_LDAC_HDR_LEN + n * ldac_enc_level_frame_octets((ldac_enc_level_t)level));
    }
    return true;
}

/* Level to use: the wanted one, lowered to the link ceiling. */
static unsigned target_level(const codec_enc_t *enc)
{
    unsigned w = enc->wanted;
    if (w >= CODEC_LDAC_LEVELS) {
        w = CODEC_LDAC_LEVELS - 1;
    }
    return w < enc->ceiling ? enc->ceiling : w;
}

static esp_err_t be_ldac_packet_plan(codec_enc_t *enc, uint16_t payload_max, codec_plan_t *plan)
{
    if (payload_max <= CODEC_LDAC_HDR_LEN) {
        return ESP_ERR_INVALID_SIZE;
    }
    uint16_t prev = enc->payload_max;
    enc->payload_max = payload_max;
    unsigned ceiling = CODEC_LDAC_LEVELS;
    for (unsigned l = 0; l < CODEC_LDAC_LEVELS; l++) {
        if (frames_per_packet(level_budget(enc, l, NULL), l) != 0) {
            ceiling = l;
            break;
        }
    }
    if (ceiling == CODEC_LDAC_LEVELS) {
        enc->payload_max = prev;
        return ESP_ERR_INVALID_SIZE;
    }
    enc->ceiling = (uint8_t)ceiling;

    memset(plan, 0, sizeof(*plan));
    plan->rate_hz = enc->rate_hz;
    unsigned tl = target_level(enc);
    plan->pattern[0] = (uint16_t)(frames_per_packet(level_budget(enc, tl, NULL), tl) * enc->frame_samples);
    plan->len = 1;
    /* The stream task sizes its buffers once per stream: cover every level the link can carry. */
    for (unsigned l = ceiling; l < CODEC_LDAC_LEVELS; l++) {
        unsigned n = frames_per_packet(level_budget(enc, l, NULL), l);
        unsigned frames = n * enc->frame_samples;
        unsigned octets = CODEC_LDAC_HDR_LEN + n * ldac_enc_level_frame_octets((ldac_enc_level_t)l);
        if (frames > plan->max_frames) {
            plan->max_frames = (uint16_t)frames;
        }
        if (octets > plan->max_payload) {
            plan->max_payload = (uint16_t)octets;
        }
    }
    return ESP_OK;
}

typedef int (*ldac_frame_fn)(ldac_enc_t *e, const void *pcm, uint8_t *out, size_t out_cap);

static int frame_s16(ldac_enc_t *e, const void *pcm, uint8_t *out, size_t out_cap)
{
    return ldac_enc_encode_s16(e, (const int16_t *)pcm, out, out_cap);
}

static int frame_s24(ldac_enc_t *e, const void *pcm, uint8_t *out, size_t out_cap)
{
    return ldac_enc_encode_s24(e, (const int32_t *)pcm, out, out_cap);
}

/*
 * Whole LDAC frames of `frames` PCM frames (a multiple of the frame size,
 * 128 or 256, else -1),
 * as many as out_cap holds, at most CODEC_LDAC_FRAMES_MAX.
 */
static int encode_packet(codec_enc_t *enc, const void *pcm, size_t sample_bytes, uint32_t frames,
                         uint8_t *out, size_t out_cap, uint32_t *frames_consumed, uint16_t *number_frame,
                         ldac_frame_fn fn)
{
    *frames_consumed = 0;
    *number_frame = 0;
    const unsigned fs = enc->frame_samples;
    if (frames == 0 || frames % fs != 0 || out_cap <= CODEC_LDAC_HDR_LEN) {
        return -1;
    }
    const unsigned octets = ldac_enc_level_frame_octets(ldac_enc_level(enc->e));
    unsigned n = frames / fs;
    unsigned fit = (unsigned)((out_cap - CODEC_LDAC_HDR_LEN) / octets);
    if (n > fit) {
        n = fit;
    }
    if (n > CODEC_LDAC_FRAMES_MAX) {
        n = CODEC_LDAC_FRAMES_MAX;
    }
    if (n == 0) {
        return -1;
    }
    const uint8_t *in = pcm;
    uint8_t *p = out + CODEC_LDAC_HDR_LEN;
    for (unsigned i = 0; i < n; i++) {
        /* The room left in the buffer, not just the frame: a library that overruns a frame may use it. */
        if (fn(enc->e, in, p, (size_t)(out + out_cap - p)) != (int)octets) {
            return -1;
        }
        in += (size_t)fs * CODEC_CHANNELS * sample_bytes;
        p += octets;
    }
    out[0] = (uint8_t)(n & CODEC_LDAC_HDR_NUM_MASK);   /* not fragmented: F, S, L zero */
    *frames_consumed = n * fs;
    *number_frame = (uint16_t)n;
    return (int)(CODEC_LDAC_HDR_LEN + n * octets);
}

static int be_ldac_encode(codec_enc_t *enc, const int16_t *pcm, uint32_t frames,
                          uint8_t *out, size_t out_cap,
                          uint32_t *frames_consumed, uint16_t *number_frame)
{
    return encode_packet(enc, pcm, sizeof(int16_t), frames, out, out_cap, frames_consumed, number_frame, frame_s16);
}

static int be_ldac_encode_s24(codec_enc_t *enc, const int32_t *pcm, uint32_t frames,
                              uint8_t *out, size_t out_cap,
                              uint32_t *frames_consumed, uint16_t *number_frame)
{
    return encode_packet(enc, pcm, sizeof(int32_t), frames, out, out_cap, frames_consumed, number_frame, frame_s24);
}

/* As encode_packet() for 24-bit samples, each frame fetched into the encoder's input area first. */
static int be_ldac_encode_pull_s24(codec_enc_t *enc, codec_pull_fn pull, void *arg, uint32_t frames,
                                   uint8_t *out, size_t out_cap,
                                   uint32_t *frames_consumed, uint16_t *number_frame, uint32_t *frames_real)
{
    *frames_consumed = 0;
    *number_frame = 0;
    *frames_real = 0;
    const unsigned fs = enc->frame_samples;
    size_t bytes;
    int32_t *in = ldac_enc_staging_s24(enc->e, &bytes);
    if (in == NULL || frames == 0 || frames % fs != 0 || out_cap <= CODEC_LDAC_HDR_LEN) {
        return -1;
    }
    const unsigned octets = ldac_enc_level_frame_octets(ldac_enc_level(enc->e));
    unsigned n = frames / fs;
    unsigned fit = (unsigned)((out_cap - CODEC_LDAC_HDR_LEN) / octets);
    if (n > fit) {
        n = fit;
    }
    if (n > CODEC_LDAC_FRAMES_MAX) {
        n = CODEC_LDAC_FRAMES_MAX;
    }
    if (n == 0) {
        return -1;
    }
    uint8_t *p = out + CODEC_LDAC_HDR_LEN;
    uint32_t real = 0;
    for (unsigned i = 0; i < n; i++) {
        real += pull(arg, in, fs);
        if (ldac_enc_encode_staged_s24(enc->e, p, (size_t)(out + out_cap - p)) != (int)octets) {
            *frames_real = real;
            return -1;
        }
        p += octets;
    }
    out[0] = (uint8_t)(n & CODEC_LDAC_HDR_NUM_MASK);   /* not fragmented: F, S, L zero */
    *frames_consumed = n * fs;
    *number_frame = (uint16_t)n;
    *frames_real = real;
    return (int)(CODEC_LDAC_HDR_LEN + n * octets);
}

static bool be_ldac_pull_ready(codec_enc_t *enc)
{
    size_t bytes;
    return enc != NULL && ldac_enc_staging_s24(enc->e, &bytes) != NULL;
}

/* Nothing to clear: renew() gave the encoder fresh state before the stream started. No allocation. */
static void be_ldac_reset(codec_enc_t *enc)
{
    (void)enc;
}

static void be_ldac_close(codec_enc_t *enc)
{
    if (enc != NULL) {
        ldac_enc_close(enc->e);
        res_close(enc);
        block_free(enc->block);
        free(enc);
    }
}

/*
 * The level to use is put in force first, so the reset sets the encoder up
 * at that level: the new stream starts exactly as a newly opened encoder at
 * that level would, whatever levels the previous stream went through.
 */
static esp_err_t be_ldac_renew(codec_enc_t *enc)
{
    ldac_enc_set_level(enc->e, (ldac_enc_level_t)target_level(enc));
    if (!ldac_enc_reset(enc->e)) {
        return ESP_ERR_NO_MEM;
    }
    enc->fresh = true;
    return ESP_OK;
}

static unsigned be_ldac_levels(const codec_enc_t *enc)
{
    (void)enc;
    return CODEC_LDAC_LEVELS;
}

static void be_ldac_set_level(codec_enc_t *enc, unsigned level)
{
    enc->wanted = (uint8_t)(level < CODEC_LDAC_LEVELS ? level : CODEC_LDAC_LEVELS - 1);
}

static bool be_ldac_plan_refresh(codec_enc_t *enc, codec_plan_t *plan, unsigned *level, uint32_t *bitrate_bps)
{
    bool changed = enc->fresh;
    enc->fresh = false;

    unsigned target = target_level(enc);
    if ((unsigned)ldac_enc_level(enc->e) != target && ldac_enc_set_level(enc->e, (ldac_enc_level_t)target)) {
        changed = true;
    }
    unsigned cur = (unsigned)ldac_enc_level(enc->e);
    uint16_t frames = (uint16_t)(frames_per_packet(level_budget(enc, cur, NULL), cur) * enc->frame_samples);
    if (plan->len != 1 || plan->pattern[0] != frames) {
        plan->pattern[0] = frames;
        plan->len = 1;
        plan->pos = 0;
        changed = true;
    }
    if (level != NULL) {
        *level = cur;
    }
    if (bitrate_bps != NULL) {
        *bitrate_bps = ldac_enc_level_bitrate((ldac_enc_level_t)cur, enc->rate_hz);
    }
    return changed;
}

const codec_ops_t codec_ldac_ops = {
    .name = "LDAC",
    .local_caps = &s_ldac_caps,
    .local_caps_48k = &s_ldac_caps_48k,
    .uses_rtp_header = true,
    /* RTP header sent; the stack writes no SBC header octet, so the payload may use it */
    .audio_mtu_extra = 1,
    .open = be_ldac_open,
    .packet_plan = be_ldac_packet_plan,
    .encode = be_ldac_encode,
    .encode_s24 = be_ldac_encode_s24,
    .encode_pull_s24 = be_ldac_encode_pull_s24,
    .pull_ready = be_ldac_pull_ready,
    .reset = be_ldac_reset,
    .close = be_ldac_close,
    .renew = be_ldac_renew,
    .levels = be_ldac_levels,
    .set_level = be_ldac_set_level,
    .plan_refresh = be_ldac_plan_refresh,
};
