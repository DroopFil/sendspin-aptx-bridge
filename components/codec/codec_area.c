/*
 * The AAC encoder's work block; see include/codec_area.h.
 */

#include <stdint.h>
#include <stdlib.h>

#include "codec.h"
#include "codec_area.h"

/* Built only with CONFIG_CODEC_AAC (CMakeLists.txt); without it the header has inline stubs. */
#include "aac_enc.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
static const char *TAG = "codec_area";
#define area_alloc(bytes) heap_caps_aligned_alloc(8, (bytes), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#define area_free(p) heap_caps_free(p)
#define area_misuse() ESP_LOGE(TAG, "work area taken twice: an encoder was opened before the last one closed")
#else
#define area_alloc(bytes) aligned_alloc(8, (bytes))
#define area_free(p) free(p)
#define area_misuse() do { } while (0)
#endif

static void *s_area;   /* the block while an encoder holds it */

size_t codec_area_bytes(void)
{
    /* AAC's internal block at its default placement (codec_aac.c); the
     * rest of W and its tables stay outside unless asked for (then from
     * the heap). */
    return (codec_aac_area_need() + 7u) & ~(size_t)7u;
}

void *codec_area_take(size_t *bytes)
{
    size_t n = codec_area_bytes();
    if (n == 0) {
        return NULL;
    }
    if (s_area != NULL) {
        area_misuse();
        return NULL;
    }
    s_area = area_alloc(n);
    if (s_area != NULL && bytes != NULL) {
        *bytes = n;
    }
    return s_area;
}

void codec_area_give(void *area)
{
    if (area != NULL && area == s_area) {
        area_free(area);
        s_area = NULL;
    }
}

bool codec_area_busy(void)
{
    return s_area != NULL;
}
