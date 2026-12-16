/*
 * ChaCha20-Poly1305 AEAD (RFC 8439 section 2.8) in one pass over the data.
 *
 * The two-pass form (MAC the whole ciphertext, then decrypt the whole
 * ciphertext) pulls a large message through the data cache twice; with the
 * message in external RAM behind a small cache, the second pass misses
 * again on every line. Here the data is processed in chunks of FA_CHUNK
 * bytes: a chunk is absorbed into Poly1305 and then XORed with the
 * keystream (decrypt), or XORed and then absorbed (encrypt), so each line
 * is fetched once.
 *
 * In-place one-pass decryption writes plaintext before the tag is known.
 * fa_aead_decrypt_st() therefore zeroes the whole output before it returns
 * a failure: an unauthenticated message never reaches the caller, and since
 * the keystream of a rejected nonce stays secret (the plaintext of a forged
 * ciphertext would reveal it), the wipe is part of the contract, not an
 * optimisation. Nothing else can observe the buffer meanwhile because the
 * caller owns it for the duration of the call.
 */
#include <string.h>

#include "fastaead.h"
#include "fa_internal.h"

/* Bytes per chunk: a few blocks, well inside the cache, few calls. */
#define FA_CHUNK 512

void fa_wipe(void *p, size_t len)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (len--) {
        *v++ = 0;
    }
}

/* Poly1305 key from block 0; leaves the counter at 1. */
static void aead_setup(uint32_t st[16], fa_poly1305_state *ps)
{
    FA_ALIGNED4 uint8_t block[64];

    memset(block, 0, sizeof(block));
    st[12] = 0;
    fa_chacha20_blocks(st, block, block, 1);
    fa_poly1305_init(ps, block);
    fa_wipe(block, sizeof(block));
}

/* Absorbs data of any alignment, zero padded to a multiple of 16. */
static void poly_padded(fa_poly1305_state *ps, const uint8_t *p, size_t len)
{
    FA_ALIGNED4 uint8_t tmp[16];

    if (((uintptr_t)p & 3u) == 0) {
        fa_poly1305_blocks(ps, p, len / 16, FA_POLY1305_HIBIT_FULL);
        p += len & ~(size_t)15;
        len &= 15;
    }
    while (len > 0) {
        size_t r = len < 16 ? len : 16;
        memcpy(tmp, p, r);
        memset(tmp + r, 0, 16 - r);
        fa_poly1305_blocks(ps, tmp, 1, FA_POLY1305_HIBIT_FULL);
        p += r;
        len -= r;
    }
}

static void poly_lengths(fa_poly1305_state *ps, size_t adlen, size_t len)
{
    FA_ALIGNED4 uint8_t b[16];

    fa_store32_le(b + 0, (uint32_t)adlen);
    fa_store32_le(b + 4, (uint32_t)((uint64_t)adlen >> 32));
    fa_store32_le(b + 8, (uint32_t)len);
    fa_store32_le(b + 12, (uint32_t)((uint64_t)len >> 32));
    fa_poly1305_blocks(ps, b, 1, FA_POLY1305_HIBIT_FULL);
}

/*
 * The data pass. decrypt: MAC the input, then XOR; encrypt: XOR, then MAC
 * the output. Either way Poly1305 sees the ciphertext.
 */
static __attribute__((noinline)) void aead_data(uint32_t st[16], fa_poly1305_state *ps, uint8_t *out, const uint8_t *in,
                      size_t len, int decrypt)
{
    FA_ALIGNED4 uint8_t tmp[64];

    if ((((uintptr_t)out | (uintptr_t)in) & 3u) == 0) {
        while (len >= 64) {
            size_t n = len < FA_CHUNK ? len : FA_CHUNK;
            n &= ~(size_t)63;
            if (decrypt) {
                fa_poly1305_blocks(ps, in, n / 16, FA_POLY1305_HIBIT_FULL);
                fa_chacha20_blocks(st, out, in, n / 64);
            } else {
                fa_chacha20_blocks(st, out, in, n / 64);
                fa_poly1305_blocks(ps, out, n / 16, FA_POLY1305_HIBIT_FULL);
            }
            in += n;
            out += n;
            len -= n;
        }
    }
    /* unaligned buffers and the last partial block: through tmp */
    while (len > 0) {
        size_t r = len < 64 ? len : 64;
        size_t nb = (r + 15) / 16;
        memcpy(tmp, in, r);
        memset(tmp + r, 0, 64 - r);
        if (decrypt) {
            fa_poly1305_blocks(ps, tmp, nb, FA_POLY1305_HIBIT_FULL);
            fa_chacha20_blocks(st, tmp, tmp, 1);
        } else {
            fa_chacha20_blocks(st, tmp, tmp, 1);
            /* the padding is MACed as zeros, not as keystream */
            memset(tmp + r, 0, 64 - r);
            fa_poly1305_blocks(ps, tmp, nb, FA_POLY1305_HIBIT_FULL);
        }
        memcpy(out, tmp, r);
        in += r;
        out += r;
        len -= r;
    }
    fa_wipe(tmp, sizeof(tmp));
}

void fa_aead_encrypt_st(uint32_t st[16], uint8_t *out, const uint8_t *in, size_t len,
                        const uint8_t *ad, size_t adlen, uint8_t tag[16])
{
    fa_poly1305_state ps;

    aead_setup(st, &ps);
    if (adlen > 0) {
        poly_padded(&ps, ad, adlen);
    }
    aead_data(st, &ps, out, in, len, 0);
    poly_lengths(&ps, adlen, len);
    fa_poly1305_finish(&ps, tag);
}

int fa_aead_decrypt_st(uint32_t st[16], uint8_t *out, const uint8_t *in, size_t len,
                       const uint8_t *ad, size_t adlen, const uint8_t tag[16])
{
    fa_poly1305_state ps;
    uint8_t mac[16];
    uint32_t diff = 0;

    aead_setup(st, &ps);
    if (adlen > 0) {
        poly_padded(&ps, ad, adlen);
    }
    /* tag may sit right after the ciphertext in the same buffer (Noise);
       only out[0..len) is written, so it stays intact */
    aead_data(st, &ps, out, in, len, 1);
    poly_lengths(&ps, adlen, len);
    fa_poly1305_finish(&ps, mac);
    for (int i = 0; i < 16; i++) {
        diff |= (uint32_t)(mac[i] ^ tag[i]);
    }
    fa_wipe(mac, sizeof(mac));
    if (diff != 0) {
        fa_wipe(out, len);
        return -1;
    }
    return 0;
}

/*
 * Incremental in-place decryption without associated data (fastaead.h).
 * update() takes whole 64-byte blocks only, so every earlier part is a
 * multiple of 16 bytes and the zero padding of the last partial block in
 * final() is the padding the one-shot form applies to the whole message.
 */
void fa_aead_dec_begin(fa_aead_dec *c, const uint32_t key[8], uint32_t n0, uint32_t n1, uint32_t n2)
{
    fa_chacha20_init_words(c->st, key, 0, n0, n1, n2);
    aead_setup(c->st, &c->ps);
    c->done = 0;
}

size_t fa_aead_dec_update(fa_aead_dec *c, uint8_t *p, size_t len)
{
    size_t n = len & ~(size_t)63;
    if (n > 0) {
        aead_data(c->st, &c->ps, p, p, n, 1);
        c->done += n;
    }
    return n;
}

int fa_aead_dec_final(fa_aead_dec *c, uint8_t *p, size_t len, const uint8_t tag[16])
{
    uint8_t mac[16];
    uint32_t diff = 0;

    if (len > 0) {
        aead_data(c->st, &c->ps, p, p, len, 1);
    }
    poly_lengths(&c->ps, 0, c->done + len);
    fa_poly1305_finish(&c->ps, mac);
    for (int i = 0; i < 16; i++) {
        diff |= (uint32_t)(mac[i] ^ tag[i]);
    }
    fa_wipe(mac, sizeof(mac));
    fa_wipe(c, sizeof(*c));
    return diff != 0 ? -1 : 0;
}

void fa_aead_encrypt(uint8_t *out, uint8_t tag[16], const uint8_t *in, size_t len,
                     const uint8_t *ad, size_t adlen, const uint8_t nonce[12],
                     const uint8_t key[32])
{
    uint32_t st[16];

    fa_chacha20_init(st, key, 0, nonce);
    fa_aead_encrypt_st(st, out, in, len, ad, adlen, tag);
    fa_wipe(st, sizeof(st));
}

int fa_aead_decrypt(uint8_t *out, const uint8_t *in, size_t len, const uint8_t tag[16],
                    const uint8_t *ad, size_t adlen, const uint8_t nonce[12],
                    const uint8_t key[32])
{
    uint32_t st[16];
    int ret;

    fa_chacha20_init(st, key, 0, nonce);
    ret = fa_aead_decrypt_st(st, out, in, len, ad, adlen, tag);
    fa_wipe(st, sizeof(st));
    return ret;
}
