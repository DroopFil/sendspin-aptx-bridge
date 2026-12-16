/*
 * codec.ldac_stream / codec.ldac_stream_walk: the LDAC frames
 * the back end sends, read out of its packets (media payload header octet
 * stripped), equal the frames of the stock ldacBT reference encoder.
 *
 *   test_codec_ldac_stream --rate R --fmt s16|s24 --level hq|sq|mq [--walk]
 *                          <in.pcm> <reference.ldac> <payload_max>...
 *
 * For every payload limit the stream is encoded from the start: the
 * encoder is opened at the level, the packet plan of that limit drives the
 * packets (frames per packet from codec_plan_next()), each packet's header
 * octet must equal its frame count and the frames must equal the next
 * octets of the reference. --walk: the level is stepped one worse at
 * packets 50, 100, 150, 200 and one better at 250, 300, 350, 400 through
 * set_level() + plan_refresh(), the steps the reference tool took with
 * --alter at the same packet boundaries; this holds when the plan gives the
 * reference's frames per packet (payload limit 661 and above).
 * --pull (s24 only): the packets come from encode_pull_s24(), the frames
 * fetched one at a time into the encoder's input area, as the stream task
 * does when the back end offers it.
 * The comparison covers the shorter of the two streams and must reach ten
 * seconds of audio. Every packet buffer has the plan's largest payload and
 * is followed by guard octets: nothing after the packet's last octet may
 * change, inside the buffer or past it.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "codec.h"
#include "codec_priv.h"

static uint8_t *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        perror(path);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc(n > 0 ? (size_t)n : 1);
    if (buf == NULL || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(buf);
        return NULL;
    }
    fclose(f);
    *len = (size_t)n;
    return buf;
}

static int walk_step(uint64_t packet)
{
    if (packet == 50 || packet == 100 || packet == 150 || packet == 200) return +1;
    if (packet == 250 || packet == 300 || packet == 350 || packet == 400) return -1;
    return 0;
}

/* Frame source for --pull: the packet's converted samples, in order. */
typedef struct {
    const int32_t *pcm;
    uint32_t pos;
    uint32_t calls;
} pull_src_t;

static uint32_t pull_frames(void *arg, int32_t *pcm, uint32_t n)
{
    pull_src_t *src = arg;
    memcpy(pcm, src->pcm + (size_t)src->pos * 2, (size_t)n * 2 * sizeof(int32_t));
    src->pos += n;
    src->calls++;
    return n;
}

static int s_pull;

static int run(uint32_t rate, int bits, codec_ldac_quality_t q, int walk, const uint8_t *pcm, size_t pcm_len,
               const uint8_t *ref, size_t ref_len, uint16_t payload_max)
{
    const size_t in_frame = bits == 16 ? 4 : 6;
    const size_t total_frames = pcm_len / in_frame;
    esp_a2d_mcc_t cfg;
    if (rate > 48000) {
        /* The multi-rate endpoint (all four rates), wanting the rate under test. */
        codec_ldac_set_local_rates(CODEC_LDAC_SF_44100 | CODEC_LDAC_SF_48000 | CODEC_LDAC_SF_88200 |
                                   CODEC_LDAC_SF_96000, rate);
    }
    const esp_a2d_mcc_t *local = codec_ldac_local_caps_at(rate);
    codec_enc_t *enc = NULL;
    codec_plan_t plan;

    codec_ldac_set_quality(q);
    memset(&cfg, 0, sizeof(cfg));
    if (local == NULL || !codec_vendor_select_cfg(local, local, &cfg) || codec_cfg_rate(&cfg) != rate ||
        codec_ldac_ops.open(&cfg, &enc) != ESP_OK ||
        codec_ldac_ops.packet_plan(enc, payload_max, &plan) != ESP_OK) {
        fprintf(stderr, "open / plan failed\n");
        return 1;
    }
    if (s_pull && (bits != 24 || codec_ldac_ops.encode_pull_s24 == NULL || !codec_ldac_ops.pull_ready(enc))) {
        fprintf(stderr, "no frame fetching for this encoder\n");
        codec_ldac_ops.close(enc);
        return 1;
    }
    codec_plan_restart(&plan);
    unsigned level = 0;
    codec_ldac_ops.plan_refresh(enc, &plan, &level, NULL);

    enum { GUARD_OCTETS = 32, GUARD_VALUE = 0xa5 };
    const size_t area = (size_t)plan.max_payload + GUARD_OCTETS;
    uint8_t *out = malloc(area);
    int16_t *p16 = malloc((size_t)plan.max_frames * 2 * sizeof(int16_t));
    int32_t *p32 = malloc((size_t)plan.max_frames * 2 * sizeof(int32_t));
    size_t frame_pos = 0, ref_pos = 0;
    uint64_t packets = 0;
    int rc = 0;

    while (rc == 0) {
        int step = walk ? walk_step(packets) : 0;
        if (step != 0) {
            level = (unsigned)((int)level + step);
            codec_ldac_ops.set_level(enc, level);
            unsigned now = 99;
            if (!codec_ldac_ops.plan_refresh(enc, &plan, &now, NULL) || now != level) {
                fprintf(stderr, "level change to %u at packet %llu not taken\n", level, (unsigned long long)packets);
                rc = 1;
                break;
            }
        }
        uint32_t inc;
        uint32_t frames = codec_plan_next(&plan, &inc);
        if (frame_pos + frames > total_frames) {
            break;
        }
        const uint8_t *src = pcm + frame_pos * in_frame;
        for (uint32_t i = 0; i < frames * 2; i++) {
            if (bits == 16) {
                p16[i] = (int16_t)(src[2 * i] | (src[2 * i + 1] << 8));
            } else {
                uint32_t v = (uint32_t)src[3 * i] | ((uint32_t)src[3 * i + 1] << 8) | ((uint32_t)src[3 * i + 2] << 16);
                p32[i] = (int32_t)(v << 8) >> 8;
            }
        }
        uint32_t consumed = 0;
        uint16_t nfr = 0;
        int n;
        memset(out, GUARD_VALUE, area);
        if (s_pull) {
            pull_src_t ps = { .pcm = p32 };
            uint32_t real = 0;
            n = codec_ldac_ops.encode_pull_s24(enc, pull_frames, &ps, frames, out, plan.max_payload, &consumed,
                                               &nfr, &real);
            if (ps.pos != frames || real != frames || ps.calls != nfr) {
                fprintf(stderr, "packet %llu: %u frames fetched in %u calls, %u real\n", (unsigned long long)packets,
                        ps.pos, ps.calls, real);
                rc = 1;
                break;
            }
        } else {
            n = bits == 16 ? codec_ldac_ops.encode(enc, p16, frames, out, plan.max_payload, &consumed, &nfr)
                           : codec_ldac_ops.encode_s24(enc, p32, frames, out, plan.max_payload, &consumed, &nfr);
        }
        if (n <= 1 || consumed != frames || nfr != frames / (rate > 48000 ? 256 : 128) || out[0] != nfr) {
            fprintf(stderr, "packet %llu: n=%d consumed=%u nfr=%u hdr=%u\n", (unsigned long long)packets, n,
                    consumed, nfr, out[0]);
            rc = 1;
            break;
        }
        size_t past = 0;
        for (size_t i = (size_t)n; i < area; i++) {
            past += out[i] != GUARD_VALUE;
        }
        if (past != 0) {
            fprintf(stderr, "packet %llu: %zu octets written after the packet's %d (buffer %u)\n",
                    (unsigned long long)packets, past, n, (unsigned)plan.max_payload);
            rc = 1;
            break;
        }
        size_t body = (size_t)n - 1;
        if (ref_pos + body > ref_len) {
            break;   /* the reference dropped its last, incomplete packet */
        }
        if (memcmp(out + 1, ref + ref_pos, body) != 0) {
            fprintf(stderr, "limit %u: packet %llu differs from the reference (reference offset %zu)\n",
                    (unsigned)payload_max, (unsigned long long)packets, ref_pos);
            rc = 1;
            break;
        }
        ref_pos += body;
        frame_pos += frames;
        packets++;
    }
    double seconds = (double)frame_pos / rate;
    if (rc == 0 && seconds < 10.0) {
        fprintf(stderr, "limit %u: only %.2f s compared\n", (unsigned)payload_max, seconds);
        rc = 1;
    }
    if (rc == 0) {
        printf("  limit %u: %llu packets, %.2f s identical\n", (unsigned)payload_max, (unsigned long long)packets,
               seconds);
    }
    free(out);
    free(p16);
    free(p32);
    codec_ldac_ops.close(enc);
    return rc;
}

int main(int argc, char **argv)
{
    uint32_t rate = 0;
    int bits = 16, walk = 0, i = 1;
    codec_ldac_quality_t q = CODEC_LDAC_Q_SQ;

    for (; i < argc && strncmp(argv[i], "--", 2) == 0; i++) {
        if (strcmp(argv[i], "--rate") == 0 && i + 1 < argc) {
            rate = (uint32_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--fmt") == 0 && i + 1 < argc) {
            bits = strcmp(argv[++i], "s24") == 0 ? 24 : 16;
        } else if (strcmp(argv[i], "--level") == 0 && i + 1 < argc) {
            const char *l = argv[++i];
            q = strcmp(l, "hq") == 0 ? CODEC_LDAC_Q_HQ : strcmp(l, "mq") == 0 ? CODEC_LDAC_Q_MQ : CODEC_LDAC_Q_SQ;
        } else if (strcmp(argv[i], "--walk") == 0) {
            walk = 1;
        } else if (strcmp(argv[i], "--pull") == 0) {
            s_pull = 1;
        } else {
            break;
        }
    }
    if (argc - i < 3 || (rate != 44100 && rate != 48000 && rate != 88200 && rate != 96000)) {
        fprintf(stderr, "usage: %s --rate R --fmt s16|s24 --level hq|sq|mq [--walk] [--pull] in.pcm ref.ldac limit...\n",
                argv[0]);
        return 2;
    }
    size_t pcm_len = 0, ref_len = 0;
    uint8_t *pcm = read_file(argv[i], &pcm_len);
    uint8_t *ref = read_file(argv[i + 1], &ref_len);
    if (pcm == NULL || ref == NULL) {
        return 2;
    }
    for (int k = i + 2; k < argc; k++) {
        if (run(rate, bits, q, walk, pcm, pcm_len, ref, ref_len, (uint16_t)atoi(argv[k])) != 0) {
            check_failures++;
        }
    }
    free(pcm);
    free(ref);
    return check_result(walk ? "codec.ldac_stream_walk" : "codec.ldac_stream");
}
