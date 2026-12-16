/*
 * Poly1305 (RFC 8439 section 2.5) for 32-bit cores with a 32x32 multiply
 * that gives the low word (MULL) and the high word (MULUH) as separate
 * instructions, and no carry flag (Xtensa LX6).
 *
 * The usual 32-bit form (26-bit limbs, "donna") sums 64-bit products; on a
 * core without a carry flag the compiler turns every 64-bit addition into a
 * compare-and-branch on the carry, which costs instructions and makes the
 * timing depend on the data. Here each r limb is stored shifted left by 6
 * (it stays below 2^32 because r limbs are below 2^26), so for a product
 * h * r:
 *
 *   (h * (r << 6) mod 2^32) >> 6   = h * r mod 2^26   (MULL, SRLI)
 *   high word of h * (r << 6)      = h * r >> 26      (MULUH)
 *
 * Each column of the product is kept as two 32-bit sums, the low parts L and
 * the high parts H (value L + 2^26 H). With h limbs below 2^27 (a reduced
 * limb plus a message limb) and r limbs below 2^26, a column has at most 21
 * low parts below 2^26 (counting the factor 5 of the wrapped terms) and 21
 * high parts below 2^27, so L < 2^30.4 and H < 2^31.4: no sum wraps, and the
 * carry chain is 32-bit shifts and masks only. No branch depends on data.
 */
#include <string.h>

#include "fastaead.h"
#include "fa_internal.h"

#define M26 0x3ffffffu

static inline uint32_t mulhi(uint32_t a, uint32_t b)
{
    return (uint32_t)(((uint64_t)a * b) >> 32);
}

void fa_poly1305_init(fa_poly1305_state *st, const uint8_t key[32])
{
    st->r[0] = (fa_load32_le(key + 0) & 0x3ffffffu) << 6;
    st->r[1] = ((fa_load32_le(key + 3) >> 2) & 0x3ffff03u) << 6;
    st->r[2] = ((fa_load32_le(key + 6) >> 4) & 0x3ffc0ffu) << 6;
    st->r[3] = ((fa_load32_le(key + 9) >> 6) & 0x3f03fffu) << 6;
    st->r[4] = ((fa_load32_le(key + 12) >> 8) & 0x00fffffu) << 6;
    for (int i = 0; i < 5; i++) {
        st->h[i] = 0;
    }
    for (int i = 0; i < 4; i++) {
        st->pad[i] = fa_load32_le(key + 16 + 4 * i);
    }
}

/* Low and high part of h * r (r pre-shifted). */
#define PL(h, r) (((uint32_t)((h) * (r))) >> 6)
#define PH(h, r) mulhi((h), (r))

void fa_poly1305_blocks(fa_poly1305_state *st, const uint8_t *in, size_t nblocks, uint32_t hibit)
{
    const uint32_t r0 = st->r[0], r1 = st->r[1], r2 = st->r[2], r3 = st->r[3], r4 = st->r[4];
    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];

    while (nblocks--) {
        const uint32_t m0 = fa_load32_aligned(in);
        const uint32_t m1 = fa_load32_aligned(in + 4);
        const uint32_t m2 = fa_load32_aligned(in + 8);
        const uint32_t m3 = fa_load32_aligned(in + 12);
        uint32_t l0, l1, l2, l3, l4, g0, g1, g2, g3, g4, lb, hb, c;


        h0 += m0 & M26;
        h1 += ((m0 >> 26) | (m1 << 6)) & M26;
        h2 += ((m1 >> 20) | (m2 << 12)) & M26;
        h3 += ((m2 >> 14) | (m3 << 18)) & M26;
        h4 += (m3 >> 8) | hibit;

        /*
         * Column k: L = direct low parts + 5 * wrapped low parts, H likewise;
         * each column is carried into the next as soon as it is complete,
         * which keeps few sums alive at a time. The carry c out of a column
         * is below 2^32; it enters the next column split, its low 26 bits
         * into L and the rest into H, so neither sum wraps.
         */
        lb = PL(h1, r4) + PL(h2, r3) + PL(h3, r2) + PL(h4, r1);
        hb = PH(h1, r4) + PH(h2, r3) + PH(h3, r2) + PH(h4, r1);
        l0 = PL(h0, r0) + lb * 5;
        g0 = PH(h0, r0) + hb * 5;
        c = (l0 >> 26) + g0;
        l0 &= M26;

        lb = PL(h2, r4) + PL(h3, r3) + PL(h4, r2);
        hb = PH(h2, r4) + PH(h3, r3) + PH(h4, r2);
        l1 = PL(h0, r1) + PL(h1, r0) + lb * 5 + (c & M26);
        g1 = PH(h0, r1) + PH(h1, r0) + hb * 5 + (c >> 26);
        c = (l1 >> 26) + g1;
        l1 &= M26;

        lb = PL(h3, r4) + PL(h4, r3);
        hb = PH(h3, r4) + PH(h4, r3);
        l2 = PL(h0, r2) + PL(h1, r1) + PL(h2, r0) + lb * 5 + (c & M26);
        g2 = PH(h0, r2) + PH(h1, r1) + PH(h2, r0) + hb * 5 + (c >> 26);
        c = (l2 >> 26) + g2;
        l2 &= M26;

        l3 = PL(h0, r3) + PL(h1, r2) + PL(h2, r1) + PL(h3, r0) + PL(h4, r4) * 5 + (c & M26);
        g3 = PH(h0, r3) + PH(h1, r2) + PH(h2, r1) + PH(h3, r0) + PH(h4, r4) * 5 + (c >> 26);
        c = (l3 >> 26) + g3;
        l3 &= M26;

        l4 = PL(h0, r4) + PL(h1, r3) + PL(h2, r2) + PL(h3, r1) + PL(h4, r0) + (c & M26);
        g4 = PH(h0, r4) + PH(h1, r3) + PH(h2, r2) + PH(h3, r1) + PH(h4, r0) + (c >> 26);
        c = (l4 >> 26) + g4; /* column 4 has no factor 5: c < 2^29.5 */
        h4 = l4 & M26;
        h3 = l3;
        h2 = l2;
        l0 += c * 5;
        h1 = l1 + (l0 >> 26);
        h0 = l0 & M26;

        in += 16;
    }
    st->h[0] = h0;
    st->h[1] = h1;
    st->h[2] = h2;
    st->h[3] = h3;
    st->h[4] = h4;
}

void fa_poly1305_finish(fa_poly1305_state *st, uint8_t mac[16])
{
    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];
    uint32_t g0, g1, g2, g3, g4, c, mask;
    uint32_t p0, p1, p2, p3, p4;

    /* full carry */
    c = h1 >> 26;
    h1 &= M26;
    h2 += c;
    c = h2 >> 26;
    h2 &= M26;
    h3 += c;
    c = h3 >> 26;
    h3 &= M26;
    h4 += c;
    c = h4 >> 26;
    h4 &= M26;
    h0 += c * 5;
    c = h0 >> 26;
    h0 &= M26;
    h1 += c;

    /* g = h + 5 - 2^130; take g when it is not negative */
    g0 = h0 + 5;
    c = g0 >> 26;
    g0 &= M26;
    g1 = h1 + c;
    c = g1 >> 26;
    g1 &= M26;
    g2 = h2 + c;
    c = g2 >> 26;
    g2 &= M26;
    g3 = h3 + c;
    c = g3 >> 26;
    g3 &= M26;
    g4 = h4 + c - (1u << 26);

    mask = (g4 >> 31) - 1u; /* all ones when g4 >= 0 */
    h0 = (h0 & ~mask) | (g0 & mask);
    h1 = (h1 & ~mask) | (g1 & mask);
    h2 = (h2 & ~mask) | (g2 & mask);
    h3 = (h3 & ~mask) | (g3 & mask);
    h4 = (h4 & ~mask) | (g4 & mask);

    /* + s mod 2^128, in 26-bit limbs so the carries are shifts */
    p0 = st->pad[0] & M26;
    p1 = ((st->pad[0] >> 26) | (st->pad[1] << 6)) & M26;
    p2 = ((st->pad[1] >> 20) | (st->pad[2] << 12)) & M26;
    p3 = ((st->pad[2] >> 14) | (st->pad[3] << 18)) & M26;
    p4 = st->pad[3] >> 8;
    h0 += p0;
    c = h0 >> 26;
    h0 &= M26;
    h1 += p1 + c;
    c = h1 >> 26;
    h1 &= M26;
    h2 += p2 + c;
    c = h2 >> 26;
    h2 &= M26;
    h3 += p3 + c;
    c = h3 >> 26;
    h3 &= M26;
    h4 += p4 + c;

    fa_store32_le(mac + 0, h0 | (h1 << 26));
    fa_store32_le(mac + 4, (h1 >> 6) | (h2 << 20));
    fa_store32_le(mac + 8, (h2 >> 12) | (h3 << 14));
    fa_store32_le(mac + 12, (h3 >> 18) | (h4 << 8));

    fa_wipe(st, sizeof(*st));
}

void fa_poly1305(uint8_t mac[16], const uint8_t *m, size_t len, const uint8_t key[32])
{
    fa_poly1305_state st;
    FA_ALIGNED4 uint8_t tmp[16];

    fa_poly1305_init(&st, key);
    if (((uintptr_t)m & 3u) == 0) {
        fa_poly1305_blocks(&st, m, len / 16, FA_POLY1305_HIBIT_FULL);
        m += len & ~(size_t)15;
        len &= 15;
    }
    while (len >= 16) {
        memcpy(tmp, m, 16);
        fa_poly1305_blocks(&st, tmp, 1, FA_POLY1305_HIBIT_FULL);
        m += 16;
        len -= 16;
    }
    if (len > 0) {
        memcpy(tmp, m, len);
        tmp[len] = 1;
        memset(tmp + len + 1, 0, 15 - len);
        fa_poly1305_blocks(&st, tmp, 1, 0);
    }
    fa_poly1305_finish(&st, mac);
    fa_wipe(tmp, sizeof(tmp));
}
