/*
 * Sample conversions of the audio pipe's writer (internal to audio_pipe.c;
 * a header so that the host tests and benchmarks run the same code).
 *
 * Each converts `samples` samples of one source format into the pipe's
 * sample format at `o`, which is the ring itself: the writer converts
 * straight into the ring, without a staging buffer and a second copy.
 * Where the source is 4-byte aligned the samples are taken a word at a
 * time: four packed 24-bit samples from three words, two 16-bit samples
 * from one. Up to three samples of a misaligned source are taken singly
 * first (a packed sample is three bytes, so the source reaches a word
 * boundary within four samples); the result is the same for any alignment.
 * No library call per sample: a two-byte memcpy() is not always expanded
 * inline (it was a call per sample where the external RAM cache workaround
 * is on).
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "audio_pipe_conv.h assumes a little-endian target"
#endif

typedef uint32_t __attribute__((may_alias, aligned(4))) ap_word_t;

static inline uint32_t ap_load_word(const uint8_t *p)
{
    return *(const ap_word_t *)(const void *)p;
}

/* One packed little-endian 24-bit sample, sign-extended. */
static inline int32_t ap_s24_packed(const uint8_t *b)
{
    return (int32_t)((uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)(int8_t)b[2] << 16));
}

/* One little-endian 16-bit sample. */
static inline int32_t ap_s16_le(const uint8_t *b)
{
    return (int32_t)(int16_t)((uint32_t)b[0] | ((uint32_t)b[1] << 8));
}

/* 24 -> 16 bits: nearest value, saturated at the top (same rule as the codec's reduction). */
static inline int16_t ap_s24_to_s16(int32_t v)
{
    v = (v + 128) >> 8;
    return (int16_t)(v > INT16_MAX ? INT16_MAX : v);
}

/* Packed 24-bit -> int32_t holding the 24-bit value. */
static inline void ap_conv_s24p_s32(int32_t *o, const uint8_t *in, size_t samples)
{
    while (samples > 0 && ((uintptr_t)in & 3u) != 0) {
        *o++ = ap_s24_packed(in);
        in += 3;
        samples--;
    }
    for (size_t q = samples / 4; q > 0; q--) {
        const uint32_t w0 = ap_load_word(in);
        const uint32_t w1 = ap_load_word(in + 4);
        const uint32_t w2 = ap_load_word(in + 8);
        o[0] = (int32_t)(w0 << 8) >> 8;
        o[1] = ((int32_t)(w1 << 16) >> 8) | (int32_t)(w0 >> 24);
        o[2] = ((int32_t)(w2 << 24) >> 8) | (int32_t)(w1 >> 16);
        o[3] = (int32_t)w2 >> 8;
        o += 4;
        in += 12;
    }
    for (samples &= 3u; samples > 0; samples--) {
        *o++ = ap_s24_packed(in);
        in += 3;
    }
}

/* 16-bit -> int32_t holding the value times 2^8. */
static inline void ap_conv_s16_s32(int32_t *o, const uint8_t *in, size_t samples)
{
    if (samples > 0 && ((uintptr_t)in & 3u) != 0) {
        /* 16-bit samples are 2-byte aligned at least in practice; any
         * other start is handled sample by sample below */
        if (((uintptr_t)in & 1u) == 0) {
            *o++ = ap_s16_le(in) * 256;
            in += 2;
            samples--;
        } else {
            for (; samples > 0; samples--) {
                *o++ = ap_s16_le(in) * 256;
                in += 2;
            }
            return;
        }
    }
    for (size_t q = samples / 2; q > 0; q--) {
        const uint32_t w = ap_load_word(in);
        o[0] = (int32_t)(w << 16) >> 8;
        o[1] = (int32_t)(w & 0xFFFF0000u) >> 8;
        o += 2;
        in += 4;
    }
    if (samples & 1u) {
        *o = ap_s16_le(in) * 256;
    }
}

/* Packed 24-bit -> 16-bit. */
static inline void ap_conv_s24p_s16(int16_t *o, const uint8_t *in, size_t samples)
{
    while (samples > 0 && ((uintptr_t)in & 3u) != 0) {
        *o++ = ap_s24_to_s16(ap_s24_packed(in));
        in += 3;
        samples--;
    }
    for (size_t q = samples / 4; q > 0; q--) {
        const uint32_t w0 = ap_load_word(in);
        const uint32_t w1 = ap_load_word(in + 4);
        const uint32_t w2 = ap_load_word(in + 8);
        o[0] = ap_s24_to_s16((int32_t)(w0 << 8) >> 8);
        o[1] = ap_s24_to_s16(((int32_t)(w1 << 16) >> 8) | (int32_t)(w0 >> 24));
        o[2] = ap_s24_to_s16(((int32_t)(w2 << 24) >> 8) | (int32_t)(w1 >> 16));
        o[3] = ap_s24_to_s16((int32_t)w2 >> 8);
        o += 4;
        in += 12;
    }
    for (samples &= 3u; samples > 0; samples--) {
        *o++ = ap_s24_to_s16(ap_s24_packed(in));
        in += 3;
    }
}

/* int32_t holding a 24-bit value -> 16-bit. */
static inline void ap_conv_s32_s16(int16_t *o, const uint8_t *in, size_t samples)
{
    if (((uintptr_t)in & 3u) == 0) {
        for (size_t i = 0; i < samples; i++) {
            o[i] = ap_s24_to_s16((int32_t)ap_load_word(in + 4 * i));
        }
        return;
    }
    for (size_t i = 0; i < samples; i++) {
        const uint8_t *b = in + 4 * i;
        o[i] = ap_s24_to_s16(
            (int32_t)((uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24)));
    }
}
