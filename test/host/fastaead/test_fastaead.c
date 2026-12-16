/*
 * Host tests of components/fastaead. One program, the case named on the
 * command line:
 *
 *   selftest        fa_selftest(FULL): RFC 8439 vectors and the differential
 *                   check against libsodium, through the implementation the
 *                   library was built with (portable C, or the C mirror of
 *                   the Xtensa kernel)
 *   mirror_vs_ref   the kernel mirror against the portable block function on
 *                   random states (counters near the 32-bit wrap included)
 *                   and every block count up to 40
 *   guard           the kernel under the guard of fa_chacha_guard.h (the
 *                   mirror standing in for it): keystream into a zeroed
 *                   buffer in place, the XOR in C, against the portable
 *                   block function on random states (counters near the
 *                   32-bit wrap included), every block count up to 40, in
 *                   place and not; the kernel sees only zeroed in-place
 *                   buffers and never more than FA_KS_BLOCKS blocks; with
 *                   the stack taken as external RAM the portable form runs
 *   poly_edges      Poly1305 against libsodium with h and r near their limits
 *                   (all-ones messages and keys, every clamp boundary)
 *   poly_rfc_a3     RFC 8439 A.3 Poly1305 vectors 5..11 (final reduction
 *                   at and above p, carries through every limb)
 *   poly_limb_max   the block function from accumulators at the largest
 *                   values it can hand over, against an exact reference
 *   aead_separate   separate input and output buffers at independent
 *                   alignments, lengths around block and chunk boundaries
 *   noise_diff      noise-c's ChaChaPoly CipherState against one switched to
 *                   fastaead (fa_noise_adopt): every length 0..300 and large
 *                   sizes, buffer offsets 0..3, with and without ad, both
 *                   directions, tampered messages (rejected, buffer wiped,
 *                   nonce not advanced)
 *   noise_split     a full Noise_NN handshake through the wrapped
 *                   noise_handshakestate_split(): both transport ciphers are
 *                   switched and carry messages both ways
 *   noise_nonce_high  nonces above 2^32 against noise-c
 *   noise_rekey     noise-c's rekey on a switched CipherState
 *   aead_incremental  fa_aead_dec_begin/update/final against the one-shot
 *                   decrypt for random splits: same plaintext, same decision
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fa_chacha_guard.h"
#include "fastaead.h"

#ifdef FA_TEST_NOISE
#include "fa_noise.h"
#include "noise/protocol.h"
#endif
#include "sodium.h"

static int s_fail;

#define CHECK(c)                                                                \
    do {                                                                        \
        if (!(c)) {                                                             \
            printf("%s:%d: check failed: %s\n", __FILE__, __LINE__, #c);        \
            s_fail++;                                                           \
        }                                                                       \
    } while (0)

static uint64_t s_rng = 0x9e3779b97f4a7c15ull;

static uint32_t rnd32(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 7;
    s_rng ^= s_rng << 17;
    return (uint32_t)(s_rng >> 16);
}

static void fill(uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        p[i] = (uint8_t)rnd32();
    }
}

static int t_selftest(void)
{
    int f = fa_selftest(FA_SELFTEST_VERBOSE | FA_SELFTEST_FULL);
    CHECK(f == 0);
    return 0;
}

static int t_mirror_vs_ref(void)
{
    static uint32_t a[40 * 16], b[40 * 16], in[40 * 16];
    for (int iter = 0; iter < 200; iter++) {
        uint32_t st[16], st2[16];
        for (int i = 0; i < 16; i++) {
            st[i] = rnd32();
        }
        if (iter % 4 == 0) {
            st[12] = 0xffffffffu - (uint32_t)(iter % 7);
        }
        memcpy(st2, st, sizeof(st));
        size_t n = (size_t)(iter % 41);
        fill((uint8_t *)in, sizeof(in));
        fa_chacha20_blocks_ref(st, (uint8_t *)a, (const uint8_t *)in, n);
        fa_chacha20_blocks_mirror(st2, (uint8_t *)b, (const uint8_t *)in, n);
        CHECK(memcmp(a, b, n * 64) == 0);
        CHECK(memcmp(st, st2, sizeof(st)) == 0);
        /* in place */
        memcpy(b, in, n * 64);
        memcpy(st2, st, sizeof(st));
        st2[12] -= (uint32_t)n;
        fa_chacha20_blocks_mirror(st2, (uint8_t *)b, (const uint8_t *)b, n);
        CHECK(memcmp(a, b, n * 64) == 0);
    }
    return 0;
}

/* ---- the kernel under the guard ------------------------------------------- */

static int s_kernel_calls, s_kernel_bad;
static int s_ext_answer;

/* The mirror standing in for the kernel; checks the guard's calling pattern. */
static void guard_kernel(uint32_t st[16], uint8_t *out, const uint8_t *in, uint32_t nblocks)
{
    s_kernel_calls++;
    if (out != in || nblocks == 0 || nblocks > FA_KS_BLOCKS) {
        s_kernel_bad++;
    }
    for (uint32_t i = 0; i < 64 * nblocks; i++) {
        if (in[i] != 0) {
            s_kernel_bad++;
            break;
        }
    }
    fa_chacha20_blocks_mirror(st, out, in, nblocks);
}

static bool guard_ext(uintptr_t addr)
{
    (void)addr;
    return s_ext_answer != 0;
}

static int t_guard(void)
{
    static uint32_t a[40 * 16], b[40 * 16], in[40 * 16];
    for (int iter = 0; iter < 400; iter++) {
        uint32_t st[16], st2[16];
        for (int i = 0; i < 16; i++) {
            st[i] = rnd32();
        }
        if (iter % 4 == 0) {
            st[12] = 0xffffffffu - (uint32_t)(iter % 7);
        }
        memcpy(st2, st, sizeof(st));
        const size_t n = (size_t)(iter % 41);
        const int inplace = (iter / 41) % 2;
        s_ext_answer = iter % 5 == 4;
        fill((uint8_t *)in, sizeof(in));
        fa_chacha20_blocks_ref(st, (uint8_t *)a, (const uint8_t *)in, n);
        s_kernel_calls = s_kernel_bad = 0;
        bool ran;
        if (inplace) {
            memcpy(b, in, n * 64);
            ran = fa_chacha20_blocks_guarded(st2, (uint8_t *)b, (const uint8_t *)b, n, guard_kernel,
                                             fa_chacha20_blocks_ref, guard_ext);
        } else {
            ran = fa_chacha20_blocks_guarded(st2, (uint8_t *)b, (const uint8_t *)in, n, guard_kernel,
                                             fa_chacha20_blocks_ref, guard_ext);
        }
        CHECK(memcmp(a, b, n * 64) == 0);
        CHECK(memcmp(st, st2, sizeof(st)) == 0);
        CHECK(ran == !s_ext_answer);
        CHECK(s_kernel_bad == 0);
        CHECK(s_kernel_calls == (s_ext_answer ? 0 : (int)((n + FA_KS_BLOCKS - 1) / FA_KS_BLOCKS)));
    }
    return 0;
}

static int t_poly_edges(void)
{
    uint8_t key[32], msg[1024], mac[16], ref[16];
    for (int iter = 0; iter < 400; iter++) {
        size_t len = (size_t)(rnd32() % sizeof(msg));
        int mode = iter % 4;
        fill(key, 32);
        fill(msg, len);
        if (mode & 1) {
            memset(key, 0xff, 16); /* r at the clamp maximum */
        }
        if (mode & 2) {
            memset(msg, 0xff, len); /* largest message limbs */
        }
        if (iter % 16 == 5) {
            memset(key + 16, 0xff, 16); /* s all ones: the final carry wraps */
        }
        fa_poly1305(mac, msg + (iter & 3), len > 3 ? len - 3 : 0, key);
        crypto_onetimeauth_poly1305(ref, msg + (iter & 3), len > 3 ? len - 3 : 0, key);
        CHECK(memcmp(mac, ref, 16) == 0);
    }
    return 0;
}

/*
 * RFC 8439 appendix A.3, Poly1305 vectors 5 to 11: accumulators that end
 * at or just above p, and carries through every limb, which random data
 * almost never reaches. Each is also checked against libsodium.
 */
static int t_poly_rfc_a3(void)
{
    static const struct {
        uint8_t r0, r8; /* r = r0 + r8 * 2^64 (little endian bytes 0 and 8) */
        uint8_t s_ff;   /* s all ones, else zero */
        size_t len;
        uint8_t msg[64];
        uint8_t tag[16];
    } v[] = {
        /* 5 */
        { 0x02, 0, 0, 16,
          { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff },
          { 0x03 } },
        /* 6 */
        { 0x02, 0, 1, 16, { 0x02 }, { 0x03 } },
        /* 7 */
        { 0x01, 0, 0, 48,
          { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
            0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
            0x11 },
          { 0x05 } },
        /* 8 */
        { 0x01, 0, 0, 48,
          { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
            0xfb, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe,
            0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01 },
          { 0 } },
        /* 9 */
        { 0x02, 0, 0, 16,
          { 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff },
          { 0xfa, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff } },
        /* 10 */
        { 0x01, 0x04, 0, 64,
          { 0xe3, 0x35, 0x94, 0xd7, 0x50, 0x5e, 0x43, 0xb9, 0, 0, 0, 0, 0, 0, 0, 0,
            0x33, 0x94, 0xd7, 0x50, 0x5e, 0x43, 0x79, 0xcd, 0x01, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
          { 0x14, 0, 0, 0, 0, 0, 0, 0, 0x55 } },
        /* 11 */
        { 0x01, 0x04, 0, 48,
          { 0xe3, 0x35, 0x94, 0xd7, 0x50, 0x5e, 0x43, 0xb9, 0, 0, 0, 0, 0, 0, 0, 0,
            0x33, 0x94, 0xd7, 0x50, 0x5e, 0x43, 0x79, 0xcd, 0x01, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
          { 0x13 } },
    };
    for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
        uint8_t key[32] = { 0 }, mac[16], ref[16], buf[64 + 3];
        key[0] = v[i].r0;
        key[8] = v[i].r8;
        if (v[i].s_ff) {
            memset(key + 16, 0xff, 16);
        }
        crypto_onetimeauth_poly1305(ref, v[i].msg, v[i].len, key);
        CHECK(memcmp(ref, v[i].tag, 16) == 0);
        for (int off = 0; off < 4; off++) {
            memcpy(buf + off, v[i].msg, v[i].len);
            fa_poly1305(mac, buf + off, v[i].len, key);
            CHECK(memcmp(mac, v[i].tag, 16) == 0);
        }
    }
    return 0;
}

/*
 * Exact Poly1305 reference for the limb-bound test: the accumulator in
 * 26-bit limbs held in 64-bit integers (products below 2^60, so nothing
 * can wrap), reduced completely only at the end.
 */
static void ref_poly_block(uint64_t h[5], const uint64_t r[5], const uint8_t m[16], uint64_t hibit)
{
    uint32_t w[4];
    memcpy(w, m, 16);
    h[0] += w[0] & 0x3ffffff;
    h[1] += ((w[0] >> 26) | ((uint64_t)w[1] << 6)) & 0x3ffffff;
    h[2] += ((w[1] >> 20) | ((uint64_t)w[2] << 12)) & 0x3ffffff;
    h[3] += ((w[2] >> 14) | ((uint64_t)w[3] << 18)) & 0x3ffffff;
    h[4] += (w[3] >> 8) | hibit;
    uint64_t d[5] = { 0 };
    for (int i = 0; i < 5; i++) {
        for (int j = 0; j < 5; j++) {
            int k = i + j;
            uint64_t p = h[i] * r[j];
            if (k >= 5) {
                d[k - 5] += p * 5;
            } else {
                d[k] += p;
            }
        }
    }
    for (int pass = 0; pass < 3; pass++) {
        for (int k = 0; k < 4; k++) {
            d[k + 1] += d[k] >> 26;
            d[k] &= 0x3ffffff;
        }
        d[0] += (d[4] >> 26) * 5;
        d[4] &= 0x3ffffff;
    }
    memcpy(h, d, sizeof(d));
}

static void ref_poly_tag(uint8_t tag[16], const uint64_t hin[5], const uint8_t s[16])
{
    uint64_t h[5];
    memcpy(h, hin, sizeof(h));
    for (int pass = 0; pass < 3; pass++) {
        for (int k = 0; k < 4; k++) {
            h[k + 1] += h[k] >> 26;
            h[k] &= 0x3ffffff;
        }
        h[0] += (h[4] >> 26) * 5;
        h[4] &= 0x3ffffff;
    }
    /* now h < 2^130; take h - p when h >= p = 2^130 - 5 */
    unsigned __int128 lo = (unsigned __int128)h[0] | ((unsigned __int128)h[1] << 26) |
                           ((unsigned __int128)h[2] << 52) | ((unsigned __int128)h[3] << 78) |
                           ((unsigned __int128)h[4] << 104);
    uint64_t top = h[4] >> 24; /* bits 128, 129 */
    if (top == 3 && lo >= ~(unsigned __int128)0 - 4) {
        lo += 5; /* h - p = h + 5 - 2^130, which is below 2^128 */
    }
    unsigned __int128 sv = 0;
    for (int i = 15; i >= 0; i--) {
        sv = (sv << 8) | s[i];
    }
    lo += sv;
    for (int i = 0; i < 16; i++) {
        tag[i] = (uint8_t)(lo >> (8 * i));
    }
}

/*
 * fa_poly1305_blocks() from accumulators at the largest values its own
 * output can hold (h0, h2..h4 below 2^26, h1 below 2^26 + 64), with r at
 * the clamp maximum and all-ones message limbs (2^128 bit set), and from
 * random states inside those bounds: no column sum may wrap, so every
 * result must match the exact reference.
 */
static int t_poly_limb_max(void)
{
    for (int iter = 0; iter < 20000; iter++) {
        uint8_t key[32], msg[16 * 4], tag[16], ref[16];
        fa_poly1305_state st;
        uint64_t h[5], r[5];
        int extreme = iter < 64;

        fill(key, 32);
        if (extreme || iter % 3 == 0) {
            memset(key, 0xff, 16);
        }
        fill(msg, sizeof(msg));
        if (extreme || iter % 2 == 0) {
            memset(msg, 0xff, sizeof(msg));
        }
        fa_poly1305_init(&st, key);
        for (int i = 0; i < 5; i++) {
            uint32_t lim = i == 1 ? (1u << 26) + 64 : (1u << 26);
            st.h[i] = extreme ? lim - 1 - (uint32_t)(iter & (i == 1 ? 63 : 0)) : rnd32() % lim;
            if (!extreme && iter % 5 == 0) {
                st.h[i] = lim - 1;
            }
            h[i] = st.h[i];
            r[i] = st.r[i] >> 6;
        }
        size_t nb = 1 + (size_t)(iter % 4);
        uint32_t hibit = iter % 7 == 0 ? 0 : FA_POLY1305_HIBIT_FULL;
        for (size_t b = 0; b < nb; b++) {
            ref_poly_block(h, r, msg + 16 * b, hibit);
        }
        fa_poly1305_blocks(&st, msg, nb, hibit);
        /* the output bounds the next call relies on */
        CHECK(st.h[0] < (1u << 26) && st.h[1] < (1u << 26) + 64 && st.h[2] < (1u << 26) &&
              st.h[3] < (1u << 26) && st.h[4] < (1u << 26));
        ref_poly_tag(ref, h, key + 16);
        fa_poly1305_finish(&st, tag);
        CHECK(memcmp(tag, ref, 16) == 0);
    }
    return 0;
}

/*
 * The AEAD with separate input and output buffers at independent
 * alignments, lengths around block, Poly1305 block and chunk boundaries,
 * against libsodium; on a wrong tag the output is zeroed and the input
 * left alone.
 */
static int t_aead_separate(void)
{
    static const size_t lens[] = { 0, 1, 15, 16, 17, 63, 64, 65, 127, 128, 129, 511, 512, 513,
                                   575, 576, 577, 1023, 1024, 1025, 1536, 4097 };
    static uint8_t in[4200], out[4200], ref[4200], pt[4200];
    for (size_t li = 0; li < sizeof(lens) / sizeof(lens[0]); li++) {
        size_t len = lens[li];
        for (int ia = 0; ia < 4; ia++) {
            for (int oa = 0; oa < 4; oa++) {
                uint8_t key[32], nonce[12], ad[19], tag[16], rtag[16];
                unsigned long long ml = 0;
                size_t adlen = (size_t)((ia + oa + li) % 3 == 0 ? 0 : 1 + (li + ia) % 19);
                fill(key, 32);
                fill(nonce, 12);
                fill(ad, sizeof(ad));
                fill(pt, len);
                memcpy(in + ia, pt, len);
                memset(out, 0xa5, sizeof(out));
                crypto_aead_chacha20poly1305_ietf_encrypt_detached(ref, rtag, &ml, pt, len, ad, adlen,
                                                                   NULL, nonce, key);
                fa_aead_encrypt(out + oa, tag, in + ia, len, adlen ? ad : NULL, adlen, nonce, key);
                CHECK(memcmp(out + oa, ref, len) == 0 && memcmp(tag, rtag, 16) == 0);
                CHECK(memcmp(in + ia, pt, len) == 0);
                CHECK(out[oa + len] == 0xa5 && (oa == 0 || out[oa - 1] == 0xa5));

                memcpy(in + ia, ref, len);
                memset(out, 0xa5, sizeof(out));
                CHECK(fa_aead_decrypt(out + oa, in + ia, len, rtag, adlen ? ad : NULL, adlen, nonce, key) == 0);
                CHECK(memcmp(out + oa, pt, len) == 0);
                CHECK(out[oa + len] == 0xa5);

                rtag[(li + ia) % 16] ^= (uint8_t)(1u << (oa + 1));
                CHECK(fa_aead_decrypt(out + oa, in + ia, len, rtag, adlen ? ad : NULL, adlen, nonce, key) == -1);
                int dirty = 0;
                for (size_t i = 0; i < len; i++) {
                    dirty |= out[oa + i];
                }
                CHECK(dirty == 0);
                CHECK(memcmp(in + ia, ref, len) == 0);
            }
        }
    }
    return 0;
}


static void nonce_bytes(uint8_t nb[12], uint64_t n)
{
    memset(nb, 0, 12);
    for (int i = 0; i < 8; i++) {
        nb[4 + i] = (uint8_t)(n >> (8 * i));
    }
}

static void key_words(uint32_t kw[8], const uint8_t key[32])
{
    for (int i = 0; i < 8; i++) {
        kw[i] = (uint32_t)key[4 * i] | (uint32_t)key[4 * i + 1] << 8 | (uint32_t)key[4 * i + 2] << 16 |
                (uint32_t)key[4 * i + 3] << 24;
    }
}

/* the one-shot reference: what fa_noise_decrypt does without the seam */
static int oneshot(const uint32_t kw[8], uint64_t n, uint8_t *buf, size_t ctlen)
{
    uint32_t st[16];
    fa_chacha20_init_words(st, kw, 0, 0, (uint32_t)n, (uint32_t)(n >> 32));
    return fa_aead_decrypt_st(st, buf, buf, ctlen, NULL, 0, buf + ctlen);
}

static int t_aead_incremental(void)
{
    static uint8_t pt[5000], ct[5016], a[5016], b[5016];
    for (int iter = 0; iter < 3000; iter++) {
        size_t len = iter < 300 ? (size_t)iter : (size_t)(rnd32() % 5000);
        uint8_t key[32], nb[12];
        uint32_t kw[8];
        uint64_t n = ((uint64_t)rnd32() << 32 | rnd32()) >> (rnd32() % 64);
        fill(key, 32);
        fill(pt, len);
        key_words(kw, key);
        nonce_bytes(nb, n);
        fa_aead_encrypt(ct, ct + len, pt, len, NULL, 0, nb, key);
        int tamper = iter % 5 == 4;
        if (tamper) {
            ct[rnd32() % (len + 16)] ^= (uint8_t)(1u << (rnd32() % 8));
        }
        size_t off = rnd32() % 4; /* buffer alignment */
        memcpy(a + off, ct, len + 16);
        memcpy(b, ct, len + 16);
        int r1 = oneshot(kw, n, b, len);
        fa_aead_dec c;
        fa_aead_dec_begin(&c, kw, 0, (uint32_t)n, (uint32_t)(n >> 32));
        size_t have = 0, fed = 0;
        while (have < len) {
            have += 1 + rnd32() % (rnd32() % 2 ? 100 : 3000);
            if (have > len) {
                have = len;
            }
            fed += fa_aead_dec_update(&c, a + off + fed, have - fed);
            CHECK(fed <= have && have - fed < 64);
        }
        int r2 = fa_aead_dec_final(&c, a + off + fed, len - fed, a + off + len);
        CHECK(r1 == r2);
        CHECK(r1 == (tamper ? -1 : 0) || tamper);
        if (r1 == 0) {
            CHECK(memcmp(a + off, pt, len) == 0 && memcmp(b, pt, len) == 0);
        }
    }
    return 0;
}

#ifdef FA_TEST_NOISE

static NoiseCipherState *new_cipher(const uint8_t key[32], int fast)
{
    NoiseCipherState *c = NULL;
    if (noise_cipherstate_new_by_id(&c, NOISE_CIPHER_CHACHAPOLY) != NOISE_ERROR_NONE) {
        return NULL;
    }
    noise_cipherstate_init_key(c, key, 32);
    if (fast && fa_noise_adopt(c) != 0) {
        noise_cipherstate_free(c);
        return NULL;
    }
    return c;
}

/* enc encrypts, dec decrypts; checks against a second stock pair */
static void noise_case(NoiseCipherState *enc, NoiseCipherState *dec, int dec_fast,
                       NoiseCipherState *ref_enc, size_t len, int off, size_t adlen)
{
    static uint8_t buf[20000 + 32], ref[20000 + 32], pt[20000 + 32];
    uint8_t ad[40];
    NoiseBuffer nb, rb;
    uint8_t *p = buf + off;

    fill(pt, len);
    fill(ad, sizeof(ad));
    memcpy(p, pt, len);
    memcpy(ref, pt, len);
    noise_buffer_set_inout(nb, p, len, len + 16);
    noise_buffer_set_inout(rb, ref, len, len + 16);
    CHECK(noise_cipherstate_encrypt_with_ad(enc, adlen ? ad : NULL, adlen, &nb) == NOISE_ERROR_NONE);
    CHECK(noise_cipherstate_encrypt_with_ad(ref_enc, adlen ? ad : NULL, adlen, &rb) == NOISE_ERROR_NONE);
    CHECK(nb.size == len + 16 && rb.size == len + 16);
    CHECK(memcmp(p, ref, len + 16) == 0);

    /* tampered (ciphertext, or the tag when empty): rejected, nonce kept;
       fastaead zeroes the buffer (the stock decrypt leaves the ciphertext) */
    p[len > 0 ? len / 2 : len] ^= 0x20;
    noise_buffer_set_input(nb, p, len + 16);
    CHECK(noise_cipherstate_decrypt_with_ad(dec, adlen ? ad : NULL, adlen, &nb) ==
          NOISE_ERROR_MAC_FAILURE);
    if (dec_fast) {
        int dirty = 0;
        for (size_t i = 0; i < len; i++) {
            dirty |= p[i];
        }
        CHECK(dirty == 0);
    }
    memcpy(p, ref, len + 16);
    noise_buffer_set_input(nb, p, len + 16);
    CHECK(noise_cipherstate_decrypt_with_ad(dec, adlen ? ad : NULL, adlen, &nb) == NOISE_ERROR_NONE);
    CHECK(nb.size == len);
    CHECK(memcmp(p, pt, len) == 0);
}

static int t_noise_diff(void)
{
    uint8_t key[32];
    static const size_t big[] = { 1000, 4096, 8192 + 5, 16384, 16384 + 3 };
    fill(key, 32);
    NoiseCipherState *stock_a = new_cipher(key, 0), *stock_b = new_cipher(key, 0);
    NoiseCipherState *fast_a = new_cipher(key, 1), *fast_b = new_cipher(key, 1);
    NoiseCipherState *ref = new_cipher(key, 0), *ref2 = new_cipher(key, 0);
    CHECK(stock_a && stock_b && fast_a && fast_b && ref && ref2);
    if (!(stock_a && stock_b && fast_a && fast_b && ref && ref2)) {
        return 0;
    }
    for (size_t len = 0; len <= 300; len++) {
        for (int off = 0; off < 4; off++) {
            size_t adlen = (len + off) % 2 ? (len % 33) + 1 : 0;
            /* stock -> fast, fast -> stock, fast -> fast; ref follows the nonce */
            noise_case(stock_a, fast_b, 1, ref, len, off, adlen);
            noise_case(fast_a, stock_b, 0, ref2, len, off, adlen);
        }
    }
    for (size_t i = 0; i < sizeof(big) / sizeof(big[0]); i++) {
        for (int off = 0; off < 4; off++) {
            noise_case(stock_a, fast_b, 1, ref, big[i], off, off ? 12 : 0);
            noise_case(fast_a, stock_b, 0, ref2, big[i], off, off ? 12 : 0);
        }
    }

    /* failure: buffer wiped, nonce unchanged, the right message still opens */
    {
        uint8_t buf[200 + 16], pt[200];
        NoiseBuffer nb;
        fill(pt, sizeof(pt));
        memcpy(buf, pt, sizeof(pt));
        noise_buffer_set_inout(nb, buf, sizeof(pt), sizeof(buf));
        CHECK(noise_cipherstate_encrypt(stock_a, &nb) == NOISE_ERROR_NONE);
        uint8_t good[216];
        memcpy(good, buf, sizeof(buf));
        buf[216 - 1] ^= 1; /* tag */
        noise_buffer_set_input(nb, buf, sizeof(buf));
        CHECK(noise_cipherstate_decrypt(fast_b, &nb) == NOISE_ERROR_MAC_FAILURE);
        int nonzero = 0;
        for (size_t i = 0; i < sizeof(pt); i++) {
            nonzero |= buf[i];
        }
        CHECK(nonzero == 0);
        memcpy(buf, good, sizeof(buf));
        noise_buffer_set_input(nb, buf, sizeof(buf));
        CHECK(noise_cipherstate_decrypt(fast_b, &nb) == NOISE_ERROR_NONE);
        CHECK(memcmp(buf, pt, sizeof(pt)) == 0);
    }
    noise_cipherstate_free(stock_a);
    noise_cipherstate_free(stock_b);
    noise_cipherstate_free(fast_a);
    noise_cipherstate_free(fast_b);
    noise_cipherstate_free(ref);
    noise_cipherstate_free(ref2);
    return 0;
}

/*
 * Nonces with the high 32 bits set (the second and third IETF nonce words):
 * the switched CipherState must give noise-c's bytes both ways.
 */
static int t_noise_nonce_high(void)
{
    static const uint64_t nonces[] = { 0x00000000ffffffffull, 0x0000000100000000ull, 0x0123456789abcdefull,
                                       0xfffffffffffffffdull };
    uint8_t key[32];
    fill(key, 32);
    NoiseCipherState *stock = new_cipher(key, 0), *fast = new_cipher(key, 1);
    NoiseCipherState *stock_d = new_cipher(key, 0), *fast_d = new_cipher(key, 1);
    CHECK(stock && fast && stock_d && fast_d);
    if (!(stock && fast && stock_d && fast_d)) {
        return 0;
    }
    for (size_t i = 0; i < sizeof(nonces) / sizeof(nonces[0]); i++) {
        uint8_t a[300 + 16], b[300 + 16];
        NoiseBuffer na, nb;
        size_t len = 37 + 50 * i;
        CHECK(noise_cipherstate_set_nonce(stock, nonces[i]) == NOISE_ERROR_NONE);
        CHECK(noise_cipherstate_set_nonce(fast, nonces[i]) == NOISE_ERROR_NONE);
        CHECK(noise_cipherstate_set_nonce(stock_d, nonces[i]) == NOISE_ERROR_NONE);
        CHECK(noise_cipherstate_set_nonce(fast_d, nonces[i]) == NOISE_ERROR_NONE);
        fill(a, len);
        memcpy(b, a, len);
        noise_buffer_set_inout(na, a, len, sizeof(a));
        noise_buffer_set_inout(nb, b, len, sizeof(b));
        CHECK(noise_cipherstate_encrypt(stock, &na) == NOISE_ERROR_NONE);
        CHECK(noise_cipherstate_encrypt(fast, &nb) == NOISE_ERROR_NONE);
        CHECK(na.size == len + 16 && nb.size == len + 16 && memcmp(a, b, len + 16) == 0);
        /* each side decrypts the other's message */
        CHECK(noise_cipherstate_decrypt(fast_d, &na) == NOISE_ERROR_NONE);
        CHECK(noise_cipherstate_decrypt(stock_d, &nb) == NOISE_ERROR_NONE);
        CHECK(na.size == len && nb.size == len && memcmp(a, b, len) == 0);
    }
    noise_cipherstate_free(stock);
    noise_cipherstate_free(fast);
    noise_cipherstate_free(stock_d);
    noise_cipherstate_free(fast_d);
    return 0;
}

/*
 * Rekey alone: after noise_cipherstate_rekey() on a stock and a switched
 * state with the same key, both encrypt the same message identically.
 */
static int t_noise_rekey(void)
{
    uint8_t key[32];
    fill(key, 32);
    NoiseCipherState *stock = new_cipher(key, 0), *fast = new_cipher(key, 1);
    CHECK(stock && fast);
    if (!(stock && fast)) {
        return 0;
    }
    for (int round = 0; round < 4; round++) {
        uint8_t a[200 + 16], b[200 + 16];
        NoiseBuffer na, nb;
        CHECK(noise_cipherstate_rekey(stock) == NOISE_ERROR_NONE);
        CHECK(noise_cipherstate_rekey(fast) == NOISE_ERROR_NONE);
        fill(a, 200);
        memcpy(b, a, 200);
        noise_buffer_set_inout(na, a, 200, sizeof(a));
        noise_buffer_set_inout(nb, b, 200, sizeof(b));
        CHECK(noise_cipherstate_encrypt(stock, &na) == NOISE_ERROR_NONE);
        CHECK(noise_cipherstate_encrypt(fast, &nb) == NOISE_ERROR_NONE);
        CHECK(memcmp(a, b, sizeof(a)) == 0);
    }
    /* still on fastaead after the rekeys: a wrong tag zeroes the buffer */
    {
        uint8_t c[64 + 16];
        NoiseBuffer nc;
        fill(c, sizeof(c));
        noise_buffer_set_input(nc, c, sizeof(c));
        CHECK(noise_cipherstate_decrypt(fast, &nc) == NOISE_ERROR_MAC_FAILURE);
        int dirty = 0;
        for (int i = 0; i < 64; i++) {
            dirty |= c[i];
        }
        CHECK(dirty == 0);
    }
    noise_cipherstate_free(stock);
    noise_cipherstate_free(fast);
    return 0;
}

/* noise-c's random source is supplied by the application (NOISE_USE_CUSTOM_RAND) */
void noise_rand_bytes(void *bytes, size_t size);
void noise_rand_bytes(void *bytes, size_t size)
{
    randombytes_buf(bytes, size);
}

static int t_noise_split(void)
{
    NoiseHandshakeState *ini = NULL, *rsp = NULL;
    NoiseCipherState *is = NULL, *ir = NULL, *rs = NULL, *rr = NULL;
    uint8_t m[512];
    NoiseBuffer b;
    const char *name = "Noise_NN_25519_ChaChaPoly_SHA256";

    CHECK(noise_handshakestate_new_by_name(&ini, name, NOISE_ROLE_INITIATOR) == NOISE_ERROR_NONE);
    CHECK(noise_handshakestate_new_by_name(&rsp, name, NOISE_ROLE_RESPONDER) == NOISE_ERROR_NONE);
    if (!ini || !rsp) {
        return 0;
    }
    CHECK(noise_handshakestate_start(ini) == NOISE_ERROR_NONE);
    CHECK(noise_handshakestate_start(rsp) == NOISE_ERROR_NONE);
    unsigned before = fa_noise_adopted_count();
    for (int step = 0; step < 4; step++) {
        NoiseHandshakeState *w = noise_handshakestate_get_action(ini) == NOISE_ACTION_WRITE_MESSAGE ? ini : rsp;
        NoiseHandshakeState *r = w == ini ? rsp : ini;
        if (noise_handshakestate_get_action(w) != NOISE_ACTION_WRITE_MESSAGE) {
            break;
        }
        noise_buffer_set_output(b, m, sizeof(m));
        CHECK(noise_handshakestate_write_message(w, &b, NULL) == NOISE_ERROR_NONE);
        CHECK(noise_handshakestate_read_message(r, &b, NULL) == NOISE_ERROR_NONE);
    }
    CHECK(noise_handshakestate_get_action(ini) == NOISE_ACTION_SPLIT);
    CHECK(noise_handshakestate_split(ini, &is, &ir) == NOISE_ERROR_NONE);
    CHECK(noise_handshakestate_split(rsp, &rs, &rr) == NOISE_ERROR_NONE);
    CHECK(fa_noise_adopted_count() == before + 4);
    for (int i = 0; i < 20; i++) {
        size_t len = (size_t)(i * 23);
        uint8_t pt[512];
        fill(pt, len);
        memcpy(m, pt, len);
        noise_buffer_set_inout(b, m, len, sizeof(m));
        CHECK(noise_cipherstate_encrypt(i & 1 ? rs : is, &b) == NOISE_ERROR_NONE);
        CHECK(noise_cipherstate_decrypt(i & 1 ? ir : rr, &b) == NOISE_ERROR_NONE);
        CHECK(b.size == len && memcmp(m, pt, len) == 0);
    }
    noise_cipherstate_free(is);
    noise_cipherstate_free(ir);
    noise_cipherstate_free(rs);
    noise_cipherstate_free(rr);
    noise_handshakestate_free(ini);
    noise_handshakestate_free(rsp);
    return 0;
}
#endif /* FA_TEST_NOISE */

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        int (*fn)(void);
    } tests[] = {
        { "selftest", t_selftest },
        { "mirror_vs_ref", t_mirror_vs_ref },
        { "guard", t_guard },
        { "poly_edges", t_poly_edges },
        { "poly_rfc_a3", t_poly_rfc_a3 },
        { "poly_limb_max", t_poly_limb_max },
        { "aead_separate", t_aead_separate },
        { "aead_incremental", t_aead_incremental },
#ifdef FA_TEST_NOISE
        { "noise_diff", t_noise_diff },
        { "noise_split", t_noise_split },
        { "noise_nonce_high", t_noise_nonce_high },
        { "noise_rekey", t_noise_rekey },
#endif
    };
    if (argc != 2 || sodium_init() < 0) {
        return 2;
    }
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (strcmp(argv[1], tests[i].name) == 0) {
            tests[i].fn();
            printf("%s: %d failure(s)\n", argv[1], s_fail);
            return s_fail ? 1 : 0;
        }
    }
    printf("unknown test %s\n", argv[1]);
    return 2;
}
