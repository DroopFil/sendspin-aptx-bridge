/*
 * `bench aac [cases|all] [variants]`: the AAC encoder benchmark of
 * test/bench (bench_aac.c, the same source) inside the bridge application,
 * for a module that can only be reached over the network. Built only with
 * -DBRIDGE_BENCH_AAC=ON and AAC in the image.
 *
 * The cases (names of test/host/faac/faac_bench_cases.h, comma-separated;
 * default: all) run one after another, each once per variant (the bench's
 * switch values, comma-separated; default 66,64), on core 1 at the stream
 * task's priority, paced in real time; the RESULT lines are those of the
 * bench project and go to the console (serial and network). Refused while
 * an A2DP stream is open; Wi-Fi and Bluetooth stay up, so their interrupts
 * and tasks on core 1 are part of the figures.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench_aac.h"
#include "bt_source.h"
#include "cfg_console.h"
#include "codec.h"
#include "esp_console.h"
#include "esp_attr.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* The run in progress, kept across a restart, so that a run that restarts
 * the chip is named by the next `bench` command. */
#define CRUMB_MAGIC 0x41414342u
static RTC_NOINIT_ATTR struct {
    uint32_t magic;
    char name[24];
    unsigned variant;
} s_crumb;

static void on_run(const char *name, unsigned variant)
{
    if (name == NULL) {
        s_crumb.magic = 0;
        return;
    }
    snprintf(s_crumb.name, sizeof(s_crumb.name), "%s", name);
    s_crumb.variant = variant;
    s_crumb.magic = CRUMB_MAGIC;
}

static const char *reset_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "other watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    default: return "other";
    }
}

#define MAX_VARIANTS 16

static struct {
    char cases[160];
    bool all;
    unsigned variants[MAX_VARIANTS];
    size_t n;
    unsigned priority;
    volatile bool busy;
} s_b;

static void bench_task(void *arg)
{
    (void)arg;
    int runs = bench_aac_run("app", s_b.all ? NULL : s_b.cases, s_b.variants, s_b.n, s_b.priority);
    printf("BENCH DONE runs=%d\n", runs);
    fflush(stdout);
    s_b.busy = false;
    vTaskDelete(NULL);
}

static int cmd_bench(int argc, char **argv)
{
    if (argc == 1) {
        if (s_crumb.magic == CRUMB_MAGIC) {
            cfg_console_reply(true, "last reset: %s; a run was in progress: %s variant %u",
                              reset_name(esp_reset_reason()), s_crumb.name, s_crumb.variant);
        } else {
            cfg_console_reply(true, "last reset: %s; no run was in progress", reset_name(esp_reset_reason()));
        }
        return 0;
    }
    if (argc < 2 || strcmp(argv[1], "aac") != 0 || argc > 4) {
        cfg_console_reply(false, "usage: bench [aac [all|case,case..] [variant,variant..]]");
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
    s_b.all = argc < 3 || strcmp(argv[2], "all") == 0;
    if (!s_b.all) {
        snprintf(s_b.cases, sizeof(s_b.cases), ",%s,", argv[2]);
    }
    s_b.n = 0;
    const char *v = argc == 4 ? argv[3] : "66,64";
    while (*v != '\0' && s_b.n < MAX_VARIANTS) {
        char *end;
        unsigned long x = strtoul(v, &end, 10);
        if (end == v) {
            cfg_console_reply(false, "variants: comma-separated numbers");
            return 0;
        }
        s_b.variants[s_b.n++] = (unsigned)x;
        v = *end == ',' ? end + 1 : end;
    }
    bt_source_config_t bc = BT_SOURCE_CONFIG_DEFAULT();
    s_b.priority = bc.stream_priority;
    s_b.busy = true;
    bench_aac_on_run = on_run;
    bench_aac_internal_ok = codec_aac_internal_room;
    if (xTaskCreatePinnedToCore(bench_task, "bench_aac", 4096, NULL, 2, NULL, 1) != pdPASS) {
        s_b.busy = false;
        cfg_console_reply(false, "no memory for the benchmark task");
        return 0;
    }
    cfg_console_reply(true, "bench aac started: %s, %u variant(s); RESULT lines follow, then BENCH DONE",
                      s_b.all ? "all cases" : argv[2], (unsigned)s_b.n);
    return 0;
}

void app_bench_aac_register(void)
{
    static const esp_console_cmd_t cmd = {
        .command = "bench",
        .help = "AAC encoder benchmark (test/bench cases; not while streaming)",
        .hint = "[aac [all|case,..] [variant,..]]",
        .func = cmd_bench,
    };
    cfg_console_register(&cmd);
}
