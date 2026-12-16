/* img_build.c - see img_build.h. */

#include "img_build.h"

#include <string.h>

#include "sha256.h"

static void ops_init(void *ctx) { sha256_init(ctx); }
static void ops_update(void *ctx, const void *d, size_t n) { sha256_update(ctx, d, n); }
static void ops_finish(void *ctx, uint8_t out[32]) { sha256_finish(ctx, out); }
static sha256_ctx_t s_sha_ctx;
const ota_sha256_ops_t IMG_SHA = { ops_init, ops_update, ops_finish, &s_sha_ctx };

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

size_t img_build(const img_spec_t *s, uint8_t *out, size_t cap)
{
    uint32_t seg0 = OTA_IMAGE_APP_DESC_LEN + (s->with_desc ? 16u : 0u) + 64u;
    uint32_t b1 = (s->body_len / 2) & ~3u;
    uint32_t b2 = (s->body_len - b1) & ~3u;
    size_t need = OTA_IMAGE_HEADER_LEN + 3 * OTA_IMAGE_SEG_HEADER_LEN + seg0 + b1 + b2 + 16 + 32;
    if (need > cap) {
        return 0;
    }
    memset(out, 0, need);
    out[0] = OTA_IMAGE_MAGIC;
    out[1] = 3;
    out[2] = 2;
    out[3] = 0x20;
    wr32(&out[4], 0x40080000u);
    out[8] = 0xEE;
    wr16(&out[12], OTA_IMAGE_CHIP_ESP32);
    wr16(&out[15], s->min_rev);
    wr16(&out[17], s->max_rev);
    out[23] = 1;

    uint32_t rng = s->seed * 2654435761u + 1u;
    uint8_t xsum = 0xEF;
    size_t off = OTA_IMAGE_HEADER_LEN;
    const uint32_t lens[3] = { seg0, b1, b2 };
    for (int i = 0; i < 3; i++) {
        uint8_t *d = &out[off + OTA_IMAGE_SEG_HEADER_LEN];
        wr32(&out[off], 0x3F400020u + 0x10000u * (uint32_t)i);
        wr32(&out[off + 4], lens[i]);
        uint32_t k0 = 0;
        if (i == 0) {
            wr32(&d[0], OTA_IMAGE_APP_DESC_MAGIC);
            strncpy((char *)&d[16], s->version, 32);
            strncpy((char *)&d[48], s->project, 32);
            k0 = OTA_IMAGE_APP_DESC_LEN;
            if (s->with_desc) {
                uint8_t *bd = &d[OTA_IMAGE_APP_DESC_LEN];
                wr32(&bd[0], BRIDGE_DESC_MAGIC);
                wr16(&bd[4], BRIDGE_DESC_VERSION);
                wr16(&bd[6], s->caps);
                k0 += 16;
            }
        }
        for (uint32_t k = k0; k < lens[i]; k++) {
            rng = rng * 1103515245u + 12345u;
            d[k] = (uint8_t)(rng >> 16);
        }
        for (uint32_t k = 0; k < lens[i]; k++) {
            xsum ^= d[k];
        }
        off += OTA_IMAGE_SEG_HEADER_LEN + lens[i];
    }
    size_t end = (off + 1 + 15) & ~(size_t)15;
    out[end - 1] = xsum;
    sha256(out, end, &out[end]);
    return end + 32;
}
