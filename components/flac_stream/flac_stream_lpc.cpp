/*
 * Prediction restore for the streaming decoder.
 *
 * micro_flac::restore_lpc() works in place on "history followed by
 * residuals", which is what each window of the streaming decoder holds, so
 * it is called per window unchanged: the decoder gets the library's
 * arithmetic (its 32/64-bit choice and its Xtensa assembly) without a copy.
 * lpc.h is one of the library's internal headers (src/); the build adds
 * that directory for this file only.
 *
 * Where the library needs its 64-bit arithmetic (24-bit audio: the sample
 * width times the coefficient sum exceeds 31 bits), the restore here uses
 * a split form instead, exact under bounds that are checked per call and
 * per sample; whatever is outside them goes to the library.
 *
 * The split form. A prediction is S = sum c[j] * s[j] over the order's
 * samples, and the library's result is (int32_t)(S >> k) for the shift k
 * (S is exact in 64 bits: |S| < 2^31 * 2^15 * 32). Write each sample as
 *
 *     s = 2^15 * h + l,   h = s >> 15 (arithmetic),   0 <= l < 2^15,
 *
 * which holds for every int32_t s. Then S = 2^15 * A + B with
 * A = sum c[j] * h[j] and B = sum c[j] * l[j]. When every h[j] fits in 16
 * bits (-2^30 <= s[j] < 2^30) and the order is at most 16, both sums are
 * below 16 * 2^15 * 2^15 = 2^34 in magnitude, so they are exact in the
 * MAC16 unit's 40-bit accumulator (and in the int64_t of the portable form).
 * For 0 <= k <= 15, 2^15 * A is a multiple of 2^k, so
 *
 *     floor(S / 2^k) = 2^(15 - k) * A + floor(B / 2^k)
 *
 * exactly, and modulo 2^32 (the library's truncation to int32_t) each term
 * may be taken modulo 2^32 on its own: the low 32 bits of A times
 * 2^(15 - k), plus bits k..k+31 of B. The sample is the residual plus that
 * prediction, wrapping as in the library. So the result equals the
 * library's for any coefficients and residuals, provided
 *
 *     1 <= order <= 16,  0 <= k <= 15,  and every sample the prediction
 *     reads lies in [-2^30, 2^30)
 *
 * (a valid stream of up to 25-bit samples always meets the last; a damaged
 * one may not). The first two are checked per call, the last for the
 * history at the start of the call and for every sample as it is restored;
 * at the first sample outside, the rest of the call goes to the library.
 *
 * The samples are kept in a second array, each as one word: h in the top
 * half, l in the bottom 15 bits, the form the MAC16 unit multiplies half by
 * half (flac_stream_lpc_xtensa.S); the portable form below uses the same
 * words, so the host tests run the arithmetic the device runs.
 */

#include "flac_stream_priv.h"

#include <cstdlib>

#include "lpc.h"
#if defined(__XTENSA__)
#include <xtensa/config/core-isa.h>
#endif
#if defined(ESP_PLATFORM)
#include "sdkconfig.h"
#endif
/* The MAC16 form is hand-written assembly without the memory barriers that
 * chips needing the external RAM cache workaround require around stores to
 * external RAM. It stores only into the two arrays it is given (the samples
 * and their split words); where the workaround is on it runs when both lie
 * in internal RAM, which the barriers do not concern, and the portable form,
 * which the compiler builds with them, takes the call otherwise. Without
 * that, every sample of a 24-bit stream went through the portable form with
 * a barrier after each store, the slowest part of the decode on those chips. */
#if defined(__XTENSA__) && XCHAL_HAVE_MAC16
#define FLAC_STREAM_LPC_MAC16 1
#else
#define FLAC_STREAM_LPC_MAC16 0
#endif
#if FLAC_STREAM_LPC_MAC16 && defined(CONFIG_SPIRAM_CACHE_WORKAROUND) && CONFIG_SPIRAM_CACHE_WORKAROUND
#include "esp_memory_utils.h"
#define FLAC_STREAM_LPC_MAC16_CHECK 1
#else
#define FLAC_STREAM_LPC_MAC16_CHECK 0
#endif

namespace {

/* The library takes its 32-bit arithmetic when the sample width times the
 * coefficient sum fits 31 bits (micro-flac src/lpc.cpp, can_use_lpc_32bit()
 * adds a second test on the shifted sum, which this one implies for the
 * split form's purpose: below it the library's own path is used). */
bool library_fast(uint32_t bps, const int16_t *coefs, uint32_t order)
{
    uint64_t sum = 0;
    for (uint32_t i = 0; i < order; i++) {
        sum += (uint64_t)std::abs((int32_t)coefs[i]);
    }
    return bps <= 32 && (sum << (bps - 1)) <= (uint64_t)INT32_MAX;
}

inline bool in_range(int32_t s)
{
    return (uint32_t)((s >> 30) + 1) < 2u;
}

inline uint32_t pack_word(int32_t s)
{
    return (((uint32_t)s << 1) & 0xFFFF0000u) | ((uint32_t)s & 0x7FFFu);
}

}  // namespace

#if FLAC_STREAM_LPC_MAC16
extern "C" int32_t *flac_stream_lpc_split_asm(uint32_t *pk, int32_t *out, uint32_t count, const uint32_t *pairs,
                                              uint32_t order, uint32_t shift);
#endif

/* The split form over buf[order .. n): returns the number of samples
 * restored (n - order unless a sample fell outside the range). */
extern "C" size_t flac_stream_lpc_split(int32_t *buf, size_t n, const int16_t *coefs, uint32_t order, int32_t shift,
                                        uint32_t *pk)
{
    for (uint32_t j = 0; j < order; j++) {
        if (!in_range(buf[j])) {
            return 0;
        }
        pk[j] = pack_word(buf[j]);
    }
    const size_t count = n - order;
#if FLAC_STREAM_LPC_MAC16
#if FLAC_STREAM_LPC_MAC16_CHECK
    if (!esp_ptr_external_ram(buf) && !esp_ptr_external_ram(buf + n - 1) && !esp_ptr_external_ram(pk) &&
        !esp_ptr_external_ram(pk + n - 1))
#endif
    {
        uint32_t pairs[8];
        for (uint32_t j = 0; j < 8; j++) {
            const uint32_t lo = 2 * j < order ? (uint16_t)coefs[2 * j] : 0u;
            const uint32_t hi = 2 * j + 1 < order ? (uint16_t)coefs[2 * j + 1] : 0u;
            pairs[j] = lo | (hi << 16);
        }
        int32_t *end = flac_stream_lpc_split_asm(pk, buf + order, (uint32_t)count, pairs, order, (uint32_t)shift);
        return (size_t)(end - (buf + order));
    }
#endif
#if !FLAC_STREAM_LPC_MAC16 || FLAC_STREAM_LPC_MAC16_CHECK
    const uint32_t mul = 1u << (15 - shift);
    for (size_t i = 0; i < count; i++) {
        int64_t a = 0, b = 0;
        for (uint32_t j = 0; j < order; j++) {
            const uint32_t w = pk[i + j];
            a += (int64_t)coefs[j] * (int16_t)(w >> 16);
            b += (int64_t)coefs[j] * (int32_t)(w & 0x7FFFu);
        }
        const uint32_t pred = (uint32_t)a * mul + (uint32_t)(b >> shift);
        const int32_t s = (int32_t)((uint32_t)buf[order + i] + pred);
        buf[order + i] = s;
        if (!in_range(s)) {
            return i + 1;
        }
        pk[order + i] = pack_word(s);
    }
    return count;
#endif
}

extern "C" void flac_stream_restore32(int32_t *buf, size_t n, uint32_t bps, const int16_t *coefs, uint32_t order,
                                      int32_t shift, uint32_t *pk)
{
    if (pk != nullptr && order >= 1 && order <= 16 && shift >= 0 && shift <= 15 && n > order &&
        !library_fast(bps, coefs, order)) {
        const size_t done = flac_stream_lpc_split(buf, n, coefs, order, shift, pk);
        if (done == n - order) {
            return;
        }
        // the rest from the first sample the split form could not take, its history included
        buf += done;
        n -= done;
    }
    micro_flac::restore_lpc(buf, n, bps, coefs, order, shift);
}

extern "C" void flac_stream_restore64(int64_t *buf, size_t n, uint32_t bps, const int16_t *coefs, uint32_t order,
                                      int32_t shift, uint32_t *pk)
{
    (void)pk;
    micro_flac::restore_lpc(buf, n, bps, coefs, order, shift);
}
