/*
 * The streaming FLAC frame decoder in the player; see ss_flacdec.h.
 *
 * Everything here runs on the library's decode thread (the FLACDecoder is
 * used only there), except the switch and the status, which only read or
 * write atomics.
 */

#include "ss_flacdec.h"

#include <atomic>
#include <cstdio>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "flac_stream.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "micro_flac/flac_decoder.h"
#include "sdkconfig.h"
#include "ss_decmem_alloc.h"

using micro_flac::FLACDecoder;
using micro_flac::FLACDecoderResult;

static const char *TAG = "ss_flacdec";


static flac_stream_t s_fs;
static void *s_scratch;
static size_t s_scratch_bytes;
static const void *s_owner;     // the FLACDecoder the stream decoder is open for
static bool s_lib_pending;      // the library holds a partial frame

static std::atomic<bool> s_selected{true};
static std::atomic<uint32_t> s_by_stream{0};
static std::atomic<uint32_t> s_by_lib{0};       // frames the library decoded while the stream decoder was open
static std::atomic<int32_t> s_last_refusal{0};  // the stream decoder's last result other than OK
static std::atomic<uint32_t> s_stack_free{UINT32_MAX};
static std::atomic<bool> s_open{false};
static uint32_t s_calls;

static void close_stream(void)
{
    flac_stream_close(&s_fs);
    s_open.store(false, std::memory_order_relaxed);
    s_owner = nullptr;
    s_lib_pending = false;
    if (s_scratch != nullptr) {
        heap_caps_free(s_scratch);
        s_scratch = nullptr;
        s_scratch_bytes = 0;
    }
}

/* The stream header is known: open the stream decoder when the stream is in scope. */
static void open_stream(const FLACDecoder *lib)
{
    close_stream();
    const micro_flac::FLACStreamInfo &si = lib->get_stream_info();
    flac_stream_format_t f;
    f.sample_rate = si.sample_rate();
    f.channels = si.num_channels();
    f.bits_per_sample = si.bits_per_sample();
    f.max_block_size = si.max_block_size();
    if (!flac_stream_format_supported(&f)) {
        ESP_LOGI(TAG, "%u channels, %u bits: frames go to the library", (unsigned)f.channels,
                 (unsigned)f.bits_per_sample);
        return;
    }
    const uint32_t window = CONFIG_SENDSPIN_PLAYER_FLAC_STREAM_WINDOW;
    flac_stream_config_t cfg = { window, 0 };
    // The first channel's residual store, for the blocks the budget holds,
    // when the placement rule lets it inside.
    const uint32_t budget = CONFIG_SENDSPIN_PLAYER_FLAC_STREAM_STORE / 3;
    if (f.channels == 2 && budget > 0) {
        cfg.store_samples = f.max_block_size < budget ? f.max_block_size : budget;
        flac_stream_config_t with = cfg;
        flac_stream_config_t without = cfg;
        without.store_samples = 0;
        const size_t extra = flac_stream_scratch_bytes_cfg(&f, &with) - flac_stream_scratch_bytes_cfg(&f, &without);
        if (!ss_decmem_scratch_want_internal(extra)) {
            cfg.store_samples = 0;
        }
    }
    const size_t n = flac_stream_scratch_bytes_cfg(&f, &cfg);
    // Read and written for every sample: internal RAM only.
    s_scratch = heap_caps_aligned_alloc(8, n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (s_scratch == nullptr ||
        !flac_stream_open_cfg(&s_fs, &f, &cfg, s_scratch, n, lib->is_crc_check_enabled())) {
        ESP_LOGW(TAG, "no internal RAM for the stream decoder's %u bytes: frames go to the library", (unsigned)n);
        close_stream();
        return;
    }
    s_scratch_bytes = n;
    s_owner = lib;
    s_open.store(true, std::memory_order_relaxed);
    ESP_LOGI(TAG,
             "stream decoder ready: %u Hz %u ch %u bits, blocks up to %u, window %u, store %u, %u bytes internal (%s)",
             (unsigned)f.sample_rate, (unsigned)f.channels, (unsigned)f.bits_per_sample, (unsigned)f.max_block_size,
             (unsigned)window, (unsigned)cfg.store_samples, (unsigned)n,
             s_selected.load() ? "selected" : "library selected");
}

extern "C" int8_t __real__ZN10micro_flac11FLACDecoder6decodeEPKhjPhjRjS4_(void *self, const uint8_t *in, size_t n,
                                                                        uint8_t *out, size_t out_n, size_t *consumed,
                                                                        size_t *samples);
extern "C" int8_t __wrap__ZN10micro_flac11FLACDecoder6decodeEPKhjPhjRjS4_(void *self, const uint8_t *in, size_t n,
                                                                        uint8_t *out, size_t out_n, size_t *consumed,
                                                                        size_t *samples)
{
    return ss_flacdec_decode(self, in, n, out, out_n, consumed, samples);
}
#define LIB_DECODE __real__ZN10micro_flac11FLACDecoder6decodeEPKhjPhjRjS4_

extern "C" int8_t ss_flacdec_decode(void *self, const uint8_t *in, size_t n, uint8_t *out, size_t out_n,
                                    size_t *consumed, size_t *samples)
{
    const bool open = s_open.load(std::memory_order_relaxed) && self == s_owner;
    if (open && !s_lib_pending && s_selected.load(std::memory_order_relaxed)) {
        flac_stream_result_t r = flac_stream_decode(&s_fs, in, n, out, out_n, consumed, samples);
        if (r == FLAC_STREAM_OK) {
            s_by_stream.fetch_add(1, std::memory_order_relaxed);
            if ((++s_calls & 255u) == 0) {
                // the decode thread's stack low point, now and then (the scan costs a little)
                uint32_t f = (uint32_t)uxTaskGetStackHighWaterMark(nullptr);
                if (f < s_stack_free.load(std::memory_order_relaxed)) {
                    s_stack_free.store(f, std::memory_order_relaxed);
                }
            }
            return micro_flac::FLAC_DECODER_SUCCESS;
        }
        s_last_refusal.store(r, std::memory_order_relaxed);
    }
    int8_t r = LIB_DECODE(self, in, n, out, out_n, consumed, samples);
    if (r == micro_flac::FLAC_DECODER_HEADER_READY) {
        open_stream(static_cast<const FLACDecoder *>(self));
    } else if (open) {
        s_lib_pending = r == micro_flac::FLAC_DECODER_NEED_MORE_DATA;
        if (r == micro_flac::FLAC_DECODER_SUCCESS) {
            s_by_lib.fetch_add(1, std::memory_order_relaxed);
            if ((++s_calls & 255u) == 0) {
                uint32_t f = (uint32_t)uxTaskGetStackHighWaterMark(nullptr);
                if (f < s_stack_free.load(std::memory_order_relaxed)) {
                    s_stack_free.store(f, std::memory_order_relaxed);
                }
            }
        }
    }
    return r;
}

extern "C" void ss_flacdec_reset(void *self)
{
    if (self == s_owner) {
        close_stream();
    }
}

extern "C" bool ss_flacdec_selected(void)
{
    return s_selected.load(std::memory_order_relaxed);
}

extern "C" void ss_flacdec_select(bool stream)
{
    s_selected.store(stream, std::memory_order_relaxed);
}

extern "C" bool ss_flacdec_active(void)
{
    return s_selected.load(std::memory_order_relaxed) && s_open.load(std::memory_order_relaxed);
}

extern "C" bool ss_flacdec_frame_ready(void)
{
    return s_open.load(std::memory_order_relaxed) && !s_lib_pending && s_selected.load(std::memory_order_relaxed);
}

extern "C" uint32_t ss_flacdec_window(void)
{
    return s_fs.window;
}

extern "C" uint32_t ss_flacdec_max_block(void)
{
    return s_fs.fmt.max_block_size;
}

extern "C" bool ss_flacdec_frame_begin(const uint8_t *in, size_t len, uint32_t *frames)
{
    if (!ss_flacdec_frame_ready()) {
        return false;
    }
    const flac_stream_result_t r = flac_stream_frame_begin(&s_fs, in, len, frames);
    if (r != FLAC_STREAM_OK) {
        s_last_refusal.store(r, std::memory_order_relaxed);
        return false;
    }
    return true;
}

extern "C" bool ss_flacdec_frame_next(uint8_t *out, uint32_t *frames)
{
    const flac_stream_result_t r = flac_stream_frame_next(&s_fs, out, frames);
    if (r != FLAC_STREAM_OK) {
        s_last_refusal.store(r, std::memory_order_relaxed);
        return false;
    }
    return true;
}

extern "C" bool ss_flacdec_frame_end(size_t *consumed)
{
    const flac_stream_result_t r = flac_stream_frame_end(&s_fs, consumed);
    if (r != FLAC_STREAM_OK) {
        s_last_refusal.store(r, std::memory_order_relaxed);
        return false;
    }
    s_by_stream.fetch_add(1, std::memory_order_relaxed);
    return true;
}

extern "C" void ss_flacdec_status(char *buf, size_t len)
{
    const uint32_t sf = s_stack_free.load(std::memory_order_relaxed);
    char stack[16] = "-";
    if (sf != UINT32_MAX) {
        snprintf(stack, sizeof(stack), "%u", (unsigned)sf);
    }
    snprintf(buf, len, "fdec=%s%s frames=%u/%u refused=%d decstack=%s", s_selected.load() ? "stream" : "lib",
             s_open.load() ? "" : "(closed)", (unsigned)s_by_stream.load(), (unsigned)s_by_lib.load(),
             (int)s_last_refusal.load(), stack);
}
