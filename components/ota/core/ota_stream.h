/*
 * ota_stream.h - writing an image into the other OTA slot while it arrives,
 * apart from the flash: the order of the stock update calls and the checks
 * around them. Used in both directions of layout B (partitions.csv):
 * recovery writes the application slot and selects it; the application
 * writes the recovery slot and leaves otadata alone.
 *
 *   1. The first OTA_IMAGE_HEAD_LEN octets are held back and checked
 *      (header, chip, project, descriptor and capabilities, and the chip
 *      revision range against the running image's), before begin(), so a
 *      foreign or mismatched image is refused before anything is erased.
 *   2. begin() (esp_ota_begin, which erases as it goes), then write() as
 *      the data arrives; the SHA-256 of the whole file runs alongside.
 *   3. finish: end() (esp_ota_end validates the image as the bootloader
 *      does), then the file digest against the one the client named, then,
 *      for the application slot only, select() (esp_ota_set_boot_partition,
 *      state NEW: the bootloader's rollback takes over from there).
 *
 * A failure or a power cut before select() leaves otadata as it was: the
 * running image stays the one that starts. The target slot is then damaged
 * until a complete image is written again.
 */

#ifndef OTA_STREAM_H
#define OTA_STREAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ota_image.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *ctx;
    int (*begin)(void *ctx, uint32_t size);                     /* 0 on success */
    int (*write)(void *ctx, const uint8_t *data, uint32_t len);
    int (*end)(void *ctx);                                       /* validates the written image */
    int (*select)(void *ctx);                                    /* NULL: never select */
} ota_stream_ops_t;

typedef struct {
    const char *project;         /* expected project name */
    uint16_t caps;               /* capabilities required (0: none) */
    unsigned chip_rev;           /* running chip, major * 100 + minor */
    uint16_t rev_min, rev_max;   /* the running image's range; the new one must be the same */
    uint32_t total;              /* announced file size */
    uint32_t part_size;          /* target slot */
    const ota_sha256_ops_t *sha;
    bool has_sha;
    uint8_t sha256[32];          /* SHA-256 of the file (sha256sum) */
} ota_stream_cfg_t;

typedef enum {
    OTA_STREAM_OK = 0,
    OTA_STREAM_TOO_LARGE,        /* announced size beyond the slot; nothing written */
    OTA_STREAM_IMAGE,            /* head refused (img_err); nothing written */
    OTA_STREAM_REV_MISMATCH,     /* built for another chip revision range; nothing written */
    OTA_STREAM_BEGIN,            /* begin() failed; the slot may be partly erased */
    OTA_STREAM_WRITE,
    OTA_STREAM_SHORT,            /* fewer octets than announced */
    OTA_STREAM_INVALID,          /* end(): the written image does not validate */
    OTA_STREAM_SHA_MISMATCH,     /* written and valid, but not the file the client named; not selected */
    OTA_STREAM_SELECT,
} ota_stream_err_t;

typedef struct {
    ota_stream_cfg_t cfg;
    const ota_stream_ops_t *ops;
    uint8_t head[OTA_IMAGE_HEAD_LEN];
    uint32_t got;                /* octets received */
    bool begun;
    bool failed;
    ota_stream_err_t err;
    ota_img_err_t img_err;
    ota_image_info_t info;       /* from the head */
} ota_stream_t;

void ota_stream_start(ota_stream_t *s, const ota_stream_cfg_t *cfg, const ota_stream_ops_t *ops);

/* Feeds received octets; returns the first error (later calls repeat it). */
ota_stream_err_t ota_stream_feed(ota_stream_t *s, const uint8_t *data, size_t len);

/* After the last octet: end(), digest, select(). */
ota_stream_err_t ota_stream_finish(ota_stream_t *s);

/* True once begin() has run: an error from here on leaves the slot damaged. */
static inline bool ota_stream_touched(const ota_stream_t *s) { return s->begun; }

const char *ota_stream_err_name(ota_stream_err_t e);

#ifdef __cplusplus
}
#endif

#endif /* OTA_STREAM_H */
