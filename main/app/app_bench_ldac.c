/*
 * `ldacbench RATE LEVEL [PCM [OUT [SECONDS [VARIANT [STATE [np]]]]]]`: the LDAC encoder
 * on the test signal of test/host/ldac/ldac_testsig.h inside the bridge,
 * for a module reached only over the network and with no speaker needed.
 * Built only with -DBRIDGE_BENCH_LDAC=ON.
 *
 * The encoder opens as the codec opens it for a stream: in one internal
 * block when one can be taken, else in parts from the heap (block=no in
 * the line).
 * As the stream task does at that rate and level (packets of 660 frame
 * octets: two HQ frames, three SQ frames), on core 1 at the stream task's
 * priority, paced on the audio clock; only the encode calls are timed.
 * PCM and OUT say where the input and the packet the frames are written
 * into live: int (internal RAM) or ext (external RAM; the Bluetooth packet
 * buffers are there). The RESULT line gives the mean time per packet and
 * per LDAC frame, the worst packet, the idle share of core 1, the internal
 * heap the open encoder took and the CRC-32 of the first
 * LDAC_BENCH_CRC_FRAMES frames, which equals the host test's value
 * (ldac.bench_vectors) when the device computes the same bitstream as the
 * unmodified library. Images built with LDAC_PROFILE=ON add a PROFILE line
 * of cycles per frame per encoder stage; VARIANT is then the encoder's
 * run-time variant switch (ldac_prof_variant).
 *
 * STATE places the encoder's memory: auto (as above), int or ext (a block
 * of ldac_enc_block_bytes() taken from internal or external RAM and given
 * to ldac_enc_open_block(); an image whose encoder keeps its memory
 * internal refuses ext). np: the scheduler is suspended
 * during each packet's encode, so only interrupts can lengthen it. A DIST
 * line gives the distribution of the packet times: the first packet,
 * percentiles, the worst and its index, and the indices and times of the
 * five slowest.
 *
 * Refused while an A2DP stream is open; Wi-Fi and Bluetooth stay up, so
 * their interrupts and tasks are part of the figures.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bt_source.h"
#include "cfg_console.h"
#include "esp_console.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ldac_enc.h"
#include "ldac_testsig.h"
#include "sdkconfig.h"
#if BRIDGE_BENCH_LDAC_PROFILE
#include "ldac_prof_stages.h"
#endif

#define PKT_OCTETS 660u
#define FPP_MAX 6u
#define STACK_BYTES 6144

static struct {
    uint32_t rate;
    ldac_enc_level_t level;
    bool pcm_ext, out_ext;
    unsigned seconds;
    unsigned variant;
    int state;                    /* 0 auto, 1 internal block, 2 external block */
    bool np;
    volatile bool busy;
} s_b;

static int cmp_u32(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static void bench_task(void *arg)
{
    (void)arg;
    const unsigned octets = ldac_enc_level_frame_octets(s_b.level);
    unsigned fpp = PKT_OCTETS / octets;
    if (fpp > FPP_MAX) {
        fpp = FPP_MAX;
    }
    const unsigned fs = ldac_enc_frame_samples(s_b.rate);
    const unsigned pkt_frames = fpp * fs;
    const uint32_t pcm_caps = (s_b.pcm_ext ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL) | MALLOC_CAP_8BIT;
    const uint32_t out_caps = (s_b.out_ext ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL) | MALLOC_CAP_8BIT;
    int32_t *pcm = heap_caps_malloc((size_t)pkt_frames * 2u * sizeof(int32_t), pcm_caps);
    uint8_t *out = heap_caps_malloc((size_t)fpp * octets, out_caps);
#if BRIDGE_BENCH_LDAC_PROFILE
    ldac_prof_variant = s_b.variant;
    uint64_t prof[LDAC_PROF_N] = { 0 };
#endif
    const size_t heap_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const size_t block_bytes = ldac_enc_block_bytes(s_b.rate, LDAC_ENC_STEREO);
    void *block = NULL;
    if (pcm != NULL && out != NULL) {
        const uint32_t where = s_b.state == 2 ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL;
        block = heap_caps_aligned_alloc(8, block_bytes, where | MALLOC_CAP_8BIT);
    }
    ldac_enc_t *e = block != NULL ? ldac_enc_open_block(s_b.rate, LDAC_ENC_STEREO, s_b.level, block, block_bytes)
                                  : NULL;
    if (e == NULL && block != NULL) {
        heap_caps_free(block);
        block = NULL;
    }
    if (e == NULL && pcm != NULL && out != NULL && s_b.state == 0) {
        e = ldac_enc_open(s_b.rate, LDAC_ENC_STEREO, s_b.level);
    }
    const size_t heap_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (e == NULL) {
        printf("RESULT ldacbench error=%s\n", pcm == NULL || out == NULL ? "buffers" : "open");
        goto done;
    }
    ldac_testsig_t gen;
    ldac_testsig_init(&gen, s_b.rate);
    const uint32_t packets = (uint32_t)(((uint64_t)s_b.seconds * s_b.rate + pkt_frames - 1) / pkt_frames);
    uint64_t total = 0;
    uint32_t worst = 0, worst_at = 0, crc = 0, frames_done = 0;
    uint32_t *times = heap_caps_malloc((size_t)packets * sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool fail = false;
    const uint64_t idle0 = ulTaskGetIdleRunTimeCounterForCore(1);
    const int64_t t_start = esp_timer_get_time();
    const TickType_t start = xTaskGetTickCount();
    TickType_t wake = start;
    for (uint32_t p = 0; p < packets && !fail; p++) {
        ldac_testsig_fill24(&gen, pcm, pkt_frames);
#if BRIDGE_BENCH_LDAC_PROFILE
        memset(&ldac_prof, 0, sizeof(ldac_prof));
#endif
        if (s_b.np) {
            vTaskSuspendAll();
        }
        const uint32_t t0 = esp_cpu_get_cycle_count();
        for (unsigned f = 0; f < fpp; f++) {
            if (ldac_enc_encode_s24(e, pcm + (size_t)f * fs * 2u, out + f * octets, (size_t)(fpp - f) * octets) !=
                (int)octets) {
                fail = true;
                break;
            }
        }
        const uint32_t dt = esp_cpu_get_cycle_count() - t0;
        if (s_b.np) {
            xTaskResumeAll();
        }
        if (times != NULL) {
            times[p] = dt;
        }
#if BRIDGE_BENCH_LDAC_PROFILE
        for (int k = 0; k < LDAC_PROF_N; k++) {
            prof[k] += ldac_prof.cycles[k];
        }
#endif
        for (unsigned f = 0; f < fpp && frames_done < LDAC_BENCH_CRC_FRAMES; f++, frames_done++) {
            crc = ldac_testsig_crc32(crc, out + f * octets, octets);
        }
        total += dt;
        if (dt > worst) {
            worst = dt;
            worst_at = p;
        }
        const uint64_t end_ms = (uint64_t)(p + 1) * pkt_frames * 1000u / s_b.rate;
        const TickType_t target = start + pdMS_TO_TICKS((uint32_t)end_ms);
        if ((int32_t)(target - wake) > 0) {
            vTaskDelayUntil(&wake, target - wake);
        }
    }
    const double idle1 = 100.0 * (double)(ulTaskGetIdleRunTimeCounterForCore(1) - idle0) /
                         (double)(esp_timer_get_time() - t_start);
    const double mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
    const double pkt_us = (double)total / mhz / packets;
    printf("RESULT ldacbench rate=%" PRIu32 " level=%u fpp=%u pcm=%s out=%s variant=%u packets=%" PRIu32
           " pkt_us=%.1f frame_us=%.1f worst_us=%.1f idle1=%.1f heap_delta=%d crc_frames=%" PRIu32 " crc=%08" PRIx32
           " stack_hwm=%u block=%s%s\n",
           s_b.rate, (unsigned)s_b.level, fpp, s_b.pcm_ext ? "ext" : "int", s_b.out_ext ? "ext" : "int", s_b.variant,
           packets, pkt_us, pkt_us / fpp, worst / mhz, idle1, (int)heap_before - (int)heap_after, frames_done, crc,
           (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)), block != NULL ? "yes" : "no",
           fail ? " error=encode" : "");
    if (times != NULL && !fail && packets >= 10) {
        /* The five slowest packets (index:us), then the percentiles from a sorted copy. */
        printf("DIST ldacbench first_us=%.0f worst_us=%.0f worst_at=%" PRIu32 " slowest=", times[0] / mhz,
               worst / mhz, worst_at);
        uint32_t lim = UINT32_MAX;
        for (int k = 0; k < 5; k++) {
            uint32_t best = 0, at = 0;
            for (uint32_t i = 0; i < packets; i++) {
                if (times[i] < lim && times[i] >= best) {
                    best = times[i];
                    at = i;
                }
            }
            printf("%s%" PRIu32 ":%.0f", k ? "," : "", at, best / mhz);
            lim = best;
        }
        qsort(times, packets, sizeof(uint32_t), cmp_u32);
        uint32_t over2 = 0;
        for (uint32_t i = 0; i < packets; i++) {
            over2 += times[i] > 2u * times[packets / 2];
        }
        printf(" p50=%.0f p90=%.0f p99=%.0f p999=%.0f min=%.0f over_2x_median=%" PRIu32 " np=%u state=%s\n",
               times[packets / 2] / mhz, times[packets * 9 / 10] / mhz, times[packets * 99 / 100] / mhz,
               times[packets * 999 / 1000] / mhz, times[0] / mhz, over2, (unsigned)s_b.np,
               s_b.state == 0 ? "auto" : s_b.state == 1 ? "int" : "ext");
    }
    heap_caps_free(times);
#if BRIDGE_BENCH_LDAC_PROFILE
    {
        static const char *const names[LDAC_PROF_N] = { "pcm", "mdct", "status", "encode", "norm", "alloc",
                                                         "side", "quant", "pack", "lib", "hdr" };
        const double nf = (double)packets * fpp;
        printf("PROFILE ldacbench cycles_per_frame=%.0f", (double)total / nf);
        for (int k = 0; k < LDAC_PROF_N; k++) {
            printf(" %s=%.0f", names[k], (double)prof[k] / nf);
        }
        printf(" wrapper=%.0f\n", ((double)total - (double)prof[LDAC_PROF_LIB] - (double)prof[LDAC_PROF_HDR]) / nf);
    }
#endif
    ldac_enc_close(e);
done:
    heap_caps_free(block);
    heap_caps_free(pcm);
    heap_caps_free(out);
    fflush(stdout);
    s_b.busy = false;
    vTaskDelete(NULL);
}

static int cmd_ldacbench(int argc, char **argv)
{
    if (argc < 3 || argc > 9) {
        cfg_console_reply(false, "usage: ldacbench 44100|48000|88200|96000 hq|sq|q0|q1|mq [int|ext PCM] [int|ext OUT] "
                                 "[SECONDS 2..60] [VARIANT] [auto|int|ext STATE] [np]");
        return 0;
    }
    static const char *const lv[] = { "hq", "sq", "q0", "q1", "mq" };
    int level = -1;
    for (int i = 0; i < 5; i++) {
        if (strcmp(argv[2], lv[i]) == 0) {
            level = i;
        }
    }
    const uint32_t rate = (uint32_t)strtoul(argv[1], NULL, 10);
    const unsigned secs = argc >= 6 ? (unsigned)atoi(argv[5]) : 10u;
    if (level < 0 || ldac_enc_frame_samples(rate) == 0 || secs < 2 || secs > 60) {
        cfg_console_reply(false, "ldacbench: bad rate, level or seconds");
        return 0;
    }
    if (s_b.busy) {
        cfg_console_reply(false, "a benchmark is running");
        return 0;
    }
    bt_source_stats_t st;
    bt_source_get_stats(&st, false);
    if (st.state == BT_SOURCE_STATE_STREAMING) {
        cfg_console_reply(false, "an A2DP stream is open: stop playback first");
        return 0;
    }
    s_b.rate = rate;
    s_b.level = (ldac_enc_level_t)level;
    s_b.pcm_ext = argc >= 4 && strcmp(argv[3], "ext") == 0;
    s_b.out_ext = argc < 5 || strcmp(argv[4], "int") != 0;
    s_b.seconds = secs;
    s_b.variant = argc >= 7 ? (unsigned)strtoul(argv[6], NULL, 0) : 0u;
    s_b.state = argc >= 8 ? (strcmp(argv[7], "int") == 0 ? 1 : strcmp(argv[7], "ext") == 0 ? 2 : 0) : 0;
    s_b.np = argc >= 9 && strcmp(argv[8], "np") == 0;
    bt_source_config_t bc = BT_SOURCE_CONFIG_DEFAULT();
    s_b.busy = true;
    if (xTaskCreatePinnedToCore(bench_task, "ldacbench", STACK_BYTES, NULL, bc.stream_priority, NULL, 1) != pdPASS) {
        s_b.busy = false;
        cfg_console_reply(false, "no memory for the benchmark task");
        return 0;
    }
    cfg_console_reply(true, "ldacbench started: %" PRIu32 " Hz %s, %u s; a RESULT line follows", rate, argv[2], secs);
    return 0;
}

void app_bench_ldac_register(void)
{
    static const esp_console_cmd_t cmd = {
        .command = "ldacbench",
        .help = "LDAC encoder benchmark on a test signal (no speaker; not while streaming)",
        .hint = "RATE LEVEL [int|ext] [int|ext] [SECONDS] [VARIANT] [auto|int|ext] [np]",
        .func = cmd_ldacbench,
    };
    cfg_console_register(&cmd);
}
