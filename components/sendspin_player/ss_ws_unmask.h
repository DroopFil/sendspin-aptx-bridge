/*
 * WebSocket payload unmasking a word at a time (header only, host tested).
 *
 * A client's frames are masked with a 4-byte key (RFC 6455, 5.3): byte i of
 * the payload is XORed with key[(i + offset) % 4], where offset is the
 * position of the first byte in the frame. esp_http_server unmasks byte by
 * byte with a modulo per byte, which at the byte rates of a high-rate
 * lossless stream costs a noticeable share of a core. Here the bytes up to
 * the first word boundary are done singly, the rest a 32-bit word at a time
 * with the key rotated to that boundary, and the tail singly again. The
 * result is the same for any alignment, offset and length.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline void ss_ws_unmask(uint8_t *p, size_t n, const uint8_t key[4], size_t offset)
{
    size_t i = 0;
    for (; i < n && ((uintptr_t)(p + i) & 3u) != 0; i++) {
        p[i] ^= key[(i + offset) & 3u];
    }
    /* The key as it falls on the words from position i on. */
    uint8_t k[4];
    for (size_t j = 0; j < 4; j++) {
        k[j] = key[(i + offset + j) & 3u];
    }
    uint32_t kw;
    memcpy(&kw, k, sizeof(kw));
    uint32_t *w = (uint32_t *)(void *)(p + i);
    const size_t words = (n - i) / 4;
    for (size_t q = 0; q < words; q++) {
        w[q] ^= kw;
    }
    for (i += words * 4; i < n; i++) {
        p[i] ^= key[(i + offset) & 3u];
    }
}
