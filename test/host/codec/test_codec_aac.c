/*
 * The AAC back end (codec_aac.c) and the AAC parts of the codec layer.
 *
 *   test_codec_aac caps | open | peer | stream | area | select | offer
 *
 * caps    the local capability per rate passes the stack's registration
 *         rule (transcribed from btc_av.c) and lists what 4.3 says
 * open    open() against a table of configurations
 * peer    codec_aac_peer_usable() and codec_aac_switch_cfg() against
 *         tables of speaker elements
 * stream  the back end's units (kept and taken, and copied) equal the
 *         wrapper's at the rule's average and ceiling, for both rates,
 *         both rate modes, 24- and 16-bit input, a renew between streams;
 *         no unit above the plan's max_payload; the encoder delay
 * area    the work block: AAC takes it at open and gives it back at close;
 *         LDAC never takes it
 * select  AAC in the ranking, the record version, codec_peer_caps_note_aac()
 * offer   the offer of an AAC link: both rates in either rate mode when the
 *         speaker has both, never above 48 kHz
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "aac_enc.h"
#include "check.h"
#include "codec.h"
#include "codec_area.h"
#include "codec_offer.h"
#include "codec_select.h"
#include "faac_port_pool.h"
#if CODEC_LDAC_ENABLED
#include "ldac_enc.h"
#endif

/* Element octets: object type, 44.1 kHz, 48 kHz + channels, VBR + bit rate. */
static esp_a2d_mcc_t m24(uint8_t o0, uint8_t o1, uint8_t o2, uint8_t o3, uint8_t o4, uint8_t o5)
{
    const uint8_t v[6] = { o0, o1, o2, o3, o4, o5 };
    esp_a2d_mcc_t m;
    codec_aac_peer_mcc(v, &m);
    return m;
}

/* btc_av.c, the source side of the registration check for an M24 capability. */
static bool stack_accepts_src_caps(const esp_a2d_mcc_t *mcc)
{
    const esp_a2d_cie_m24_t *c = &mcc->cie.m24_info;
    if (!(c->obj_type & ESP_A2D_M24_CIE_OBJ_TYPE_2_AAC_LC) || !(c->samp_freq1 | c->samp_freq2) || !c->ch) {
        return false;
    }
    if (c->obj_type == ESP_A2D_M24_CIE_OBJ_TYPE_2_AAC_LC && c->drc) {
        return false;
    }
    return ((c->samp_freq1 & ESP_A2D_M24_CIE_SF1_44K) || (c->samp_freq2 & ESP_A2D_M24_CIE_SF2_48K)) &&
           (c->ch & (ESP_A2D_M24_CIE_CH_1 | ESP_A2D_M24_CIE_CH_2));
}

static void test_caps(void)
{
    static const uint32_t rates[] = { 44100, 48000 };
    for (unsigned i = 0; i < 2; i++) {
        const esp_a2d_mcc_t *c = codec_local_caps(&codec_aac_ops, rates[i]);
        CHECK(c != NULL && stack_accepts_src_caps(c));
        uint8_t v[6];
        codec_aac_mcc_octets(c, v);
        CHECK_EQ(v[0], 0xC0);          /* MPEG-2 and MPEG-4 AAC LC, no DRC */
        /* The base rate only: the stack's first configuration would take 44.1 kHz if it could. */
        CHECK_EQ(v[1], rates[i] == 44100 ? 0x01 : 0x00);
        CHECK_EQ(v[2], rates[i] == 48000 ? 0x84 : 0x04);
        CHECK_EQ(v[3], 0x84);          /* VBR, 320000 = 0x04E200 */
        CHECK_EQ(v[4], 0xE2);
        CHECK_EQ(v[5], 0x00);
        CHECK(codec_for_mcc(c) == &codec_aac_ops);
    }
    /* The capability lists the wanted rate; out-of-range settings are ignored. */
    codec_aac_set_bitrate(256000);
    uint8_t v[6];
    codec_aac_mcc_octets(codec_aac_ops.local_caps, v);
    CHECK_EQ(((v[3] & 0x7F) << 16) | (v[4] << 8) | v[5], 256000);
    codec_aac_set_bitrate(50000);
    CHECK_EQ(codec_aac_bitrate(), 256000);
    codec_aac_mcc_octets(codec_aac_ops.local_caps_48k, v);
    CHECK_EQ(((v[3] & 0x7F) << 16) | (v[4] << 8) | v[5], 256000);
    CHECK_EQ(v[1], 0x00);
    CHECK_EQ(v[2], 0x84);                /* the bit rate change keeps each capability's rate */
    codec_aac_set_bitrate(0);
    codec_aac_mcc_octets(codec_aac_ops.local_caps_48k, v);
    CHECK_EQ(((v[3] & 0x7F) << 16) | (v[4] << 8) | v[5], 320000);
    codec_aac_mcc_octets(codec_aac_ops.local_caps, v);
    CHECK_EQ(v[1], 0x01);
    CHECK_EQ(v[2], 0x04);
    CHECK(codec_aac_ops.uses_rtp_header && codec_aac_ops.audio_mtu_extra == 0 && codec_aac_ops.alloc_after_encode &&
          codec_aac_ops.take != NULL && codec_aac_ops.encode_s24 != NULL && codec_aac_ops.levels == NULL);
}

static void test_open(void)
{
    const struct {
        const char *what;
        esp_a2d_mcc_t cfg;
        esp_err_t want;
        uint32_t rate;
    } rows[] = {
        { "MPEG-2 LC 48k VBR 320k", m24(0x80, 0x00, 0x84, 0x84, 0xE2, 0x00), ESP_OK, 48000 },
        { "MPEG-2 LC 44.1k VBR 0", m24(0x80, 0x01, 0x04, 0x80, 0x00, 0x00), ESP_OK, 44100 },
        { "MPEG-4 LC 48k CBR 256k", m24(0x40, 0x00, 0x84, 0x03, 0xE8, 0x00), ESP_OK, 48000 },
        { "MPEG-2 LC 48k 128k", m24(0x80, 0x00, 0x84, 0x01, 0xF4, 0x00), ESP_OK, 48000 },
        { "bit rate above ours", m24(0x80, 0x00, 0x84, 0x87, 0xA1, 0x20), ESP_OK, 48000 },
        { "both object types", m24(0xC0, 0x00, 0x84, 0x80, 0, 0), ESP_ERR_NOT_SUPPORTED, 0 },
        { "MPEG-4 LTP", m24(0x20, 0x00, 0x84, 0x80, 0, 0), ESP_ERR_NOT_SUPPORTED, 0 },
        { "HE-AAC", m24(0x08, 0x00, 0x84, 0x80, 0, 0), ESP_ERR_NOT_SUPPORTED, 0 },
        { "32 kHz", m24(0x80, 0x02, 0x04, 0x80, 0, 0), ESP_ERR_NOT_SUPPORTED, 0 },
        { "96 kHz", m24(0x80, 0x00, 0x14, 0x80, 0, 0), ESP_ERR_NOT_SUPPORTED, 0 },
        { "two rates", m24(0x80, 0x01, 0x84, 0x80, 0, 0), ESP_ERR_NOT_SUPPORTED, 0 },
        { "mono", m24(0x80, 0x00, 0x88, 0x80, 0, 0), ESP_ERR_NOT_SUPPORTED, 0 },
        { "1 and 2 channels", m24(0x80, 0x00, 0x8C, 0x80, 0, 0), ESP_ERR_NOT_SUPPORTED, 0 },
    };
    for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        codec_enc_t *e = NULL;
        esp_err_t err = codec_aac_ops.open(&rows[i].cfg, &e);
        if (err != rows[i].want) {
            fprintf(stderr, "open %s: %d, expected %d\n", rows[i].what, err, rows[i].want);
            check_failures++;
        }
        if (err == ESP_OK) {
            CHECK_EQ(codec_cfg_rate(&rows[i].cfg), rows[i].rate);
            CHECK(codec_cfg_rate_usable(&rows[i].cfg, 48000) && codec_cfg_rate_usable(&rows[i].cfg, 44100));
            codec_aac_ops.close(e);
        }
    }
    esp_a2d_mcc_t sbc = { .type = ESP_A2D_MCT_SBC };
    codec_enc_t *e = NULL;
    CHECK(codec_aac_ops.open(&sbc, &e) == ESP_ERR_INVALID_ARG);
}

static void test_peer(void)
{
    static const struct {
        const char *what;
        uint8_t v[6];
        bool u44, u48;
        uint8_t obj;   /* object type of switch_cfg's result at 48 kHz (or 44.1 kHz when 48 is not usable) */
        uint8_t vbr;
        uint32_t bps;
    } rows[] = {
        { "typical sink", { 0xC0, 0x01, 0x8C, 0x84, 0xE2, 0x00 }, true, true, 0x80, 0x80, 320000 },
        { "256k sink", { 0x80, 0x01, 0x8C, 0x83, 0xE8, 0x00 }, true, true, 0x80, 0x80, 256000 },
        { "unknown bit rate", { 0x80, 0x01, 0x8C, 0x80, 0x00, 0x00 }, true, true, 0x80, 0x80, 320000 },
        { "no VBR", { 0x80, 0x01, 0x8C, 0x04, 0xE2, 0x00 }, true, true, 0x80, 0x00, 320000 },
        { "above ours", { 0x80, 0x01, 0x8C, 0x87, 0xA1, 0x20 }, true, true, 0x80, 0x80, 320000 },
        { "44.1 kHz only", { 0x80, 0x01, 0x0C, 0x80, 0x00, 0x00 }, true, false, 0x80, 0x80, 320000 },
        { "48 kHz only", { 0x80, 0x00, 0x8C, 0x80, 0x00, 0x00 }, false, true, 0x80, 0x80, 320000 },
        { "MPEG-4 only", { 0x40, 0x01, 0x8C, 0x80, 0x00, 0x00 }, false, false, 0, 0, 0 },
        { "mono only", { 0x80, 0x01, 0x88, 0x80, 0x00, 0x00 }, false, false, 0, 0, 0 },
    };
    for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        bool u44 = codec_aac_peer_usable(rows[i].v, 44100), u48 = codec_aac_peer_usable(rows[i].v, 48000);
        if (u44 != rows[i].u44 || u48 != rows[i].u48) {
            fprintf(stderr, "peer %s: usable %d/%d\n", rows[i].what, u44, u48);
            check_failures++;
        }
        uint32_t rate = u48 ? 48000 : 44100;
        esp_a2d_mcc_t cfg;
        bool ok = codec_aac_switch_cfg(rate, rows[i].v, &cfg);
        CHECK(ok == (u44 || u48));
        if (!ok) {
            continue;
        }
        uint8_t c[6];
        codec_aac_mcc_octets(&cfg, c);
        CHECK_EQ(c[0], rows[i].obj);
        CHECK_EQ(codec_cfg_rate(&cfg), rate);
        CHECK_EQ(c[2] & 0x0F, 0x04);
        CHECK_EQ(c[3] & 0x80, rows[i].vbr);
        CHECK_EQ(((c[3] & 0x7F) << 16) | (c[4] << 8) | c[5], rows[i].bps);
        /* The result is a configuration open() takes, and codec_switch_cfg() gives the same. */
        codec_enc_t *e = NULL;
        CHECK(codec_aac_ops.open(&cfg, &e) == ESP_OK);
        codec_aac_ops.close(e);
        esp_a2d_mcc_t peer, cfg2;
        codec_aac_peer_mcc(rows[i].v, &peer);
        CHECK(codec_switch_cfg(&codec_aac_ops, rate, &peer, &cfg2) && memcmp(&cfg, &cfg2, sizeof(cfg)) == 0);
    }
}

/* A test signal with attacks, tones and noise, 24-bit values. */
static void signal24(int32_t *pcm, size_t frames, double rate)
{
    uint32_t x = 12345;
    for (size_t i = 0; i < frames; i++) {
        double t = (double)i / rate;
        double env = (i % 9000) < 400 ? 1.0 : 0.35;
        x = x * 1664525u + 1013904223u;
        double n = ((int32_t)(x >> 8) - (1 << 23)) / (double)(1 << 23);
        double l = env * (0.4 * sin(2 * M_PI * 440 * t) + 0.2 * sin(2 * M_PI * 6100 * t)) + 0.15 * n;
        double r = env * (0.4 * sin(2 * M_PI * 660 * t) + 0.2 * sin(2 * M_PI * 9300 * t)) - 0.1 * n;
        pcm[2 * i] = (int32_t)(l * 8000000.0);
        pcm[2 * i + 1] = (int32_t)(r * 8000000.0);
    }
}

static const codec_aac_link_t LINK_3M = { .known = true, .peer_edr3 = true, .peer_edr_5slot = true };

/* One stream through the back end against the wrapper opened at the rule's rate. */
static void stream_case(uint32_t rate, bool vbr, unsigned bits, uint16_t audio_mtu)
{
    const unsigned nfr = 60;
    const size_t frames = (size_t)nfr * 1024;
    int32_t *pcm = malloc(frames * 2 * sizeof(int32_t));
    int16_t *pcm16 = malloc(frames * 2 * sizeof(int16_t));
    signal24(pcm, frames, rate);
    for (size_t i = 0; i < frames * 2; i++) {
        int32_t s = (pcm[i] + 128) >> 8;
        pcm16[i] = (int16_t)(s > 32767 ? 32767 : s);
    }
    uint8_t v[6] = { 0x80, rate == 44100 ? 0x01 : 0x00, (uint8_t)((rate == 48000 ? 0x80 : 0x00) | 0x04),
                     (uint8_t)(vbr ? 0x84 : 0x04), 0xE2, 0x00 };
    esp_a2d_mcc_t cfg;
    codec_aac_peer_mcc(v, &cfg);

    codec_aac_set_link(&LINK_3M);
    codec_aac_set_input_bits(bits);
    codec_enc_t *enc = NULL;
    CHECK(codec_aac_ops.open(&cfg, &enc) == ESP_OK);
    codec_plan_t plan;
    CHECK(codec_aac_ops.packet_plan(enc, codec_payload_max(&codec_aac_ops, audio_mtu), &plan) == ESP_OK);
    codec_aac_rate_t r, r2;
    CHECK(codec_aac_rate_choose(0, 320000, audio_mtu, rate, &LINK_3M, CODEC_AAC_CARRIER_AUTO, &r));
    CHECK(codec_aac_rate_in_force(enc, &r2) && r2.avg_bps == r.avg_bps && r2.peak_bps == r.peak_bps);
    CHECK(plan.len == 1 && plan.pattern[0] == 1024 && plan.max_frames == 1024 && plan.rate_hz == rate &&
          plan.max_payload == r.au_max);
    CHECK(codec_aac_ops.renew(enc) == ESP_OK);
    CHECK_EQ(codec_aac_ops.delay_frames(enc), 3072);

    aac_enc_cfg_t ac = { .rate_hz = rate, .bits = bits, .bitrate_bps = r.avg_bps, .peak_bps = r.peak_bps,
                         .rc = vbr ? AAC_ENC_RC_ABR : AAC_ENC_RC_CBR, .flags = AAC_ENC_F_DEFAULT };
    aac_enc_t *ref = NULL;
    CHECK(aac_enc_open(&ac, &ref) == ESP_OK);
    uint8_t got[AAC_ENC_AU_MAX], want[AAC_ENC_AU_MAX];
    unsigned bad = 0, over = 0;
    size_t total = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (unsigned f = 0; f < nfr; f++) {
            uint32_t consumed = 0;
            uint16_t nf = 0;
            int n, m;
            /* First stream kept and taken (the stream task's path), the second copied directly. */
            if (bits == 24) {
                n = codec_aac_ops.encode_s24(enc, pcm + (size_t)f * 2048, 1024, pass == 0 ? NULL : got,
                                             pass == 0 ? 0 : sizeof(got), &consumed, &nf);
                m = aac_enc_encode_s24(ref, pcm + (size_t)f * 2048, want, sizeof(want));
            } else {
                n = codec_aac_ops.encode(enc, pcm16 + (size_t)f * 2048, 1024, pass == 0 ? NULL : got,
                                         pass == 0 ? 0 : sizeof(got), &consumed, &nf);
                m = aac_enc_encode_s16(ref, pcm16 + (size_t)f * 2048, want, sizeof(want));
            }
            if (pass == 0 && n > 0) {
                CHECK(codec_aac_ops.take(enc, got, (size_t)n - 1) < 0);   /* too small: refused */
                CHECK_EQ(codec_aac_ops.take(enc, got, (size_t)n), n);
            }
            if (n <= 0 || n != m || consumed != 1024 || nf != 1 || memcmp(got, want, (size_t)n) != 0) {
                bad++;
            }
            if (n > plan.max_payload) {
                over++;
            }
            total += n > 0 ? (size_t)n : 0;
        }
        /* A new stream: the back end's renew and the wrapper's reset. */
        CHECK(codec_aac_ops.renew(enc) == ESP_OK);
        CHECK(aac_enc_reset(ref) == ESP_OK);
    }
    if (bad || over) {
        fprintf(stderr, "stream %u Hz %s %u-bit mtu %u: %u units differ, %u above %u\n", (unsigned)rate,
                vbr ? "abr" : "cbr", bits, audio_mtu, bad, over, plan.max_payload);
        check_failures++;
    } else {
        printf("stream %u Hz %s %u-bit mtu %u: %u units equal, avg %u peak %u, %.0f kbit/s\n", (unsigned)rate,
               vbr ? "abr" : "cbr", bits, audio_mtu, 2 * nfr, (unsigned)r.avg_bps, (unsigned)r.peak_bps,
               total * 8.0 * rate / (2.0 * frames) / 1000.0);
    }
    /* Wrong frame counts are refused. */
    uint32_t consumed;
    uint16_t nf;
    CHECK(codec_aac_ops.encode_s24(enc, pcm, 512, got, sizeof(got), &consumed, &nf) < 0);
    aac_enc_close(ref);
    codec_aac_ops.close(enc);
    codec_aac_set_input_bits(24);
    free(pcm);
    free(pcm16);
}

static void test_stream(void)
{
    stream_case(48000, true, 24, 1005);
    stream_case(44100, true, 24, 1005);
    stream_case(48000, false, 24, 1005);
    stream_case(44100, false, 24, 1005);
    stream_case(48000, true, 16, 1005);
    stream_case(48000, true, 24, 660);    /* the MTU limits */
    /* An MTU too small for the lowest rate: no plan. */
    uint8_t v[6] = { 0x80, 0x00, 0x84, 0x84, 0xE2, 0x00 };
    esp_a2d_mcc_t cfg;
    codec_aac_peer_mcc(v, &cfg);
    codec_enc_t *enc = NULL;
    codec_plan_t plan;
    CHECK(codec_aac_ops.open(&cfg, &enc) == ESP_OK);
    CHECK(codec_aac_ops.packet_plan(enc, 200, &plan) == ESP_ERR_INVALID_SIZE);
    CHECK(!codec_aac_rate_in_force(enc, NULL));
    codec_aac_ops.close(enc);
}

static void test_area(void)
{
    CHECK(codec_aac_w_place() == codec_aac_w_place_default());
    CHECK(codec_area_bytes() >= codec_aac_area_need());
    /* One block: the head (and on the target the helper's stack), then the library's handle and part of W. */
    CHECK(codec_aac_area_need() == codec_aac_head_bytes() + aac_enc_area_need(codec_aac_w_place_default()));
    CHECK(aac_enc_area_need(codec_aac_w_place_default()) < aac_enc_area_need(AAC_ENC_PLACE_W));   /* a part, not all of W */
    CHECK(codec_area_bytes() == ((codec_aac_area_need() + 7u) & ~(size_t)7u));   /* AAC's alone */
    CHECK(!codec_area_busy());   /* nothing held before an encoder opens */
    uint8_t v[6] = { 0x80, 0x00, 0x84, 0x84, 0xE2, 0x00 };
    esp_a2d_mcc_t cfg;
    codec_aac_peer_mcc(v, &cfg);
    codec_enc_t *enc = NULL;
    codec_plan_t plan;
    CHECK(!codec_area_busy());
    CHECK(codec_aac_ops.open(&cfg, &enc) == ESP_OK && codec_area_busy());
    CHECK(codec_aac_ops.packet_plan(enc, 1005, &plan) == ESP_OK);
    codec_aac_mem_t m;
    CHECK(codec_aac_mem(enc, &m) && m.w_in_area && !m.t_internal);
    CHECK(m.w_place == codec_aac_w_place_default() && m.w_bytes == aac_enc_w_bytes() &&
          m.x_bytes == aac_enc_w_bytes() - (aac_enc_area_need(codec_aac_w_place_default()) - aac_enc_handle_bytes()));
    codec_aac_ops.close(enc);
    CHECK(!codec_area_busy());

    /* Diagnostics: all of W inside does not fit the area (heap, inside);
     * all outside leaves the area alone. */
    codec_aac_set_w_place(AAC_ENC_PLACE_W);
    CHECK(codec_aac_ops.open(&cfg, &enc) == ESP_OK && codec_aac_ops.packet_plan(enc, 1005, &plan) == ESP_OK);
    CHECK(codec_aac_mem(enc, &m) && !m.w_in_area && m.x_bytes == 0 && m.w_bytes == aac_enc_w_bytes());
    codec_aac_ops.close(enc);
    /* Floor rule, area branch: above the floor the block is kept; below it
       the block goes back and W goes outside, reported as short. */
    codec_aac_set_w_place(codec_aac_w_place_default());
    codec_aac_host_internal_heap(24576 + 1, 8192 + 1);
    CHECK(codec_aac_internal_room(0, NULL, NULL) && !codec_aac_internal_room(2, NULL, NULL));
    CHECK(codec_aac_ops.open(&cfg, &enc) == ESP_OK && codec_area_busy());
    CHECK(codec_aac_ops.packet_plan(enc, 1005, &plan) == ESP_OK);
    CHECK(codec_aac_mem(enc, &m) && m.w_in_area && !m.w_short);
    codec_aac_ops.close(enc);
    codec_aac_host_internal_heap(24575, 65536);
    CHECK(codec_aac_ops.open(&cfg, &enc) == ESP_OK && !codec_area_busy());
    CHECK(codec_aac_ops.packet_plan(enc, 1005, &plan) == ESP_OK);
    CHECK(codec_aac_mem(enc, &m) && !m.w_in_area && !m.w_internal && m.w_short && m.w_place == 0);
    codec_aac_ops.close(enc);
    codec_aac_host_internal_heap(65536, 8191);
    CHECK(codec_aac_ops.open(&cfg, &enc) == ESP_OK && !codec_area_busy());
    CHECK(codec_aac_ops.packet_plan(enc, 1005, &plan) == ESP_OK);
    CHECK(codec_aac_mem(enc, &m) && m.w_short && m.w_place == 0);
    codec_aac_ops.close(enc);
    /* Heap branch (all of W inside does not fit the area): the inside part is
       judged before it is taken. */
    codec_aac_set_w_place(AAC_ENC_PLACE_W);
    codec_aac_host_internal_heap(aac_enc_area_need(AAC_ENC_PLACE_W) + 24576, aac_enc_area_need(AAC_ENC_PLACE_W) + 8192);
    CHECK(codec_aac_ops.open(&cfg, &enc) == ESP_OK && codec_aac_ops.packet_plan(enc, 1005, &plan) == ESP_OK);
    CHECK(codec_aac_mem(enc, &m) && !m.w_short && m.w_place == AAC_ENC_PLACE_W && m.x_bytes == 0);
    codec_aac_ops.close(enc);
    codec_aac_host_internal_heap(aac_enc_area_need(AAC_ENC_PLACE_W) + 24575, aac_enc_area_need(AAC_ENC_PLACE_W) + 8192);
    CHECK(codec_aac_ops.open(&cfg, &enc) == ESP_OK && codec_aac_ops.packet_plan(enc, 1005, &plan) == ESP_OK);
    CHECK(codec_aac_mem(enc, &m) && m.w_short && m.w_place == 0 && m.x_bytes == aac_enc_w_bytes());
    codec_aac_ops.close(enc);
    codec_aac_host_internal_heap(SIZE_MAX, SIZE_MAX);
    CHECK(!codec_area_busy());

    /* No internal block for the inside part: W outside, the stream still opens. */
    faac_port_host_fail_internal(true);
    CHECK(codec_aac_ops.open(&cfg, &enc) == ESP_OK && codec_aac_ops.packet_plan(enc, 1005, &plan) == ESP_OK);
    CHECK(codec_aac_mem(enc, &m) && !m.w_in_area && !m.w_internal && m.w_short && m.w_place == 0 &&
          m.x_bytes == aac_enc_w_bytes());
    codec_aac_ops.close(enc);
    faac_port_host_fail_internal(false);
    codec_aac_set_w_place(0);
    CHECK(codec_aac_ops.open(&cfg, &enc) == ESP_OK && !codec_area_busy());
    CHECK(codec_aac_ops.packet_plan(enc, 1005, &plan) == ESP_OK);
    CHECK(codec_aac_mem(enc, &m) && !m.w_in_area && m.w_place == 0);
    codec_aac_ops.close(enc);
    codec_aac_set_w_place(codec_aac_w_place_default());
    CHECK(codec_aac_ops.open(&cfg, &enc) == ESP_OK && codec_area_busy());
    CHECK(codec_aac_ops.packet_plan(enc, 1005, &plan) == ESP_OK);
#if CODEC_LDAC_ENABLED
    /* LDAC opens in its own block whether or not AAC holds the area, and never takes the area. */
    esp_a2d_mcc_t ldac;
    const uint8_t lv[2] = { 0x10, 0x01 };
    codec_ldac_peer_mcc(lv, &ldac);
    codec_enc_t *l = NULL;
    CHECK(codec_ldac_ops.open(&ldac, &l) == ESP_OK);
    codec_ldac_ops.close(l);
    codec_aac_ops.close(enc);
    CHECK(!codec_area_busy());
    CHECK(codec_ldac_ops.open(&ldac, &l) == ESP_OK && !codec_area_busy());
    CHECK(codec_ldac_last_mem(NULL) == CODEC_LDAC_MEM_BLOCK);
    CHECK(codec_aac_ops.open(&cfg, &enc) == ESP_OK);
    CHECK(codec_aac_ops.packet_plan(enc, 1005, &plan) == ESP_OK);
    CHECK(codec_aac_mem(enc, &m) && m.w_in_area);   /* the area stays AAC's */
    codec_aac_ops.close(enc);
    codec_ldac_ops.close(l);
#else
    codec_aac_ops.close(enc);
#endif
    printf("area: %zu octets (AAC inside part %zu of W %zu)\n", codec_area_bytes(), codec_aac_area_need(),
           aac_enc_w_bytes());
    CHECK(!codec_area_busy());
}

static void test_select(void)
{
    codec_id_t r[CODEC_ID_COUNT];
    unsigned n = codec_pref_ranking(CODEC_PREF_AAC, CODEC_AUTO_LDAC_OFF, r);
#if CODEC_LDAC_ENABLED
    /* AAC, then the ldac ranking, whatever auto's LDAC rank: LDAC is never left unprobed. */
    for (unsigned rank = CODEC_AUTO_LDAC_OFF; rank <= CODEC_AUTO_LDAC_AFTER_APTX_HD; rank++) {
        n = codec_pref_ranking(CODEC_PREF_AAC, rank, r);
        CHECK(n == 4 && r[0] == CODEC_ID_AAC && r[1] == CODEC_ID_LDAC && r[2] == CODEC_ID_APTX_HD &&
              r[3] == CODEC_ID_APTX);
    }
    /* Probe order on a speaker with none known: AAC and LDAC on the first link, then aptX HD and aptX. */
    {
        codec_id_t s2[2];
        bool more2 = false;
        CHECK(codec_select_endpoints(r, n, NULL, 2, s2, &more2) == 2 && s2[0] == CODEC_ID_AAC &&
              s2[1] == CODEC_ID_LDAC && more2);
        codec_peer_caps_t none;
        memset(&none, 0, sizeof(none));
        none.probed = CODEC_ID_BIT(CODEC_ID_AAC) | CODEC_ID_BIT(CODEC_ID_LDAC);
        CHECK(codec_select_endpoints(r, n, &none, 2, s2, &more2) == 2 && s2[0] == CODEC_ID_APTX_HD &&
              s2[1] == CODEC_ID_APTX && !more2);
    }
#else
    CHECK(n >= 3 && r[0] == CODEC_ID_AAC && r[1] == CODEC_ID_APTX_HD && r[2] == CODEC_ID_APTX);
#endif
    n = codec_pref_ranking(CODEC_PREF_AUTO, CODEC_AUTO_LDAC_OFF, r);
    for (unsigned i = 0; i < n; i++) {
        CHECK(r[i] != CODEC_ID_AAC);   /* auto never picks AAC; only the preference aac does */
    }
    CHECK(codec_ops_of_id(CODEC_ID_AAC) == &codec_aac_ops);
    CHECK(codec_build_mask() & CODEC_ID_BIT(CODEC_ID_AAC));
    CHECK_EQ(CODEC_CAPS_RECORD_VERSION, 2);

    codec_peer_caps_t c;
    memset(&c, 0, sizeof(c));
    const uint8_t sink[6] = { 0xC0, 0x01, 0x8C, 0x84, 0xE2, 0x00 };
    CHECK(codec_peer_caps_note_aac(&c, sink, 48000));
    CHECK((c.probed & CODEC_ID_BIT(CODEC_ID_AAC)) && (c.has & CODEC_ID_BIT(CODEC_ID_AAC)));
    CHECK(memcmp(c.aac_value, sink, 6) == 0);
    CHECK(!codec_peer_caps_note_aac(&c, sink, 48000));
    CHECK(codec_peer_caps_note_aac(&c, NULL, 48000));
    CHECK((c.probed & CODEC_ID_BIT(CODEC_ID_AAC)) && !(c.has & CODEC_ID_BIT(CODEC_ID_AAC)));
    /* Probed on every link: an AAC sink never asks for a probing reconnect. */
    codec_peer_caps_note_aac(&c, sink, 48000);
    codec_id_t sel[2];
    bool more = true;
    n = codec_pref_ranking(CODEC_PREF_AAC, CODEC_AUTO_LDAC_OFF, r);
    c.probed |= CODEC_ID_BIT(CODEC_ID_APTX_HD) | CODEC_ID_BIT(CODEC_ID_APTX) | CODEC_ID_BIT(CODEC_ID_LDAC);
    unsigned k = codec_select_endpoints(r, n, &c, 2, sel, &more);
    CHECK(k == 1 && sel[0] == CODEC_ID_AAC && !more);
    codec_id_t reconnect;
    CHECK(codec_link_target(r, n, &c, CODEC_ID_BIT(CODEC_ID_AAC), CODEC_ID_SBC, 0, 0, &reconnect) == CODEC_ID_AAC &&
          reconnect == CODEC_ID_COUNT);
}

static void test_offer(void)
{
    codec_offer_settings_t s = { .base_rate = 48000, .rate_max = 48000, .follow = false, .bits = 24,
                                 .ldac_high_levels = true };
    codec_offer_link_t l = { .up = true, .codec = CODEC_ID_AAC, .rate_hz = 48000,
                             .aac_peer_rates = CODEC_RATE_BIT_44K | CODEC_RATE_BIT_48K };
    codec_offer_t o;
    for (int follow = 0; follow < 2; follow++) {
        for (uint32_t cap = 48000; cap <= 96000; cap += 48000) {
            s.follow = follow != 0;
            s.rate_max = cap;
            codec_offer_build(&s, &l, 0, &o);
            CHECK(o.n == 2 && o.rate[0] == 48000 && o.rate[1] == 44100 && o.bits == 24);
        }
    }
    /* At 44.1 kHz too, and before the first link from the record. */
    l.rate_hz = 44100;
    codec_offer_build(&s, &l, 0, &o);
    CHECK(o.n == 2 && o.rate[0] == 48000 && o.rate[1] == 44100);
    l.up = false;
    codec_offer_build(&s, &l, 0, &o);
    CHECK(o.n == 2 && o.rate[0] == 48000 && o.rate[1] == 44100);
    /* A speaker with one of the two rates gets that one. */
    l.up = true;
    l.rate_hz = 48000;
    l.aac_peer_rates = CODEC_RATE_BIT_48K;
    codec_offer_build(&s, &l, 0, &o);
    CHECK(o.n == 1 && o.rate[0] == 48000);
    /* A rate the link did not reach is withdrawn. */
    l.aac_peer_rates = CODEC_RATE_BIT_44K | CODEC_RATE_BIT_48K;
    codec_offer_build(&s, &l, CODEC_RATE_BIT_44K, &o);
    CHECK(o.n == 1 && o.rate[0] == 48000);
    /* The pipe follows the stream's rate on an AAC link (link_multi). */
    codec_offer_build(&s, &l, 0, &o);
    codec_offer_pipe_t p;
    codec_offer_pipe_plan(&o, 44100, true, 48000, &p);
    CHECK(p.pipe_hz == 44100 && p.request_hz == 0);
}

int main(int argc, char **argv)
{
    const char *t = argc > 1 ? argv[1] : "";
    if (strcmp(t, "caps") == 0) {
        test_caps();
    } else if (strcmp(t, "open") == 0) {
        test_open();
    } else if (strcmp(t, "peer") == 0) {
        test_peer();
    } else if (strcmp(t, "stream") == 0) {
        test_stream();
    } else if (strcmp(t, "area") == 0) {
        test_area();
    } else if (strcmp(t, "select") == 0) {
        test_select();
    } else if (strcmp(t, "offer") == 0) {
        test_offer();
    } else {
        fprintf(stderr, "usage: %s caps|open|peer|stream|area|select|offer\n", argv[0]);
        return 2;
    }
    return check_result(t);
}
