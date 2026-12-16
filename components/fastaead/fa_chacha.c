/*
 * ChaCha20 (RFC 8439): state setup, the portable C block function, the C
 * mirror of the Xtensa kernel, and the any-length XOR on top of them.
 */
#include <string.h>

#include "fastaead.h"
#include "fa_internal.h"

#if FA_XTENSA_GUARDED
#include "esp_memory_utils.h"
#include "fa_chacha_guard.h"

static volatile bool s_kernel_on = true;
static uint32_t s_kernel_blocks, s_c_blocks;

/* External RAM, or the kernel switched off: either way the portable form.
 * Not inlined, so that the compiler does not take the question about a
 * buffer for a read of it. */
static __attribute__((noinline)) bool ext_ram(uintptr_t addr)
{
    return !s_kernel_on || esp_ptr_external_ram((const void *)addr);
}

void fa_chacha_rev1_set(bool kernel)
{
    s_kernel_on = kernel;
}

void fa_chacha_rev1_get(bool *kernel, uint32_t *kernel_blocks, uint32_t *c_blocks)
{
    *kernel = s_kernel_on;
    *kernel_blocks = s_kernel_blocks;
    *c_blocks = s_c_blocks;
}
#endif

static const uint32_t k_sigma[4] = { 0x61707865u, 0x3320646eu, 0x79622d32u, 0x6b206574u };

void fa_chacha20_init_words(uint32_t st[16], const uint32_t key[8], uint32_t counter,
                            uint32_t n0, uint32_t n1, uint32_t n2)
{
    st[0] = k_sigma[0];
    st[1] = k_sigma[1];
    st[2] = k_sigma[2];
    st[3] = k_sigma[3];
    for (int i = 0; i < 8; i++) {
        st[4 + i] = key[i];
    }
    st[12] = counter;
    st[13] = n0;
    st[14] = n1;
    st[15] = n2;
}

void fa_chacha20_init(uint32_t st[16], const uint8_t key[32], uint32_t counter,
                      const uint8_t nonce[12])
{
    uint32_t k[8];
    for (int i = 0; i < 8; i++) {
        k[i] = fa_load32_le(key + 4 * i);
    }
    fa_chacha20_init_words(st, k, counter, fa_load32_le(nonce), fa_load32_le(nonce + 4),
                           fa_load32_le(nonce + 8));
    fa_wipe(k, sizeof(k));
}

/* ---- portable C ---------------------------------------------------------- */

#define ROTL(v, n) (((v) << (n)) | ((v) >> (32 - (n))))
#define QR(a, b, c, d) \
    a += b; d ^= a; d = ROTL(d, 16); \
    c += d; b ^= c; b = ROTL(b, 12); \
    a += b; d ^= a; d = ROTL(d, 8); \
    c += d; b ^= c; b = ROTL(b, 7);

void fa_chacha20_blocks_ref(uint32_t st[16], uint8_t *out, const uint8_t *in, size_t nblocks)
{
    while (nblocks--) {
        uint32_t x[16];
        memcpy(x, st, sizeof(x));
        for (int i = 0; i < 10; i++) {
            QR(x[0], x[4], x[8], x[12])
            QR(x[1], x[5], x[9], x[13])
            QR(x[2], x[6], x[10], x[14])
            QR(x[3], x[7], x[11], x[15])
            QR(x[0], x[5], x[10], x[15])
            QR(x[1], x[6], x[11], x[12])
            QR(x[2], x[7], x[8], x[13])
            QR(x[3], x[4], x[9], x[14])
        }
        for (int i = 0; i < 16; i++) {
            fa_store32_aligned(out + 4 * i, (x[i] + st[i]) ^ fa_load32_aligned(in + 4 * i));
        }
        st[12]++;
        in += 64;
        out += 64;
    }
}

/* ---- C mirror of fa_chacha_xtensa.S -------------------------------------- */

/*
 * The double round is the same source as the kernel's (fa_chacha_dr.inc),
 * with every instruction rendered as one C statement on a variable named
 * after its register; SAR is a variable too. The block set-up and the final
 * addition follow the kernel step by step (fr[] is its stack frame).
 */
void fa_chacha20_blocks_mirror(uint32_t st[16], uint8_t *out, const uint8_t *in, size_t nblocks)
{
    uint32_t fr[22]; /* J[16], S8, S10, S12..S15 as in the kernel's frame */
    uint32_t a0, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15;
    uint32_t sar = 0;

    if (nblocks == 0) {
        return;
    }
    memcpy(fr, st, 64);
    while (nblocks--) {
#define X0 a2
#define X1 a3
#define X2 a4
#define X3 a5
#define X4 a6
#define X5 a7
#define X6 a8
#define X7 a9
#define X9 a14
#define X11 a15
#define X12 a10
#define X13 a11
#define X14 a12
#define X15 a13
#define RP a0
#define S8 16
#define S10 17
#define ADD(r, s, t) r = (uint32_t)(s + t);
#define XOR(r, s, t) r = s ^ t;
#define SSAI(n) sar = (n);
#define SRC(r, s, t) r = (uint32_t)(((((uint64_t)(s)) << 32) | (t)) >> sar);
#define LDS(r, slot) r = fr[slot];
#define STS(r, slot) fr[slot] = r;
        fr[S8] = fr[8];
        fr[S10] = fr[10];
        X0 = fr[0];
        X1 = fr[1];
        X2 = fr[2];
        X3 = fr[3];
        X4 = fr[4];
        X5 = fr[5];
        X6 = fr[6];
        X7 = fr[7];
        X9 = fr[9];
        X11 = fr[11];
        X12 = fr[12];
        X13 = fr[13];
        X14 = fr[14];
        X15 = fr[15];
        a0 = 0; /* the loop count register; LDS overwrites it first thing */
        for (int lc = 0; lc < 10; lc++) {
#include "fa_chacha_dr.inc"
        }
        fr[18] = X12;
        fr[19] = X13;
        fr[20] = X14;
        fr[21] = X15;
#define FIN(w, i) fa_store32_aligned(out + 4 * (i), (uint32_t)((w) + fr[i]) ^ fa_load32_aligned(in + 4 * (i)));
        FIN(X0, 0)
        FIN(X1, 1)
        FIN(X2, 2)
        FIN(X3, 3)
        FIN(X4, 4)
        FIN(X5, 5)
        FIN(X6, 6)
        FIN(X7, 7)
        FIN(fr[S8], 8)
        FIN(X9, 9)
        FIN(fr[S10], 10)
        FIN(X11, 11)
        FIN(fr[18], 12)
        FIN(fr[19], 13)
        FIN(fr[20], 14)
        FIN(fr[21], 15)
#undef FIN
        fr[12]++;
        in += 64;
        out += 64;
#undef X0
#undef X1
#undef X2
#undef X3
#undef X4
#undef X5
#undef X6
#undef X7
#undef X9
#undef X11
#undef X12
#undef X13
#undef X14
#undef X15
#undef RP
#undef S8
#undef S10
#undef ADD
#undef XOR
#undef SSAI
#undef SRC
#undef LDS
#undef STS
    }
    st[12] = fr[12];
    (void)a0;
    fa_wipe(fr, sizeof(fr));
}

/* ---- selection and any-length XOR ---------------------------------------- */

void fa_chacha20_blocks(uint32_t st[16], uint8_t *out, const uint8_t *in, size_t nblocks)
{
#if FA_HAVE_XTENSA_ASM
    fa_chacha20_blocks_xtensa(st, out, in, (uint32_t)nblocks);
#elif FA_XTENSA_GUARDED
    if (fa_chacha20_blocks_guarded(st, out, in, nblocks, fa_chacha20_blocks_xtensa, fa_chacha20_blocks_ref,
                                   ext_ram)) {
        s_kernel_blocks += (uint32_t)nblocks;
    } else {
        s_c_blocks += (uint32_t)nblocks;
    }
#elif defined(FA_HOST_MIRROR)
    fa_chacha20_blocks_mirror(st, out, in, nblocks);
#else
    fa_chacha20_blocks_ref(st, out, in, nblocks);
#endif
}

void fa_chacha20_xor(uint32_t st[16], uint8_t *out, const uint8_t *in, size_t len)
{
    FA_ALIGNED4 uint8_t tmp[64];

    if ((((uintptr_t)out | (uintptr_t)in) & 3u) == 0) {
        size_t n = len / 64;
        fa_chacha20_blocks(st, out, in, n);
        out += 64 * n;
        in += 64 * n;
        len -= 64 * n;
    }
    while (len > 0) {
        size_t r = len < 64 ? len : 64;
        memcpy(tmp, in, r);
        memset(tmp + r, 0, 64 - r);
        fa_chacha20_blocks(st, tmp, tmp, 1);
        memcpy(out, tmp, r);
        out += r;
        in += r;
        len -= r;
    }
    fa_wipe(tmp, sizeof(tmp));
}
