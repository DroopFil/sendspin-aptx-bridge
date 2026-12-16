/*
 * Guard of micro-flac's prediction restore assembly where the external RAM
 * cache workaround is on (header only: flac_stream_libguard.c on the
 * device, the host tests).
 *
 * micro-flac restores linear prediction in place with hand-written
 * assembly (restore_lpc_32bit_asm, restore_lpc_64bit_asm). Chips that need
 * the workaround rely on the compiler to order stores and loads on
 * external RAM, and the assembly never went through it; yet the library's
 * own block of samples can lie in external RAM (ss_decmem places it by the
 * internal heap), where such code can read or write stale samples. The
 * build wraps the two symbols (flac_stream_libguard.c): a call goes to the
 * assembly when the samples and the coefficients are both outside
 * external RAM (the only memory it reads or writes besides its code: it
 * keeps everything else in registers, and its stack frame is the bare
 * save area), and otherwise to the C forms below, which the compiler
 * builds with its workaround like the rest of the firmware. Buffers in
 * internal RAM, which is where the streaming decoder's windows are, keep
 * the speed of the assembly.
 *
 * The C forms compute what the library's portable forms compute
 * (micro-flac src/lpc.cpp, restore_lpc_32bit_order and
 * restore_lpc_64bit_order), and so what the assembly computes; the
 * wrap-around of the 32-bit sums is written out in unsigned arithmetic.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* True when p lies in external RAM. */
typedef bool (*fs_libguard_ext_fn)(const void *p);

/* The assembly's signature. */
typedef void (*fs_libguard_restore_fn)(int32_t *buf, size_t n, const int16_t *coefs, uint32_t order,
                                       int32_t shift);

/* The assembly may run: neither the samples nor the coefficients are in external RAM. */
static inline bool fs_libguard_asm_ok(const int32_t *buf, size_t n, const int16_t *coefs, uint32_t order,
                                      fs_libguard_ext_fn ext)
{
    if (n != 0 && (ext(buf) || ext(buf + n - 1))) {
        return false;
    }
    return order == 0 || (!ext(coefs) && !ext(coefs + order - 1));
}

/* The library's 32-bit restore: the sum wraps modulo 2^32. */
static inline void fs_libguard_restore32_c(int32_t *buf, size_t n, const int16_t *coefs, uint32_t order,
                                           int32_t shift)
{
    for (size_t i = 0; i + order < n; i++) {
        uint32_t sum = 0;
        for (uint32_t j = 0; j < order; j++) {
            sum += (uint32_t)buf[i + j] * (uint32_t)(int32_t)coefs[j];
        }
        buf[i + order] = (int32_t)((uint32_t)buf[i + order] + (uint32_t)((int32_t)sum >> shift));
    }
}

/* The library's 64-bit restore: an exact sum, the shifted result added modulo 2^32. */
static inline void fs_libguard_restore64_c(int32_t *buf, size_t n, const int16_t *coefs, uint32_t order,
                                           int32_t shift)
{
    for (size_t i = 0; i + order < n; i++) {
        int64_t sum = 0;
        for (uint32_t j = 0; j < order; j++) {
            sum += (int64_t)buf[i + j] * (int64_t)coefs[j];
        }
        buf[i + order] = (int32_t)((uint32_t)buf[i + order] + (uint32_t)(int32_t)(sum >> shift));
    }
}

/*
 * One guarded call: `fast` (the assembly) when its memory allows it, else
 * `safe` (the matching C form). Returns true when the assembly ran.
 */
static inline bool fs_libguard_restore(int32_t *buf, size_t n, const int16_t *coefs, uint32_t order,
                                       int32_t shift, fs_libguard_ext_fn ext, fs_libguard_restore_fn fast,
                                       fs_libguard_restore_fn safe)
{
    if (fs_libguard_asm_ok(buf, n, coefs, order, ext)) {
        fast(buf, n, coefs, order, shift);
        return true;
    }
    safe(buf, n, coefs, order, shift);
    return false;
}

#ifdef __cplusplus
}
#endif
