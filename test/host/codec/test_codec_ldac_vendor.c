/*
 * LDAC in the vendor codec operations and the back-end lookup.
 *
 * Built twice. With LDAC (codec.vendor_ops_ldac): the local capabilities,
 * select_cfg against peer capabilities (rates, channel modes, value
 * lengths, reserved bits), cfg_in_caps single-bit rules, no_rtp_hdr, the
 * back-end lookup, codec_cfg_rate() and open(); the multi-rate endpoint
 * (every local mask x peer mask x wanted rate x cfg input against a model
 * of the rule, the capabilities codec_ldac_set_local_rates() builds, and
 * codec_switch_cfg() returning the requested rate). Without LDAC
 * (codec.vendor_ops_noldac): LDAC is refused like any unknown vendor codec.
 * aptX and aptX HD answers are unchanged next to LDAC in both builds.
 */

#include <stdbool.h>
#include <string.h>

#include "check.h"
#include "codec.h"
#include "codec_priv.h"
#include "codec_select.h"

static const uint8_t LDAC_VID[4] = { 0x2D, 0x01, 0x00, 0x00 };
static const uint8_t LDAC_CID[2] = { 0xAA, 0x00 };

static esp_a2d_mcc_t ldac_n(const uint8_t *value, uint8_t len)
{
    esp_a2d_mcc_t m;
    memset(&m, 0xA5, sizeof(m)); /* garbage outside the used octets */
    m.type = ESP_A2D_MCT_NON_A2DP;
    memcpy(m.cie.vendor_info.vendor_id, LDAC_VID, 4);
    memcpy(m.cie.vendor_info.codec_id, LDAC_CID, 2);
    m.cie.vendor_info.value_len = len;
    if (len) {
        memcpy(m.cie.vendor_info.value, value, len);
    }
    return m;
}

static esp_a2d_mcc_t ldac(uint8_t v0, uint8_t v1)
{
    const uint8_t v[2] = { v0, v1 };
    return ldac_n(v, 2);
}

#if CODEC_LDAC_ENABLED
struct select_case {
    const char *what;
    esp_a2d_mcc_t peer;
    bool ok;
    uint8_t ch;      /* expected channel bit */
};

static void select_cases(const esp_a2d_mcc_t *local, uint8_t sf, uint8_t other_sf)
{
    const uint8_t three[3] = { 0x3F, 0x07, 0x00 };
    const uint8_t one[1] = { 0x3F };
    struct select_case cases[] = {
        { "all rates, stereo + dual",        ldac(0x3F, 0x03), true, 0x01 },
        { "all rates, stereo + dual + mono", ldac(0x3F, 0x07), true, 0x01 },
        { "AOSP source set, stereo + dual",  ldac(0x3C, 0x03), true, 0x01 },
        { "our rate only, stereo",           ldac(sf, 0x01), true, 0x01 },
        { "no stereo: dual",                 ldac(0x3F, 0x06), true, 0x02 },
        { "dual only",                       ldac(sf, 0x02), true, 0x02 },
        { "reserved bits set",               ldac((uint8_t)(0xC0 | sf), 0xF9), true, 0x01 },
        { "mono only",                       ldac(0x3F, 0x04), false, 0 },
        { "no channel mode",                 ldac(0x3F, 0x00), false, 0 },
        { "rate missing",                    ldac((uint8_t)(0x3F & ~sf), 0x07), false, 0 },
        { "other rate only",                 ldac(other_sf, 0x07), false, 0 },
        { "88.2 / 96 kHz only",              ldac(0x0C, 0x07), false, 0 },
        { "value_len 1",                     ldac_n(one, 1), false, 0 },
        { "value_len 3",                     ldac_n(three, 3), false, 0 },
        { "aptX peer",                       *codec_aptx_ops.local_caps, false, 0 },
        { "SBC peer",                        *codec_sbc_ops.local_caps, false, 0 },
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (int rep = 0; rep < 2; rep++) {
            esp_a2d_mcc_t cfg;
            memset(&cfg, rep ? 0x00 : 0xFF, sizeof(cfg));
            bool ok = codec_vendor_select_cfg(local, &cases[i].peer, &cfg);
            if (ok != cases[i].ok) {
                fprintf(stderr, "select_cfg(%s) at 0x%02x = %d, expected %d\n", cases[i].what, sf, ok, cases[i].ok);
                check_failures++;
                continue;
            }
            if (!ok) {
                continue;
            }
            CHECK(codec_ldac_is_ldac(&cfg));
            CHECK_EQ(cfg.cie.vendor_info.value_len, 2);
            CHECK_EQ(cfg.cie.vendor_info.value[0], sf);
            CHECK_EQ(cfg.cie.vendor_info.value[1], cases[i].ch);
            /* What select_cfg picks passes cfg_in_caps, has our rate and opens. */
            CHECK(codec_vendor_cfg_in_caps(local, &cfg));
            CHECK_EQ(codec_cfg_rate(&cfg), sf == CODEC_LDAC_SF_48000 ? 48000 : 44100);
            CHECK(!codec_vendor_no_rtp_hdr(&cfg));
            CHECK(codec_for_mcc(&cfg) == &codec_ldac_ops);
            codec_enc_t *enc = NULL;
            CHECK_EQ(codec_ldac_ops.open(&cfg, &enc), ESP_OK);
            codec_ldac_ops.close(enc);
        }
    }
    /* A local aptX endpoint does not take an LDAC peer, and the other way round. */
    esp_a2d_mcc_t cfg;
    esp_a2d_mcc_t peer = ldac(0x3F, 0x07);
    CHECK(!codec_vendor_select_cfg(codec_aptx_ops.local_caps, &peer, &cfg));
    CHECK(!codec_vendor_select_cfg(local, codec_aptx_ops.local_caps, &cfg));
    CHECK(!codec_vendor_select_cfg(local, &peer, NULL));
}

static void in_caps_cases(const esp_a2d_mcc_t *local, uint8_t sf, uint8_t other_sf)
{
    const uint8_t three[3] = { sf, 0x01, 0x00 };
    struct {
        const char *what;
        esp_a2d_mcc_t cfg;
        bool ok;
    } cases[] = {
        { "stereo",                   ldac(sf, 0x01), true },
        { "dual channel",             ldac(sf, 0x02), true },
        { "reserved bits ignored",    ldac((uint8_t)(0xC0 | sf), 0xF9), true },
        { "mono",                     ldac(sf, 0x04), false },
        { "two channel modes",        ldac(sf, 0x03), false },
        { "two rates",                ldac((uint8_t)(sf | other_sf), 0x01), false },
        { "other rate",               ldac(other_sf, 0x01), false },
        { "no rate",                  ldac(0x00, 0x01), false },
        { "value_len 3",              ldac_n(three, 3), false },
        { "the local capability",     *local, false },
        { "aptX",                     *codec_aptx_ops.local_caps, false },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        bool ok = codec_vendor_cfg_in_caps(local, &cases[i].cfg);
        if (ok != cases[i].ok) {
            fprintf(stderr, "cfg_in_caps(%s) at 0x%02x = %d, expected %d\n", cases[i].what, sf, ok, cases[i].ok);
            check_failures++;
        }
    }
    /* An LDAC configuration against a local aptX capability, and the other way round. */
    esp_a2d_mcc_t cfg = ldac(sf, 0x01);
    CHECK(!codec_vendor_cfg_in_caps(codec_aptx_ops.local_caps, &cfg));
    CHECK(!codec_vendor_cfg_in_caps(local, codec_aptx_ops.local_caps));
}

static void ldac_tests(void)
{
    const esp_a2d_mcc_t *l44 = codec_local_caps(&codec_ldac_ops, 44100);
    const esp_a2d_mcc_t *l48 = codec_local_caps(&codec_ldac_ops, 48000);

    /* Local capabilities: one rate, stereo and dual channel, IDs LSB first. */
    for (int i = 0; i < 2; i++) {
        const esp_a2d_mcc_t *l = i ? l48 : l44;
        CHECK(l != NULL);
        CHECK_EQ(l->type, ESP_A2D_MCT_NON_A2DP);
        CHECK(memcmp(l->cie.vendor_info.vendor_id, LDAC_VID, 4) == 0);
        CHECK(memcmp(l->cie.vendor_info.codec_id, LDAC_CID, 2) == 0);
        CHECK_EQ(l->cie.vendor_info.value_len, 2);
        CHECK_EQ(l->cie.vendor_info.value[0], i ? 0x10 : 0x20);
        CHECK_EQ(l->cie.vendor_info.value[1], 0x03);
        CHECK(codec_for_mcc(l) == &codec_ldac_ops);
    }
    CHECK(codec_ldac_ops.uses_rtp_header);
    CHECK_EQ(codec_ldac_ops.audio_mtu_extra, 1);
    CHECK(codec_ldac_ops.encode_s24 != NULL);
    CHECK(codec_ldac_ops.renew != NULL && codec_ldac_ops.levels != NULL &&
          codec_ldac_ops.set_level != NULL && codec_ldac_ops.plan_refresh != NULL);
    /* The fixed-rate back ends have no level operations. */
    CHECK(codec_aptx_ops.renew == NULL && codec_aptx_ops.plan_refresh == NULL);
    CHECK(codec_sbc_ops.levels == NULL && codec_sbc_ops.set_level == NULL);

    select_cases(l48, CODEC_LDAC_SF_48000, CODEC_LDAC_SF_44100);
    select_cases(l44, CODEC_LDAC_SF_44100, CODEC_LDAC_SF_48000);
    in_caps_cases(l48, CODEC_LDAC_SF_48000, CODEC_LDAC_SF_44100);
    in_caps_cases(l44, CODEC_LDAC_SF_44100, CODEC_LDAC_SF_48000);

    /* Rate of configurations: single-valued only; the four rates of the table. */
    esp_a2d_mcc_t two_rates = ldac(0x30, 0x01), r96 = ldac(0x04, 0x01), r88 = ldac(0x08, 0x01);
    esp_a2d_mcc_t r176 = ldac(0x02, 0x01), r192 = ldac(0x01, 0x01);
    CHECK_EQ(codec_cfg_rate(&two_rates), 0);
    CHECK_EQ(codec_cfg_rate(&r96), 96000);
    CHECK_EQ(codec_cfg_rate(&r88), 88200);
    CHECK_EQ(codec_cfg_rate(&r176), 0);
    CHECK_EQ(codec_cfg_rate(&r192), 0);

    /* open(): mono, both channel modes, other rates and other codecs are refused. */
    codec_enc_t *enc = NULL;
    esp_a2d_mcc_t mono = ldac(0x10, 0x04), both = ldac(0x10, 0x03), dual = ldac(0x20, 0x02);
    const uint8_t three[3] = { 0x10, 0x01, 0 };
    esp_a2d_mcc_t len3 = ldac_n(three, 3);
    CHECK_EQ(codec_ldac_ops.open(&mono, &enc), ESP_ERR_NOT_SUPPORTED);
    CHECK_EQ(codec_ldac_ops.open(&both, &enc), ESP_ERR_NOT_SUPPORTED);
    CHECK_EQ(codec_ldac_ops.open(&r176, &enc), ESP_ERR_NOT_SUPPORTED);
    CHECK_EQ(codec_ldac_ops.open(&r192, &enc), ESP_ERR_NOT_SUPPORTED);
    CHECK_EQ(codec_ldac_ops.open(&r96, &enc), ESP_OK);
    codec_ldac_ops.close(enc);
    CHECK_EQ(codec_ldac_ops.open(&r88, &enc), ESP_OK);
    codec_ldac_ops.close(enc);
    CHECK_EQ(codec_ldac_ops.open(&len3, &enc), ESP_ERR_NOT_SUPPORTED);
    CHECK_EQ(codec_ldac_ops.open(codec_aptx_ops.local_caps, &enc), ESP_ERR_INVALID_ARG);
    CHECK_EQ(codec_ldac_ops.open(&dual, &enc), ESP_OK);
    codec_ldac_ops.close(enc);
    CHECK_EQ(codec_ldac_ops.open(&dual, NULL), ESP_ERR_INVALID_ARG);
}

/* The four rate bits, highest rate first. */
static const uint8_t SF_DESC[4] = { 0x04, 0x08, 0x10, 0x20 };

static uint32_t sf_rate(uint8_t sf)
{
    return sf == 0x04 ? 96000 : sf == 0x08 ? 88200 : sf == 0x10 ? 48000 : sf == 0x20 ? 44100 : 0;
}

/* Model of select_cfg's rate: 0 if none. */
static uint8_t model_sf(uint8_t common, uint8_t in_sf, uint8_t want_sf)
{
    if (in_sf != 0 && (in_sf & (in_sf - 1)) == 0 && (in_sf & common)) {
        return in_sf;
    }
    bool below = false;
    for (int i = 0; i < 4; i++) {
        below = below || SF_DESC[i] == want_sf;
        if (below && (common & SF_DESC[i])) {
            return SF_DESC[i];
        }
    }
    for (int i = 3; i >= 0; i--) {
        if (common & SF_DESC[i]) {
            return SF_DESC[i];
        }
    }
    return 0;
}

static void multi_rate_select(void)
{
    /* cfg inputs: none (garbage), each single rate, two rates, a non-LDAC configuration */
    unsigned n = 0;
    for (uint8_t lm = 1; lm < 16; lm++) {
        const uint8_t lmask = (uint8_t)(lm << 2);
        const esp_a2d_mcc_t local = ldac(lmask, 0x03);
        for (uint8_t pm = 0; pm < 16; pm++) {
            const uint8_t pmask = (uint8_t)(pm << 2);
            const esp_a2d_mcc_t peer = ldac((uint8_t)(pmask | 0xC3), 0x07);   /* reserved bits set */
            for (int w = 0; w < 4; w++) {
                codec_ldac_set_local_rates(0, sf_rate(SF_DESC[w]));
                for (int in = -2; in < 4; in++) {
                    esp_a2d_mcc_t cfg;
                    uint8_t in_sf = 0;
                    if (in == -2) {
                        memset(&cfg, 0xA5, sizeof(cfg));
                    } else if (in == -1) {
                        cfg = ldac(0x30, 0x01);
                        in_sf = 0x30;
                    } else {
                        cfg = ldac(SF_DESC[in], 0x01);
                        in_sf = SF_DESC[in];
                    }
                    const uint8_t want = model_sf((uint8_t)(lmask & pmask), in_sf, SF_DESC[w]);
                    const bool ok = codec_vendor_select_cfg(&local, &peer, &cfg);
                    n++;
                    if (ok != (want != 0) || (ok && cfg.cie.vendor_info.value[0] != want)) {
                        fprintf(stderr, "multi-rate select: local 0x%02x peer 0x%02x want 0x%02x in 0x%02x: %d 0x%02x,"
                                " expected 0x%02x\n", lmask, pmask, SF_DESC[w], in_sf, ok,
                                ok ? cfg.cie.vendor_info.value[0] : 0, want);
                        check_failures++;
                        continue;
                    }
                    if (ok) {
                        CHECK_EQ(cfg.cie.vendor_info.value[1], 0x01);
                        CHECK(codec_vendor_cfg_in_caps(&local, &cfg));
                        CHECK_EQ(codec_cfg_rate(&cfg), sf_rate(want));
                    }
                }
            }
        }
    }
    CHECK_EQ(n, 15u * 16u * 4u * 6u);
    /* A configuration outside the local mask is refused, whatever the peer. */
    const esp_a2d_mcc_t low = ldac(0x30, 0x03);
    esp_a2d_mcc_t c96 = ldac(0x04, 0x01), c48 = ldac(0x10, 0x01);
    CHECK(!codec_vendor_cfg_in_caps(&low, &c96));
    CHECK(codec_vendor_cfg_in_caps(&low, &c48));
    codec_ldac_set_local_rates(0, 0);
}

static void multi_rate_endpoint(void)
{
    const esp_a2d_mcc_t *l44 = codec_local_caps(&codec_ldac_ops, 44100);
    const esp_a2d_mcc_t *l48 = codec_local_caps(&codec_ldac_ops, 48000);
    struct {
        uint8_t mask;
        uint8_t v44, v48;
        uint8_t at88, at96;   /* rate bits of the capability codec_ldac_local_caps_at() returns, 0 for NULL */
    } cases[] = {
        { 0x00, 0x20, 0x10, 0, 0 },          /* no rate bit: single-rate */
        { 0x10, 0x20, 0x10, 0, 0 },          /* one rate: single-rate */
        { 0x04, 0x20, 0x10, 0, 0 },
        { 0x30, 0x30, 0x30, 0, 0 },          /* 44.1 and 48 kHz */
        { 0x3C, 0x3C, 0x3C, 0x3C, 0x3C },    /* all four */
        { 0x14, 0x20, 0x14, 0, 0x14 },       /* 48 and 96 kHz: the 44.1 kHz endpoint keeps its rate */
        { 0x28, 0x28, 0x10, 0x28, 0 },
        { 0xFF, 0x3C, 0x3C, 0x3C, 0x3C },    /* reserved bits and 176.4 / 192 kHz dropped */
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        codec_ldac_set_local_rates(cases[i].mask, 96000);
        CHECK_EQ(l44->cie.vendor_info.value[0], cases[i].v44);
        CHECK_EQ(l48->cie.vendor_info.value[0], cases[i].v48);
        CHECK_EQ(l44->cie.vendor_info.value[1], 0x03);
        CHECK_EQ(codec_ldac_local_rates(44100), cases[i].v44);
        CHECK_EQ(codec_ldac_local_rates(48000), cases[i].v48);
        CHECK_EQ(codec_ldac_local_rates(96000), 0);
        /* The preview gives what the call just applied. */
        CHECK_EQ(codec_ldac_endpoint_rates(cases[i].mask, 44100), cases[i].v44);
        CHECK_EQ(codec_ldac_endpoint_rates(cases[i].mask, 48000), cases[i].v48);
        CHECK_EQ(codec_ldac_endpoint_rates(cases[i].mask, 96000), 0);
        const esp_a2d_mcc_t *a88 = codec_ldac_local_caps_at(88200), *a96 = codec_ldac_local_caps_at(96000);
        CHECK_EQ(a88 != NULL ? a88->cie.vendor_info.value[0] : 0, cases[i].at88);
        CHECK_EQ(a96 != NULL ? a96->cie.vendor_info.value[0] : 0, cases[i].at96);
        CHECK(codec_ldac_local_caps_at(44100) == l44);
        CHECK(codec_ldac_local_caps_at(48000) == l48);
        CHECK(codec_ldac_local_caps_at(32000) == NULL);
    }

    /* A new link (the capability as cfg input) starts at the wanted rate when both sides have it. */
    const esp_a2d_mcc_t peer = ldac(0x3F, 0x07), peer_low = ldac(0x30, 0x03), peer_48_96 = ldac(0x14, 0x01);
    esp_a2d_mcc_t cfg;
    codec_ldac_set_local_rates(0x3C, 96000);
    cfg = *l48;
    CHECK(codec_vendor_select_cfg(l48, &peer, &cfg));
    CHECK_EQ(codec_cfg_rate(&cfg), 96000);
    cfg = *l48;
    CHECK(codec_vendor_select_cfg(l48, &peer_low, &cfg));
    CHECK_EQ(codec_cfg_rate(&cfg), 48000);
    codec_ldac_set_local_rates(0x3C, 48000);
    cfg = *l48;
    CHECK(codec_vendor_select_cfg(l48, &peer, &cfg));
    CHECK_EQ(codec_cfg_rate(&cfg), 48000);
    codec_ldac_set_local_rates(0x3C, 44100);
    cfg = *l48;
    CHECK(codec_vendor_select_cfg(l48, &peer_48_96, &cfg));
    CHECK_EQ(codec_cfg_rate(&cfg), 48000);   /* nothing at or below 44.1 kHz in common: the lowest */

    /* codec_switch_cfg(): the requested rate, or nothing. */
    static const uint32_t rates[4] = { 44100, 48000, 88200, 96000 };
    codec_ldac_set_local_rates(0x3C, 48000);
    for (int r = 0; r < 4; r++) {
        memset(&cfg, 0, sizeof(cfg));
        CHECK(codec_switch_cfg(&codec_ldac_ops, rates[r], &peer, &cfg));
        CHECK_EQ(codec_cfg_rate(&cfg), rates[r]);
        CHECK_EQ(cfg.cie.vendor_info.value[1], 0x01);
        CHECK_EQ(codec_switch_cfg(&codec_ldac_ops, rates[r], &peer_low, &cfg), rates[r] <= 48000);
    }
    CHECK(!codec_switch_cfg(&codec_ldac_ops, 96000, NULL, &cfg));
    CHECK(!codec_switch_cfg(&codec_ldac_ops, 32000, &peer, &cfg));
    codec_ldac_set_local_rates(0x30, 48000);
    CHECK(!codec_switch_cfg(&codec_ldac_ops, 96000, &peer, &cfg));   /* not in the endpoint */
    CHECK(codec_switch_cfg(&codec_ldac_ops, 44100, &peer, &cfg));
    CHECK_EQ(codec_cfg_rate(&cfg), 44100);
    codec_ldac_set_local_rates(0, 0);
    CHECK(!codec_switch_cfg(&codec_ldac_ops, 96000, &peer, &cfg));
    CHECK(codec_switch_cfg(&codec_ldac_ops, 48000, &peer, &cfg));
    CHECK_EQ(codec_cfg_rate(&cfg), 48000);
    /* aptX at 96 kHz: no capability. */
    CHECK(!codec_switch_cfg(&codec_aptx_ops, 96000, &peer, &cfg));

    /* codec_ldac_set_want_rate(): only the rate a new link starts at; the
     * capabilities stay as they are. */
    codec_ldac_set_local_rates(0x3C, 48000);
    codec_ldac_set_want_rate(96000);
    CHECK_EQ(l48->cie.vendor_info.value[0], 0x3C);
    cfg = *l48;
    CHECK(codec_vendor_select_cfg(l48, &peer, &cfg));
    CHECK_EQ(codec_cfg_rate(&cfg), 96000);
    codec_ldac_set_want_rate(44100);
    cfg = *l48;
    CHECK(codec_vendor_select_cfg(l48, &peer, &cfg));
    CHECK_EQ(codec_cfg_rate(&cfg), 44100);
    codec_ldac_set_want_rate(0);   /* 48 kHz */
    cfg = *l48;
    CHECK(codec_vendor_select_cfg(l48, &peer, &cfg));
    CHECK_EQ(codec_cfg_rate(&cfg), 48000);
    codec_ldac_set_want_rate(32000);   /* not an LDAC rate: 48 kHz */
    cfg = *l48;
    CHECK(codec_vendor_select_cfg(l48, &peer, &cfg));
    CHECK_EQ(codec_cfg_rate(&cfg), 48000);
    codec_ldac_set_local_rates(0, 0);
}
#endif

int main(void)
{
    esp_a2d_mcc_t l48 = ldac(0x10, 0x03), peer = ldac(0x3F, 0x07), cfg48 = ldac(0x10, 0x01);
    esp_a2d_mcc_t out;

    /* Identity is known in every build. */
    CHECK(codec_ldac_is_ldac(&l48));
    CHECK(!codec_ldac_is_ldac(codec_aptx_ops.local_caps));
    CHECK(!codec_ldac_is_ldac(codec_sbc_ops.local_caps));
    CHECK(!codec_ldac_is_ldac(NULL));

#if CODEC_LDAC_ENABLED
    ldac_tests();
    multi_rate_select();
    multi_rate_endpoint();
#else
    /* Compiled out: refused like any unknown vendor codec. */
    CHECK(!codec_vendor_select_cfg(&l48, &peer, &out));
    CHECK(!codec_vendor_cfg_in_caps(&l48, &cfg48));
    CHECK(!codec_vendor_no_rtp_hdr(&cfg48));
    CHECK(codec_for_mcc(&cfg48) == NULL);
    CHECK_EQ(codec_cfg_rate(&cfg48), 0);
#endif
    (void)peer;
    (void)out;
    (void)cfg48;

    /* aptX next to it: unchanged. */
    esp_a2d_mcc_t aptx_cfg;
    CHECK(codec_vendor_select_cfg(codec_aptx_ops.local_caps, codec_aptx_ops.local_caps, &aptx_cfg));
    CHECK(codec_vendor_cfg_in_caps(codec_aptx_ops.local_caps, &aptx_cfg));
    CHECK(codec_vendor_no_rtp_hdr(&aptx_cfg));
#if CODEC_APTX_HD_ENABLED
    CHECK(!codec_vendor_no_rtp_hdr(codec_aptx_hd_ops.local_caps));
#endif

    return check_result(CODEC_LDAC_ENABLED ? "codec.vendor_ops_ldac" : "codec.vendor_ops_noldac");
}
