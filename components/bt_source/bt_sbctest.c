/*
 * SBC bitstream self-test and capture of live media packets (development
 * images, CONFIG_BT_SOURCE_SBC_SELFTEST; console command "sbctest").
 *
 * Self-test: a fixed test vector is encoded through the same path a stream
 * uses (codec_sbc_ops: the configuration parsed from the capability
 * octets, the encoder library opened with it), and the frame length, a
 * CRC-32 of all output and the first frames in hex are printed, so that a
 * host can check the frames with a reference decoder against the same
 * vector, regenerated bit for bit.
 *
 * The vector (16-bit stereo, SBCT_FRAMES x 128 PCM frames): each channel a
 * sine from an integer oscillator (x += (e * y) >> 30; y -= (e * x) >> 30;
 * in 64-bit arithmetic, y starting at A << 16, sample y >> 16), left
 * e = 140447000, A = 12000 (about 1 kHz at 48 kHz), right e = 418953000,
 * A = 6000 (about 3 kHz); from PCM frame 4096 for 512 frames the left
 * channel adds noise from s = s * 1664525 + 1013904223 (uint32, s starting
 * at 12345), (int16)(s >> 16) >> 3, clipped to 16 bits.
 *
 * Capture: the next N media packets of a stream are copied, just before
 * they go to the stack, into a buffer in external RAM taken when the
 * capture is armed; "sbctest live show" prints them and frees it.
 */

#include "sdkconfig.h"

#if CONFIG_BT_SOURCE_SBC_SELFTEST

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_a2dp_api.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "bt_source.h"
#include "bt_source_priv.h"
#include "codec.h"

#define SBCT_FRAMES      64u
#define SBCT_PCM_FRAMES  128u   /* 16 blocks x 8 subbands */
#define SBCT_DUMP_FRAMES SBCT_FRAMES
#define SBCT_OUT_MAX     512u
#define CAP_MAX_PKTS     8u
#define CAP_MAX_OCTETS   1024u

typedef struct {
    int64_t x, y;
    int64_t e;
} osc_t;

static int16_t osc_next(osc_t *o)
{
    o->x += (o->e * o->y) >> 30;
    o->y -= (o->e * o->x) >> 30;
    return (int16_t)(o->y >> 16);
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

static void hex_line(char *dst, size_t cap, const uint8_t *p, size_t n)
{
    size_t o = 0;
    for (size_t i = 0; i < n && o + 3 < cap; i++) {
        o += (size_t)snprintf(dst + o, cap - o, "%02x", p[i]);
    }
    dst[o < cap ? o : cap - 1] = '\0';
}

typedef struct {
    int16_t pcm[SBCT_PCM_FRAMES * 2];
    uint8_t out[SBCT_OUT_MAX];
    char line[SBCT_OUT_MAX * 2 + 64];
} sbct_buf_t;

static int selftest(int argc, char **argv, bt_source_probe_reply_t reply)
{
    if (argc < 4 || argc > 5) {
        reply(false, "usage: sbctest joint|stereo|dual BITPOOL loudness|snr [44100|48000]");
        return 0;
    }
    esp_a2d_mcc_t mcc;
    memset(&mcc, 0, sizeof(mcc));
    mcc.type = ESP_A2D_MCT_SBC;
    esp_a2d_cie_sbc_t *c = &mcc.cie.sbc_info;
    if (strcasecmp(argv[1], "joint") == 0) {
        c->ch_mode = ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO;
    } else if (strcasecmp(argv[1], "stereo") == 0) {
        c->ch_mode = ESP_A2D_SBC_CIE_CH_MODE_STEREO;
    } else if (strcasecmp(argv[1], "dual") == 0) {
        c->ch_mode = ESP_A2D_SBC_CIE_CH_MODE_DUAL_CHANNEL;
    } else {
        reply(false, "sbctest: mode joint|stereo|dual");
        return 0;
    }
    long bp = strtol(argv[2], NULL, 10);
    if (bp < 2 || bp > 53) {
        reply(false, "sbctest: bitpool 2..53");
        return 0;
    }
    if (strcasecmp(argv[3], "loudness") == 0) {
        c->alloc_mthd = ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS;
    } else if (strcasecmp(argv[3], "snr") == 0) {
        c->alloc_mthd = ESP_A2D_SBC_CIE_ALLOC_MTHD_SNR;
    } else {
        reply(false, "sbctest: allocation loudness|snr");
        return 0;
    }
    long rate = argc == 5 ? strtol(argv[4], NULL, 10) : 48000;
    c->samp_freq = rate == 44100 ? ESP_A2D_SBC_CIE_SF_44K : ESP_A2D_SBC_CIE_SF_48K;
    if (rate != 44100 && rate != 48000) {
        reply(false, "sbctest: rate 44100|48000");
        return 0;
    }
    c->block_len = ESP_A2D_SBC_CIE_BLOCK_LEN_16;
    c->num_subbands = ESP_A2D_SBC_CIE_NUM_SUBBANDS_8;
    c->min_bitpool = 2;
    c->max_bitpool = (uint8_t)bp;

    sbct_buf_t *b = heap_caps_malloc(sizeof(*b), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (b == NULL) {
        reply(false, "sbctest: no external memory");
        return 0;
    }
    codec_enc_t *enc = NULL;
    esp_err_t err = codec_sbc_ops.open(&mcc, &enc);
    if (err != ESP_OK) {
        free(b);
        reply(false, "sbctest: open: %s", esp_err_to_name(err));
        return 0;
    }
    codec_sbc_ops.reset(enc);

    osc_t l = { .x = 0, .y = (int64_t)12000 << 16, .e = 140447000 };
    osc_t r = { .x = 0, .y = (int64_t)6000 << 16, .e = 418953000 };
    uint32_t seed = 12345u;
    uint32_t crc = 0, total = 0, flen = 0;
    bool ok = true;
    for (uint32_t f = 0; f < SBCT_FRAMES && ok; f++) {
        for (uint32_t i = 0; i < SBCT_PCM_FRAMES; i++) {
            uint32_t k = f * SBCT_PCM_FRAMES + i;
            int32_t lv = osc_next(&l);
            int16_t rv = osc_next(&r);
            if (k >= 4096u && k < 4096u + 512u) {
                seed = seed * 1664525u + 1013904223u;
                lv += (int16_t)(seed >> 16) >> 3;
                lv = lv > 32767 ? 32767 : lv < -32768 ? -32768 : lv;
            }
            b->pcm[2 * i] = (int16_t)lv;
            b->pcm[2 * i + 1] = rv;
        }
        uint32_t consumed = 0;
        uint16_t nf = 0;
        int n = codec_sbc_ops.encode(enc, b->pcm, SBCT_PCM_FRAMES, b->out, sizeof(b->out), &consumed, &nf);
        if (n <= 0 || nf != 1 || consumed != SBCT_PCM_FRAMES) {
            ok = false;
            break;
        }
        if (flen == 0) {
            flen = (uint32_t)n;
        }
        crc = crc32_update(crc, b->out, (size_t)n);
        total += (uint32_t)n;
        if (f < SBCT_DUMP_FRAMES) {
            hex_line(b->line, sizeof(b->line), b->out, (size_t)n);
            ESP_LOGI("sbctest", "SBCT f%" PRIu32 " %s", f, b->line);
        }
    }
    codec_sbc_ops.close(enc);
    free(b);
    if (!ok) {
        reply(false, "sbctest: the encoder refused a frame");
        return 0;
    }
    reply(true, "SBCT mode=%s bp=%ld alloc=%s rate=%ld frame_len=%" PRIu32 " frames=%u octets=%" PRIu32
                " crc32=%08" PRIx32,
          argv[1], bp, argv[3], rate, flen, (unsigned)SBCT_FRAMES, total, crc);
    return 0;
}

/* --- Capture of live packets ------------------------------------------------ */

typedef struct {
    uint16_t len, nf;
    uint32_t ts;
    uint8_t data[CAP_MAX_OCTETS];
} cap_pkt_t;

static cap_pkt_t *s_cap;
static volatile uint8_t s_cap_want, s_cap_have;

void bt_sbctest_capture(const uint8_t *data, uint16_t len, uint16_t nf, uint32_t ts)
{
    cap_pkt_t *cap = s_cap;
    if (cap == NULL || s_cap_have >= s_cap_want) {
        return;
    }
    cap_pkt_t *c = &cap[s_cap_have];
    c->len = len;
    c->nf = nf;
    c->ts = ts;
    memcpy(c->data, data, len < CAP_MAX_OCTETS ? len : CAP_MAX_OCTETS);
    s_cap_have++;
}

static int live(int argc, char **argv, bt_source_probe_reply_t reply)
{
    if (argc == 3 && strcmp(argv[2], "show") == 0) {
        if (s_cap == NULL) {
            reply(false, "sbctest live: nothing armed");
            return 0;
        }
        uint8_t have = s_cap_have;
        char *line = heap_caps_malloc(CAP_MAX_OCTETS * 2 + 8, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        for (uint8_t i = 0; i < have && line != NULL; i++) {
            const cap_pkt_t *c = &s_cap[i];
            hex_line(line, CAP_MAX_OCTETS * 2 + 8, c->data, c->len < CAP_MAX_OCTETS ? c->len : CAP_MAX_OCTETS);
            ESP_LOGI("sbctest", "SBCL p%u len=%u nf=%u ts=%" PRIu32 " %s", i, c->len, c->nf, c->ts, line);
        }
        free(line);
        s_cap_want = 0;
        cap_pkt_t *p = s_cap;
        s_cap = NULL;
        vTaskDelay(pdMS_TO_TICKS(20)); /* a capture in progress finishes its copy */
        free(p);
        reply(true, "sbctest live: %u packets shown", have);
        return 0;
    }
    long n = argc == 3 ? strtol(argv[2], NULL, 10) : 0;
    if (argc != 3 || n < 1 || n > (long)CAP_MAX_PKTS) {
        reply(false, "usage: sbctest live 1..%u | sbctest live show", (unsigned)CAP_MAX_PKTS);
        return 0;
    }
    if (s_cap != NULL) {
        reply(false, "sbctest live: armed already; show first");
        return 0;
    }
    cap_pkt_t *p = heap_caps_calloc((size_t)n, sizeof(cap_pkt_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        reply(false, "sbctest live: no external memory");
        return 0;
    }
    s_cap_have = 0;
    s_cap_want = (uint8_t)n;
    s_cap = p;
    reply(true, "sbctest live: the next %ld packets are kept", n);
    return 0;
}

int bt_source_sbctest_cmd(int argc, char **argv, bt_source_probe_reply_t reply)
{
    if (argc >= 2 && strcmp(argv[1], "live") == 0) {
        return live(argc, argv, reply);
    }
    return selftest(argc, argv, reply);
}

#endif
