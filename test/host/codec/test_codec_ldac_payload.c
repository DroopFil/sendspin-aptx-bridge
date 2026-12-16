/*
 * codec.ldac_payload: the LDAC media payload the back end writes. Header
 * octet = frame count with F, S, L zero; payload length 1 + n * frame
 * octets; every frame starts with the LDAC sync word; frames_consumed and
 * number_frame; the 16- and 24-bit entry points; a frame count that is not
 * a multiple of the frame size (128 PCM frames at 44.1 and 48 kHz, 256 at
 * 88.2 and 96 kHz) is refused; a short output buffer limits the frames.
 */

#include <string.h>

#include "check.h"
#include "codec.h"
#include "codec_priv.h"

static const unsigned OCTETS[CODEC_LDAC_LEVELS] = { 330, 220, 164, 132, 110 };

static int16_t s_pcm16[6 * 256 * 2];
static int32_t s_pcm24[6 * 256 * 2];
static unsigned s_fs;   /* PCM frames per LDAC frame at the rate under test */
static uint8_t s_out[1024];

static void fill(unsigned seed)
{
    uint32_t x = seed * 2654435761u + 1;
    for (size_t i = 0; i < sizeof(s_pcm16) / sizeof(s_pcm16[0]); i++) {
        x = x * 1664525u + 1013904223u;
        s_pcm16[i] = (int16_t)(x >> 18);
        s_pcm24[i] = (int32_t)(x >> 8) - (1 << 23);
    }
}

static void check_packet(int n, unsigned frames_in, unsigned level, uint32_t consumed, uint16_t number_frame)
{
    unsigned nf = frames_in / s_fs;
    CHECK_EQ(n, (int)(1 + nf * OCTETS[level]));
    CHECK_EQ(s_out[0], nf);                 /* F, S, L and the reserved bit zero */
    CHECK_EQ(s_out[0] & 0xF0, 0);
    CHECK_EQ(consumed, frames_in);
    CHECK_EQ(number_frame, nf);
    for (unsigned i = 0; i < nf; i++) {
        const uint8_t *f = s_out + 1 + i * OCTETS[level];
        CHECK_EQ(f[0], 0xAA);
        unsigned len = (((unsigned)(f[1] & 0x07) << 6) | (f[2] >> 2)) + 1 + 3;
        CHECK_EQ(len, OCTETS[level]);
    }
}

int main(void)
{
    static const uint32_t rates[4] = { 44100, 48000, 88200, 96000 };
    static const uint8_t sfs[4] = { CODEC_LDAC_SF_44100, CODEC_LDAC_SF_48000, CODEC_LDAC_SF_88200,
                                    CODEC_LDAC_SF_96000 };
    for (int r = 0; r < 4; r++) {
        uint32_t rate = rates[r];
        s_fs = rate > 48000 ? 256 : 128;
        esp_a2d_mcc_t cfg;
        const uint8_t value[2] = { sfs[r], CODEC_LDAC_CH_STEREO };
        codec_ldac_peer_mcc(value, &cfg);
        CHECK_EQ(codec_cfg_rate(&cfg), rate);
        codec_enc_t *enc = NULL;
        CHECK_EQ(codec_ldac_ops.open(&cfg, &enc), ESP_OK);
        codec_plan_t plan;
        CHECK_EQ(codec_ldac_ops.packet_plan(enc, 661, &plan), ESP_OK);

        for (unsigned level = 0; level < CODEC_LDAC_LEVELS; level++) {
            codec_ldac_ops.set_level(enc, level);
            codec_ldac_ops.plan_refresh(enc, &plan, NULL, NULL);
            uint32_t inc;
            uint32_t frames = codec_plan_next(&plan, &inc);
            for (int bits = 16; bits <= 24; bits += 8) {
                uint32_t consumed = 0;
                uint16_t nfr = 0;
                fill(level * 2 + (unsigned)bits);
                memset(s_out, 0x5A, sizeof(s_out));
                int n = bits == 16
                      ? codec_ldac_ops.encode(enc, s_pcm16, frames, s_out, plan.max_payload, &consumed, &nfr)
                      : codec_ldac_ops.encode_s24(enc, s_pcm24, frames, s_out, plan.max_payload, &consumed, &nfr);
                check_packet(n, frames, level, consumed, nfr);
                CHECK(n <= plan.max_payload);
            }
        }

        /* Not a multiple of the frame size: refused, nothing consumed. */
        uint32_t consumed = 7;
        uint16_t nfr = 7;
        CHECK_EQ(codec_ldac_ops.encode(enc, s_pcm16, 300, s_out, sizeof(s_out), &consumed, &nfr), -1);
        CHECK_EQ(consumed, 0);
        CHECK_EQ(nfr, 0);
        CHECK_EQ(codec_ldac_ops.encode_s24(enc, s_pcm24, s_fs - 1, s_out, sizeof(s_out), &consumed, &nfr), -1);
        CHECK_EQ(codec_ldac_ops.encode(enc, s_pcm16, 0, s_out, sizeof(s_out), &consumed, &nfr), -1);
        if (s_fs == 256) {
            /* 128 frames, a whole frame at 44.1 / 48 kHz, are half a frame here. */
            CHECK_EQ(codec_ldac_ops.encode(enc, s_pcm16, 128, s_out, sizeof(s_out), &consumed, &nfr), -1);
            CHECK_EQ(codec_ldac_ops.encode(enc, s_pcm16, 384, s_out, sizeof(s_out), &consumed, &nfr), -1);
        }

        /* A short buffer limits the packet to the frames that fit (MQ in force from the loop). */
        int n = codec_ldac_ops.encode(enc, s_pcm16, 6 * s_fs, s_out, 1 + 3 * 110 + 50, &consumed, &nfr);
        check_packet(n, 3 * s_fs, CODEC_LDAC_LEVEL_MQ, consumed, nfr);
        CHECK_EQ(codec_ldac_ops.encode(enc, s_pcm16, 6 * s_fs, s_out, 100, &consumed, &nfr), -1);

        codec_ldac_ops.close(enc);
    }
    return check_result("codec.ldac_payload");
}
