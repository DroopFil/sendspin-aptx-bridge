/*
 * Placement of the FLAC decoder's working memory (ss_decmem.h).
 *
 * Two allocation points are redirected here: micro-flac's FLAC_MALLOC,
 * which allocates the block of decoded samples (and a few small items), and
 * the library's output buffer (TransferBuffer::allocate() with the location
 * the player configures for the decode buffer, PREFER_INTERNAL, which no
 * other buffer of the library uses with a TransferBuffer). The decision
 * needs the stream's rate, which the codec header carries
 * (ss_decmem_hooks.cpp passes it on before either buffer is allocated),
 * and asks the A2DP source what its encoder will still take at that rate.
 *
 * The library keeps both buffers from one stream to the next; the hooks of
 * ss_decmem_hooks.cpp give them back at every reset of the decoder (the
 * decoder task going idle, and before each codec header), so every stream
 * decides afresh with its own rate and the room is held only while audio
 * plays.
 */

#include "ss_decmem.h"

#include <stdint.h>
#include <stdio.h>

#include "bt_source.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "sdkconfig.h"
#include "ss_decmem_alloc.h"
#include "ss_flacdec.h"

static const char *TAG = "ss_decmem";

#define CAPS_INT (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#define CAPS_EXT (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

#if CONFIG_SENDSPIN_PLAYER_FLAC_STREAM
#define STREAM_DECODER true
#else
#define STREAM_DECODER false
#endif

/* Only buffers this large are tracked and logged: the block, the side channel and the output buffer. */
#define LARGE_BYTES 1024

static const ss_decmem_cfg_t s_cfg = {
    .max_internal = CONFIG_SENDSPIN_PLAYER_DECODER_INTERNAL_MAX,
    .reserve = CONFIG_SENDSPIN_PLAYER_DECODER_INTERNAL_RESERVE,
};

/* Written and read by the decoder task only (the hooks run on it). */
static uint32_t s_rate;            /* the current stream's rate, from its codec header; 0: none yet */
static ss_decmem_track_t s_track;

static bool want_internal(size_t size, size_t then, ss_decmem_heap_t *h)
{
    h->free = heap_caps_get_free_size(CAPS_INT);
    h->largest = heap_caps_get_largest_free_block(CAPS_INT);
    h->encoder = s_rate != 0 ? bt_source_internal_need(s_rate, &h->encoder_block) : 0;
    if (s_rate == 0) {
        h->encoder_block = 0;
    }
    return ss_decmem_internal(&s_cfg, size, then, h);
}

static const char *where(const void *p)
{
    return p == NULL ? "neither (FAILED)" : (esp_ptr_external_ram(p) ? "PSRAM" : "internal RAM");
}

void ss_decmem_stream_rate(uint32_t rate_hz)
{
    s_rate = rate_hz;
}

void *ss_decmem_flac_malloc(size_t size)
{
    ss_decmem_heap_t h = { 0 };
#if CONFIG_SENDSPIN_PLAYER_FLAC_STREAM
    /* The streaming decoder decodes the frames; the library's block is
     * needed only for a frame it hands over (more than two channels, an
     * incomplete or damaged frame) or while the library is selected on the
     * console: it goes to PSRAM, never into internal RAM, and an
     * allocation that fails there fails that frame. */
    if (size >= LARGE_BYTES) {
        void *p = heap_caps_malloc(size, CAPS_EXT);
        ss_decmem_track_flac_alloc(&s_track, p, false);
        ESP_LOGI(TAG, "FLAC block buffer %u B (library decode): %s", (unsigned)size, where(p));
        return p;
    }
#endif
    bool in = want_internal(size, 0, &h);
    void *p = in ? heap_caps_malloc_prefer(size, 2, CAPS_INT, CAPS_EXT) : heap_caps_malloc_prefer(size, 2, CAPS_EXT, CAPS_INT);
    if (size >= LARGE_BYTES) {
        ss_decmem_track_flac_alloc(&s_track, p, p != NULL && !esp_ptr_external_ram(p));
        ESP_LOGI(TAG, "FLAC block buffer %u B at %u Hz in %s (internal free %u -> %u, encoder still needs %u)",
                 (unsigned)size, (unsigned)s_rate, where(p), (unsigned)h.free,
                 (unsigned)heap_caps_get_free_size(CAPS_INT), (unsigned)h.encoder);
    }
    return p;
}

bool ss_decmem_scratch_want_internal(size_t size)
{
    ss_decmem_heap_t h = { 0 };
    return want_internal(size, 0, &h);
}

void ss_decmem_flac_free(void *p)
{
    ss_decmem_track_flac_free(&s_track, p);
    heap_caps_free(p);
}

/* The output buffer, before and after its allocation (ss_decmem_hooks.cpp). */
static ss_decmem_heap_t s_out_heap;

bool ss_decmem_out_want_internal(size_t size)
{
    return want_internal(size, ss_decmem_out_then(size, STREAM_DECODER), &s_out_heap);
}

void ss_decmem_out_placed(size_t size, bool wanted_internal, const void *p)
{
    ss_decmem_track_out(&s_track, p != NULL, p != NULL && !esp_ptr_external_ram(p));
    if (size >= LARGE_BYTES) {
        ESP_LOGI(TAG, "decoder output buffer %u B at %u Hz: %s first, in %s (internal free %u -> %u, encoder still needs %u)",
                 (unsigned)size, (unsigned)s_rate, wanted_internal ? "internal RAM" : "PSRAM", where(p),
                 (unsigned)s_out_heap.free, (unsigned)heap_caps_get_free_size(CAPS_INT), (unsigned)s_out_heap.encoder);
    }
}

bool ss_decmem_reset_new_decoder(void)
{
    return ss_decmem_track_need_new_decoder(&s_track);
}

bool ss_decmem_reset_release_out(void)
{
    bool r = ss_decmem_track_need_out_release(&s_track);
    ss_decmem_track_out_released(&s_track);
    return r;
}

void ss_decmem_forget_out(void)
{
    ss_decmem_track_out_released(&s_track);
}

static const char *where_name(ss_decmem_where_t w)
{
    return w == SS_DECMEM_INTERNAL ? "int" : (w == SS_DECMEM_PSRAM ? "psram" : "-");
}

void ss_decmem_status(char *buf, size_t len)
{
    snprintf(buf, len, "decmem=%s/%s", where_name(s_track.block_at), where_name(s_track.out_at));
}
