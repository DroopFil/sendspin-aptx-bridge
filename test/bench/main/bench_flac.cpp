/*
 * FLAC decoding benchmark cases, run by
 * bench_main.c in each phase after the LDAC cases, and the decoder load of
 * the combined cases in bench_ldac.c.
 *
 * Each case first encodes BENCH_FLAC_SOURCE_S seconds of the LDAC
 * benchmark's 24-bit test signal (test/host/ldac/ldac_testsig.h) with
 * micro-flac's encoder: linear prediction at the highest order it offers
 * (12), stereo decorrelation search, Rice partitions; not timed. It then
 * decodes that stream the way the Sendspin library does (micro_flac::
 * FLACDecoder, CRC check off, packed 24-bit output into a block buffer in
 * external RAM, the library's decode_buffer_location), one block per block
 * duration, on core 1, looping over the stream (the decoder is reset at
 * each wrap, not timed). Only the decode calls are timed. Cases:
 *
 *   flac48_s24  48 kHz, blocks of 4096 frames and of 7200 (150 ms)
 *   flac96_s24  96 kHz, blocks of 4096 frames and of 14400 (150 ms, the
 *               longest block a 150 ms chunk holds)
 *
 * RESULT line fields:
 *   block       frames per block
 *   us_per_s    CPU microseconds spent decoding per second of audio
 *   core_pct    the same as a percentage of one core
 *   mean_us     mean decode time of one block
 *   worst_us    longest single block decode (includes any interrupt or
 *               preemption that hit the call)
 *   rt          real-time factor: audio seconds per decode second
 *   ratio       encoded octets per PCM octet (24-bit samples as 3 octets)
 *   heap_delta  internal heap taken by the decoder while it runs (octets)
 *   psram_delta external RAM taken by the decoder and the block buffer
 *   stack_hwm   decode task stack never used, bytes
 *
 * At 24 bits the decoder restores linear prediction on its 64-bit path
 * whenever 2^23 times the sum of the coefficient magnitudes exceeds
 * INT32_MAX (micro-flac src/lpc.cpp, can_use_lpc_32bit()): any quantised
 * predictor whose coefficients sum to more than 256 in magnitude, which is
 * every predictor the encoder quantises at its usual precision. The cases
 * therefore measure the wide path; no counter is needed for that.
 *
 * micro-flac's own allocations (its block buffer) go to external RAM here
 * (bench_flac_malloc()). Built with -DBENCH_FLAC_STREAM=ON the benchmark
 * runs only the decoder matrix (bench_flac_stream_matrix()): 24-bit stereo
 * at 48 kHz in blocks of 1024, 4096 and 8192 frames, encoded with
 * predictors up to order 8 (FFmpeg's default compression, which the
 * Sendspin server uses) from the test signal lowered by 8 bits (residuals
 * of about the width 24-bit music has: codec=flac48_s24low_o8), decoded as
 * fast as it goes by the library and by components/flac_stream (window
 * 256; without and with first-channel residual stores of three sizes),
 * with the library's block buffer and the output buffer in external RAM
 * (as the library places them) and then in internal RAM (the streaming
 * decoder's scratch is always internal), every case three times; two more
 * variants include the hand-off to the output: stream_out reads each whole
 * frame back as the audio pipe reads it, stream_win_out decodes window by
 * window into internal staging (flac_stream_frame_*) and reads each window
 * back (the sync task's windowed hand-off, sync_override); PROFILE
 * lines give the decoder's stage shares. RESULT lines give cycles per
 * encoded byte; out_md is a hash of the decoded output, which must be the
 * same for every decoder.
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <new>

#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "micro_flac/flac_decoder.h"
#include "micro_flac/flac_encoder.h"
#include "sdkconfig.h"
#if BENCH_FLAC_STREAM
#include "flac_stream.h"
#endif

extern "C" {
#include "ldac_testsig.h"
}

#include "bench_flac.h"

namespace {

const char *TAG = "bench_flac";

// Where micro-flac's own allocations go (its block buffer): FLAC_MALLOC is
// redirected here by the benchmark's CMakeLists.txt.
std::atomic<bool> s_lib_internal{false};

constexpr uint32_t CASE_SECONDS = 20;
#if BENCH_FLAC_STREAM
constexpr uint32_t SOURCE_S = 3;          // the matrix's source length
#else
constexpr uint32_t SOURCE_S = 2;          // encoded once per case, decoded in a loop
#endif          // encoded once per case, decoded in a loop
constexpr uint32_t STACK = 12288;         // the encoder needs about 4.3 KB, the decoder less
constexpr uint8_t LPC_ORDER = 12;         // FLACEncoderOptions' highest

struct FlacCase {
    const char *name;
    uint32_t rate;
    uint32_t block;
};

const FlacCase s_cases[] = {
    { "flac48_s24", 48000, 4096 },
    { "flac48_s24", 48000, 7200 },
    { "flac96_s24", 96000, 4096 },
    { "flac96_s24", 96000, 14400 },
};

// An encoded stream: the 42-octet header, then frames back to back.
struct Stream {
    uint8_t *data = nullptr;
    size_t len = 0;
    size_t pcm_bytes = 0;
};

size_t internal_free()
{
    return heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

size_t psram_free()
{
    return heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
}

// shift: the test signal is lowered by this many bits (8: residuals of
// about the width real music at 24 bits has, mostly within 16 bits)
bool encode_stream(uint32_t rate, uint32_t block, Stream *out, unsigned shift = 0, uint8_t order = LPC_ORDER)
{
    micro_flac::FLACEncoderOptions opt;
    opt.block_size = block;
    opt.lpc = true;
    opt.max_lpc_order = order;
    opt.lpc_stereo_search = true;
    opt.max_rice_partition_order = micro_flac::FLACEncoder::MAX_RICE_PARTITION_ORDER;
    auto *enc = new (std::nothrow) micro_flac::FLACEncoder(micro_flac::PcmFormat(rate, 2, 24), opt);
    if (enc == nullptr || enc->get_input_block_bytes() == 0) {
        ESP_LOGE(TAG, "encoder for %u Hz, block %u: unsupported", (unsigned)rate, (unsigned)block);
        delete enc;
        return false;
    }
    const size_t in_bytes = enc->get_input_block_bytes();
    const size_t max_out = enc->get_max_output_bytes();
    const uint32_t blocks = (SOURCE_S * rate + block - 1) / block;
    const size_t cap = (size_t)blocks * max_out + max_out;
    uint8_t *pcm = (uint8_t *)heap_caps_malloc(in_bytes, MALLOC_CAP_SPIRAM);
    int32_t *gen = (int32_t *)heap_caps_malloc((size_t)block * 2 * sizeof(int32_t), MALLOC_CAP_SPIRAM);
    out->data = (uint8_t *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    bool ok = pcm != nullptr && gen != nullptr && out->data != nullptr;
    size_t written = 0, pos = 0;
    if (ok) {
        ok = enc->write_header(out->data, cap, written) == micro_flac::FLAC_ENCODER_SUCCESS;
        pos = written;
    }
    ldac_testsig_t g;
    ldac_testsig_init(&g, rate);
    for (uint32_t b = 0; ok && b < blocks; b++) {
        ldac_testsig_fill24(&g, gen, block);
        for (size_t i = 0; shift != 0 && i < (size_t)block * 2; i++) {
            gen[i] >>= shift;
        }
        for (size_t i = 0; i < (size_t)block * 2; i++) {
            const uint32_t v = (uint32_t)gen[i];
            pcm[3 * i] = (uint8_t)v;
            pcm[3 * i + 1] = (uint8_t)(v >> 8);
            pcm[3 * i + 2] = (uint8_t)(v >> 16);
        }
        size_t consumed = 0;
        ok = enc->encode(pcm, in_bytes, out->data + pos, cap - pos, consumed, written) ==
                 micro_flac::FLAC_ENCODER_SUCCESS &&
             consumed == in_bytes;
        pos += written;
        out->pcm_bytes += in_bytes;
    }
    if (ok) {
        ok = enc->finish(pcm, 0, out->data + pos, cap - pos, written) == micro_flac::FLAC_ENCODER_SUCCESS;
        pos += written;
    }
    out->len = pos;
    heap_caps_free(pcm);
    heap_caps_free(gen);
    delete enc;
    if (!ok) {
        ESP_LOGE(TAG, "encoding %u Hz, block %u failed", (unsigned)rate, (unsigned)block);
        heap_caps_free(out->data);
        out->data = nullptr;
    }
    return ok;
}

void free_stream(Stream *s)
{
    heap_caps_free(s->data);
    *s = Stream{};
}

// Decodes a stream in a loop; one decode() call per block.
struct Decoder {
    micro_flac::FLACDecoder *dec = nullptr;
    uint8_t *out = nullptr;
    size_t out_size = 0;
    const Stream *s = nullptr;
    size_t pos = 0;         // next frame in s
    size_t frames_at = 0;   // first frame (after the header)

    bool start(const Stream *stream)
    {
        s = stream;
        dec = new (std::nothrow) micro_flac::FLACDecoder();
        if (dec == nullptr) {
            return false;
        }
        dec->set_crc_check_enabled(false);
        return restart();
    }

    // Reset and read the header again (not timed).
    bool restart()
    {
        dec->reset();
        size_t consumed = 0, samples = 0;
        if (dec->decode(s->data, s->len, static_cast<uint8_t *>(nullptr), 0, consumed, samples) !=
            micro_flac::FLAC_DECODER_HEADER_READY) {
            return false;
        }
        const auto &info = dec->get_stream_info();
        const size_t need = (size_t)info.max_block_size() * info.num_channels() * info.bytes_per_sample();
        if (out == nullptr) {
            out = (uint8_t *)heap_caps_malloc(need, MALLOC_CAP_SPIRAM);
            out_size = need;
        }
        frames_at = consumed;
        pos = consumed;
        return out != nullptr && out_size >= need;
    }

    // One block; false on an error. *frames: PCM frames of the block.
    bool block(uint32_t *cycles, uint32_t *frames)
    {
        if (pos >= s->len) {
            if (!restart()) {
                return false;
            }
        }
        size_t consumed = 0, samples = 0;
        const uint32_t t0 = esp_cpu_get_cycle_count();
        auto r = dec->decode(s->data + pos, s->len - pos, out, out_size, consumed, samples);
        *cycles = esp_cpu_get_cycle_count() - t0;
        if (r == micro_flac::FLAC_DECODER_END_OF_STREAM) {
            pos = s->len;
            *frames = 0;
            return true;
        }
        if (r != micro_flac::FLAC_DECODER_SUCCESS || consumed == 0) {
            ESP_LOGE(TAG, "decode error %d at %u", (int)r, (unsigned)pos);
            return false;
        }
        pos += consumed;
        *frames = (uint32_t)(samples / 2);
        return true;
    }

    void stop()
    {
        delete dec;
        dec = nullptr;
        heap_caps_free(out);
        out = nullptr;
    }
};

struct Job {
    const char *phase;
    const FlacCase *c;
    TaskHandle_t notify;
};

void flac_task(void *arg)
{
    Job *job = (Job *)arg;
    const FlacCase *c = job->c;
    Stream s;
    if (!encode_stream(c->rate, c->block, &s)) {
        abort();
    }
    const size_t heap0 = internal_free(), psram0 = psram_free();
    Decoder d;
    if (!d.start(&s)) {
        ESP_LOGE(TAG, "decoder start failed");
        abort();
    }
    const size_t heap1 = internal_free(), psram1 = psram_free();

    const uint64_t target_frames = (uint64_t)CASE_SECONDS * c->rate;
    uint64_t frames_done = 0, total_cycles = 0;
    uint32_t worst = 0, blocks = 0;
    const TickType_t start = xTaskGetTickCount();
    TickType_t wake = start;
    while (frames_done < target_frames) {
        uint32_t cy = 0, fr = 0;
        if (!d.block(&cy, &fr)) {
            abort();
        }
        if (fr == 0) {
            continue;   // end of the stream: the next call starts it again
        }
        total_cycles += cy;
        worst = std::max(worst, cy);
        blocks++;
        frames_done += fr;
        // Paced on the audio clock: the end of this block, rounded to the tick.
        const uint64_t end_ms = frames_done * 1000u / c->rate;
        const TickType_t t = start + pdMS_TO_TICKS((uint32_t)end_ms);
        if ((int32_t)(t - wake) > 0) {
            vTaskDelayUntil(&wake, t - wake);
        }
    }

    const double mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
    const double audio_s = (double)frames_done / c->rate;
    const double us_per_s = (double)total_cycles / mhz / audio_s;
    printf("RESULT phase=%s codec=%s rate=%" PRIu32 " bits=24 block=%" PRIu32 " board=wrover %s cpu=%dMHz"
           " blocks=%" PRIu32 " us_per_s=%.0f core_pct=%.2f mean_us=%.1f worst_us=%.1f rt=%.1f ratio=%.3f"
           " stack_hwm=%u heap_delta=%d psram_delta=%d\n",
           job->phase, c->name, c->rate, c->block, BENCH_VARIANT, CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ, blocks, us_per_s,
           us_per_s / 1e4, (double)total_cycles / mhz / blocks, worst / mhz, 1e6 / us_per_s,
           (double)(s.len) / (double)s.pcm_bytes, (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)),
           (int)heap0 - (int)heap1, (int)psram0 - (int)psram1);
    d.stop();
    free_stream(&s);
    xTaskNotifyGive(job->notify);
    vTaskDelete(NULL);
}

// --- decoder load for the combined cases ---------------------------------

std::atomic<bool> s_bg_run{false};
TaskHandle_t s_bg_task;
TaskHandle_t s_bg_waiter;
uint32_t s_bg_rate;
std::atomic<uint32_t> s_bg_worst{0};
std::atomic<uint32_t> s_bg_blocks{0};
std::atomic<bool> s_bg_ok{false};

void bg_task(void *arg)
{
    (void)arg;
    const uint32_t rate = s_bg_rate;
    const uint32_t block = rate * 150 / 1000;   // the longest block of a 150 ms chunk
    Stream s;
    Decoder d;
    bool ok = encode_stream(rate, block, &s) && d.start(&s);
    s_bg_ok.store(ok);
    xTaskNotifyGive(s_bg_waiter);   // ready (or failed): the encoder case may start
    uint64_t frames_done = 0;
    const TickType_t start = xTaskGetTickCount();
    TickType_t wake = start;
    while (ok && s_bg_run.load()) {
        uint32_t cy = 0, fr = 0;
        if (!d.block(&cy, &fr)) {
            break;
        }
        if (fr == 0) {
            continue;
        }
        s_bg_worst.store(std::max(s_bg_worst.load(), cy));
        s_bg_blocks.fetch_add(1);
        frames_done += fr;
        const TickType_t t = start + pdMS_TO_TICKS((uint32_t)(frames_done * 1000u / rate));
        if ((int32_t)(t - wake) > 0) {
            vTaskDelayUntil(&wake, t - wake);
        }
    }
    d.stop();
    free_stream(&s);
    xTaskNotifyGive(s_bg_waiter);
    vTaskDelete(NULL);
}

#if BENCH_FLAC_STREAM
// --- streaming decoder against the library --------------------------------

constexpr uint32_t MATRIX_SOURCE_S = 3;
constexpr uint32_t MATRIX_PASSES = 3;   // the stream decoded this many times per case

uint32_t fnv(uint32_t h, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        h = (h ^ p[i]) * 16777619u;
    }
    return h;
}

// A decoder of the matrix: the library (window 0) or the streaming decoder
// in one configuration.
struct Variant {
    const char *name;
    uint32_t window;
    uint32_t store;         // first-channel store, values (UINT32_MAX: the whole block)
    bool consume;           // the output is read back as the audio pipe reads it
    bool windowed;          // window by window into internal staging (flac_stream_frame_*)
};

const Variant s_variants[] = {
    { "lib", 0, 0, false, false },
    { "stream", 256, 0, false, false },
    { "stream_store1024", 256, 1024, false, false },
    // the hand-off to the output included: the whole frame decoded, then read back as the audio pipe
    // reads it, against each window read back as it is decoded (the sync task's windowed hand-off)
    { "stream_out", 256, 0, true, false },
    { "stream_win_out", 256, 0, true, true },
};

// The audio pipe's read of packed 24-bit stereo: 32 frames at a time into 32-bit samples (in a
// small internal buffer; the sum keeps the work from being optimised away).
uint32_t consume_s24(const uint8_t *p, size_t frames)
{
    static int32_t tmp[64];
    uint32_t acc = 0;
    while (frames > 0) {
        const size_t n = frames < 32 ? frames : 32;
        for (size_t i = 0; i < 2 * n; i++) {
            tmp[i] = (int32_t)((uint32_t)p[3 * i] << 8 | (uint32_t)p[3 * i + 1] << 16 | (uint32_t)p[3 * i + 2] << 24);
        }
        for (size_t i = 0; i < 2 * n; i++) {
            acc += (uint32_t)tmp[i];
        }
        p += 6 * n;
        frames -= n;
    }
    return acc;
}
volatile uint32_t s_consumed_sum;

// Decodes the stream MATRIX_PASSES times.
const char *s_source = "flac48_s24";

bool matrix_case(const Stream &s, uint32_t block, bool internal, const Variant &v, uint32_t *sum)
{
    const uint32_t window = v.window;
    s_lib_internal.store(internal);
    const uint32_t caps = internal ? (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) : MALLOC_CAP_SPIRAM;
    const size_t heap0 = internal_free();
    auto *lib = new (std::nothrow) micro_flac::FLACDecoder();
    if (lib == nullptr) {
        return false;
    }
    lib->set_crc_check_enabled(false);
    size_t consumed = 0, samples = 0;
    if (lib->decode(s.data, s.len, static_cast<uint8_t *>(nullptr), 0, consumed, samples) !=
        micro_flac::FLAC_DECODER_HEADER_READY) {
        delete lib;
        return false;
    }
    const size_t frames_at = consumed;
    const auto &info = lib->get_stream_info();
    const size_t out_size = (size_t)info.max_block_size() * info.num_channels() * info.bytes_per_sample();
    // windowed: (window + 1) frames of internal staging, wherever the case puts its buffers
    uint8_t *out = v.windowed ? (uint8_t *)heap_caps_malloc((size_t)(window + 1) * info.num_channels() *
                                                                 info.bytes_per_sample(),
                                                             MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
                              : (uint8_t *)heap_caps_malloc(out_size, caps);
    flac_stream_t fs;
    void *scratch = nullptr;
    size_t scratch_bytes = 0;
    if (window != 0) {
        flac_stream_format_t f = { info.sample_rate(), info.num_channels(), info.bits_per_sample(),
                                   info.max_block_size() };
        const flac_stream_config_t cfg = { window, v.store == UINT32_MAX ? info.max_block_size() : v.store };
        scratch_bytes = flac_stream_scratch_bytes_cfg(&f, &cfg);
        scratch = heap_caps_aligned_alloc(8, scratch_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (scratch == nullptr || !flac_stream_open_cfg(&fs, &f, &cfg, scratch, scratch_bytes, false)) {
            ESP_LOGE(TAG, "stream decoder open failed");
            heap_caps_free(scratch);
            heap_caps_free(out);
            delete lib;
            return false;
        }
    }
    memset(&flac_stream_prof, 0, sizeof(flac_stream_prof));
    bool ok = out != nullptr;
    uint64_t cycles = 0, bytes = 0;
    uint32_t h = 2166136261u, worst = 0, frames = 0;
    size_t heap_low = internal_free();
    for (uint32_t pass = 0; ok && pass < MATRIX_PASSES; pass++) {
        size_t pos = frames_at;
        while (ok && pos < s.len) {
            consumed = samples = 0;
            uint32_t t0 = esp_cpu_get_cycle_count();
            if (v.windowed) {
                uint32_t n = 0;
                ok = flac_stream_frame_begin(&fs, s.data + pos, s.len - pos, &n) == FLAC_STREAM_OK;
                while (ok) {
                    ok = flac_stream_frame_next(&fs, out, &n) == FLAC_STREAM_OK;
                    if (!ok || n == 0) {
                        break;
                    }
                    s_consumed_sum = s_consumed_sum + consume_s24(out, n);
                    if (pass == 0) {
                        h = fnv(h, out, (size_t)n * info.num_channels() * info.bytes_per_sample());
                    }
                    samples += (size_t)n * info.num_channels();
                }
                ok = ok && flac_stream_frame_end(&fs, &consumed) == FLAC_STREAM_OK;
            } else if (window != 0) {
                ok = flac_stream_decode(&fs, s.data + pos, s.len - pos, out, out_size, &consumed, &samples) ==
                     FLAC_STREAM_OK;
                if (ok && v.consume) {
                    s_consumed_sum = s_consumed_sum + consume_s24(out, samples / info.num_channels());
                }
            } else {
                ok = lib->decode(s.data + pos, s.len - pos, out, out_size, consumed, samples) ==
                     micro_flac::FLAC_DECODER_SUCCESS;
            }
            const uint32_t cy = esp_cpu_get_cycle_count() - t0;
            if (!ok || consumed == 0) {
                ESP_LOGE(TAG, "decode failed at %u", (unsigned)pos);
                ok = false;
                break;
            }
            cycles += cy;
            worst = std::max(worst, cy);
            bytes += consumed;
            frames++;
            if (pass == 0 && !v.windowed) {
                h = fnv(h, out, samples * info.bytes_per_sample());
            }
            pos += consumed;
            heap_low = std::min(heap_low, internal_free());
            if ((frames & 3) == 0) {
                vTaskDelay(1);   // let the idle task run
            }
        }
    }
    const double mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
    if (ok) {
        *sum = h;
        printf("RESULT phase=flac_matrix codec=%s block=%" PRIu32 " dec=%s window=%" PRIu32
               " buffers=%s cycles_per_byte=%.1f frames=%" PRIu32 " mean_us=%.1f worst_us=%.1f core_pct=%.2f"
               " internal_used=%d scratch=%u out_md=%08" PRIx32 "\n",
               s_source, block, v.name, window, internal ? "internal" : "external", (double)cycles / bytes,
               frames, (double)cycles / mhz / frames, worst / mhz,
               (double)cycles / mhz / (MATRIX_PASSES * (double)MATRIX_SOURCE_S * 1e6) * 100.0 *
                   ((double)MATRIX_SOURCE_S * 48000 / (double)(((MATRIX_SOURCE_S * 48000 + block - 1) / block) * block)),
               (int)heap0 - (int)heap_low, (unsigned)scratch_bytes, h);
        const flac_stream_prof_t &p = flac_stream_prof;
        if (window != 0 && p.total > 0) {
            // stage shares of the decode calls' cycles, and per input byte
            const double t = (double)p.total;
            const double other = t - (double)(p.skim + p.residual + p.restore + p.move + p.pack);
            printf("PROFILE codec=%s block=%" PRIu32 " dec=%s buffers=%s skim=%.1f%% residual=%.1f%% restore=%.1f%%"
                   " move=%.1f%% pack=%.1f%% other=%.1f%% skim_c_per_code=%.1f skim_cpb=%.1f residual_cpb=%.1f"
                   " restore_cpb=%.1f pack_cpb=%.1f stored=%" PRIu32 "/%" PRIu32 " full=%" PRIu32 "\n",
                   s_source, block, v.name, internal ? "internal" : "external", 100.0 * p.skim / t, 100.0 * p.residual / t,
                   100.0 * p.restore / t, 100.0 * p.move / t, 100.0 * p.pack / t, 100.0 * other / t,
                   p.skim_codes ? (double)p.skim / (double)p.skim_codes : 0.0, (double)p.skim / bytes,
                   (double)p.residual / bytes, (double)p.restore / bytes, (double)p.pack / bytes, p.stored_frames,
                   p.frames, p.store_full);
        }
    }
    if (window != 0) {
        flac_stream_close(&fs);
    }
    heap_caps_free(scratch);
    heap_caps_free(out);
    delete lib;
    return ok;
}

struct MatrixJob {
    TaskHandle_t notify;
};

extern "C" void flac_stream_restore32(int32_t *buf, size_t n, uint32_t bps, const int16_t *coefs, uint32_t order,
                                      int32_t shift, uint32_t *pk);

// The prediction restore's split form on the MAC16 unit against the library, on random
// vectors at the edges of its bounds (orders 1..32, shifts 0..31, coefficients up to the
// int16_t extremes, 17- to 25-bit samples at full scale, residuals that carry samples out of
// range part way), and the cycles of both on in-bound vectors of order 8.
extern "C" uint32_t probe_mula16(void *, uint32_t);
extern "C" uint32_t probe_ldinc_same(void *, uint32_t);
extern "C" uint32_t probe_ldinc_other(void *, uint32_t);
extern "C" uint32_t probe_dd_ldinc(void *, uint32_t);
extern "C" uint32_t probe_rsr_after(void *, uint32_t);
extern "C" uint32_t probe_mul_after_rsr(void *, uint32_t);
extern "C" uint32_t probe_ldinc_plain(void *, uint32_t);
bool lpc_selftest()
{
    static int32_t a[400], b[400];
    static uint32_t pk[400];
    uint32_t st = 2463534242u;
    auto rnd = [&st](uint32_t n) {
        st ^= st << 13;
        st ^= st >> 17;
        st ^= st << 5;
        return n ? st % n : 0;
    };
    uint32_t bad = 0, cases = 0;
    for (int it = 0; it < 20000; it++) {
        const uint32_t order = 1 + rnd(32);
        const int32_t shift = rnd(8) ? (int32_t)rnd(16) : (int32_t)rnd(32);
        const uint32_t bps = 17 + rnd(9);
        const uint32_t prec = 1 + rnd(15);
        int16_t cf[32];
        const uint32_t mode = rnd(6);
        for (uint32_t j = 0; j < order; j++) {
            const int32_t lo = -(1 << (prec - 1)), hi = (1 << (prec - 1)) - 1;
            int32_t v = mode == 0 ? hi : mode == 1 ? lo : mode == 2 ? ((j & 1) ? 32767 : -32768)
                                                                      : lo + (int32_t)rnd((uint32_t)(hi - lo + 1));
            cf[j] = (int16_t)v;
        }
        const uint32_t n = order + 1 + rnd(360);
        const int32_t full = 1 << (bps - 1);
        const uint32_t smode = rnd(4);
        for (uint32_t i = 0; i < n; i++) {
            int32_t v;
            if (i < order || smode == 0) {
                v = rnd(3) ? (rnd(2) ? full - 1 : -full) : (int32_t)rnd(2u * (uint32_t)full) - full;
            } else if (smode == 1) {
                v = (int32_t)(rnd(0x10000) << 16 | rnd(0x10000));
            } else {
                v = (int32_t)rnd((uint32_t)full / 8 + 1) - full / 16;
            }
            a[i] = b[i] = v;
        }
        flac_stream_restore32(a, n, bps, cf, order, shift, nullptr);
        flac_stream_restore32(b, n, bps, cf, order, shift, pk);
        cases++;
        if (memcmp(a, b, n * sizeof(int32_t)) != 0) {
            if (bad++ < 5) {
                uint32_t at = 0;
                while (a[at] == b[at]) {
                    at++;
                }
                printf("LPC selftest: order %" PRIu32 " shift %" PRId32 " bps %" PRIu32 " prec %" PRIu32
                       " mode %" PRIu32 "/%" PRIu32 ": sample %" PRIu32 " of %" PRIu32 ": %" PRId32 ", library %" PRId32
                       "\n",
                       order, shift, bps, prec, mode, smode, at, n, b[at], a[at]);
            }
        }
        if ((it & 255) == 0) {
            vTaskDelay(1);
        }
    }
    // cycles per sample, order 8: a stable predictor (the mean of the last eight samples at
    // shift 14) and small residuals, so that every sample stays in the split form's range
    int16_t cf8[8] = { 2048, 2048, 2048, 2048, 2048, 2048, 2048, 2048 };
    uint32_t c_lib = 0, c_split = 0;
    for (int rep = 0; rep < 50; rep++) {
        for (uint32_t i = 0; i < 264; i++) {
            a[i] = b[i] = i < 8 ? (int32_t)rnd(1u << 21) - (1 << 20) : (int32_t)rnd(1u << 10) - (1 << 9);
        }
        uint32_t t0 = esp_cpu_get_cycle_count();
        flac_stream_restore32(a, 264, 25, cf8, 8, 14, nullptr);
        uint32_t t1 = esp_cpu_get_cycle_count();
        flac_stream_restore32(b, 264, 25, cf8, 8, 14, pk);
        uint32_t t2 = esp_cpu_get_cycle_count();
        c_lib += t1 - t0;
        c_split += t2 - t1;
        if (memcmp(a, b, 264 * sizeof(int32_t)) != 0) {
            bad++;
        }
    }
    printf("LPC selftest: %" PRIu32 " vectors, %" PRIu32 " differ; order 8 cycles/sample library %.1f split %.1f\n",
           cases, bad, c_lib / (50.0 * 256), c_split / (50.0 * 256));
    return bad == 0;
}

void matrix_task(void *arg)
{
    MatrixJob *job = (MatrixJob *)arg;
    static const uint32_t blocks[] = { 1024, 4096, 8192 };
    bool all_equal = lpc_selftest();

    // The test signal lowered by 8 bits (residuals of about the width 24-bit
    // music has), predictors up to order 8 (FFmpeg's default compression,
    // which the Sendspin server uses); the output buffer in external RAM, as
    // the library places it, then in internal RAM. Every case three times.
    s_source = "flac48_s24low_o8";
    for (uint32_t block : blocks) {
        Stream s;
        if (!encode_stream(48000, block, &s, 8, 8)) {
            abort();
        }
        for (int run = 0; run < 6; run++) {
            const bool internal = run >= 3;
            uint32_t ref = 0;
            for (const Variant &v : s_variants) {
                uint32_t h = 0;
                if (!matrix_case(s, block, internal, v, &h)) {
                    printf("RESULT phase=flac_matrix block=%" PRIu32 " dec=%s buffers=%s failed\n", block, v.name,
                           internal ? "internal" : "external");
                    all_equal = false;
                    continue;
                }
                if (v.window == 0) {
                    ref = h;
                } else if (h != ref) {
                    all_equal = false;
                }
            }
        }
        free_stream(&s);
    }
    printf("flac matrix: stream decoder output %s the library's\n", all_equal ? "identical to" : "DIFFERS FROM");
    xTaskNotifyGive(job->notify);
    vTaskDelete(NULL);
}
#endif

} // namespace

extern "C" void *bench_flac_malloc(size_t size)
{
    return heap_caps_malloc(size, s_lib_internal.load() ? (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) : MALLOC_CAP_SPIRAM);
}

extern "C" void bench_flac_free(void *p)
{
    heap_caps_free(p);
}

#if BENCH_FLAC_STREAM
extern "C" void bench_flac_stream_matrix(void)
{
    MatrixJob job = { xTaskGetCurrentTaskHandle() };
    xTaskCreatePinnedToCore(matrix_task, "flac_matrix", STACK, &job, configMAX_PRIORITIES - 3, NULL, 1);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}
#endif

extern "C" void bench_flac_run_phase(const char *phase)
{
    for (size_t i = 0; i < sizeof(s_cases) / sizeof(s_cases[0]); i++) {
        Job job = { phase, &s_cases[i], xTaskGetCurrentTaskHandle() };
        ESP_LOGI(TAG, "phase %s, %s block %u: %u s of audio", phase, s_cases[i].name, (unsigned)s_cases[i].block,
                 (unsigned)CASE_SECONDS);
        xTaskCreatePinnedToCore(flac_task, "flac_bench", STACK, &job, configMAX_PRIORITIES - 3, NULL, 1);
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
}

extern "C" bool bench_flac_load_start(uint32_t rate_hz)
{
    s_bg_rate = rate_hz;
    s_bg_worst.store(0);
    s_bg_blocks.store(0);
    s_bg_run.store(true);
    s_bg_waiter = xTaskGetCurrentTaskHandle();
    if (xTaskCreatePinnedToCore(bg_task, "flac_load", STACK, NULL, configMAX_PRIORITIES - 4, &s_bg_task, 1) !=
        pdPASS) {
        return false;
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    return s_bg_ok.load();
}

extern "C" void bench_flac_load_stop(uint32_t *worst_us, uint32_t *blocks)
{
    s_bg_run.store(false);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    *worst_us = (uint32_t)(s_bg_worst.load() / CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
    *blocks = s_bg_blocks.load();
}
