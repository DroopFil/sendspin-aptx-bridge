/*
 * ChaCha20-Poly1305 (RFC 8439) shaped for the ESP32's Xtensa LX6, with a
 * one-pass in-place decrypt-and-authenticate.
 *
 * - ChaCha20: an assembly kernel on Xtensa (fa_chacha_xtensa.S), portable C
 *   elsewhere; whole 64-byte blocks, word loads and stores.
 * - Poly1305: radix 2^26 limbs with the multiplier limbs pre-shifted, so
 *   every product is one MULL plus one MULUH and no sum needs a 64-bit
 *   carry; no data-dependent branches.
 * - AEAD: the message is processed in chunks of a few blocks; each chunk is
 *   absorbed into Poly1305 and XORed with the keystream while it is still
 *   in the cache, so a message in external RAM crosses the cache once.
 *
 * Everything runs in time independent of key and data (lengths and buffer
 * alignment are public).
 */
#ifndef FASTAEAD_H
#define FASTAEAD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FA_KEYBYTES   32
#define FA_NONCEBYTES 12
#define FA_TAGBYTES   16

/* ---- ChaCha20 ------------------------------------------------------------ */

/*
 * State words as RFC 8439 lays them out: constants, key (8 words, little
 * endian), block counter (word 12), nonce (words 13..15).
 */
void fa_chacha20_init(uint32_t st[16], const uint8_t key[32], uint32_t counter,
                      const uint8_t nonce[12]);

/* The same from key words (st[4..11]) already in host order. */
void fa_chacha20_init_words(uint32_t st[16], const uint32_t key[8], uint32_t counter,
                            uint32_t n0, uint32_t n1, uint32_t n2);

/*
 * out = in ^ keystream for nblocks whole blocks, counter in st[12] advanced
 * by nblocks. in and out 4-byte aligned; out == in allowed, other overlaps
 * not. The selected implementation (assembly on Xtensa unless
 * CONFIG_FASTAEAD_C_ONLY, C elsewhere).
 */
void fa_chacha20_blocks(uint32_t st[16], uint8_t *out, const uint8_t *in, size_t nblocks);

/*
 * Any length and alignment; a partial last block uses up its counter value.
 * out == in allowed.
 */
void fa_chacha20_xor(uint32_t st[16], uint8_t *out, const uint8_t *in, size_t len);

/* Implementations, for tests and the benchmark. */
void fa_chacha20_blocks_ref(uint32_t st[16], uint8_t *out, const uint8_t *in, size_t nblocks);
/* C rendering of the assembly kernel's exact instruction sequence. */
void fa_chacha20_blocks_mirror(uint32_t st[16], uint8_t *out, const uint8_t *in, size_t nblocks);
/*
 * The kernel under its guard where the external RAM cache workaround is on
 * (CONFIG_FASTAEAD_XTENSA_REV1, fa_chacha_guard.h; defined only there):
 * switched at run time (on at start), and the blocks that took the kernel
 * and the portable form since start (diagnostic counts, not atomic).
 */
void fa_chacha_rev1_set(bool kernel);
void fa_chacha_rev1_get(bool *kernel, uint32_t *kernel_blocks, uint32_t *c_blocks);
#if defined(__XTENSA__)
void fa_chacha20_blocks_xtensa(uint32_t st[16], uint8_t *out, const uint8_t *in, uint32_t nblocks);
#endif

/* ---- Poly1305 ------------------------------------------------------------ */

typedef struct {
    uint32_t r[5];   /* clamped r in 26-bit limbs, each shifted left by 6 */
    uint32_t h[5];   /* accumulator, 26-bit limbs (partially reduced) */
    uint32_t pad[4]; /* s, the second key half */
} fa_poly1305_state;

#define FA_POLY1305_HIBIT_FULL (1u << 24) /* 2^128 in limb 4: a full 16-byte block */

void fa_poly1305_init(fa_poly1305_state *st, const uint8_t key[32]);

/*
 * nblocks 16-byte blocks; in 4-byte aligned. hibit FA_POLY1305_HIBIT_FULL for
 * full blocks, 0 for the padded final block of a raw Poly1305 message.
 */
void fa_poly1305_blocks(fa_poly1305_state *st, const uint8_t *in, size_t nblocks, uint32_t hibit);

/* Writes the tag and wipes the state. */
void fa_poly1305_finish(fa_poly1305_state *st, uint8_t mac[16]);

/* One-shot Poly1305 (RFC 8439 section 2.5) of any length and alignment. */
void fa_poly1305(uint8_t mac[16], const uint8_t *m, size_t len, const uint8_t key[32]);

/* ---- AEAD ------------------------------------------------------------------ */

/*
 * ChaCha20-Poly1305 of RFC 8439 with the state prepared by
 * fa_chacha20_init*() at any counter (it is set to 0 for the Poly1305 key
 * and 1 for the data). in and out may be the same buffer (in place) and may
 * have any alignment; ad may be NULL when adlen is 0.
 */
void fa_aead_encrypt_st(uint32_t st[16], uint8_t *out, const uint8_t *in, size_t len,
                        const uint8_t *ad, size_t adlen, uint8_t tag[16]);

/*
 * Returns 0 and the plaintext in out when the tag is right. Otherwise
 * returns -1 and out[0..len) is zeroed: one-pass decryption writes
 * plaintext before the tag can be checked, so on failure that plaintext of
 * an unauthenticated message is wiped before the call returns, and the
 * caller sees nothing of it. The caller must still treat out as garbage on
 * failure (it holds zeros, not the ciphertext).
 */
int fa_aead_decrypt_st(uint32_t st[16], uint8_t *out, const uint8_t *in, size_t len,
                       const uint8_t *ad, size_t adlen, const uint8_t tag[16]);

/* RFC 8439 interface: 32-byte key, 12-byte nonce. */
void fa_aead_encrypt(uint8_t *out, uint8_t tag[16], const uint8_t *in, size_t len,
                     const uint8_t *ad, size_t adlen, const uint8_t nonce[12],
                     const uint8_t key[32]);
int fa_aead_decrypt(uint8_t *out, const uint8_t *in, size_t len, const uint8_t tag[16],
                    const uint8_t *ad, size_t adlen, const uint8_t nonce[12],
                    const uint8_t key[32]);

/*
 * Incremental in-place decryption of one message without associated data,
 * for a receiver that wants to decrypt each part while it is still in the
 * cache. begin() takes the key as eight little-endian words and the nonce
 * as three; update() decrypts the largest multiple of 64 bytes of p[0..len)
 * and returns how many bytes it took (the caller passes the rest again with
 * the next part); final() decrypts the last len (< 64) bytes, checks the tag
 * and wipes the context. Unlike fa_aead_decrypt_st(), final() does NOT wipe
 * the buffer on a wrong tag: the caller owns that decision (it may still
 * restore the ciphertext with the same keystream). Plaintext and the
 * accept/reject decision equal the one-shot form's for any split.
 */
typedef struct {
    uint32_t st[16];
    fa_poly1305_state ps;
    size_t done;
} fa_aead_dec;

void fa_aead_dec_begin(fa_aead_dec *c, const uint32_t key[8], uint32_t n0, uint32_t n1, uint32_t n2);
size_t fa_aead_dec_update(fa_aead_dec *c, uint8_t *p, size_t len);
int fa_aead_dec_final(fa_aead_dec *c, uint8_t *p, size_t len, const uint8_t tag[16]);

/* Wipes len bytes in a way the compiler keeps. */
void fa_wipe(void *p, size_t len);

/* ---- On-board self-test (fa_selftest.c) ------------------------------------ */

#define FA_SELFTEST_VERBOSE 1 /* a line per check, not only per failure */
#define FA_SELFTEST_FULL    2 /* add the differential check against libsodium */

/*
 * RFC 8439 vectors (block function, encryption, Poly1305, AEAD both ways,
 * wrong tag) through the selected implementation, at all four alignments;
 * with FA_SELFTEST_FULL, when built with libsodium (FA_SELFTEST_SODIUM), a
 * differential check against it on messages of 0..300 bytes and several
 * large sizes, all alignments, with and without associated data, and
 * tampered ciphertext, ad and tag; on the chip once with the buffers in
 * internal RAM and once in PSRAM (when present). Returns the number of
 * failures.
 *
 * Run it on the chip from an ordinary task while the system is live (the
 * console command "fastaead selftest full" does): the assembly kernel must
 * survive interrupts that spill the register windows into its frame, which
 * no host test exercises.
 */
int fa_selftest(int flags);

#ifdef __cplusplus
}
#endif

#endif /* FASTAEAD_H */
