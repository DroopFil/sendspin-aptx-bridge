/*
 * Sampling profiler (diagnostic, CONFIG_SPROF_SAMPLER).
 *
 * A general purpose timer per core raises a level-1 interrupt with a period
 * that is not a multiple of the scheduler tick or of the packet period. The
 * handler reads the program counter the interrupted task was at: on entry
 * to the first interrupt level the FreeRTOS Xtensa port saves the task's
 * exception frame on its stack and stores the stack pointer in the task's
 * control block (pxTopOfStack, the block's first member); the frame's
 * second word is the interrupted pc. Each sample adds one to a histogram
 * entry keyed by (pc / 4, task), per core, in PSRAM.
 *
 * A level-1 interrupt cannot preempt code that runs with interrupts masked
 * (critical sections, interrupt handlers of any level): such time is
 * sampled where the mask is lifted, inside the routine that restores the
 * interrupt level. tools/sprof.py reports that share separately.
 *
 * Console: sprof start   clear the histograms and start sampling
 *          sprof stop    stop sampling
 *          sprof dump    print the histograms (PSTAT, PN, P0, P1, PEND lines)
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "driver/gptimer.h"
#include "esp_attr.h"
#include "esp_console.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "cfg_console.h"
#include "sprof.h"

#define HBITS   14
#define HSIZE   (1u << HBITS)
#define NTASK   64
#define PROBE   64

typedef struct {
    uint32_t key;
    uint32_t cnt;
} hent_t;

static hent_t *s_h[2];
static gptimer_handle_t s_timer[2];
static DRAM_ATTR TaskHandle_t s_task[NTASK];
static DRAM_ATTR volatile bool s_on;
static DRAM_ATTR uint32_t s_n[2], s_drop[2], s_nest[2], s_notask[2];

extern volatile uint32_t port_interruptNesting[portNUM_PROCESSORS];

static uint32_t IRAM_ATTR task_index(TaskHandle_t t)
{
    uint32_t h = ((uint32_t)t >> 3) & (NTASK - 1);
    for (uint32_t k = 0; k < NTASK; k++) {
        uint32_t i = (h + k) & (NTASK - 1);
        if (s_task[i] == t) {
            return i;
        }
        if (s_task[i] == NULL) {
            s_task[i] = t; /* one timer per core, each at level 1: never concurrent on one slot search */
            return i;
        }
    }
    return h;
}

static bool IRAM_ATTR on_alarm(gptimer_handle_t timer, const gptimer_alarm_event_data_t *ev, void *arg)
{
    (void)timer;
    (void)ev;
    (void)arg;
    int c = esp_cpu_get_core_id();
    if (!s_on) {
        return false;
    }
    TaskHandle_t t = xTaskGetCurrentTaskHandleForCore(c);
    if (t == NULL) {
        s_notask[c]++;
        return false;
    }
    if (port_interruptNesting[c] != 1) {
        s_nest[c]++;
        return false;
    }
    const uint32_t *frame = *(uint32_t *const *)t;
    uint32_t pc = frame[1];
    uint32_t key = (((pc - 0x40000000u) >> 2) << 6) | task_index(t);
    hent_t *h = s_h[c];
    uint32_t i = (key * 2654435761u) >> (32 - HBITS);
    for (uint32_t k = 0; k < PROBE; k++) {
        hent_t *e = &h[(i + k) & (HSIZE - 1)];
        if (e->key == key && e->cnt != 0) {
            e->cnt++;
            s_n[c]++;
            return false;
        }
        if (e->cnt == 0) {
            e->key = key;
            e->cnt = 1;
            s_n[c]++;
            return false;
        }
    }
    s_drop[c]++;
    return false;
}

typedef struct {
    SemaphoreHandle_t done;
    esp_err_t err;
} setup_t;

/* Runs pinned on each core: the timer's interrupt is allocated on the calling core. */
static void setup_task(void *arg)
{
    setup_t *su = arg;
    int c = esp_cpu_get_core_id();
    gptimer_config_t cfg = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000,
    };
    gptimer_event_callbacks_t cbs = { .on_alarm = on_alarm };
    gptimer_alarm_config_t al = {
        .alarm_count = c == 0 ? 937 : 1061,
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    };
    esp_err_t err = gptimer_new_timer(&cfg, &s_timer[c]);
    if (err == ESP_OK) {
        err = gptimer_register_event_callbacks(s_timer[c], &cbs, NULL);
    }
    if (err == ESP_OK) {
        err = gptimer_set_alarm_action(s_timer[c], &al);
    }
    if (err == ESP_OK) {
        err = gptimer_enable(s_timer[c]);
    }
    if (err == ESP_OK) {
        err = gptimer_start(s_timer[c]);
    }
    if (err != ESP_OK) {
        su->err = err;
    }
    xSemaphoreGive(su->done);
    vTaskDelete(NULL);
}

static esp_err_t sampler_init(void)
{
    if (s_h[0] != NULL) {
        return ESP_OK;
    }
    for (int c = 0; c < 2; c++) {
        s_h[c] = heap_caps_calloc(HSIZE, sizeof(hent_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_h[c] == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    setup_t su = { .done = xSemaphoreCreateBinary(), .err = ESP_OK };
    if (su.done == NULL) {
        return ESP_ERR_NO_MEM;
    }
    for (int c = 0; c < 2; c++) {
        if (xTaskCreatePinnedToCore(setup_task, "sprof", 3072, &su, configMAX_PRIORITIES - 1, NULL, c) != pdPASS) {
            su.err = ESP_ERR_NO_MEM;
            break;
        }
        xSemaphoreTake(su.done, portMAX_DELAY);
    }
    vSemaphoreDelete(su.done);
    return su.err;
}

static void clear(void)
{
    s_on = false;
    vTaskDelay(2);
    for (int c = 0; c < 2; c++) {
        memset(s_h[c], 0, HSIZE * sizeof(hent_t));
        s_n[c] = s_drop[c] = s_nest[c] = s_notask[c] = 0;
    }
}

static void dump(void)
{
    bool was = s_on;
    s_on = false;
    vTaskDelay(2);
    printf("PSTAT n0=%" PRIu32 " n1=%" PRIu32 " drop=%" PRIu32 "/%" PRIu32 " nest=%" PRIu32 "/%" PRIu32
           " notask=%" PRIu32 "/%" PRIu32 "\n",
           s_n[0], s_n[1], s_drop[0], s_drop[1], s_nest[0], s_nest[1], s_notask[0], s_notask[1]);
    /* Names of the tasks still alive; a deleted task's samples keep its number. */
    UBaseType_t n = uxTaskGetNumberOfTasks() + 4;
    TaskStatus_t *ts = heap_caps_calloc(n, sizeof(TaskStatus_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ts != NULL) {
        n = uxTaskGetSystemState(ts, n, NULL);
        for (int k = 0; k < NTASK; k++) {
            for (UBaseType_t j = 0; s_task[k] != NULL && j < n; j++) {
                if (ts[j].xHandle == s_task[k]) {
                    printf("PN %d %s\n", k, ts[j].pcTaskName);
                }
            }
        }
        heap_caps_free(ts);
    }
    char line[128];
    for (int c = 0; c < 2; c++) {
        int len = 0;
        for (uint32_t i = 0; i < HSIZE; i++) {
            hent_t e = s_h[c][i];
            if (e.cnt == 0) {
                continue;
            }
            len += snprintf(line + len, sizeof(line) - len, " %" PRIx32 ":%" PRIx32, e.key, e.cnt);
            if (len > 100) {
                printf("P%d%s\n", c, line);
                len = 0;
                vTaskDelay(1);
            }
        }
        if (len > 0) {
            printf("P%d%s\n", c, line);
        }
    }
    printf("PEND\n");
    s_on = was;
}

static int cmd_sprof(int argc, char **argv)
{
    if (argc != 2) {
        cfg_console_reply(false, "usage: sprof start|stop|clear|dump");
        return 1;
    }
    esp_err_t err = sampler_init();
    if (err != ESP_OK) {
        cfg_console_reply(false, "sprof: %s", esp_err_to_name(err));
        return 1;
    }
    if (strcmp(argv[1], "start") == 0) {
        clear();
        s_on = true;
    } else if (strcmp(argv[1], "stop") == 0) {
        s_on = false;
    } else if (strcmp(argv[1], "clear") == 0) {
        bool was = s_on;
        clear();
        s_on = was;
    } else if (strcmp(argv[1], "dump") == 0) {
        dump();
    } else {
        cfg_console_reply(false, "usage: sprof start|stop|clear|dump");
        return 1;
    }
    cfg_console_reply(true, "sprof %s n0=%" PRIu32 " n1=%" PRIu32, argv[1], s_n[0], s_n[1]);
    return 0;
}

void sprof_register(void)
{
    static const esp_console_cmd_t c = {
        .command = "sprof",
        .help = "sampling profiler: start|stop|clear|dump (diagnostic)",
        .func = cmd_sprof,
    };
    cfg_console_register(&c);
}
