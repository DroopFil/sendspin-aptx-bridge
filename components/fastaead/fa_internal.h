/* Shared helpers of the fastaead sources (not part of the API). */
#ifndef FA_INTERNAL_H
#define FA_INTERNAL_H

#include <stdint.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

/* The hand-written kernel has no memory barriers around its stores, which
 * chips needing the external RAM cache workaround require; there the C form
 * is used, which the compiler builds with them. */
#if defined(__XTENSA__) && !(defined(CONFIG_FASTAEAD_C_ONLY) && CONFIG_FASTAEAD_C_ONLY) && \
    !(defined(CONFIG_SPIRAM_CACHE_WORKAROUND) && CONFIG_SPIRAM_CACHE_WORKAROUND)
#define FA_HAVE_XTENSA_ASM 1
#else
#define FA_HAVE_XTENSA_ASM 0
#endif

/* Where the workaround is on, the kernel may still run under the guard of
 * fa_chacha_guard.h in a development image (CONFIG_FASTAEAD_XTENSA_REV1). */
#if defined(__XTENSA__) && !FA_HAVE_XTENSA_ASM && defined(CONFIG_FASTAEAD_XTENSA_REV1) && \
    CONFIG_FASTAEAD_XTENSA_REV1
#define FA_XTENSA_GUARDED 1
#else
#define FA_XTENSA_GUARDED 0
#endif

#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "fastaead assumes a little-endian target"
#endif

#define FA_ALIGNED4 __attribute__((aligned(4)))

/* Word access through a may_alias type: a plain 32-bit load or store. */
typedef uint32_t __attribute__((may_alias)) fa_u32_alias;

static inline uint32_t fa_load32_aligned(const uint8_t *p)
{
    return *(const fa_u32_alias *)(const void *)p;
}

static inline void fa_store32_aligned(uint8_t *p, uint32_t v)
{
    *(fa_u32_alias *)(void *)p = v;
}

static inline uint32_t fa_load32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void fa_store32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

#endif /* FA_INTERNAL_H */
