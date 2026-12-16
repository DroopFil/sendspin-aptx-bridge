/*
 * ldac.frame_sizes: frame octets and bit rates per level and rate (44.1,
 * 48, 88.2, 96 kHz), the frame size per rate, the
 * level lookup by frame length, refusal of unsupported parameters, and the
 * frame the wrapper writes (sync word, length in the header, both channel
 * modes), and that encoding writes nothing past the frame: an output buffer
 * of exactly the frame's size is followed by guard octets that must keep
 * their value, for every rate, sample width, level and input path.
 */

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "ldac_enc.h"
#include "ldac_testsig.h"

static int s_failures;

#define CHECK(cond, ...)                                     \
    do {                                                     \
        if (!(cond)) {                                       \
            fprintf(stderr, "%s:%d: ", __FILE__, __LINE__);  \
            fprintf(stderr, __VA_ARGS__);                    \
            fprintf(stderr, "\n");                           \
            s_failures++;                                    \
        }                                                    \
    } while (0)

#define GUARD_OCTETS 32u
#define GUARD_VALUE 0xa5u

/* Frames of every level into a buffer of exactly the frame's size; the octets after it must stay untouched. */
static void check_guard(uint32_t rate, ldac_enc_chmode_t cm, int bits, bool staged)
{
    static uint8_t area[LDAC_ENC_FRAME_MAX + GUARD_OCTETS];
    static int16_t p16[LDAC_ENC_FRAME_SAMPLES_MAX * 2];
    static int32_t p24[LDAC_ENC_FRAME_SAMPLES_MAX * 2];
    const unsigned fs = ldac_enc_frame_samples(rate);
    ldac_enc_t *e = ldac_enc_open(rate, cm, LDAC_ENC_LEVEL_HQ);
    CHECK(e != NULL, "open %u Hz", (unsigned)rate);
    if (e == NULL) {
        return;
    }
    if (staged) {
        size_t bytes;
        if (ldac_enc_staging_s24(e, &bytes) == NULL) {
            ldac_enc_close(e);
            return;   /* this build has no input area */
        }
    }
    ldac_testsig_t g;
    ldac_testsig_init(&g, rate);
    for (int l = 0; l < LDAC_ENC_LEVELS; l++) {
        CHECK(ldac_enc_set_level(e, (ldac_enc_level_t)l), "set level %d", l);
        const unsigned octets = ldac_enc_level_frame_octets((ldac_enc_level_t)l);
        for (unsigned f = 0; f < 24; f++) {
            memset(area, GUARD_VALUE, sizeof(area));
            int n;
            if (staged) {
                size_t bytes;
                int32_t *in = ldac_enc_staging_s24(e, &bytes);
                ldac_testsig_fill24(&g, in, fs);
                n = ldac_enc_encode_staged_s24(e, area, octets);
            } else if (bits == 24) {
                ldac_testsig_fill24(&g, p24, fs);
                n = ldac_enc_encode_s24(e, p24, area, octets);
            } else {
                ldac_testsig_fill16(&g, p16, fs);
                n = ldac_enc_encode_s16(e, p16, area, octets);
            }
            CHECK(n == (int)octets, "%u Hz level %d: %d octets", (unsigned)rate, l, n);
            unsigned bad = 0, first = 0;
            for (unsigned i = octets; i < sizeof(area); i++) {
                if (area[i] != GUARD_VALUE) {
                    if (bad++ == 0) {
                        first = i - octets;
                    }
                }
            }
            CHECK(bad == 0, "%u Hz mode %d %d-bit%s level %d frame %u: %u octets written past the frame, first at +%u",
                  (unsigned)rate, (int)cm, bits, staged ? " staged" : "", l, f, bad, first);
            if (bad != 0) {
                ldac_enc_close(e);
                return;
            }
        }
    }
    ldac_enc_close(e);
}

int main(void)
{
    static const unsigned octets[LDAC_ENC_LEVELS] = { 330, 220, 164, 132, 110 };
    static const unsigned kbps48[LDAC_ENC_LEVELS] = { 990, 660, 492, 396, 330 };
    /* Rounded down, as the stock layer reports them (ldacBT_get_bitrate()): Q1 is 363.8. */
    static const unsigned kbps44[LDAC_ENC_LEVELS] = { 909, 606, 452, 363, 303 };
    /* A frame of 256 samples at 88.2 / 96 kHz lasts as long as one of 128 at 44.1 / 48 kHz. */
    static const uint32_t rates[4] = { 44100, 48000, 88200, 96000 };

    for (int l = 0; l < LDAC_ENC_LEVELS; l++) {
        CHECK(ldac_enc_level_frame_octets((ldac_enc_level_t)l) == octets[l], "octets of level %d", l);
        CHECK(ldac_enc_level_bitrate((ldac_enc_level_t)l, 48000) / 1000 == kbps48[l], "48 kHz rate of level %d: %u",
              l, (unsigned)ldac_enc_level_bitrate((ldac_enc_level_t)l, 48000));
        CHECK(ldac_enc_level_bitrate((ldac_enc_level_t)l, 44100) / 1000 == kbps44[l], "44.1 kHz rate of level %d: %u",
              l, (unsigned)ldac_enc_level_bitrate((ldac_enc_level_t)l, 44100));
        CHECK(ldac_enc_level_bitrate((ldac_enc_level_t)l, 96000) == ldac_enc_level_bitrate((ldac_enc_level_t)l, 48000),
              "96 kHz rate of level %d", l);
        CHECK(ldac_enc_level_bitrate((ldac_enc_level_t)l, 88200) == ldac_enc_level_bitrate((ldac_enc_level_t)l, 44100),
              "88.2 kHz rate of level %d", l);
        CHECK(ldac_enc_level_bitrate((ldac_enc_level_t)l, 96000) / 1000 == kbps48[l], "96 kHz kbit/s of level %d", l);
        CHECK(ldac_enc_level_bitrate((ldac_enc_level_t)l, 88200) / 1000 == kbps44[l], "88.2 kHz kbit/s of level %d", l);
        CHECK(ldac_enc_level_of_octets(octets[l]) == (ldac_enc_level_t)l, "level of %u octets", octets[l]);
    }
    CHECK(ldac_enc_frame_samples(44100) == 128 && ldac_enc_frame_samples(48000) == 128, "128 samples at 44.1 / 48 kHz");
    CHECK(ldac_enc_frame_samples(88200) == 256 && ldac_enc_frame_samples(96000) == 256, "256 samples at 88.2 / 96 kHz");
    CHECK(ldac_enc_frame_samples(32000) == 0 && ldac_enc_frame_samples(192000) == 0, "no frame size for other rates");
    CHECK(ldac_enc_level_bitrate(LDAC_ENC_LEVEL_HQ, 48000) == 990000, "exact HQ rate at 48 kHz");
    CHECK(ldac_enc_level_frame_octets(LDAC_ENC_LEVELS) == 0, "invalid level");
    CHECK(ldac_enc_level_bitrate(LDAC_ENC_LEVEL_HQ, 96000) == 990000, "exact HQ rate at 96 kHz");
    CHECK(ldac_enc_level_bitrate(LDAC_ENC_LEVEL_HQ, 192000) == 0, "unsupported rate");
    CHECK(ldac_enc_level_of_octets(100) == LDAC_ENC_LEVELS, "no level of 100 octets");
    CHECK(LDAC_ENC_FRAME_MAX == octets[0], "largest frame");

    CHECK(ldac_enc_open(176400, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_HQ) == NULL, "176.4 kHz refused");
    CHECK(ldac_enc_open(192000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_HQ) == NULL, "192 kHz refused");
    CHECK(ldac_enc_open(32000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_HQ) == NULL, "32 kHz refused");
    CHECK(ldac_enc_open(48000, (ldac_enc_chmode_t)2, LDAC_ENC_LEVEL_HQ) == NULL, "unknown channel mode refused");
    CHECK(ldac_enc_open(48000, LDAC_ENC_STEREO, LDAC_ENC_LEVELS) == NULL, "invalid level refused");

    /* Frame header: sync word, sampling rate index, channel config, length - 1. */
    for (int cm = 0; cm < 2; cm++) {
        for (int r = 0; r < 4; r++) {
            uint32_t rate = rates[r];
            const unsigned fs = ldac_enc_frame_samples(rate);
            ldac_enc_t *e = ldac_enc_open(rate, (ldac_enc_chmode_t)cm, LDAC_ENC_LEVEL_HQ);
            CHECK(e != NULL, "open");
            if (e == NULL) {
                continue;
            }
            ldac_testsig_t g;
            ldac_testsig_init(&g, rate);
            CHECK(ldac_enc_rate(e) == rate, "rate of the encoder");
            int16_t pcm[LDAC_ENC_FRAME_SAMPLES_MAX * 2];
            uint8_t out[LDAC_ENC_FRAME_MAX];
            for (int l = 0; l < LDAC_ENC_LEVELS; l++) {
                CHECK(ldac_enc_set_level(e, (ldac_enc_level_t)l), "set level %d", l);
                ldac_testsig_fill16(&g, pcm, fs);
                CHECK(ldac_enc_encode_s16(e, pcm, out, octets[l] - 1) == -1, "short output buffer refused");
                int n = ldac_enc_encode_s16(e, pcm, out, sizeof(out));
                CHECK(n == (int)octets[l], "frame of level %d: %d octets", l, n);
                unsigned len = ((((unsigned)out[1] & 0x07u) << 6) | (out[2] >> 2)) + 1 + LDAC_ENC_HEADER_LEN;
                CHECK(out[0] == LDAC_ENC_SYNCWORD, "sync word");
                CHECK((out[1] >> 5) == (unsigned)r, "sampling rate index");
                CHECK(((out[1] >> 3) & 3u) == (cm == LDAC_ENC_STEREO ? 2u : 1u), "channel config");
                CHECK(len == octets[l], "length in the header: %u", len);
            }
            ldac_enc_close(e);
        }
    }

    for (int cm = 0; cm < 2; cm++) {
        for (int r = 0; r < 4; r++) {
            check_guard(rates[r], (ldac_enc_chmode_t)cm, 16, false);
            check_guard(rates[r], (ldac_enc_chmode_t)cm, 24, false);
            check_guard(rates[r], (ldac_enc_chmode_t)cm, 24, true);
        }
    }

    if (s_failures) {
        fprintf(stderr, "%d failure(s)\n", s_failures);
        return 1;
    }
    printf("frame sizes, bit rates and frame headers as specified\n");
    return 0;
}
