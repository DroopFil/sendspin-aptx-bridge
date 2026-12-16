/*
 * ota_image.h - checks of an ESP32 application image held in memory or seen
 * as the start of a stream, before any of it is written to flash.
 *
 * Pure logic without any ESP-IDF dependency, so the same code runs on the
 * device (application and recovery image) and in the host tests. The image
 * format follows ESP-IDF's esp_app_format.h and esp_app_desc.h:
 *
 *   offset   0  image header, 24 octets (magic 0xE9, segment count, chip id,
 *               hash_appended, ...)
 *   offset  24  header of the first segment, 8 octets (load address, length)
 *   offset  32  esp_app_desc_t, 256 octets, first data of the first segment
 *   offset 288  project descriptor (bridge_image_desc_t), the object the
 *               linker places in .rodata_custom_desc directly behind the
 *               application description
 *   ...         further segments, each an 8-octet header and its data
 *   ...         zero padding up to the checksum octet, which ends on a
 *               16-octet boundary; the checksum is 0xEF XOR every octet of
 *               segment data
 *   ...         SHA-256 of everything before it, when hash_appended is 1
 *
 * An image without the project descriptor was built before update support
 * existed. It carries no code that confirms a fresh install, so the update
 * paths refuse it (OTA_IMG_NO_CONFIRM, see ota_image_check_caps()): handed
 * to the bootloader on probation it would run once and be rolled back at its
 * next restart of any kind.
 */

#ifndef OTA_IMAGE_H
#define OTA_IMAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    OTA_IMG_OK = 0,
    OTA_IMG_TOO_SHORT,          /* data ends before the image does */
    OTA_IMG_BAD_MAGIC,          /* not an application image (header or app description magic) */
    OTA_IMG_BAD_CHIP,           /* built for another chip */
    OTA_IMG_BAD_SEGMENTS,       /* segment count or a segment length is impossible */
    OTA_IMG_BAD_CHECKSUM,       /* checksum octet does not match the segment data */
    OTA_IMG_NO_HASH,            /* the image carries no appended SHA-256 */
    OTA_IMG_BAD_HASH,           /* appended or expected SHA-256 does not match */
    OTA_IMG_WRONG_PROJECT,      /* another project's image */
    OTA_IMG_TOO_LARGE,          /* larger than the target partition */
    OTA_IMG_NO_CONFIRM,         /* returned by the callers' policy: no update support */
    OTA_IMG_BAD_CHIP_REV,       /* the chip's revision is outside the image's range */
} ota_img_err_t;

/* Image format constants (ESP-IDF esp_app_format.h, esp_app_desc.h). */
#define OTA_IMAGE_MAGIC          0xE9u
#define OTA_IMAGE_MAX_SEGMENTS   16u
#define OTA_IMAGE_CHIP_ESP32     0x0000u
#define OTA_IMAGE_HEADER_LEN     24u
#define OTA_IMAGE_SEG_HEADER_LEN 8u
#define OTA_IMAGE_APP_DESC_OFFSET 32u
#define OTA_IMAGE_APP_DESC_LEN   256u
#define OTA_IMAGE_APP_DESC_MAGIC 0xABCD5432u
#define OTA_IMAGE_HASH_LEN       32u

/* Project descriptor, placed by the application in .rodata_custom_desc,
 * which the linker script puts directly behind esp_app_desc_t. */
#define BRIDGE_DESC_OFFSET  288u
#define BRIDGE_DESC_MAGIC   0x43445242u     /* "BRDC" little-endian */
#define BRIDGE_DESC_VERSION 1u
#define BRIDGE_CAP_CONFIRMS 0x0001u         /* confirms itself by ota_health when started in state NEW */

typedef struct {
    uint32_t magic;             /* BRIDGE_DESC_MAGIC */
    uint16_t desc_version;      /* BRIDGE_DESC_VERSION */
    uint16_t caps;              /* BRIDGE_CAP_* */
    uint32_t reserved[2];       /* 0 */
} bridge_image_desc_t;          /* 16 octets, little-endian in the image */

/* Octets ota_image_check_head() needs: image header, first segment header,
 * application description and project descriptor. */
#define OTA_IMAGE_HEAD_LEN (BRIDGE_DESC_OFFSET + 16u)   /* 304 */

typedef struct {
    uint32_t image_len;         /* header to the end of the appended hash; 0 after the head check */
    char     project_name[33];  /* NUL-terminated; the image field is 32 octets */
    char     version[33];       /* NUL-terminated; the image field is 32 octets */
    uint16_t chip_id;
    uint16_t min_chip_rev;      /* image header min_chip_rev_full: major * 100 + minor */
    uint16_t max_chip_rev;      /* image header max_chip_rev_full; 0 or 0xFFFF: no limit */
    uint16_t caps;              /* 0 when the image has no descriptor */
    uint16_t desc_version;      /* 0 when the image has no descriptor */
    bool     has_desc;
    uint8_t  sha256[32];        /* the appended digest; zero after the head check */
} ota_image_info_t;

/* SHA-256 provided by the caller (mbedTLS or the hardware on the device, a
 * plain implementation in the host tests). */
typedef struct {
    void (*init)(void *ctx);
    void (*update)(void *ctx, const void *data, size_t len);
    void (*finish)(void *ctx, uint8_t out[32]);
    void *ctx;
} ota_sha256_ops_t;

/*
 * Checks the first OTA_IMAGE_HEAD_LEN octets of an image: header magic, chip,
 * segment count, the first segment large enough for the application
 * description, the description's magic, the project name (when
 * expect_project is not NULL) and the appended-hash flag. Fills *out (when
 * not NULL) with project, version, chip and the descriptor's capabilities,
 * so a caller can refuse another chip, another project or an image without
 * update support before anything is erased. Fewer than OTA_IMAGE_HEAD_LEN
 * octets give OTA_IMG_TOO_SHORT. The total length is not known yet; the
 * caller compares the announced length with the partition size.
 */
ota_img_err_t ota_image_check_head(const uint8_t *buf, size_t len,
                                   const char *expect_project,
                                   ota_image_info_t *out);

/*
 * Checks a whole image in memory: everything ota_image_check_head() checks,
 * then the segment walk (count, 4-octet aligned lengths, no segment past the
 * end of the data), the checksum octet and the appended SHA-256 computed
 * with *sha. The image must end within max_len octets (the target
 * partition), otherwise OTA_IMG_TOO_LARGE; so must len, since the caller
 * writes all of it. Octets after the appended hash are not part of the image
 * (out->image_len says where it ends). sha may be NULL only where the digest
 * is checked elsewhere; the digest is then copied but not verified.
 */
ota_img_err_t ota_image_check_full(const uint8_t *img, size_t len, size_t max_len,
                                   const char *expect_project,
                                   const ota_sha256_ops_t *sha,
                                   ota_image_info_t *out);

/*
 * Policy check after a successful head or full check: OTA_IMG_OK when the
 * image has a descriptor and carries every capability in required_caps,
 * OTA_IMG_NO_CONFIRM otherwise.
 */
ota_img_err_t ota_image_check_caps(const ota_image_info_t *info, uint16_t required_caps);

/*
 * The chip-revision rule of the bootloader, applied before anything is
 * erased: an image whose minimum revision is above the running chip's
 * (an image built for revision 3 on an older chip), or whose set maximum is
 * below it, would be refused by the bootloader at every start, so the
 * update would only have destroyed the installed application. chip_rev is
 * major * 100 + minor, as efuse_hal_chip_revision() reports it.
 */
ota_img_err_t ota_image_check_chip_rev(const ota_image_info_t *info, unsigned chip_rev);

/* Name of an error value for logs and status ("OTA_IMG_BAD_HASH" -> "bad_hash"). */
const char *ota_img_err_name(ota_img_err_t e);

#ifdef __cplusplus
}
#endif

#endif /* OTA_IMAGE_H */
