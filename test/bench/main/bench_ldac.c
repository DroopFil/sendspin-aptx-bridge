/*
 * LDAC encoder benchmark cases, run by bench_main.c in each
 * phase after the aptX cases.
 *
 * Each case encodes the integer test signal of test/host/ldac/ldac_testsig.h
 * through the frame-level wrapper (components/ldac) in packet-sized pieces:
 * the frames per packet of the firmware's packet plan for one 2-DH5 packet
 * (HQ 2, SQ 3, MQ 6 frames; a frame is 128 PCM frames at 44.1 / 48 kHz
 * and 256 at 88.2 / 96 kHz, so a packet lasts as long at 96 kHz as at
 * 48 kHz), paced in real time on core 1 like the stream task. Only the
 * encode calls are timed. Cases:
 *
 *   ldac48hq_s24 ldac48sq_s24 ldac48mq_s24 ldac48hq_s16
 *   ldac44hq_s24 ldac44sq_s16 ldac44mq_s16
 *   ldac96hq_s24 ldac96sq_s24 ldac96mq_s24 ldac88hq_s24 ldac88sq_s24
 *   with BENCH_LDAC_MATRIX also the rest of the level x rate x width matrix:
 *   ldac48sq_s16 ldac48mq_s16 ldac44hq_s16 ldac44sq_s24 ldac44mq_s24
 *   ldac48hq_s24_fpu2 ldac48sq_s24_fpu2   as the first two, with a second
 *       task on core 1 below the encoder's priority that does
 *       single-precision arithmetic in bursts of about 1 ms with 1 ms
 *       pauses: every switch between it and the encoder task saves and
 *       restores the FPU registers, as the decoder threads sharing core 1
 *       cause in the bridge.
 *   ldac96hq_s24_fpu2 ldac96sq_s24_fpu2   the same at 96 kHz
 *   ldac96hq_s24+flac96 ldac96sq_s24+flac96 ldac48hq_s24+flac48
 *   ldac48sq_s24+flac48   the encoder with a FLAC decoder task on core 1
 *       below its priority, decoding a stream at the case's rate (blocks
 *       of 150 ms) at the pace of the audio (bench_flac.cpp), as the
 *       Sendspin decoder does when it shares core 1 with the stream task
 *
 * BENCH_LDAC_CASES runs only the named cases; BENCH_LDAC_ONLY skips the
 * aptX and FLAC cases and the radio phase and shortens each case to 10 s.
 *
 * With BENCH_LDAC_PROFILE each case is followed by a PROFILE line: CPU
 * cycles per LDAC frame of each encoder stage (port/ldac_prof_stages.h;
 * "encode" contains norm, alloc and quant, "alloc" contains side, "lib" is
 * the library call as a whole, "wrapper" what the wrapper adds around it),
 * and with BENCH_LDAC_VARIANTS each case runs once per listed value of the
 * run-time switch ldac_prof_variant, which selects the library's own
 * versions of the functions the port layer replaces: an A/B comparison in
 * one image. The CRC must be the same in every variant. Bit 64 of the
 * switch (BENCH_V_EVICT, the benchmark's own) evicts the flash cache before
 * every packet; bits 7 to 10 then read the table groups LDAC_PROF_WARM_*
 * back, which prices each group's share of the refills.
 *
 * RESULT line fields, in addition to those of the aptX cases:
 *   frame_us    mean encode time of one LDAC frame
 *   heap_delta  internal heap taken by the open encoder (octets)
 *   crc         CRC-32 of the first LDAC_BENCH_CRC_FRAMES encoded frames;
 *               equals the host value of ldac.bench_vectors for the same
 *               arithmetic when the device computes the same bitstream
 *   pcm         where the PCM the encoder reads and the wrapper context
 *               with its de-interleave scratch live (BENCH_PCM)
 *   fpu_sw_us   _fpu2 cases only: mean time per packet above the same case
 *               without the second task, in the same phase
 *   idle1       +flac cases only: idle share of core 1 over the case (%)
 *   flac_worst_us, flac_blocks   +flac cases only: the decoder's longest
 *               block and the blocks it decoded meanwhile
 */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ldac_enc.h"
#include "ldac_testsig.h"
#include "sdkconfig.h"

#include "bench_flac.h"

#if BENCH_LDAC_PROFILE
/*
 * Variant bit BENCH_V_EVICT: before each packet, outside the timed part,
 * read through twice the flash cache's size of flash data, so the encoder
 * starts every packet with none of its flash code and data cached, as when
 * other tasks run between packets on the same core.
 */
#define BENCH_V_EVICT 64u
#define BENCH_EVICT_BYTES (64 * 1024)
static const uint8_t s_evict[BENCH_EVICT_BYTES] = { 1 };

static void bench_evict_cache(void)
{
    const volatile uint8_t *p = s_evict;
    uint32_t sum = 0;
    for (size_t i = 0; i < BENCH_EVICT_BYTES; i += 32) {
        sum += p[i];
    }
    __asm__ volatile("" : : "r"(sum));
}
#endif
#include "bench_ldac.h"
#if BENCH_LDAC_PROFILE
#include "ldac_prof_stages.h"
#endif

static const char *TAG = "bench_ldac";

#ifndef BENCH_LDAC_ONLY
#define BENCH_LDAC_ONLY 0
#endif
#ifndef BENCH_LDAC_PROFILE
#define BENCH_LDAC_PROFILE 0
#endif
/* at least LDAC_BENCH_CRC_FRAMES frames at every rate */
#define LDAC_CASE_SECONDS  (BENCH_LDAC_ONLY ? 10 : 20)
#define LDAC_STACK         6144
#define LDAC_PKT_OCTETS    660    /* frame octets per packet: one 2-DH5 packet */
#define LDAC_FPP_MAX       6

_Static_assert((uint64_t)LDAC_CASE_SECONDS * 44100 / LDAC_ENC_FRAME_SAMPLES >= LDAC_BENCH_CRC_FRAMES,
               "case too short for the CRC");
_Static_assert((uint64_t)LDAC_CASE_SECONDS * 88200 / LDAC_ENC_FRAME_SAMPLES_MAX >= LDAC_BENCH_CRC_FRAMES,
               "case too short for the CRC");

#ifndef BENCH_PCM_PSRAM
#define BENCH_PCM_PSRAM 0
#endif
#ifndef BENCH_LDAC_MATRIX
#define BENCH_LDAC_MATRIX 0
#endif

typedef struct {
    const char *name;
    uint32_t rate;
    unsigned level;
    unsigned bits;
    bool fpu2;
    const char *base;    /* fpu2: the case it is compared with */
    uint32_t flac;       /* rate of a FLAC decoder load running meanwhile, 0 none */
} ldac_case_t;

#define CASE_ENTRY(n, r, l, b) { n, r, l, b, false, NULL, 0 },
static const ldac_case_t s_cases[] = {
    LDAC_BENCH_CASES(CASE_ENTRY)
#if BENCH_LDAC_MATRIX
    LDAC_BENCH_MATRIX_CASES(CASE_ENTRY)
#endif
    { "ldac48hq_s24_fpu2", 48000, LDAC_ENC_LEVEL_HQ, 24, true, "ldac48hq_s24", 0 },
    { "ldac48sq_s24_fpu2", 48000, LDAC_ENC_LEVEL_SQ, 24, true, "ldac48sq_s24", 0 },
    LDAC_BENCH_HIRES_CASES(CASE_ENTRY)
    { "ldac96hq_s24_fpu2", 96000, LDAC_ENC_LEVEL_HQ, 24, true, "ldac96hq_s24", 0 },
    { "ldac96sq_s24_fpu2", 96000, LDAC_ENC_LEVEL_SQ, 24, true, "ldac96sq_s24", 0 },
    { "ldac96hq_s24+flac96", 96000, LDAC_ENC_LEVEL_HQ, 24, false, NULL, 96000 },
    { "ldac96sq_s24+flac96", 96000, LDAC_ENC_LEVEL_SQ, 24, false, NULL, 96000 },
    { "ldac48hq_s24+flac48", 48000, LDAC_ENC_LEVEL_HQ, 24, false, NULL, 48000 },
    { "ldac48sq_s24+flac48", 48000, LDAC_ENC_LEVEL_SQ, 24, false, NULL, 48000 },
};
#define N_CASES (sizeof(s_cases) / sizeof(s_cases[0]))

#if BENCH_LDAC_PROFILE
static char s_prof_line[512];
#ifndef BENCH_LDAC_VARIANTS
#define BENCH_LDAC_VARIANTS 0
#endif
#endif

/* Mean packet time of each case in the current phase, for fpu_sw_us. */
static double s_mean_us[N_CASES];

typedef struct {
    const char *phase;
    const ldac_case_t *c;
    TaskHandle_t notify;
    double mean_us;
    double idle1;
} ldac_job_t;

/* ---- second FPU user ---------------------------------------------------- */

static volatile bool s_fpu_run;
static volatile float s_fpu_sink;

static void fpu_task(void *arg)
{
    (void)arg;
    float a = 1.0001f, b = 0.9999f, acc = 0.0f;
    while (s_fpu_run) {
        int64_t end = esp_timer_get_time() + 1000;
        while (esp_timer_get_time() < end) {
            for (int i = 0; i < 64; i++) {
                acc = acc * a + b;
                acc = acc * b - a;
            }
        }
        s_fpu_sink = acc;
        vTaskDelay(1);
    }
    vTaskDelete(NULL);
}

/* ---- encoder task -------------------------------------------------------- */

static void ldac_task(void *arg)
{
    ldac_job_t *job = arg;
    const ldac_case_t *c = job->c;
    const unsigned octets = ldac_enc_level_frame_octets((ldac_enc_level_t)c->level);
    unsigned fpp = LDAC_PKT_OCTETS / octets;
    if (fpp > LDAC_FPP_MAX) {
        fpp = LDAC_FPP_MAX;
    }
    const unsigned frame_samples = ldac_enc_frame_samples(c->rate);
    const unsigned packet_frames = fpp * frame_samples;
    const size_t sample_bytes = c->bits == 24 ? sizeof(int32_t) : sizeof(int16_t);
    const uint32_t caps = BENCH_PCM_PSRAM ? (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                                          : (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    void *pcm = heap_caps_malloc((size_t)packet_frames * 2 * sample_bytes, caps);
    static uint8_t out[LDAC_ENC_FRAME_MAX * LDAC_FPP_MAX];
    if (pcm == NULL) {
        ESP_LOGE(TAG, "PCM buffer allocation failed");
        abort();
    }

    ldac_testsig_t gen;
    ldac_testsig_init(&gen, c->rate);

    size_t heap_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    ldac_enc_t *e = ldac_enc_open(c->rate, LDAC_ENC_STEREO, (ldac_enc_level_t)c->level);
    size_t heap_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (e == NULL) {
        ESP_LOGE(TAG, "ldac_enc_open failed");
        abort();
    }

    const uint32_t packets = (uint32_t)(((uint64_t)LDAC_CASE_SECONDS * c->rate + packet_frames - 1) / packet_frames);
    uint64_t total_cycles = 0;
    uint32_t worst_cycles = 0, frames_done = 0, crc = 0;
#if BENCH_LDAC_PROFILE
    uint64_t prof[LDAC_PROF_N] = { 0 };
#endif
    size_t bytes = 0;

    const uint64_t idle0 = ulTaskGetIdleRunTimeCounterForCore(1);
    const int64_t t_start = esp_timer_get_time();
    const TickType_t start = xTaskGetTickCount();
    TickType_t wake = start;
    for (uint32_t p = 0; p < packets; p++) {
        if (c->bits == 24) {
            ldac_testsig_fill24(&gen, pcm, packet_frames);
        } else {
            ldac_testsig_fill16(&gen, pcm, packet_frames);
        }
#if BENCH_LDAC_PROFILE
        memset(&ldac_prof, 0, sizeof(ldac_prof));
        if (ldac_prof_variant & BENCH_V_EVICT) {
            bench_evict_cache();
            /* Bits 7..10: table groups read back after the eviction (LDAC_PROF_WARM_*). */
            ldac_prof_warm_tables((ldac_prof_variant >> 7) & 0xfu);
        }
#endif
        uint32_t t0 = esp_cpu_get_cycle_count();
        for (unsigned f = 0; f < fpp; f++) {
            int n = c->bits == 24
                  ? ldac_enc_encode_s24(e, (const int32_t *)pcm + (size_t)f * frame_samples * 2,
                                        out + f * octets, octets)
                  : ldac_enc_encode_s16(e, (const int16_t *)pcm + (size_t)f * frame_samples * 2,
                                        out + f * octets, octets);
            if (n != (int)octets) {
                ESP_LOGE(TAG, "encode returned %d", n);
                abort();
            }
        }
        uint32_t dt = esp_cpu_get_cycle_count() - t0;
#if BENCH_LDAC_PROFILE
        for (int k = 0; k < LDAC_PROF_N; k++) {
            prof[k] += ldac_prof.cycles[k];
        }
#endif
        for (unsigned f = 0; f < fpp && frames_done < LDAC_BENCH_CRC_FRAMES; f++, frames_done++) {
            crc = ldac_testsig_crc32(crc, out + f * octets, octets);
        }
        bytes += (size_t)fpp * octets;
        total_cycles += dt;
        if (dt > worst_cycles) {
            worst_cycles = dt;
        }
        /* Paced on the audio clock: the end of packet p, rounded to the tick. */
        uint64_t end_ms = (uint64_t)(p + 1) * packet_frames * 1000u / c->rate;
        TickType_t target = start + pdMS_TO_TICKS((uint32_t)end_ms);
        if ((int32_t)(target - wake) > 0) {
            vTaskDelayUntil(&wake, target - wake);
        }
    }

    /* The run-time counter counts microseconds (esp_timer). */
    const double idle1 = 100.0 * (double)(ulTaskGetIdleRunTimeCounterForCore(1) - idle0) /
                         (double)(esp_timer_get_time() - t_start);
    const double mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
    const double audio_s = (double)packets * packet_frames / c->rate;
    const double us_per_s = (double)total_cycles / mhz / audio_s;
    job->mean_us = (double)total_cycles / mhz / packets;
    printf("RESULT phase=%s codec=%s rate=%" PRIu32 " bits=%u level=%u fpp=%u board=wrover %s cpu=%dMHz pcm=%s"
           " packets=%" PRIu32 " bytes=%u us_per_s=%.0f core_pct=%.2f mean_us=%.1f worst_us=%.1f frame_us=%.1f"
           " stack_hwm=%u heap_delta=%d crc=%08" PRIx32,
           job->phase, c->name, c->rate, c->bits, c->level, fpp, BENCH_VARIANT, CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
           BENCH_PCM_PSRAM ? "psram" : "internal", packets, (unsigned)bytes, us_per_s, us_per_s / 1e4,
           job->mean_us, worst_cycles / mhz, job->mean_us / fpp,
           (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)),
           (int)heap_before - (int)heap_after, crc);
#if BENCH_LDAC_PROFILE
    {
        /* Cycles per LDAC frame of each stage; wrapper = de-interleave and calls. Printed after the RESULT line. */
        static const char *const names[LDAC_PROF_N] = { "pcm", "mdct", "status", "encode", "norm", "alloc",
                                                         "side", "quant", "pack", "lib", "hdr" };
        const double nf = (double)packets * fpp;
        int n = snprintf(s_prof_line, sizeof(s_prof_line), "PROFILE phase=%s codec=%s variant=%u cycles_per_frame=%.0f",
                         job->phase, c->name, ldac_prof_variant, (double)total_cycles / nf);
        for (int k = 0; k < LDAC_PROF_N && n < (int)sizeof(s_prof_line); k++) {
            n += snprintf(s_prof_line + n, sizeof(s_prof_line) - n, " %s=%.0f", names[k], (double)prof[k] / nf);
        }
        if (n < (int)sizeof(s_prof_line)) {
            snprintf(s_prof_line + n, sizeof(s_prof_line) - n, " wrapper=%.0f\n",
                     ((double)total_cycles - (double)prof[LDAC_PROF_LIB] - (double)prof[LDAC_PROF_HDR]) / nf);
        }
    }
#endif
    if (c->fpu2) {
        for (size_t i = 0; i < N_CASES; i++) {
            if (strcmp(s_cases[i].name, c->base) == 0 && s_mean_us[i] > 0) {
                printf(" fpu_sw_us=%.1f", job->mean_us - s_mean_us[i]);
            }
        }
    }
    if (c->flac != 0) {
        job->idle1 = idle1;
    } else {
        printf("\n");
    }

    ldac_enc_close(e);
    heap_caps_free(pcm);
    xTaskNotifyGive(job->notify);
    vTaskDelete(NULL);
}

void bench_ldac_run_phase(const char *phase)
{
    for (size_t i = 0; i < N_CASES; i++) {
        s_mean_us[i] = 0;
    }
    for (size_t i = 0; i < N_CASES; i++) {
        const ldac_case_t *c = &s_cases[i];
#ifdef BENCH_LDAC_CASES
        {
            char key[40];
            snprintf(key, sizeof(key), ",%s,", c->name);
            if (strstr(BENCH_LDAC_CASES, key) == NULL) {
                continue;
            }
        }
#endif
#if BENCH_LDAC_PROFILE
        static const unsigned variants[] = { BENCH_LDAC_VARIANTS };
        for (size_t v = 0; v < sizeof(variants) / sizeof(variants[0]); v++) {
        ldac_prof_variant = variants[v];
        printf("VARIANT %u\n", ldac_prof_variant);
#endif
        ldac_job_t job = { .phase = phase, .c = c, .notify = xTaskGetCurrentTaskHandle() };
        ESP_LOGI(TAG, "phase %s, %s: %d s of audio", phase, c->name, LDAC_CASE_SECONDS);
        if (c->fpu2) {
            s_fpu_run = true;
            xTaskCreatePinnedToCore(fpu_task, "fpu2", 2048, NULL, configMAX_PRIORITIES - 4, NULL, 1);
        }
        if (c->flac != 0 && !bench_flac_load_start(c->flac)) {
            ESP_LOGE(TAG, "FLAC decoder load did not start");
            abort();
        }
        xTaskCreatePinnedToCore(ldac_task, "ldac_bench", LDAC_STACK, &job, configMAX_PRIORITIES - 3, NULL, 1);
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (c->flac != 0) {
            /* The RESULT line ends here, with the decoder's figures. */
            uint32_t worst = 0, blocks = 0;
            bench_flac_load_stop(&worst, &blocks);
            printf(" idle1=%.1f flac_worst_us=%" PRIu32 " flac_blocks=%" PRIu32 "\n", job.idle1, worst, blocks);
        }
        if (c->fpu2) {
            s_fpu_run = false;
            vTaskDelay(pdMS_TO_TICKS(20));   /* the FPU task ends at its next pause */
        }
        s_mean_us[i] = job.mean_us;
#if BENCH_LDAC_PROFILE
        fputs(s_prof_line, stdout);
        }
#endif
    }
}

void bench_ldac_print_info(void)
{
    ESP_LOGI(TAG, "ldac_enc_encode_s16 at %p, LDAC cases: %u, PCM in %s", (void *)ldac_enc_encode_s16,
             (unsigned)N_CASES, BENCH_PCM_PSRAM ? "PSRAM" : "internal RAM");
#if BENCH_PAD_OCTETS > 0
    ESP_LOGI(TAG, "pad: %u octets of code at %p (%s the encoder), %u of read-only data at %p",
             (unsigned)BENCH_PAD_OCTETS, (void *)bench_pad_text,
             (uintptr_t)bench_pad_text < (uintptr_t)ldac_enc_encode_s16 ? "before" : "after",
             (unsigned)BENCH_PAD_OCTETS, (const void *)bench_pad_rodata);
#endif
}
