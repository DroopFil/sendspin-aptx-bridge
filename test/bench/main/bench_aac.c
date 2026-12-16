/*
 * AAC encoder benchmark cases, run by bench_main.c in each phase after the
 * LDAC cases when the image is built with -DBENCH_AAC=ON.
 *
 * Each case encodes the integer test signal of test/host/ldac/ldac_testsig.h
 * through the wrapper aac_enc (components/faac), one AAC frame (1024 PCM
 * frames) per call, paced in real time on core 1 like the stream task. Only
 * the encode calls are timed. The cases are those of
 * test/host/faac/faac_bench_cases.h, whose host test faac.bench_vectors
 * prints the CRC each must give.
 *
 * Run-time switches in the one image: every case runs once per value of
 * BENCH_AAC_VARIANTS (default 3,67,1,2,0,7), a bit set of
 *   1    class T (shared tables) in internal RAM, else external
 *   2    class W (working state) in internal RAM, else external
 *   4    class B (sample buffers, output scratch) in internal RAM, else external
 *   W by part (any of these set: W split, bit 2 ignored; patch 0010):
 *   8    spectrum of channel 0 (8 KB) inside
 *   16   spectrum of channel 1 (8 KB) inside
 *   32   the transform's work buffer (8 KB) inside
 *   2048 the codeword buffers (12 KB) inside
 *   4096 the small working state (about 6.5 KB) inside
 *   the other parts of W in external RAM
 *   64   evict the flash cache before every frame (outside the timed part),
 *        as when other tasks run between frames on the same core
 *   256  temporal noise shaping off          (lever O4; changes the stream)
 *   512  long windows only                   (lever O4; changes the stream)
 *   1024 mid/side only, no intensity stereo  (lever O4; changes the stream)
 * A requested placement the heap cannot give is reported (place= shows
 * what was used) rather than silently replaced.
 *
 * RESULT line fields:
 *   variant     the switch value above; place  T/W/B: i internal, e external
 *               (W h: split, xw= the octets outside, parts= the parts inside)
 *   us_per_s, core_pct   encode time per second of audio, share of a core
 *   mean_us, worst_us    per frame; worst_us must stay below the
 *               frame period (21333 us at 48 kHz, 23220 at 44.1 kHz)
 *   open_us     aac_enc_open() with the shared tables built (first open)
 *   reset_us    aac_enc_reset() (reopen in place, tables kept)
 *   heap_int, heap_ext   internal and external heap taken by the open
 *               encoder (octets)
 *   stack_hwm   octets of the case task's stack never used
 *               (stack - stack_hwm is what the encoder needs)
 *   stack       octets of the case task's stack
 *   max_au, kbps        largest unit and long-run rate
 *   requant     frames the ceiling made the library code again (with
 *               -DFAAC_STATS=ON only; else -1)
 *   over40, over55, over100   frames whose encode took more than 40 %,
 *               55 % and 100 % of the frame period
 *   behind      frames after which the case was behind the audio clock (the
 *               encoder slower than real time); it then yields one tick
 *   crc         CRC-32 of the first AAC_BENCH_CRC_FRAMES units; equals the
 *               host's faac.bench_vectors value when flags are the default
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aac_enc.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "faac_bench_cases.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ldac_testsig.h"
#include "sdkconfig.h"

#include "bench_aac.h"
#if BENCH_AAC_PROFILE
#include "bench_aac_prof.h"
#endif

static const char *TAG = "bench_aac";

#ifndef BENCH_AAC_ONLY
#define BENCH_AAC_ONLY 0
#endif
#ifndef BENCH_AAC_VARIANTS
#define BENCH_AAC_VARIANTS 3, 67, 1, 2, 0, 7
#endif

#define AAC_CASE_SECONDS   (BENCH_AAC_ONLY ? 12 : 20)
/* Generous on purpose: the high-water mark gives the encoder's need. In
 * the bridge application (`bench aac`) the internal heap has no block of
 * that size while Wi-Fi and Bluetooth are up: 12 KB there. */
#ifndef BENCH_AAC_STACK
#define BENCH_AAC_STACK    24576
#endif

#define V_EVICT   64u
#define V_SPEC_L  8u
#define V_SPEC_R  16u
#define V_XFORM   32u
#define V_CODE    2048u
#define V_STATE   4096u
#define V_SPLIT   (V_SPEC_L | V_SPEC_R | V_XFORM | V_CODE | V_STATE)

/* The wrapper's placement for a variant. */
static uint32_t place_of(unsigned v)
{
    uint32_t p = v & (AAC_ENC_PLACE_T | AAC_ENC_PLACE_B);
    if ((v & V_SPLIT) == 0) {
        return p | ((v & 2u) ? AAC_ENC_PLACE_W : 0u);
    }
    return p | ((v & V_SPEC_L) ? AAC_ENC_PLACE_SPEC_L : 0u) | ((v & V_SPEC_R) ? AAC_ENC_PLACE_SPEC_R : 0u) |
           ((v & V_XFORM) ? AAC_ENC_PLACE_XFORM : 0u) | ((v & V_CODE) ? AAC_ENC_PLACE_CODE : 0u) |
           ((v & V_STATE) ? AAC_ENC_PLACE_STATE : 0u);
}
#define V_NOTNS   256u
#define V_NOSHORT 512u
#define V_MSONLY  1024u

_Static_assert((uint64_t)AAC_CASE_SECONDS * 44100 / AAC_ENC_FRAME_SAMPLES >= AAC_BENCH_CRC_FRAMES,
               "a case covers the CRC frames");

typedef struct {
    const char *name;
    uint32_t rate, br, peak;
    unsigned bits;
    unsigned cbr;
} aac_case_t;

#define CASE(name_, rate_, bits_, br_, peak_, rc_) { #name_, rate_, br_, peak_, bits_, rc_ },
static const aac_case_t s_cases[] = { AAC_BENCH_CASES(CASE) };
#undef CASE
#define N_CASES (sizeof(s_cases) / sizeof(s_cases[0]))

typedef struct {
    const char *phase;
    const aac_case_t *c;
    unsigned variant;
    TaskHandle_t notify;
} aac_job_t;

#define BENCH_EVICT_BYTES (64 * 1024)
static const uint8_t s_evict[BENCH_EVICT_BYTES] = { 1 };

static void evict_cache(void)
{
    const volatile uint8_t *p = s_evict;
    uint32_t sum = 0;
    for (size_t i = 0; i < BENCH_EVICT_BYTES; i += 32) {
        sum += p[i];
    }
    __asm__ volatile("" : : "r"(sum));
}

static size_t free_int(void)
{
    return heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static size_t free_ext(void)
{
    return heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
}

static void aac_task(void *arg)
{
    aac_job_t *job = arg;
    const aac_case_t *c = job->c;
    const unsigned v = job->variant;
    /* PCM in internal RAM, as the stream task's buffer. */
    void *pcm = heap_caps_malloc(AAC_ENC_FRAME_SAMPLES * 2 * sizeof(int32_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    static uint8_t out[AAC_ENC_AU_MAX];
    if (pcm == NULL) {
        ESP_LOGE(TAG, "PCM buffer allocation failed");
        abort();
    }
    uint32_t flags = AAC_ENC_F_DEFAULT;
    if (v & V_NOTNS) {
        flags &= ~AAC_ENC_F_TNS;
    }
    if (v & V_NOSHORT) {
        flags |= AAC_ENC_F_NOSHORT;
    }
    if (v & V_MSONLY) {
        flags &= ~AAC_ENC_F_IS;
    }
    aac_enc_cfg_t cfg = {
        .rate_hz = c->rate, .bits = c->bits, .bitrate_bps = c->br, .peak_bps = c->peak,
        .rc = c->cbr ? AAC_ENC_RC_CBR : AAC_ENC_RC_ABR, .flags = flags, .place = place_of(v),
    };

    /* Internal RAM this case takes: the inside parts (and T when asked), and B when asked. */
    const size_t inside = ((cfg.place & AAC_ENC_PLACE_W) ? aac_enc_area_need(cfg.place & AAC_ENC_PLACE_W) : 0) +
                          ((cfg.place & AAC_ENC_PLACE_T) ? aac_enc_t_bytes() : 0) +
                          ((cfg.place & AAC_ENC_PLACE_B) ? aac_enc_b_bytes() : 0);
    size_t fr = 0, lg = 0;
    if (inside != 0 && bench_aac_internal_ok != NULL && !bench_aac_internal_ok(inside, &fr, &lg)) {
        printf("RESULT phase=%s codec=%s variant=%u refused=internal_floor need=%u free=%u largest=%u\n", job->phase,
               c->name, v, (unsigned)inside, (unsigned)fr, (unsigned)lg);
        heap_caps_free(pcm);
        xTaskNotifyGive(job->notify);
        vTaskDelete(NULL);
        return;
    }
    const size_t int0 = free_int(), ext0 = free_ext();
    aac_enc_t *e = NULL;
    uint32_t t0 = esp_cpu_get_cycle_count();
    esp_err_t err = aac_enc_open(&cfg, &e);
    const uint32_t open_cycles = esp_cpu_get_cycle_count() - t0;
    const size_t int1 = free_int(), ext1 = free_ext();
    if (err != ESP_OK) {
        printf("RESULT phase=%s codec=%s variant=%u open_failed=%s\n", job->phase, c->name, v, esp_err_to_name(err));
        heap_caps_free(pcm);
        xTaskNotifyGive(job->notify);
        vTaskDelete(NULL);
        return;
    }
    t0 = esp_cpu_get_cycle_count();
    err = aac_enc_reset(e);
    const uint32_t reset_cycles = esp_cpu_get_cycle_count() - t0;
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "reset failed");
        abort();
    }
    aac_enc_mem_t m;
    aac_enc_mem(e, &m);

    ldac_testsig_t gen;
    ldac_testsig_init(&gen, c->rate);
    const uint32_t frames = (uint32_t)(((uint64_t)AAC_CASE_SECONDS * c->rate) / AAC_ENC_FRAME_SAMPLES);
    uint64_t total_cycles = 0, bytes = 0;
    uint32_t worst_cycles = 0, crc = 0, max_au = 0;

#if BENCH_AAC_PROFILE
    bench_aac_prof_reset();
#endif
    /* Frame period in cycles and the shares of it the result counts frames above. */
    const uint32_t p100 = (uint32_t)((uint64_t)AAC_ENC_FRAME_SAMPLES * CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ * 1000000u / c->rate);
    const uint32_t p40 = p100 / 100u * 40u, p55 = p100 / 100u * 55u;
    uint32_t over40 = 0, over55 = 0, over100 = 0, behind = 0;
    const TickType_t start = xTaskGetTickCount();
    TickType_t wake = start;
    for (uint32_t f = 0; f < frames; f++) {
        if (c->bits == 24) {
            ldac_testsig_fill24(&gen, pcm, AAC_ENC_FRAME_SAMPLES);
        } else {
            ldac_testsig_fill16(&gen, pcm, AAC_ENC_FRAME_SAMPLES);
        }
        if (v & V_EVICT) {
            evict_cache();
        }
#if BENCH_AAC_PROFILE
        bench_aac_prof_begin();
#endif
        t0 = esp_cpu_get_cycle_count();
        int n = c->bits == 24 ? aac_enc_encode_s24(e, pcm, out, sizeof(out))
                              : aac_enc_encode_s16(e, pcm, out, sizeof(out));
        const uint32_t dt = esp_cpu_get_cycle_count() - t0;
#if BENCH_AAC_PROFILE
        bench_aac_prof_end(dt);
#endif
        if (n <= 0) {
            ESP_LOGE(TAG, "encode returned %d", n);
            abort();
        }
        if (f < AAC_BENCH_CRC_FRAMES) {
            crc = ldac_testsig_crc32(crc, out, (size_t)n);
        }
        bytes += (uint64_t)n;
        if ((uint32_t)n > max_au) {
            max_au = (uint32_t)n;
        }
        total_cycles += dt;
        if (dt > worst_cycles) {
            worst_cycles = dt;
        }
        if (dt > p40) {
            over40++;
        }
        if (dt > p55) {
            over55++;
        }
        if (dt > p100) {
            over100++;
        }
        /* Paced on the audio clock: the end of frame f, rounded to the tick. */
        uint64_t end_ms = (uint64_t)(f + 1) * AAC_ENC_FRAME_SAMPLES * 1000u / c->rate;
        TickType_t target = start + pdMS_TO_TICKS((uint32_t)end_ms);
        if ((int32_t)(target - xTaskGetTickCount()) > 0) {
            vTaskDelayUntil(&wake, target - wake);
        } else {
            /* Behind the audio clock (encoder slower than real time): still
             * give the core's idle task a tick, or its watchdog fires. */
            behind++;
            vTaskDelay(1);
            wake = xTaskGetTickCount();
        }
    }

    const double mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
    const double audio_s = (double)frames * AAC_ENC_FRAME_SAMPLES / c->rate;
    const double us_per_s = (double)total_cycles / mhz / audio_s;
    const uint32_t rq = aac_enc_requant_frames(e);
    printf("RESULT phase=%s codec=%s variant=%u rate=%" PRIu32 " bits=%u br=%" PRIu32 " peak=%" PRIu32 " rc=%s"
           " board=wrover %s cpu=%dMHz place=T%cW%cB%c xw=%u parts=%02x frames=%" PRIu32 " us_per_s=%.0f core_pct=%.2f"
           " mean_us=%.1f worst_us=%.1f open_us=%.0f reset_us=%.0f heap_int=%d heap_ext=%d"
           " t=%u w=%u b=%u stack=%u stack_hwm=%u max_au=%" PRIu32 " kbps=%.1f requant=%ld crc=%08" PRIx32 " over40=%" PRIu32 " over55=%" PRIu32 " over100=%" PRIu32 " behind=%" PRIu32 "\n",
           job->phase, c->name, v, c->rate, c->bits, c->br, c->peak, c->cbr ? "cbr" : "abr", BENCH_VARIANT,
           CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ, m.t_internal ? 'i' : 'e',
           m.w_internal ? 'i' : (m.w_place != 0 ? 'h' : 'e'), m.b_internal ? 'i' : 'e', (unsigned)m.x_bytes,
           (unsigned)m.w_place, frames, us_per_s, us_per_s / 1e4, (double)total_cycles / mhz / frames,
           worst_cycles / mhz, open_cycles / mhz, reset_cycles / mhz, (int)int0 - (int)int1, (int)ext0 - (int)ext1,
           (unsigned)m.t_bytes, (unsigned)m.w_bytes, (unsigned)m.b_bytes, (unsigned)BENCH_AAC_STACK,
           (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)), max_au,
           (double)bytes * 8.0 / audio_s / 1000.0, rq == UINT32_MAX ? -1L : (long)rq, crc, over40, over55, over100, behind);

#if BENCH_AAC_PROFILE
    bench_aac_prof_print(job->phase, c->name, v, frames);
#endif
    aac_enc_close(e);
    heap_caps_free(pcm);
    xTaskNotifyGive(job->notify);
    vTaskDelete(NULL);
}

void (*bench_aac_on_run)(const char *name, unsigned variant);
bool (*bench_aac_internal_ok)(size_t more, size_t *free_bytes, size_t *largest);

int bench_aac_run(const char *phase, const char *cases, const unsigned *variants, size_t n_variants,
                  unsigned priority)
{
    int runs = 0;
    for (size_t i = 0; i < N_CASES; i++) {
        const aac_case_t *c = &s_cases[i];
        if (cases != NULL) {
            char key[40];
            snprintf(key, sizeof(key), ",%s,", c->name);
            if (strstr(cases, key) == NULL) {
                continue;
            }
        }
        for (size_t k = 0; k < n_variants; k++) {
            aac_job_t job = { .phase = phase, .c = c, .variant = variants[k], .notify = xTaskGetCurrentTaskHandle() };
            ESP_LOGI(TAG, "phase %s, %s variant %u: %d s of audio", phase, c->name, variants[k], AAC_CASE_SECONDS);
            if (bench_aac_on_run != NULL) {
                bench_aac_on_run(c->name, variants[k]);
            }
            if (xTaskCreatePinnedToCore(aac_task, "aac_bench", BENCH_AAC_STACK, &job, priority, NULL, 1) != pdPASS) {
                printf("RESULT phase=%s codec=%s variant=%u task_failed=no_memory\n", phase, c->name, variants[k]);
                continue;
            }
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            runs++;
        }
    }
    if (bench_aac_on_run != NULL) {
        bench_aac_on_run(NULL, 0);
    }
    return runs;
}

void bench_aac_run_phase(const char *phase)
{
    static const unsigned variants[] = { BENCH_AAC_VARIANTS };
#ifdef BENCH_AAC_CASES
    const char *cases = BENCH_AAC_CASES;
#else
    const char *cases = NULL;
#endif
    bench_aac_run(phase, cases, variants, sizeof(variants) / sizeof(variants[0]), configMAX_PRIORITIES - 3);
}

const char *bench_aac_case_name(size_t i)
{
    return i < N_CASES ? s_cases[i].name : NULL;
}

void bench_aac_print_info(void)
{
    ESP_LOGI(TAG, "aac_enc_encode_s24 at %p, AAC cases: %u, classes T %u W %u B %u octets",
             (void *)aac_enc_encode_s24, (unsigned)N_CASES, (unsigned)aac_enc_t_bytes(), (unsigned)aac_enc_w_bytes(),
             (unsigned)aac_enc_b_bytes());
}
