/*
 * Host tests for components/ota/core/ota_image.c: crafted ESP32 application
 * images for every ota_img_err_t value, the project descriptor cases, the
 * head check on the first OTA_IMAGE_HEAD_LEN octets, and single bit flips
 * anywhere in an image. Images are built here from the layout in
 * ESP-IDF's esp_app_format.h and esp_app_desc.h, with made-up contents.
 *
 * Usage: test_ota_image <test name>
 *        test_ota_image file <image.bin> [project]   (checks a real image)
 *        test_ota_image write <dir>   (crafted images for test/host/tools)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "ota_image.h"
#include "sha256.h"

#define PROJECT "aptx_bridge"
#define MAX_IMG (64 * 1024)

/* --- SHA-256 behind ota_sha256_ops_t --------------------------------------- */

static void ops_init(void *ctx) { sha256_init(ctx); }
static void ops_update(void *ctx, const void *d, size_t n) { sha256_update(ctx, d, n); }
static void ops_finish(void *ctx, uint8_t out[32]) { sha256_finish(ctx, out); }

static sha256_ctx_t sha_ctx;
static const ota_sha256_ops_t SHA = { ops_init, ops_update, ops_finish, &sha_ctx };

/* --- Image builder ---------------------------------------------------------- */

typedef struct {
    uint16_t    chip_id;
    uint8_t     hash_appended;
    const char *project;
    const char *version;        /* copied with up to 32 octets, no NUL needed */
    int         with_desc;
    uint32_t    desc_magic;
    uint16_t    desc_version;
    uint16_t    caps;
    uint32_t    seg0_extra;     /* data in segment 0 after app description and descriptor */
    int         nseg;           /* 1 to 3 */
    uint32_t    seg_len[3];     /* data length of segments 1 and 2 (index 0 unused) */
} spec_t;

static spec_t default_spec(void)
{
    spec_t s = {
        .chip_id = OTA_IMAGE_CHIP_ESP32,
        .hash_appended = 1,
        .project = PROJECT,
        .version = "v1.2.3-test",
        .with_desc = 1,
        .desc_magic = BRIDGE_DESC_MAGIC,
        .desc_version = BRIDGE_DESC_VERSION,
        .caps = BRIDGE_CAP_CONFIRMS,
        .seg0_extra = 1000,
        .nseg = 3,
        .seg_len = { 0, 2000, 340 },
    };
    return s;
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

static uint32_t rng_state = 12345;
static uint8_t rnd8(void)
{
    rng_state = rng_state * 1103515245u + 12345u;
    return (uint8_t)(rng_state >> 16);
}

/* Builds an image into img (MAX_IMG octets) and returns its length. The
 * offsets of each segment header are stored in seg_off when not NULL. */
static size_t build(const spec_t *s, uint8_t *img, size_t seg_off[3])
{
    memset(img, 0, MAX_IMG);
    img[0] = OTA_IMAGE_MAGIC;
    img[1] = (uint8_t)s->nseg;
    img[2] = 2;                         /* DIO */
    img[3] = 0x20;                      /* 4 MB, 40 MHz */
    wr32(&img[4], 0x40080000u);         /* entry */
    img[8] = 0xEE;                      /* WP pin disabled */
    wr16(&img[12], s->chip_id);
    img[23] = s->hash_appended;

    size_t off = OTA_IMAGE_HEADER_LEN;
    uint8_t xsum = 0xEF;
    for (int i = 0; i < s->nseg; i++) {
        uint32_t len;
        uint8_t *d = &img[off + OTA_IMAGE_SEG_HEADER_LEN];
        if (seg_off) {
            seg_off[i] = off;
        }
        if (i == 0) {
            uint32_t desc_len = s->with_desc ? (uint32_t)sizeof(bridge_image_desc_t) : 0;
            len = OTA_IMAGE_APP_DESC_LEN + desc_len + s->seg0_extra;
            wr32(&img[off], 0x3F400020u);
            wr32(&d[0], OTA_IMAGE_APP_DESC_MAGIC);
            strncpy((char *)&d[16], s->version, 32);
            strncpy((char *)&d[48], s->project, 32);
            memcpy(&d[80], "12:00:00", 8);
            if (s->with_desc) {
                uint8_t *bd = &d[OTA_IMAGE_APP_DESC_LEN];
                wr32(&bd[0], s->desc_magic);
                wr16(&bd[4], s->desc_version);
                wr16(&bd[6], s->caps);
            }
            for (uint32_t k = OTA_IMAGE_APP_DESC_LEN + desc_len; k < len; k++) {
                d[k] = rnd8();
            }
        } else {
            len = s->seg_len[i];
            wr32(&img[off], 0x3FFB0000u + 0x1000u * (uint32_t)i);
            for (uint32_t k = 0; k < len; k++) {
                d[k] = rnd8();
            }
        }
        wr32(&img[off + 4], len);
        for (uint32_t k = 0; k < len; k++) {
            xsum ^= d[k];
        }
        off += OTA_IMAGE_SEG_HEADER_LEN + len;
    }
    size_t end = (off + 1 + 15) & ~(size_t)15;
    img[end - 1] = xsum;
    if (!s->hash_appended) {
        return end;
    }
    sha256(img, end, &img[end]);
    return end + 32;
}

/* Recomputes checksum and digest after a deliberate change of segment data,
 * so that only the property under test is wrong. */
static void reseal(uint8_t *img, size_t len)
{
    size_t off = OTA_IMAGE_HEADER_LEN;
    uint8_t xsum = 0xEF;
    for (int i = 0; i < img[1]; i++) {
        uint32_t n = (uint32_t)img[off + 4] | ((uint32_t)img[off + 5] << 8) |
                     ((uint32_t)img[off + 6] << 16) | ((uint32_t)img[off + 7] << 24);
        off += OTA_IMAGE_SEG_HEADER_LEN;
        for (uint32_t k = 0; k < n; k++) {
            xsum ^= img[off + k];
        }
        off += n;
    }
    size_t end = (off + 1 + 15) & ~(size_t)15;
    img[end - 1] = xsum;
    if (len >= end + 32) {
        sha256(img, end, &img[end]);
    }
}

static uint8_t img[MAX_IMG];

static ota_img_err_t full(size_t len, ota_image_info_t *info)
{
    return ota_image_check_full(img, len, MAX_IMG, PROJECT, &SHA, info);
}

/* --- Tests ------------------------------------------------------------------ */

static void test_sha256_vectors(void)
{
    static const uint8_t abc[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
    };
    static const uint8_t two_blocks[32] = {   /* "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq" */
        0x24, 0x8d, 0x6a, 0x61, 0xd2, 0x06, 0x38, 0xb8, 0xe5, 0xc0, 0x26, 0x93, 0x0c, 0x3e, 0x60, 0x39,
        0xa3, 0x3c, 0xe4, 0x59, 0x64, 0xff, 0x21, 0x67, 0xf6, 0xec, 0xed, 0xd4, 0x19, 0xdb, 0x06, 0xc1,
    };
    uint8_t out[32];
    sha256("abc", 3, out);
    CHECK(memcmp(out, abc, 32) == 0);
    const char *m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    sha256(m, strlen(m), out);
    CHECK(memcmp(out, two_blocks, 32) == 0);
    /* Fed in odd pieces through the ops table. */
    SHA.init(SHA.ctx);
    for (size_t i = 0; i < strlen(m); i += 7) {
        size_t n = strlen(m) - i < 7 ? strlen(m) - i : 7;
        SHA.update(SHA.ctx, m + i, n);
    }
    SHA.finish(SHA.ctx, out);
    CHECK(memcmp(out, two_blocks, 32) == 0);
}

static void test_valid(void)
{
    spec_t s = default_spec();
    size_t len = build(&s, img, NULL);
    ota_image_info_t info;
    CHECK_EQ(full(len, &info), OTA_IMG_OK);
    CHECK_EQ(info.image_len, len);
    CHECK_EQ(len % 16, 0);
    CHECK(strcmp(info.project_name, PROJECT) == 0);
    CHECK(strcmp(info.version, "v1.2.3-test") == 0);
    CHECK_EQ(info.chip_id, OTA_IMAGE_CHIP_ESP32);
    CHECK(info.has_desc);
    CHECK_EQ(info.desc_version, 1);
    CHECK_EQ(info.caps, BRIDGE_CAP_CONFIRMS);
    CHECK(memcmp(info.sha256, &img[len - 32], 32) == 0);
    CHECK_EQ(ota_image_check_caps(&info, BRIDGE_CAP_CONFIRMS), OTA_IMG_OK);

    /* The partition may be exactly as large as the image. */
    CHECK_EQ(ota_image_check_full(img, len, len, PROJECT, &SHA, NULL), OTA_IMG_OK);
    /* No project expected: any project passes. */
    CHECK_EQ(ota_image_check_full(img, len, MAX_IMG, NULL, &SHA, NULL), OTA_IMG_OK);

    /* The head check on exactly the first OTA_IMAGE_HEAD_LEN octets reports
     * the same project, version and capabilities. */
    ota_image_info_t head;
    CHECK_EQ(OTA_IMAGE_HEAD_LEN, 304);
    CHECK_EQ(ota_image_check_head(img, OTA_IMAGE_HEAD_LEN, PROJECT, &head), OTA_IMG_OK);
    CHECK_EQ(head.image_len, 0);
    CHECK(strcmp(head.project_name, info.project_name) == 0);
    CHECK(strcmp(head.version, info.version) == 0);
    CHECK(head.has_desc);
    CHECK_EQ(head.caps, info.caps);

    /* One segment only, and every segment length the builder can produce. */
    for (uint32_t extra = 0; extra <= 64; extra += 4) {
        s = default_spec();
        s.nseg = 1;
        s.seg0_extra = extra;
        len = build(&s, img, NULL);
        CHECK_EQ(full(len, &info), OTA_IMG_OK);
        CHECK_EQ(info.image_len, len);
    }
}

static void test_trailing_data(void)
{
    spec_t s = default_spec();
    size_t len = build(&s, img, NULL);
    memset(&img[len], 0xFF, 100);
    ota_image_info_t info;
    CHECK_EQ(full(len + 100, &info), OTA_IMG_OK);
    CHECK_EQ(info.image_len, len);
    /* The data to be written must fit the partition as well. */
    CHECK_EQ(ota_image_check_full(img, len + 100, len + 99, PROJECT, &SHA, NULL), OTA_IMG_TOO_LARGE);
}

static void test_truncated(void)
{
    spec_t s = default_spec();
    size_t seg_off[3];
    size_t len = build(&s, img, seg_off);
    size_t cuts[] = { 0, 1, 23, 100, OTA_IMAGE_HEAD_LEN - 1, OTA_IMAGE_HEAD_LEN, seg_off[1],
                      seg_off[1] + 4, seg_off[1] + 100, seg_off[2] + 8, len - 33, len - 32,
                      len - 1 };
    for (size_t i = 0; i < sizeof(cuts) / sizeof(cuts[0]); i++) {
        ota_img_err_t e = full(cuts[i], NULL);
        if (e != OTA_IMG_TOO_SHORT) {
            fprintf(stderr, "cut at %zu: %s\n", cuts[i], ota_img_err_name(e));
        }
        CHECK_EQ(e, OTA_IMG_TOO_SHORT);
    }
    CHECK_EQ(ota_image_check_head(img, OTA_IMAGE_HEAD_LEN - 1, PROJECT, NULL), OTA_IMG_TOO_SHORT);
    CHECK_EQ(ota_image_check_head(NULL, 0, PROJECT, NULL), OTA_IMG_TOO_SHORT);
    CHECK_EQ(ota_image_check_full(NULL, 0, MAX_IMG, PROJECT, &SHA, NULL), OTA_IMG_TOO_SHORT);
}

static void test_bad_magic(void)
{
    spec_t s = default_spec();
    size_t len = build(&s, img, NULL);
    img[0] = 0xEA;
    CHECK_EQ(full(len, NULL), OTA_IMG_BAD_MAGIC);
    CHECK_EQ(ota_image_check_head(img, len, PROJECT, NULL), OTA_IMG_BAD_MAGIC);

    /* Header right, but no application description (for example a
     * bootloader image). */
    len = build(&s, img, NULL);
    img[OTA_IMAGE_APP_DESC_OFFSET] ^= 0x01;
    reseal(img, len);
    CHECK_EQ(full(len, NULL), OTA_IMG_BAD_MAGIC);
    CHECK_EQ(ota_image_check_head(img, len, PROJECT, NULL), OTA_IMG_BAD_MAGIC);
}

static void test_bad_chip(void)
{
    spec_t s = default_spec();
    s.chip_id = 0x0009;     /* ESP32-S3 */
    size_t len = build(&s, img, NULL);
    ota_image_info_t info;
    CHECK_EQ(full(len, &info), OTA_IMG_BAD_CHIP);
    CHECK_EQ(info.chip_id, 0x0009);
    CHECK_EQ(ota_image_check_head(img, OTA_IMAGE_HEAD_LEN, PROJECT, NULL), OTA_IMG_BAD_CHIP);
}

static void test_bad_segments(void)
{
    spec_t s = default_spec();
    size_t seg_off[3];
    size_t len = build(&s, img, seg_off);

    img[1] = 0;
    CHECK_EQ(full(len, NULL), OTA_IMG_BAD_SEGMENTS);
    CHECK_EQ(ota_image_check_head(img, OTA_IMAGE_HEAD_LEN, PROJECT, NULL), OTA_IMG_BAD_SEGMENTS);
    img[1] = OTA_IMAGE_MAX_SEGMENTS + 1;
    CHECK_EQ(full(len, NULL), OTA_IMG_BAD_SEGMENTS);

    /* A segment length that is not a multiple of 4. */
    len = build(&s, img, seg_off);
    wr32(&img[seg_off[1] + 4], s.seg_len[1] + 2);
    CHECK_EQ(full(len, NULL), OTA_IMG_BAD_SEGMENTS);
    len = build(&s, img, seg_off);
    wr32(&img[seg_off[0] + 4], OTA_IMAGE_APP_DESC_LEN + 18);
    CHECK_EQ(ota_image_check_head(img, OTA_IMAGE_HEAD_LEN, PROJECT, NULL), OTA_IMG_BAD_SEGMENTS);

    /* A first segment too short for the application description. */
    len = build(&s, img, seg_off);
    wr32(&img[seg_off[0] + 4], OTA_IMAGE_APP_DESC_LEN - 4);
    CHECK_EQ(ota_image_check_head(img, OTA_IMAGE_HEAD_LEN, PROJECT, NULL), OTA_IMG_BAD_SEGMENTS);

    /* More segments announced than present: the walk runs out of data. */
    len = build(&s, img, seg_off);
    img[1] = 4;
    CHECK(full(len, NULL) != OTA_IMG_OK);
}

static void test_segment_past_end(void)
{
    spec_t s = default_spec();
    size_t seg_off[3];
    size_t len = build(&s, img, seg_off);
    /* Longer than any partition could hold: impossible, not truncated. */
    wr32(&img[seg_off[1] + 4], 0x00F00000u);
    CHECK_EQ(full(len, NULL), OTA_IMG_BAD_SEGMENTS);
    wr32(&img[seg_off[2] + 4], 0xFFFFFFFCu);
    wr32(&img[seg_off[1] + 4], s.seg_len[1]);
    CHECK_EQ(full(len, NULL), OTA_IMG_BAD_SEGMENTS);
    /* Past the data but within the partition: looks like a cut-off image. */
    wr32(&img[seg_off[2] + 4], s.seg_len[2] + 4096);
    CHECK_EQ(full(len, NULL), OTA_IMG_TOO_SHORT);
}

static void test_bad_checksum(void)
{
    spec_t s = default_spec();
    size_t len = build(&s, img, NULL);
    size_t end = len - 32;
    img[end - 1] ^= 0x40;
    /* The digest is recomputed so that only the checksum is wrong. */
    sha256(img, end, &img[end]);
    CHECK_EQ(full(len, NULL), OTA_IMG_BAD_CHECKSUM);
}

static void test_no_hash(void)
{
    spec_t s = default_spec();
    s.hash_appended = 0;
    size_t len = build(&s, img, NULL);
    CHECK_EQ(full(len, NULL), OTA_IMG_NO_HASH);
    CHECK_EQ(ota_image_check_head(img, OTA_IMAGE_HEAD_LEN, PROJECT, NULL), OTA_IMG_NO_HASH);
    /* Flag set to a value other than 1. */
    s.hash_appended = 2;
    len = build(&s, img, NULL);
    CHECK_EQ(full(len, NULL), OTA_IMG_NO_HASH);
}

static void test_bad_hash(void)
{
    spec_t s = default_spec();
    size_t seg_off[3];
    size_t len = build(&s, img, seg_off);
    ota_image_info_t info;

    /* Wrong digest. */
    img[len - 5] ^= 0x01;
    CHECK_EQ(full(len, &info), OTA_IMG_BAD_HASH);
    CHECK(memcmp(info.sha256, &img[len - 32], 32) == 0);

    /* Changed segment data with a matching checksum: only the digest
     * catches it. */
    len = build(&s, img, seg_off);
    size_t p = seg_off[1] + 8 + 10;
    img[p] ^= 0x01;
    img[p + 1] ^= 0x01;
    CHECK_EQ(full(len, NULL), OTA_IMG_BAD_HASH);

    /* Changed header field outside the checks (entry address). */
    len = build(&s, img, seg_off);
    img[5] ^= 0x10;
    CHECK_EQ(full(len, NULL), OTA_IMG_BAD_HASH);

    /* Without SHA operations the digest is reported but not verified. */
    len = build(&s, img, seg_off);
    img[len - 1] ^= 0x01;
    CHECK_EQ(ota_image_check_full(img, len, MAX_IMG, PROJECT, NULL, &info), OTA_IMG_OK);
    CHECK_EQ(info.sha256[31], img[len - 1]);
}

static void test_wrong_project(void)
{
    spec_t s = default_spec();
    s.project = "other_project";
    size_t len = build(&s, img, NULL);
    ota_image_info_t info;
    CHECK_EQ(full(len, &info), OTA_IMG_WRONG_PROJECT);
    CHECK(strcmp(info.project_name, "other_project") == 0);
    CHECK_EQ(ota_image_check_head(img, OTA_IMAGE_HEAD_LEN, PROJECT, NULL), OTA_IMG_WRONG_PROJECT);

    /* Prefix and extension of the expected name. */
    s.project = "aptx_bridge_x";
    len = build(&s, img, NULL);
    CHECK_EQ(full(len, NULL), OTA_IMG_WRONG_PROJECT);
    s.project = "aptx_bridg";
    len = build(&s, img, NULL);
    CHECK_EQ(full(len, NULL), OTA_IMG_WRONG_PROJECT);

    /* A full 32-octet name without NUL compares on all 32 octets, and an
     * expected name longer than the field never matches. */
    s.project = "abcdefghijklmnopqrstuvwxyz012345";
    len = build(&s, img, NULL);
    CHECK_EQ(ota_image_check_full(img, len, MAX_IMG, "abcdefghijklmnopqrstuvwxyz012345", &SHA, &info),
             OTA_IMG_OK);
    CHECK_EQ(strlen(info.project_name), 32);
    CHECK_EQ(ota_image_check_full(img, len, MAX_IMG, "abcdefghijklmnopqrstuvwxyz0123456", &SHA, NULL),
             OTA_IMG_WRONG_PROJECT);
}

static void test_too_large(void)
{
    spec_t s = default_spec();
    size_t len = build(&s, img, NULL);
    CHECK_EQ(ota_image_check_full(img, len, len - 1, PROJECT, &SHA, NULL), OTA_IMG_TOO_LARGE);
    CHECK_EQ(ota_image_check_full(img, len, len - 32, PROJECT, &SHA, NULL), OTA_IMG_TOO_LARGE);
    /* The segments fit, only the checksum block and digest do not. */
    CHECK_EQ(ota_image_check_full(img, len, len - 16, PROJECT, &SHA, NULL), OTA_IMG_TOO_LARGE);
    CHECK_EQ(ota_image_check_full(img, len, 1000, PROJECT, &SHA, NULL), OTA_IMG_TOO_LARGE);
}

static void test_no_desc(void)
{
    spec_t s = default_spec();
    s.with_desc = 0;
    size_t len = build(&s, img, NULL);
    ota_image_info_t info;
    CHECK_EQ(full(len, &info), OTA_IMG_OK);
    CHECK(!info.has_desc);
    CHECK_EQ(info.caps, 0);
    CHECK_EQ(info.desc_version, 0);
    CHECK_EQ(ota_image_check_caps(&info, BRIDGE_CAP_CONFIRMS), OTA_IMG_NO_CONFIRM);
    CHECK_EQ(ota_image_check_caps(&info, 0), OTA_IMG_NO_CONFIRM);
    CHECK_EQ(ota_image_check_caps(NULL, 0), OTA_IMG_NO_CONFIRM);

    /* The first segment ends with the application description: the octets
     * at the descriptor offset are the next segment's header, even if they
     * happen to look like a descriptor. */
    s.seg0_extra = 0;
    s.seg_len[1] = 16;
    len = build(&s, img, NULL);
    wr32(&img[BRIDGE_DESC_OFFSET], BRIDGE_DESC_MAGIC);
    wr32(&img[BRIDGE_DESC_OFFSET + 4], 16);     /* version 16, caps 0: still a valid segment header */
    reseal(img, len);
    CHECK_EQ(full(len, &info), OTA_IMG_OK);
    CHECK(!info.has_desc);
}

static void test_desc_bad_magic(void)
{
    spec_t s = default_spec();
    s.desc_magic = BRIDGE_DESC_MAGIC ^ 0x00010000u;
    size_t len = build(&s, img, NULL);
    ota_image_info_t info;
    CHECK_EQ(full(len, &info), OTA_IMG_OK);
    CHECK(!info.has_desc);
    CHECK_EQ(info.caps, 0);
    CHECK_EQ(ota_image_check_caps(&info, BRIDGE_CAP_CONFIRMS), OTA_IMG_NO_CONFIRM);

    /* Version 0 is not a descriptor either. */
    s = default_spec();
    s.desc_version = 0;
    len = build(&s, img, NULL);
    CHECK_EQ(full(len, &info), OTA_IMG_OK);
    CHECK(!info.has_desc);
}

static void test_desc_no_confirm(void)
{
    spec_t s = default_spec();
    s.caps = 0;
    size_t len = build(&s, img, NULL);
    ota_image_info_t info;
    CHECK_EQ(full(len, &info), OTA_IMG_OK);
    CHECK(info.has_desc);
    CHECK_EQ(info.caps, 0);
    CHECK_EQ(ota_image_check_caps(&info, BRIDGE_CAP_CONFIRMS), OTA_IMG_NO_CONFIRM);
    CHECK_EQ(ota_image_check_caps(&info, 0), OTA_IMG_OK);

    /* Other capability bits do not stand in for the confirmation. */
    s.caps = 0xFFFE;
    len = build(&s, img, NULL);
    CHECK_EQ(full(len, &info), OTA_IMG_OK);
    CHECK_EQ(ota_image_check_caps(&info, BRIDGE_CAP_CONFIRMS), OTA_IMG_NO_CONFIRM);

    /* A later descriptor version keeps the fields read here. */
    s = default_spec();
    s.desc_version = 2;
    s.caps = BRIDGE_CAP_CONFIRMS | 0x0100;
    len = build(&s, img, NULL);
    CHECK_EQ(full(len, &info), OTA_IMG_OK);
    CHECK(info.has_desc);
    CHECK_EQ(info.desc_version, 2);
    CHECK_EQ(ota_image_check_caps(&info, BRIDGE_CAP_CONFIRMS), OTA_IMG_OK);
}

static void test_text_fields(void)
{
    spec_t s = default_spec();
    s.version = "0123456789abcdef0123456789ABCDEFxyz";   /* fills all 32 octets */
    size_t len = build(&s, img, NULL);
    ota_image_info_t info;
    CHECK_EQ(full(len, &info), OTA_IMG_OK);
    CHECK(strcmp(info.version, "0123456789abcdef0123456789ABCDEF") == 0);
    s.version = "";
    len = build(&s, img, NULL);
    CHECK_EQ(full(len, &info), OTA_IMG_OK);
    CHECK_EQ(info.version[0], '\0');
}

static void test_bit_flips(void)
{
    /* One flipped bit anywhere in a small image is never accepted. */
    spec_t s = default_spec();
    s.seg0_extra = 40;
    s.seg_len[1] = 64;
    s.seg_len[2] = 8;
    size_t len = build(&s, img, NULL);
    CHECK_EQ(full(len, NULL), OTA_IMG_OK);
    int accepted = 0;
    for (size_t i = 0; i < len; i++) {
        for (int b = 0; b < 8; b++) {
            img[i] ^= (uint8_t)(1u << b);
            if (full(len, NULL) == OTA_IMG_OK) {
                if (accepted++ < 5) {
                    fprintf(stderr, "flip at %zu bit %d accepted\n", i, b);
                }
            }
            img[i] ^= (uint8_t)(1u << b);
        }
    }
    CHECK_EQ(accepted, 0);
    CHECK_EQ(full(len, NULL), OTA_IMG_OK);
}

/* Header fields min_chip_rev_full (15..16) and max_chip_rev_full (17..18). */
static void test_chip_rev(void)
{
    spec_t s = default_spec();
    size_t len = build(&s, img, NULL);
    ota_image_info_t info;
    /* Revision 1.0 minimum, no maximum: runs on 1.0 and later. */
    wr16(&img[15], 100);
    wr16(&img[17], 0xFFFF);
    reseal(img, len);
    CHECK_EQ(full(len, &info), OTA_IMG_OK);
    CHECK_EQ(info.min_chip_rev, 100);
    CHECK_EQ(info.max_chip_rev, 0xFFFF);
    CHECK_EQ(ota_image_check_chip_rev(&info, 0), OTA_IMG_BAD_CHIP_REV);
    CHECK_EQ(ota_image_check_chip_rev(&info, 100), OTA_IMG_OK);
    CHECK_EQ(ota_image_check_chip_rev(&info, 301), OTA_IMG_OK);
    /* Built for revision 3: refused on a 1.0 chip before anything is erased. */
    wr16(&img[15], 300);
    wr16(&img[17], 399);
    reseal(img, len);
    CHECK_EQ(full(len, &info), OTA_IMG_OK);
    CHECK_EQ(ota_image_check_chip_rev(&info, 100), OTA_IMG_BAD_CHIP_REV);
    CHECK_EQ(ota_image_check_chip_rev(&info, 300), OTA_IMG_OK);
    CHECK_EQ(ota_image_check_chip_rev(&info, 399), OTA_IMG_OK);
    CHECK_EQ(ota_image_check_chip_rev(&info, 400), OTA_IMG_BAD_CHIP_REV);
    /* A maximum of 0 is "not set". */
    wr16(&img[17], 0);
    reseal(img, len);
    CHECK_EQ(full(len, &info), OTA_IMG_OK);
    CHECK_EQ(ota_image_check_chip_rev(&info, 999), OTA_IMG_OK);
    CHECK_EQ(ota_image_check_chip_rev(NULL, 300), OTA_IMG_BAD_CHIP_REV);
}

static void test_err_names(void)
{
    const char *seen[OTA_IMG_BAD_CHIP_REV + 1];
    for (int e = OTA_IMG_OK; e <= OTA_IMG_BAD_CHIP_REV; e++) {
        seen[e] = ota_img_err_name((ota_img_err_t)e);
        CHECK(seen[e] != NULL && strcmp(seen[e], "unknown") != 0);
        for (int k = 0; k < e; k++) {
            CHECK(strcmp(seen[k], seen[e]) != 0);
        }
    }
    CHECK(strcmp(ota_img_err_name(OTA_IMG_NO_CONFIRM), "no_confirm") == 0);
    CHECK(strcmp(ota_img_err_name((ota_img_err_t)99), "unknown") == 0);
}

/* Checks an image file built by ESP-IDF; for manual use on a build. */
static int check_file(const char *path, const char *project)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return 2;
    }
    static uint8_t buf[4 * 1024 * 1024];
    size_t n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    ota_image_info_t info;
    ota_img_err_t e = ota_image_check_full(buf, n, sizeof(buf), project, &SHA, &info);
    printf("%s: %s, file %zu octets, image %u octets, project '%s', version '%s', "
           "descriptor %s (version %u, caps 0x%04x)\n",
           path, ota_img_err_name(e), n, (unsigned)info.image_len, info.project_name,
           info.version, info.has_desc ? "yes" : "no", info.desc_version, info.caps);
    return e == OTA_IMG_OK ? 0 : 1;
}

/* Writes crafted images for the cross-check with tools/image_desc.py
 * (test/host/tools), so both readers are held to the same layout. */
static int write_images(const char *dir)
{
    static const struct {
        const char *file;
        int with_desc;
        uint16_t caps;
        int break_hash;
    } out[] = {
        { "confirms.bin", 1, BRIDGE_CAP_CONFIRMS, 0 },
        { "no_confirm.bin", 1, 0, 0 },
        { "no_desc.bin", 0, 0, 0 },
        { "bad_hash.bin", 1, BRIDGE_CAP_CONFIRMS, 1 },
    };
    for (size_t i = 0; i < sizeof(out) / sizeof(out[0]); i++) {
        spec_t s = default_spec();
        s.with_desc = out[i].with_desc;
        s.caps = out[i].caps;
        size_t len = build(&s, img, NULL);
        if (out[i].break_hash) {
            img[len - 1] ^= 0x01;
        }
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", dir, out[i].file);
        FILE *f = fopen(path, "wb");
        if (!f || fwrite(img, 1, len, f) != len) {
            perror(path);
            if (f) {
                fclose(f);
            }
            return 1;
        }
        fclose(f);
    }
    return 0;
}

static const struct {
    const char *name;
    void (*fn)(void);
} tests[] = {
    { "sha256_vectors", test_sha256_vectors },
    { "image_valid", test_valid },
    { "image_trailing_data", test_trailing_data },
    { "image_truncated", test_truncated },
    { "image_bad_magic", test_bad_magic },
    { "image_bad_chip", test_bad_chip },
    { "image_bad_segments", test_bad_segments },
    { "image_segment_past_end", test_segment_past_end },
    { "image_bad_checksum", test_bad_checksum },
    { "image_no_hash", test_no_hash },
    { "image_bad_hash", test_bad_hash },
    { "image_wrong_project", test_wrong_project },
    { "image_too_large", test_too_large },
    { "image_no_desc", test_no_desc },
    { "image_desc_bad_magic", test_desc_bad_magic },
    { "image_desc_no_confirm", test_desc_no_confirm },
    { "image_text_fields", test_text_fields },
    { "image_bit_flips", test_bit_flips },
    { "image_chip_rev", test_chip_rev },
    { "image_err_names", test_err_names },
};

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "write") == 0) {
        return write_images(argv[2]);
    }
    if (argc >= 3 && strcmp(argv[1], "file") == 0) {
        return check_file(argv[2], argc >= 4 ? argv[3] : NULL);
    }
    if (argc != 2) {
        fprintf(stderr, "usage: %s <test name> | file <image.bin> [project] | write <dir>\n", argv[0]);
        return 2;
    }
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (strcmp(argv[1], tests[i].name) == 0) {
            tests[i].fn();
            return check_result(argv[1]);
        }
    }
    fprintf(stderr, "unknown test '%s'\n", argv[1]);
    return 2;
}
