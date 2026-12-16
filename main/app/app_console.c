/*
 * The bridge application's console commands: "bt" (the statistics lines
 * now, and the subcommands of bt_source_console_cmd(): speaker search,
 * pairing, link, the speaker's codec record), "modem" on the LilyGO board,
 * and in development images (CONFIG_BRIDGE_DEV_COMMANDS) the measurement
 * switches of "bt", the test tone and "fastaead selftest"; "probe" and
 * "sbctest" where bt_source has them. Each command's hint and usage text
 * list the subcommands the image has ("help"). The settings commands are
 * in cfg_console.h, "aac" in app_main_bridge.c, "sendspin" in
 * sendspin_player.h, "coex" in coex_policy.c.
 */

#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_log.h"
#include "app_priv.h"
#include "audio_pipe.h"
#include "board_modem.h"
#include "bt_source.h"
#include "bt_source_diag.h"
#include "cfg_console.h"
#if CONFIG_FASTAEAD_NOISE && CONFIG_BRIDGE_DEV_COMMANDS
#include "fastaead.h"
#endif

#if CONFIG_BRIDGE_DEV_COMMANDS
static const char *TAG = "bridge";   /* the tone and the self-test log their end */
#endif

#if CONFIG_BRIDGE_DEV_COMMANDS
/*
 * "bt tone SECS": the A2DP stream with a local source. A task starts the
 * stream and writes a 1 kHz tone into the pipe at the pipe's rate (the
 * stream task sets the pace, as with a network stream), for SECS seconds,
 * then stops it.
 */
static void tone_task(void *arg)
{
    const uint32_t secs = (uint32_t)(uintptr_t)arg;
    audio_pipe_t *p = app_pipe;
    enum { N = 240 };
    /* allocated per run: a static buffer would hold internal RAM in every development image */
    int32_t *buf = heap_caps_malloc(N * 2 * sizeof(int32_t), MALLOC_CAP_SPIRAM);
    if (buf == NULL) {
        buf = malloc(N * 2 * sizeof(int32_t));
    }
    if (p != NULL && buf != NULL) {
        uint32_t rate = audio_pipe_rate(p);
        bt_source_stream_start();
        int64_t end = esp_timer_get_time() + (int64_t)secs * 1000000;
        uint32_t ph = 0, inc = (uint32_t)(1000.0 * 4294967296.0 / rate);
        uint64_t frames = 0;
        while (esp_timer_get_time() < end) {
            for (int i = 0; i < N; i++) {
                int32_t v = (int32_t)(sinf((float)ph * (2.0f * (float)M_PI / 4294967296.0f)) * 2097152.0f);
                buf[2 * i] = buf[2 * i + 1] = v;   /* -12 dBFS, 24-bit */
                ph += inc;
            }
            frames += audio_pipe_write_fmt(p, buf, AUDIO_PIPE_SRC_S24_32, N, 1000);
        }
        bt_source_stream_stop();
        ESP_LOGI(TAG, "tone done: %" PRIu64 " frames at %" PRIu32 " Hz", frames, rate);
    }
    free(buf);
    vTaskDelete(NULL);
}

#define APP_BT_DEV_HINT "|log sync|async|afh FIRST LAST|tone SECS"
#else
#define APP_BT_DEV_HINT ""
#endif
/* The application's subcommands of "bt" behind bt_source's (bt_source_diag.h). */
#define BT_HINT BT_SOURCE_CONSOLE_HINT "|stats" APP_BT_DEV_HINT

/* "bt": the statistics lines now and, in development images, the log
 * mode, a manual AFH range and the test tone; the rest is bt_source's
 * (bt_source_console_cmd()). */
static int cmd_bt(int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "";
    esp_err_t err = ESP_OK;
    if (strcmp(sub, "stats") == 0 && argc == 2) {
        app_msg_t m = { .id = APP_MSG_STATS };
        app_post(&m);
        if (bt_source_has_ldac() && !bt_source_log_signals()) {
            cfg_console_reply(true, "bt stats; " RATE_QUEUE_FULL_ONLY);
            return 0;
        }
#if CONFIG_BRIDGE_DEV_COMMANDS
    } else if (strcmp(sub, "log") == 0 && argc == 3 &&
               (strcmp(argv[2], "sync") == 0 || strcmp(argv[2], "async") == 0)) {
        app_log_set_async(strcmp(argv[2], "async") == 0);
    } else if (strcmp(sub, "afh") == 0 && argc == 4) {
        bt_source_link_cfg_t lc;
        bt_source_get_link_cfg(&lc);
        uint32_t lo = 0, hi = 0;
        if (!cfg_parse_uint(argv[2], 0, 78, &lo) || !cfg_parse_uint(argv[3], 0, 78, &hi) || lo > hi) {
            cfg_console_reply(false, "usage: bt afh FIRST LAST (channels 0..78)");
            return 0;
        }
        app_afh_auto = false;
        app_afh_chan = 0;
        lc.afh_bad_first = (uint8_t)lo;
        lc.afh_bad_last = (uint8_t)hi;
        err = bt_source_set_link_cfg(&lc);
    } else if (strcmp(sub, "tone") == 0 && argc == 3) {
        uint32_t secs = 0;
        if (!cfg_parse_uint(argv[2], 1, 600, &secs) || app_pipe == NULL) {
            cfg_console_reply(false, "usage: bt tone SECS(1..600)");
            return 0;
        }
        bool ok = xTaskCreatePinnedToCore(tone_task, "tone", 3072, (void *)(uintptr_t)secs, 5, NULL, 1) == pdPASS;
        cfg_console_reply(ok, "bt tone %" PRIu32 " s", secs);
        return 0;
#endif
    } else {
        return bt_source_console_cmd(argc, argv, BT_HINT);
    }
    if (err != ESP_OK) {
        cfg_console_reply(false, "%s", esp_err_to_name(err));
    } else {
        cfg_console_reply(true, "bt %s", sub);
    }
    return 0;
}

#if CONFIG_BT_SOURCE_SBC_SELFTEST
static int cmd_sbctest(int argc, char **argv)
{
    return bt_source_sbctest_cmd(argc, argv, cfg_console_reply);
}

static const esp_console_cmd_t s_sbctest_cmd = {
    .command = "sbctest",
    .help = "SBC self-test: encode a fixed test vector through the stream's SBC path and print frame length, "
            "CRC-32 and the first frames; 'live N' keeps the next N media packets, 'live show' prints them",
    .hint = "joint|stereo|dual BITPOOL loudness|snr [44100|48000] | live 1..8 | live show",
    .func = cmd_sbctest,
};
#endif

#if CONFIG_BT_SOURCE_CAPPROBE
static int cmd_probe(int argc, char **argv)
{
    return bt_source_probe_cmd(argc, argv, cfg_console_reply);
}

static const esp_console_cmd_t s_probe_cmd = {
    .command = "probe",
    .help = "Capability probe (development): the speaker's raw endpoint list (dump, show), a sweep over endpoint "
            "sets, rates and identities (sweep), single settings (rate, seps, ident), off. Audio is off meanwhile; "
            "nothing is stored",
    .hint = "[status|dump|show|sweep|off|rate HZ|seps LIST|ident PROFILE|ident set KEY=VALUE...]",
    .func = cmd_probe,
};
#endif

static const esp_console_cmd_t s_bt_cmd = {
    .command = "bt",
    .help = "Bluetooth: search by name again, be discoverable, drop the link, forget the bond, statistics, "
            "stack log lines, link settings",
    .hint = BT_HINT,
    .func = cmd_bt,
};

#if CONFIG_FASTAEAD_NOISE && CONFIG_BRIDGE_DEV_COMMANDS
/* Development images: "fastaead selftest [full]": the cipher's on-chip self-test, run in an
   ordinary task while Wi-Fi, Bluetooth and the stream keep interrupting it.
   The result comes as a log line when the task ends (the full test takes a
   few seconds). */
static void fastaead_test_task(void *arg)
{
    const int flags = (int)(intptr_t)arg;
    const int64_t t0 = esp_timer_get_time();
    const int fails = fa_selftest(flags);
    ESP_LOGI(TAG, "fastaead selftest%s: %s, %d failure(s), %lld ms", (flags & FA_SELFTEST_FULL) ? " full" : "",
             fails ? "FAILED" : "passed", fails, (long long)((esp_timer_get_time() - t0) / 1000));
    vTaskDelete(NULL);
}

static int cmd_fastaead(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "selftest") != 0) {
        cfg_console_reply(false, "usage: fastaead selftest [full]");
        return 1;
    }
    const int full = argc > 2 && strcmp(argv[2], "full") == 0;
    const int flags = FA_SELFTEST_VERBOSE | (full ? FA_SELFTEST_FULL : 0);
    if (xTaskCreate(fastaead_test_task, "fa_test", 8192, (void *)(intptr_t)flags, 1, NULL) != pdPASS) {
        cfg_console_reply(false, "fastaead: no memory for the test task");
        return 1;
    }
    cfg_console_reply(true, "fastaead selftest%s started", full ? " full" : "");
    return 0;
}

static const esp_console_cmd_t s_fastaead_cmd = {
    .command = "fastaead",
    .help = "Run the ChaCha20-Poly1305 self-test (vectors; full: also the differential check, "
            "buffers in internal RAM and PSRAM)",
    .hint = "selftest [full]",
    .func = cmd_fastaead,
};
#endif

#if CONFIG_BRIDGE_BOARD_LILYGO_T_A7670
static void modem_status(char *buf, size_t len, void *ctx)
{
    (void)ctx;
    snprintf(buf, len, "modem=%s", board_modem_result_name(board_modem_result()));
}

/* "modem": the latest probe result, its time and rate, how many probes ran
   and at how many the modem was running. "modem probe": probe again now
   (with the rate scan); takes under a second while the modem is silent. */
static int cmd_modem(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "probe") == 0) {
        (void)board_modem_probe_now();
    } else if (argc != 1) {
        cfg_console_reply(false, "usage: modem [probe]");
        return 1;
    }
    bm_history_t h;
    board_modem_history(&h);
    cfg_console_reply(true, "modem=%s at=%lums rate=%lu probes=%u answered=%u", board_modem_result_name(h.last),
                      (unsigned long)h.last_ms, (unsigned long)h.last_rate, h.probes, h.answered);
    return 0;
}

static const esp_console_cmd_t s_modem_cmd = {
    .command = "modem",
    .help = "On-board modem: the latest probe result, or probe again now (switches a running modem off)",
    .hint = "[probe]",
    .func = cmd_modem,
};

void app_console_register_modem(void)
{
    cfg_status_register(modem_status, NULL);
    cfg_console_register(&s_modem_cmd);
}
#endif

void app_console_register(void)
{
    cfg_console_register(&s_bt_cmd);
#if CONFIG_BT_SOURCE_CAPPROBE
    cfg_console_register(&s_probe_cmd);
#endif
#if CONFIG_BT_SOURCE_SBC_SELFTEST
    cfg_console_register(&s_sbctest_cmd);
#endif
#if CONFIG_FASTAEAD_NOISE && CONFIG_BRIDGE_DEV_COMMANDS
    cfg_console_register(&s_fastaead_cmd);
#endif
    cfg_status_register(app_stats_bt_status, NULL);
}
