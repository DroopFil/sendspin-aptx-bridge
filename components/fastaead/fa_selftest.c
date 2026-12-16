/*
 * Self-test of the selected implementation: RFC 8439 vectors, and with
 * FA_SELFTEST_SODIUM a differential check against libsodium's
 * ChaCha20-Poly1305 (IETF) on generated messages of many lengths and
 * alignments, including wrong tags. Runs on the host (tests) and on the
 * chip (before the Noise seam is switched on, and from the bench app), where
 * it exercises the assembly kernel itself.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fastaead.h"
#include "fa_internal.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#ifdef FA_SELFTEST_SODIUM
#include "sodium.h"
#endif

static const char k_ladies[] =
    "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the "
    "future, sunscreen would be it.";

static const uint8_t k_block_232[64] = {
    0x10, 0xf1, 0xe7, 0xe4, 0xd1, 0x3b, 0x59, 0x15, 0x50, 0x0f, 0xdd, 0x1f, 0xa3, 0x20, 0x71, 0xc4,
    0xc7, 0xd1, 0xf4, 0xc7, 0x33, 0xc0, 0x68, 0x03, 0x04, 0x22, 0xaa, 0x9a, 0xc3, 0xd4, 0x6c, 0x4e,
    0xd2, 0x82, 0x64, 0x46, 0x07, 0x9f, 0xaa, 0x09, 0x14, 0xc2, 0xd7, 0x05, 0xd9, 0x8b, 0x02, 0xa2,
    0xb5, 0x12, 0x9c, 0xd1, 0xde, 0x16, 0x4e, 0xb9, 0xcb, 0xd0, 0x83, 0xe8, 0xa2, 0x50, 0x3c, 0x4e,
};

static const uint8_t k_ct_242[114] = {
    0x6e, 0x2e, 0x35, 0x9a, 0x25, 0x68, 0xf9, 0x80, 0x41, 0xba, 0x07, 0x28, 0xdd, 0x0d, 0x69, 0x81,
    0xe9, 0x7e, 0x7a, 0xec, 0x1d, 0x43, 0x60, 0xc2, 0x0a, 0x27, 0xaf, 0xcc, 0xfd, 0x9f, 0xae, 0x0b,
    0xf9, 0x1b, 0x65, 0xc5, 0x52, 0x47, 0x33, 0xab, 0x8f, 0x59, 0x3d, 0xab, 0xcd, 0x62, 0xb3, 0x57,
    0x16, 0x39, 0xd6, 0x24, 0xe6, 0x51, 0x52, 0xab, 0x8f, 0x53, 0x0c, 0x35, 0x9f, 0x08, 0x61, 0xd8,
    0x07, 0xca, 0x0d, 0xbf, 0x50, 0x0d, 0x6a, 0x61, 0x56, 0xa3, 0x8e, 0x08, 0x8a, 0x22, 0xb6, 0x5e,
    0x52, 0xbc, 0x51, 0x4d, 0x16, 0xcc, 0xf8, 0x06, 0x81, 0x8c, 0xe9, 0x1a, 0xb7, 0x79, 0x37, 0x36,
    0x5a, 0xf9, 0x0b, 0xbf, 0x74, 0xa3, 0x5b, 0xe6, 0xb4, 0x0b, 0x8e, 0xed, 0xf2, 0x78, 0x5e, 0x42,
    0x87, 0x4d,
};

static const uint8_t k_poly_key_252[32] = {
    0x85, 0xd6, 0xbe, 0x78, 0x57, 0x55, 0x6d, 0x33, 0x7f, 0x44, 0x52, 0xfe, 0x42, 0xd5, 0x06, 0xa8,
    0x01, 0x03, 0x80, 0x8a, 0xfb, 0x0d, 0xb2, 0xfd, 0x4a, 0xbf, 0xf6, 0xaf, 0x41, 0x49, 0xf5, 0x1b,
};
static const uint8_t k_poly_tag_252[16] = {
    0xa8, 0x06, 0x1d, 0xc1, 0x30, 0x51, 0x36, 0xc6, 0xc2, 0x2b, 0x8b, 0xaf, 0x0c, 0x01, 0x27, 0xa9,
};

static const uint8_t k_aead_ct_282[114] = {
    0xd3, 0x1a, 0x8d, 0x34, 0x64, 0x8e, 0x60, 0xdb, 0x7b, 0x86, 0xaf, 0xbc, 0x53, 0xef, 0x7e, 0xc2,
    0xa4, 0xad, 0xed, 0x51, 0x29, 0x6e, 0x08, 0xfe, 0xa9, 0xe2, 0xb5, 0xa7, 0x36, 0xee, 0x62, 0xd6,
    0x3d, 0xbe, 0xa4, 0x5e, 0x8c, 0xa9, 0x67, 0x12, 0x82, 0xfa, 0xfb, 0x69, 0xda, 0x92, 0x72, 0x8b,
    0x1a, 0x71, 0xde, 0x0a, 0x9e, 0x06, 0x0b, 0x29, 0x05, 0xd6, 0xa5, 0xb6, 0x7e, 0xcd, 0x3b, 0x36,
    0x92, 0xdd, 0xbd, 0x7f, 0x2d, 0x77, 0x8b, 0x8c, 0x98, 0x03, 0xae, 0xe3, 0x28, 0x09, 0x1b, 0x58,
    0xfa, 0xb3, 0x24, 0xe4, 0xfa, 0xd6, 0x75, 0x94, 0x55, 0x85, 0x80, 0x8b, 0x48, 0x31, 0xd7, 0xbc,
    0x3f, 0xf4, 0xde, 0xf0, 0x8e, 0x4b, 0x7a, 0x9d, 0xe5, 0x76, 0xd2, 0x65, 0x86, 0xce, 0xc6, 0x4b,
    0x61, 0x16,
};
static const uint8_t k_aead_tag_282[16] = {
    0x1a, 0xe1, 0x0b, 0x59, 0x4f, 0x09, 0xe2, 0x6a, 0x7e, 0x90, 0x2e, 0xcb, 0xd0, 0x60, 0x06, 0x91,
};

static int check(int verbose, const char *name, int ok)
{
    if (verbose || !ok) {
        printf("fastaead selftest %s: %s\n", name, ok ? "ok" : "FAIL");
    }
    return ok ? 0 : 1;
}

static int rfc_vectors(int verbose)
{
    FA_ALIGNED4 uint8_t key[32], nonce[12], buf[128], tag[16], ad[12];
    uint32_t st[16];
    int fails = 0;

    for (int i = 0; i < 32; i++) {
        key[i] = (uint8_t)i;
    }

    /* 2.3.2 block function: counter 1, nonce 00:00:00:09:00:00:00:4a:00:00:00:00 */
    memset(nonce, 0, sizeof(nonce));
    nonce[3] = 0x09;
    nonce[7] = 0x4a;
    fa_chacha20_init(st, key, 1, nonce);
    memset(buf, 0, 64);
    fa_chacha20_blocks(st, buf, buf, 1);
    fails += check(verbose, "rfc8439 2.3.2 block", memcmp(buf, k_block_232, 64) == 0 && st[12] == 2);

    /* 2.4.2 encryption: counter 1, nonce 00:00:00:00:00:00:00:4a:00:00:00:00 */
    nonce[3] = 0;
    for (int off = 0; off < 4; off++) {
        fa_chacha20_init(st, key, 1, nonce);
        memcpy(buf + off, k_ladies, 114);
        fa_chacha20_xor(st, buf + off, buf + off, 114);
        fails += check(verbose, "rfc8439 2.4.2 encrypt", memcmp(buf + off, k_ct_242, 114) == 0);
    }

    /* 2.5.2 Poly1305 */
    fa_poly1305(tag, (const uint8_t *)"Cryptographic Forum Research Group", 34, k_poly_key_252);
    fails += check(verbose, "rfc8439 2.5.2 poly1305", memcmp(tag, k_poly_tag_252, 16) == 0);

    /* 2.8.2 AEAD */
    for (int i = 0; i < 32; i++) {
        key[i] = (uint8_t)(0x80 + i);
    }
    static const uint8_t n282[12] = { 0x07, 0, 0, 0, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47 };
    static const uint8_t ad282[12] = { 0x50, 0x51, 0x52, 0x53, 0xc0, 0xc1, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7 };
    memcpy(ad, ad282, 12);
    for (int off = 0; off < 4; off++) {
        memcpy(buf + off, k_ladies, 114);
        fa_aead_encrypt(buf + off, tag, buf + off, 114, ad, 12, n282, key);
        fails += check(verbose, "rfc8439 2.8.2 aead encrypt",
                       memcmp(buf + off, k_aead_ct_282, 114) == 0 && memcmp(tag, k_aead_tag_282, 16) == 0);
        fails += check(verbose, "rfc8439 2.8.2 aead decrypt",
                       fa_aead_decrypt(buf + off, buf + off, 114, tag, ad, 12, n282, key) == 0 &&
                           memcmp(buf + off, k_ladies, 114) == 0);
        memcpy(buf + off, k_aead_ct_282, 114);
        tag[15] ^= 0x80;
        int rej = fa_aead_decrypt(buf + off, buf + off, 114, tag, ad, 12, n282, key);
        int zero = 1;
        for (int i = 0; i < 114; i++) {
            zero &= buf[off + i] == 0;
        }
        fails += check(verbose, "rfc8439 2.8.2 wrong tag rejected and wiped", rej == -1 && zero);
    }
    return fails;
}

#ifdef FA_SELFTEST_SODIUM

static uint32_t s_rng = 0x2545f491u;

static void fill(uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        s_rng ^= s_rng << 13;
        s_rng ^= s_rng >> 17;
        s_rng ^= s_rng << 5;
        p[i] = (uint8_t)(s_rng >> 7);
    }
}

/* One message: libsodium and fastaead each way, in place, then a wrong tag. */
static int diff_one(uint8_t *work, uint8_t *ref, size_t len, int align, size_t adlen)
{
    uint8_t key[32], nonce[12], ad[32], tag[16], rtag[16];
    unsigned long long maclen = 0;
    uint8_t *w = work + align;
    int fails = 0;

    fill(key, sizeof(key));
    fill(nonce, sizeof(nonce));
    fill(ad, sizeof(ad));
    fill(ref, len);
    memcpy(w, ref, len);

    /* encrypt: same ciphertext and tag as libsodium */
    crypto_aead_chacha20poly1305_ietf_encrypt_detached(ref, rtag, &maclen, ref, len, ad, adlen,
                                                       NULL, nonce, key);
    fa_aead_encrypt(w, tag, w, len, adlen ? ad : NULL, adlen, nonce, key);
    fails += memcmp(w, ref, len) != 0 || memcmp(tag, rtag, 16) != 0;

    /* decrypt libsodium's ciphertext in place */
    fails += fa_aead_decrypt(w, w, len, rtag, adlen ? ad : NULL, adlen, nonce, key) != 0;
    fails += crypto_aead_chacha20poly1305_ietf_decrypt_detached(ref, NULL, ref, len, rtag, ad, adlen,
                                                                nonce, key) != 0;
    fails += memcmp(w, ref, len) != 0;

    /* a flipped ciphertext, ad or tag bit is rejected and the output wiped */
    crypto_aead_chacha20poly1305_ietf_encrypt_detached(ref, rtag, &maclen, ref, len, ad, adlen,
                                                       NULL, nonce, key);
    for (int what = 0; what < 3; what++) {
        if ((what == 0 && len == 0) || (what == 1 && adlen == 0)) {
            continue;
        }
        memcpy(w, ref, len);
        memcpy(tag, rtag, 16);
        uint8_t adx[32];
        memcpy(adx, ad, sizeof(adx));
        if (what == 0) {
            w[(len * 7) / 11] ^= 0x01;
        } else if (what == 1) {
            adx[adlen - 1] ^= 0x40;
        } else {
            tag[3] ^= 0x10;
        }
        fails += fa_aead_decrypt(w, w, len, tag, adlen ? adx : NULL, adlen, nonce, key) != -1;
        for (size_t i = 0; i < len; i++) {
            fails += w[i] != 0;
        }
    }
    return fails != 0;
}

/* One differential pass with its buffers in the given memory (on the chip:
   internal RAM or PSRAM, which the transport's messages come from). */
static int differential_in(int verbose, const char *where, unsigned caps)
{
    static const size_t big[] = { 1023, 1024, 4096, 8192 + 13, 16384 };
    size_t cap = 16384 + 8;
#ifdef ESP_PLATFORM
    /* Internal RAM is short on a running bridge: the large sizes are tested
       up to what two buffers of the largest free block leave room for. */
    const size_t largest = heap_caps_get_largest_free_block(caps);
    if (largest < 2 * cap + 4096) {
        cap = largest > 4096 + 2 * (1024 + 8) ? (largest - 4096) / 2 : 1024 + 8;
    }
    uint8_t *work = heap_caps_malloc(cap, caps);
    uint8_t *ref = heap_caps_malloc(cap, caps);
#else
    (void)caps;
    uint8_t *work = malloc(cap);
    uint8_t *ref = malloc(cap);
#endif
    int fails = 0;
    char name[64];

    if (work == NULL || ref == NULL) {
        free(work);
        free(ref);
        snprintf(name, sizeof(name), "differential (%s): no memory", where);
        return check(verbose, name, 0);
    }
    for (size_t len = 0; len <= 300; len++) {
        for (int align = 0; align < 4; align++) {
            fails += diff_one(work, ref, len, align, (len + align) % 3 == 0 ? 0 : (len % 29) + 1);
        }
    }
    size_t largest_len = 300;
    for (size_t i = 0; i < sizeof(big) / sizeof(big[0]); i++) {
        if (big[i] + 4 > cap) {
            continue;
        }
        largest_len = big[i];
        for (int align = 0; align < 4; align++) {
            fails += diff_one(work, ref, big[i], align, align & 1 ? 12 : 0);
        }
    }
    free(work);
    free(ref);
    snprintf(name, sizeof(name), "differential vs libsodium (%s, up to %u B)", where, (unsigned)largest_len);
    check(verbose, name, fails == 0);
    return fails;
}

static int differential(int verbose)
{
#ifdef ESP_PLATFORM
    int fails = differential_in(verbose, "internal RAM", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0) {
        fails += differential_in(verbose, "PSRAM", MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    return fails;
#else
    return differential_in(verbose, "heap", 0);
#endif
}
#endif /* FA_SELFTEST_SODIUM */

int fa_selftest(int flags)
{
    const int verbose = (flags & FA_SELFTEST_VERBOSE) != 0;
    int fails = rfc_vectors(verbose);
#ifdef FA_SELFTEST_SODIUM
    if (flags & FA_SELFTEST_FULL) {
        fails += differential(verbose);
    }
#endif
    return fails;
}
