/*
 * ota_image.c - see ota_image.h. All multi-octet fields of the image are
 * little-endian and are read octet by octet, so the code does not depend on
 * the host's byte order or on the alignment of the buffer.
 */

#include "ota_image.h"

#include <string.h>

#define ESP_CHECKSUM_INITIAL 0xEFu

/* Offsets inside the 24-octet image header. */
#define HDR_SEGMENT_COUNT  1u
#define HDR_CHIP_ID        12u
#define HDR_MIN_REV_FULL   15u
#define HDR_MAX_REV_FULL   17u
#define HDR_HASH_APPENDED  23u

/* Offsets inside esp_app_desc_t. */
#define DESC_VERSION       16u
#define DESC_PROJECT_NAME  48u
#define DESC_FIELD_LEN     32u

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Copies a fixed 32-octet text field that may lack a terminating NUL. */
static void copy_field(char dst[DESC_FIELD_LEN + 1], const uint8_t *src)
{
    size_t n = 0;
    while (n < DESC_FIELD_LEN && src[n] != 0) {
        n++;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

ota_img_err_t ota_image_check_head(const uint8_t *buf, size_t len,
                                   const char *expect_project,
                                   ota_image_info_t *out)
{
    ota_image_info_t info;
    memset(&info, 0, sizeof(info));
    if (out) {
        *out = info;
    }
    if (!buf || len < OTA_IMAGE_HEAD_LEN) {
        return OTA_IMG_TOO_SHORT;
    }
    if (buf[0] != OTA_IMAGE_MAGIC) {
        return OTA_IMG_BAD_MAGIC;
    }

    info.chip_id = rd16(&buf[HDR_CHIP_ID]);
    if (info.chip_id != OTA_IMAGE_CHIP_ESP32) {
        if (out) {
            out->chip_id = info.chip_id;
        }
        return OTA_IMG_BAD_CHIP;
    }

    info.min_chip_rev = rd16(&buf[HDR_MIN_REV_FULL]);
    info.max_chip_rev = rd16(&buf[HDR_MAX_REV_FULL]);

    uint8_t nseg = buf[HDR_SEGMENT_COUNT];
    if (nseg == 0 || nseg > OTA_IMAGE_MAX_SEGMENTS) {
        return OTA_IMG_BAD_SEGMENTS;
    }
    /* The application description is the first data of the first segment;
     * a shorter first segment means the image is not an application. */
    uint32_t seg0_len = rd32(&buf[OTA_IMAGE_HEADER_LEN + 4]);
    if (seg0_len < OTA_IMAGE_APP_DESC_LEN || (seg0_len % 4) != 0) {
        return OTA_IMG_BAD_SEGMENTS;
    }
    const uint8_t *desc = &buf[OTA_IMAGE_APP_DESC_OFFSET];
    if (rd32(desc) != OTA_IMAGE_APP_DESC_MAGIC) {
        return OTA_IMG_BAD_MAGIC;
    }
    copy_field(info.project_name, &desc[DESC_PROJECT_NAME]);
    copy_field(info.version, &desc[DESC_VERSION]);

    /* The project descriptor counts only when it lies inside the first
     * segment and starts with the magic and a version. Later versions may
     * append fields; the ones read here keep their place. */
    if (seg0_len >= OTA_IMAGE_APP_DESC_LEN + sizeof(bridge_image_desc_t)) {
        const uint8_t *bd = &buf[BRIDGE_DESC_OFFSET];
        uint16_t ver = rd16(&bd[4]);
        if (rd32(bd) == BRIDGE_DESC_MAGIC && ver >= 1) {
            info.has_desc = true;
            info.desc_version = ver;
            info.caps = rd16(&bd[6]);
        }
    }

    if (out) {
        *out = info;
    }
    if (expect_project &&
        (strlen(expect_project) > DESC_FIELD_LEN ||
         strncmp(expect_project, (const char *)&desc[DESC_PROJECT_NAME], DESC_FIELD_LEN) != 0)) {
        return OTA_IMG_WRONG_PROJECT;
    }
    if (buf[HDR_HASH_APPENDED] != 1) {
        return OTA_IMG_NO_HASH;
    }
    return OTA_IMG_OK;
}

ota_img_err_t ota_image_check_full(const uint8_t *img, size_t len, size_t max_len,
                                   const char *expect_project,
                                   const ota_sha256_ops_t *sha,
                                   ota_image_info_t *out)
{
    ota_image_info_t info;
    ota_img_err_t err = ota_image_check_head(img, len, expect_project, &info);
    if (out) {
        *out = info;
    }
    if (err != OTA_IMG_OK) {
        return err;
    }
    if (len > max_len) {
        return OTA_IMG_TOO_LARGE;
    }

    /* Segment walk. A segment that ends past the data is a truncated image
     * when it would still fit the partition, and an impossible length
     * otherwise. */
    uint8_t xsum = ESP_CHECKSUM_INITIAL;
    size_t off = OTA_IMAGE_HEADER_LEN;
    uint8_t nseg = img[HDR_SEGMENT_COUNT];
    for (uint8_t i = 0; i < nseg; i++) {
        if (len - off < OTA_IMAGE_SEG_HEADER_LEN) {
            return OTA_IMG_TOO_SHORT;
        }
        uint32_t data_len = rd32(&img[off + 4]);
        off += OTA_IMAGE_SEG_HEADER_LEN;
        if ((data_len % 4) != 0) {
            return OTA_IMG_BAD_SEGMENTS;
        }
        if (data_len > len - off) {
            return (data_len > max_len - off) ? OTA_IMG_BAD_SEGMENTS : OTA_IMG_TOO_SHORT;
        }
        for (size_t k = 0; k < data_len; k++) {
            xsum ^= img[off + k];
        }
        off += data_len;
    }

    /* Zero padding, then the checksum octet at the end of a 16-octet block. */
    size_t end = (off + 1 + 15) & ~(size_t)15;
    size_t image_len = end + OTA_IMAGE_HASH_LEN;
    if (image_len > max_len) {
        return OTA_IMG_TOO_LARGE;
    }
    if (len < end) {
        return OTA_IMG_TOO_SHORT;
    }
    if (img[end - 1] != xsum) {
        return OTA_IMG_BAD_CHECKSUM;
    }
    if (len < image_len) {
        return OTA_IMG_TOO_SHORT;
    }

    memcpy(info.sha256, &img[end], OTA_IMAGE_HASH_LEN);
    info.image_len = (uint32_t)image_len;
    if (out) {
        *out = info;
    }
    if (sha) {
        uint8_t digest[OTA_IMAGE_HASH_LEN];
        sha->init(sha->ctx);
        sha->update(sha->ctx, img, end);
        sha->finish(sha->ctx, digest);
        if (memcmp(digest, info.sha256, OTA_IMAGE_HASH_LEN) != 0) {
            return OTA_IMG_BAD_HASH;
        }
    }
    return OTA_IMG_OK;
}

ota_img_err_t ota_image_check_caps(const ota_image_info_t *info, uint16_t required_caps)
{
    if (!info || !info->has_desc || (info->caps & required_caps) != required_caps) {
        return OTA_IMG_NO_CONFIRM;
    }
    return OTA_IMG_OK;
}

ota_img_err_t ota_image_check_chip_rev(const ota_image_info_t *info, unsigned chip_rev)
{
    if (!info || chip_rev < info->min_chip_rev) {
        return OTA_IMG_BAD_CHIP_REV;
    }
    if (info->max_chip_rev != 0 && info->max_chip_rev != 0xFFFFu && chip_rev > info->max_chip_rev) {
        return OTA_IMG_BAD_CHIP_REV;
    }
    return OTA_IMG_OK;
}

const char *ota_img_err_name(ota_img_err_t e)
{
    switch (e) {
    case OTA_IMG_OK:            return "ok";
    case OTA_IMG_TOO_SHORT:     return "too_short";
    case OTA_IMG_BAD_MAGIC:     return "bad_magic";
    case OTA_IMG_BAD_CHIP:      return "bad_chip";
    case OTA_IMG_BAD_SEGMENTS:  return "bad_segments";
    case OTA_IMG_BAD_CHECKSUM:  return "bad_checksum";
    case OTA_IMG_NO_HASH:       return "no_hash";
    case OTA_IMG_BAD_HASH:      return "bad_hash";
    case OTA_IMG_WRONG_PROJECT: return "wrong_project";
    case OTA_IMG_TOO_LARGE:     return "too_large";
    case OTA_IMG_NO_CONFIRM:    return "no_confirm";
    case OTA_IMG_BAD_CHIP_REV:  return "bad_chip_rev";
    }
    return "unknown";
}
