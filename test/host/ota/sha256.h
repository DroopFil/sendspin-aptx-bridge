/*
 * Plain SHA-256 (FIPS 180-4) for the host tests, behind ota_sha256_ops_t.
 * The device uses its own implementation; this one only has to be correct.
 */

#ifndef HOST_TEST_SHA256_H
#define HOST_TEST_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[8];
    uint64_t total;
    uint8_t  buf[64];
    size_t   used;
} sha256_ctx_t;

void sha256_init(sha256_ctx_t *c);
void sha256_update(sha256_ctx_t *c, const void *data, size_t len);
void sha256_finish(sha256_ctx_t *c, uint8_t out[32]);
void sha256(const void *data, size_t len, uint8_t out[32]);

#endif
