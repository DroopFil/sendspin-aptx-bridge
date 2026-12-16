/*
 * The AAC encoder's internal block: everything an open encoder keeps in
 * internal RAM at the default placement (its structure, the helper task's
 * control block, semaphores and stack, the library's handle and the inside
 * part of its working arrays, class W), taken from the internal heap as
 * one block at the encoder's open and freed at its close, so nothing is
 * held while AAC is not in use and the encoder never leaves more than one
 * hole behind. One user at a time; bt_source closes the old encoder before
 * it opens the new one. An image without AAC has none (codec_area_bytes()
 * is 0).
 *
 * The LDAC encoder keeps its memory in a block of its own (codec_ldac.c).
 */

#ifndef CODEC_AREA_H
#define CODEC_AREA_H

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#include "codec.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CODEC_AAC_ENABLED

/* Octets of the area in this image; 0 when it has none. */
size_t codec_area_bytes(void);

/*
 * Allocates the area for one encoder from the internal heap: its start
 * (8-octet aligned) and *bytes, or NULL when the image has none, the block
 * cannot be had, or another encoder holds it (an error of the caller's
 * order: logged on the target).
 */
void *codec_area_take(size_t *bytes);

/* Frees the area (the encoder that took it has closed). NULL: nothing. */
void codec_area_give(void *area);

/* Whether an encoder holds the area now. */
bool codec_area_busy(void);

#else

/* No area in an image without AAC: nothing of it is linked. */
static inline size_t codec_area_bytes(void)
{
    return 0;
}
static inline void *codec_area_take(size_t *bytes)
{
    (void)bytes;
    return NULL;
}
static inline void codec_area_give(void *area)
{
    (void)area;
}
static inline bool codec_area_busy(void)
{
    return false;
}

#endif

#ifdef __cplusplus
}
#endif

#endif
