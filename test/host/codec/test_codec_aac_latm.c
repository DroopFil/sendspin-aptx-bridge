/*
 * LATM header of A2DP AAC packets:
 *
 *   test_codec_aac_latm vectors   codec.aac_latm_vectors
 *       hand-built AudioMuxElement headers (octets written out below with
 *       the field layout) for MPEG-2 and MPEG-4 AAC LC at both rates and
 *       units of 1 to 992 octets, against the reference writer of
 *       aac_latm_ref.c and codec_aac_latm_hdr_len(); each parsed back.
 *   test_codec_aac_latm stack     codec.aac_latm_stack
 *       the pinned ESP-IDF stack's btc_a2dp_latm_raw.c (compiled in when
 *       IDF_PATH was set at configure time) writes the same octets, and
 *       its prefix length equals codec_aac_latm_hdr_len().
 *   test_codec_aac_latm alloc     codec.aac_alloc_exact
 *       a model of the stack's send path: the header room is reserved at
 *       allocation from the allocation size, the header is written for the
 *       actual length, and the packet is header room plus unit. Units of
 *       varying size, allocated after encoding for their exact size, all
 *       parse back to the encoded unit; allocated before encoding for the
 *       largest unit, those of a smaller length class do not, which is why
 *       the stream task allocates after encoding for AAC.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aac_latm_ref.h"
#include "check.h"
#include "codec_aac_rate.h"

#ifdef AAC_LATM_STACK
#include "btc_a2dp_latm_raw.h"
#endif

/*
 * Header for AAC LC, two channels, at sampling frequency index 3 (48 kHz):
 *
 *   0       useSameStreamMux
 *   1       audioMuxVersion
 *   0       audioMuxVersionA
 *   00 11111111            taraBufferFullness (LatmValue, one octet: 0xFF)
 *   1       allStreamsSameTimeFraming
 *   000000  numSubFrames
 *   0000    numProgram
 *   000     numLayer
 *   00 00010110            ascLen (LatmValue: 22 bits, the ASC and its fill)
 *   00010   audioObjectType 2 (AAC LC; MPEG-2 and MPEG-4 AAC LC alike)
 *   0011    samplingFrequencyIndex 3 (0100: 4, 44.1 kHz)
 *   0010    channelConfiguration 2
 *   0 0 0   frameLengthFlag, dependsOnCoreCoder, extensionFlag
 *   000000  fill to the octet boundary
 *   000     frameLengthType 0
 *   11000000                latmBufferFullness 0xC0
 *   0       otherDataPresent
 *   0       crcCheckPresent
 *   payloadLengthInfo: 0xFF per full 255 octets, then the rest
 */
static const uint8_t HDR48[9] = { 0x47, 0xfc, 0x00, 0x00, 0xb0, 0x8c, 0x80, 0x03, 0x00 };
static const uint8_t HDR44[9] = { 0x47, 0xfc, 0x00, 0x00, 0xb0, 0x90, 0x80, 0x03, 0x00 };
static const size_t LENS[] = { 1, 254, 255, 509, 510, 764, 765, 992 };

static size_t expected(const uint8_t *mux, size_t au, uint8_t *out)
{
    memcpy(out, mux, 9);
    size_t n = 9;
    while (au >= 255) {
        out[n++] = 0xff;
        au -= 255;
    }
    out[n++] = (uint8_t)au;
    return n;
}

static int test_vectors(void)
{
    for (int r = 0; r < 2; r++) {
        unsigned sf = r ? 4 : 3;
        const uint8_t *mux = r ? HDR44 : HDR48;
        for (size_t i = 0; i < sizeof(LENS) / sizeof(LENS[0]); i++) {
            uint8_t want[16], got[16];
            size_t n = expected(mux, LENS[i], want);
            size_t m = aac_latm_ref_write_hdr(sf, 2, LENS[i], got, sizeof(got));
            CHECK_EQ(m, n);
            CHECK(memcmp(want, got, n) == 0);
            CHECK_EQ(codec_aac_latm_hdr_len(LENS[i]), n);
            CHECK_EQ(aac_latm_ref_hdr_len(LENS[i]), n);
            /* whole element, parsed back */
            uint8_t au[992], elem[1100];
            for (size_t k = 0; k < LENS[i]; k++) {
                au[k] = (uint8_t)(k * 7u + LENS[i]);
            }
            size_t el = aac_latm_ref_write(sf, 2, au, LENS[i], elem, sizeof(elem));
            CHECK_EQ(el, n + LENS[i]);
            unsigned psf = 0, pch = 0;
            size_t off = 0, len = 0;
            CHECK_EQ(aac_latm_ref_parse(elem, el, &psf, &pch, &off, &len), 0);
            CHECK(psf == sf && pch == 2 && off == n && len == LENS[i]);
            CHECK(memcmp(elem + off, au, LENS[i]) == 0);
            /* a header that claims another length does not parse */
            CHECK_EQ(aac_latm_ref_parse(elem, el - 1, &psf, &pch, &off, &len), -1);
        }
    }
    return check_result("codec.aac_latm_vectors");
}

#ifdef AAC_LATM_STACK
/* Codec information as the stack holds it: LOSC, media type, codec type,
 * then the six octets of the M24 element (A2D_M24_CIE_OFF = 3). */
static void m24_cfg(uint8_t *cfg, uint8_t obj, uint32_t rate)
{
    memset(cfg, 0, 9);
    cfg[0] = 8;
    cfg[1] = 0x00;
    cfg[2] = 0x02;                                       /* MPEG-2,4 AAC */
    cfg[3] = obj;                                        /* 0x80 MPEG-2 LC, 0x40 MPEG-4 LC */
    cfg[4] = rate == 44100 ? 0x01 : 0x00;                /* 44.1 kHz */
    cfg[5] = (uint8_t)((rate == 48000 ? 0x80 : 0x00) | 0x04);  /* 48 kHz, two channels */
    cfg[6] = 0x80 | 0x04;                                /* VBR, bit rate 320000 */
    cfg[7] = 0xe2;
    cfg[8] = 0x00;
}
#endif

static int test_stack(void)
{
#ifndef AAC_LATM_STACK
    printf("IDF_PATH not set at configure time: skipped\n");
    return 0;
#else
    static const uint8_t objs[2] = { 0x80, 0x40 };
    for (int o = 0; o < 2; o++) {
        for (int r = 0; r < 2; r++) {
            uint32_t rate = r ? 44100 : 48000;
            uint8_t cfg[9];
            m24_cfg(cfg, objs[o], rate);
            for (size_t i = 0; i < sizeof(LENS) / sizeof(LENS[0]); i++) {
                uint8_t ref[16], got[16];
                size_t n = aac_latm_ref_write_hdr(r ? 4 : 3, 2, LENS[i], ref, sizeof(ref));
                memset(got, 0xA5, sizeof(got));
                CHECK(btc_a2dp_latm_build_hdr(cfg, (uint16_t)LENS[i], got, (uint16_t)n));
                CHECK(memcmp(ref, got, n) == 0);
                CHECK_EQ(btc_a2dp_latm_au_prefix_bytes(cfg, (uint16_t)LENS[i]), codec_aac_latm_hdr_len(LENS[i]));
                if (memcmp(ref, got, n) != 0) {
                    printf("obj %02x rate %u len %zu:", objs[o], rate, LENS[i]);
                    for (size_t k = 0; k < n; k++) {
                        printf(" %02x/%02x", ref[k], got[k]);
                    }
                    printf("\n");
                }
            }
        }
    }
    return check_result("codec.aac_latm_stack");
#endif
}

/* --- model of the stack's buffer ---------------------------------------- */

/* esp_a2d_audio_buff_alloc(size): header room from the allocation size. */
typedef struct {
    uint8_t mem[1200];
    size_t room;      /* header room in front of the data */
} buf_t;

static void model_alloc(buf_t *b, size_t size)
{
    memset(b->mem, 0x5A, sizeof(b->mem));   /* stale contents of a pool buffer */
    b->room = codec_aac_latm_hdr_len(size);
}

/* btc_a2d_src_audio_data_send(): header for the actual length at the start
 * of the room, the packet is the whole room plus the data. */
static size_t model_send(buf_t *b, size_t data_len, uint8_t *pkt)
{
    uint8_t hdr[16];
    size_t h = aac_latm_ref_write_hdr(3, 2, data_len, hdr, sizeof(hdr));
    if (h == 0 || h > b->room) {
        return 0;   /* the stack refuses: header longer than the room */
    }
    memcpy(b->mem, hdr, h);
    memcpy(pkt, b->mem, b->room + data_len);
    return b->room + data_len;
}

static int test_alloc(void)
{
    static const size_t units[] = { 600, 992, 300, 254, 255, 765, 764, 1, 510, 509, 900, 700 };
    unsigned bad_before = 0;
    for (int after = 1; after >= 0; after--) {
        for (size_t i = 0; i < sizeof(units) / sizeof(units[0]); i++) {
            size_t n = units[i];
            uint8_t au[992], pkt[1200];
            for (size_t k = 0; k < n; k++) {
                au[k] = (uint8_t)(k * 13u + i);
            }
            buf_t b;
            /* after: allocate for the encoded unit; before: for the largest */
            model_alloc(&b, after ? n : 992);
            memcpy(b.mem + b.room, au, n);
            size_t pl = model_send(&b, n, pkt);
            unsigned sf, ch;
            size_t off, len;
            bool good = pl != 0 && aac_latm_ref_parse(pkt, pl, &sf, &ch, &off, &len) == 0 && len == n &&
                        memcmp(pkt + off, au, n) == 0;
            if (after) {
                CHECK(good);
            } else if (!good) {
                bad_before++;
                /* only units of a smaller length class than the allocation */
                CHECK(codec_aac_latm_hdr_len(n) < codec_aac_latm_hdr_len(992));
            }
        }
    }
    /* Before encoding, every unit under 765 octets is misread. */
    CHECK_EQ(bad_before, 9);
    printf("allocate after encode: every unit parses; allocate before: %u of 12 misread\n", bad_before);
    return check_result("codec.aac_alloc_exact");
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s vectors|stack|alloc\n", argv[0]);
        return 2;
    }
    if (strcmp(argv[1], "vectors") == 0) {
        return test_vectors();
    }
    if (strcmp(argv[1], "stack") == 0) {
        return test_stack();
    }
    if (strcmp(argv[1], "alloc") == 0) {
        return test_alloc();
    }
    return 2;
}
