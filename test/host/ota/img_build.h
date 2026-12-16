/*
 * img_build.h - crafted ESP32 application images for the update tests:
 * header, application description, optional project descriptor, segments
 * of pseudo-random data, checksum and appended SHA-256, in the layout
 * components/ota/core/ota_image.h describes.
 */

#ifndef IMG_BUILD_H
#define IMG_BUILD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ota_image.h"

typedef struct {
    const char *project;
    const char *version;
    bool     with_desc;
    uint16_t caps;
    uint32_t body_len;       /* data octets after the first segment (split in two segments) */
    uint32_t seed;
    uint16_t min_rev;        /* min_chip_rev_full */
    uint16_t max_rev;        /* max_chip_rev_full */
} img_spec_t;

/* Builds the image into out (cap octets); returns its length, 0 when it does not fit. */
size_t img_build(const img_spec_t *s, uint8_t *out, size_t cap);

/* SHA-256 operations for ota_image_check_full() (plain implementation). */
extern const ota_sha256_ops_t IMG_SHA;

#endif
