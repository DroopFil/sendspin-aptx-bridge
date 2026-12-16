/* rcv_update.c - see rcv_update.h. */

#include "rcv_update.h"

#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "ota_dev.h"
#include "ota_stream.h"
#include "rcv_status.h"

static const char *TAG = "rcv_update";

static volatile bool s_busy;
static volatile int64_t s_touch_us;

/* Retries between two power-ons: survives the software restarts of the
 * retry itself; a power cycle leaves arbitrary data, which the magic turns
 * into a fresh count. */
#define RETRY_MAGIC 0x52435652u
static RTC_NOINIT_ATTR uint32_t s_retry_magic, s_retry_count;

const esp_partition_t *rcv_app_partition(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
}

bool rcv_update_busy(void)
{
    return s_busy || ota_worker_busy();
}

void rcv_update_touch(void)
{
    s_touch_us = esp_timer_get_time();
}

static void do_restart(void *arg)
{
    (void)arg;
    esp_restart();
}

static void restart_soon(void)
{
    static esp_timer_handle_t t;
    const esp_timer_create_args_t a = { .callback = do_restart, .name = "rcv_restart" };
    if (t || esp_timer_create(&a, &t) == ESP_OK) {
        esp_timer_start_once(t, 500 * 1000);     /* the reply goes out first */
    } else {
        esp_restart();
    }
}

/* --- Stream into the application slot ------------------------------------------------------ */

typedef struct {
    const esp_partition_t *part;
    esp_ota_handle_t h;
    uint32_t total;
    int64_t t_begin, t_end, t_select, t_done;   /* esp_timer_get_time() at each step, 0: not reached */
} up_ctx_t;

static int u_begin(void *c, uint32_t size)
{
    up_ctx_t *u = c;
    (void)size;
    rcv_status_progress(RCV_PHASE_WRITE, 0, u->total);
    u->t_begin = esp_timer_get_time();
    return esp_ota_begin(u->part, OTA_WITH_SEQUENTIAL_WRITES, &u->h) == ESP_OK ? 0 : -1;
}

static int u_write(void *c, const uint8_t *d, uint32_t len)
{
    return esp_ota_write(((up_ctx_t *)c)->h, d, len) == ESP_OK ? 0 : -1;
}

/* esp_ota_end() and esp_ota_set_boot_partition() verify the whole image on
 * the caller's stack: on the worker. */
static esp_err_t job_end(void *arg)
{
    return esp_ota_end(*(esp_ota_handle_t *)arg);
}

static esp_err_t job_select(void *arg)
{
    return esp_ota_set_boot_partition((const esp_partition_t *)arg);
}

static int u_end(void *c)
{
    up_ctx_t *u = c;
    rcv_status_progress(RCV_PHASE_CHECK, u->total, u->total);
    u->t_end = esp_timer_get_time();
    esp_err_t err = ota_worker_run(job_end, &u->h, true);
    u->h = 0;
    return err == ESP_OK ? 0 : -1;
}

static int u_select(void *c)
{
    up_ctx_t *u = c;
    rcv_status_progress(RCV_PHASE_SELECT, u->total, u->total);
    u->t_select = esp_timer_get_time();
    int rc = ota_worker_run(job_select, (void *)u->part, true) == ESP_OK ? 0 : -1;
    u->t_done = esp_timer_get_time();
    return rc;
}

static esp_err_t reply(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, text);
}

esp_err_t rcv_update_upload(httpd_req_t *req, bool has_sha, const uint8_t sha256[32])
{
    const esp_partition_t *app = rcv_app_partition();
    if (!app) {
        return reply(req, "503 Service Unavailable", "no application slot in this layout");
    }
    if (rcv_update_busy()) {
        return reply(req, "409 Conflict", "busy");
    }
    s_busy = true;
    /* The application must be built for this chip revision range, like
     * recovery itself: both share the bootloader and the external-RAM
     * workaround. */
    esp_image_header_t own;
    if (esp_partition_read(esp_ota_get_running_partition(), 0, &own, sizeof(own)) != ESP_OK) {
        s_busy = false;
        return reply(req, "500 Internal Server Error", "own image header not readable");
    }
    up_ctx_t ctx = { .part = app, .total = (uint32_t)req->content_len };
    ota_stream_ops_t ops = { &ctx, u_begin, u_write, u_end, u_select };
    ota_stream_cfg_t cfg = {
        .project = "aptx_bridge", .caps = BRIDGE_CAP_CONFIRMS, .chip_rev = ota_dev_chip_rev(),
        .rev_min = own.min_chip_rev_full, .rev_max = own.max_chip_rev_full,
        .total = (uint32_t)req->content_len, .part_size = app->size,
        .sha = ota_dev_sha256(), .has_sha = has_sha,
    };
    if (has_sha) {
        memcpy(cfg.sha256, sha256, 32);
    }
    ota_stream_t st;
    ota_stream_start(&st, &cfg, &ops);
    rcv_status_progress(RCV_PHASE_RECEIVE, 0, cfg.total);
    const int64_t t_start = esp_timer_get_time();
    static uint8_t buf[2048];
    uint32_t got = 0;
    int timeouts = 0;
    ota_stream_err_t e = st.failed ? st.err : OTA_STREAM_OK;
    while (e == OTA_STREAM_OK && got < cfg.total) {
        size_t want = cfg.total - got < sizeof(buf) ? cfg.total - got : sizeof(buf);
        int n = httpd_req_recv(req, (char *)buf, want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 6) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        timeouts = 0;
        got += (uint32_t)n;
        e = ota_stream_feed(&st, buf, (size_t)n);
        rcv_status_progress(st.begun ? RCV_PHASE_WRITE : RCV_PHASE_RECEIVE, got, cfg.total);
        rcv_update_touch();
    }
    e = ota_stream_finish(&st);
    /* Where the time of an install goes: head, receive and write (erase as
     * the data arrives), the whole-image check of esp_ota_end, the select. */
    if (ctx.t_begin) {
        const int64_t t_end = ctx.t_end ? ctx.t_end : esp_timer_get_time();
        ESP_LOGI(TAG, "install times: head %u ms, receive+write %u ms (%u KB/s), check %u ms, select %u ms",
                 (unsigned)((ctx.t_begin - t_start) / 1000), (unsigned)((t_end - ctx.t_begin) / 1000),
                 (unsigned)(t_end > ctx.t_begin ? (uint64_t)got * 1000 / (uint64_t)(t_end - ctx.t_begin) : 0),
                 (unsigned)(ctx.t_end && ctx.t_select ? (ctx.t_select - ctx.t_end) / 1000 : 0),
                 (unsigned)(ctx.t_done ? (ctx.t_done - ctx.t_select) / 1000 : 0));
    }
    if (ctx.h) {
        esp_ota_abort(ctx.h);
    }
    if (e == OTA_STREAM_OK) {
        ESP_LOGI(TAG, "install: %s written and selected; restarting", st.info.version);
        rcv_status_progress(RCV_PHASE_DONE, cfg.total, cfg.total);
        reply(req, "202 Accepted", "installed; restarting into the application");
        restart_soon();
        return ESP_OK;                   /* s_busy stays set until the restart */
    }
    const char *why = e == OTA_STREAM_IMAGE ? ota_img_err_name(st.img_err) : ota_stream_err_name(e);
    ESP_LOGW(TAG, "install: %s after %u of %u octets%s", why, (unsigned)got, (unsigned)cfg.total,
             ota_stream_touched(&st) ? " (application slot changed)" : "");
    (void)ota_dev_last_store(why);
    rcv_status_set_last(why);
    if (ota_stream_touched(&st)) {
        /* The slot may still hold a complete image (a wrong file digest):
         * it must not be started. */
        (void)esp_partition_erase_range(app, 0, app->erase_size);
        rcv_status_app_gone();
    }
    rcv_status_progress(RCV_PHASE_IDLE, 0, 0);
    s_busy = false;
    char text[120];
    snprintf(text, sizeof(text), "%s: %s", why,
             ota_stream_touched(&st) ? "no valid application now; upload again"
                                     : "refused before anything was erased");
    return reply(req, ota_stream_touched(&st) ? "500 Internal Server Error" : "422 Unprocessable Entity", text);
}

/* --- Starting the application ----------------------------------------------------------------- */

static esp_err_t job_check_app(void *arg)
{
    const esp_partition_t *app = arg;
    const esp_partition_pos_t pos = { .offset = app->address, .size = app->size };
    esp_image_metadata_t meta;
    return esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, &meta);
}

esp_err_t rcv_update_boot_app(void)
{
    const esp_partition_t *app = rcv_app_partition();
    if (rcv_update_busy()) {
        return ESP_ERR_INVALID_STATE;
    }
    const esp_err_t chk = app ? ota_worker_run(job_check_app, (void *)app, true) : ESP_ERR_NOT_FOUND;
    if (chk == ESP_ERR_NO_MEM || chk == ESP_ERR_TIMEOUT) {
        return chk;                      /* not checked: says nothing about the application */
    }
    if (chk != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    s_busy = true;
    esp_err_t err = ota_worker_run(job_select, (void *)app, true);
    if (err != ESP_OK) {
        s_busy = false;
        return err;
    }
    ESP_LOGI(TAG, "starting the application");
    restart_soon();
    return ESP_OK;
}

/* --- Retry --------------------------------------------------------------------------------------- */

static rcv_reason_t s_reason;
static bool s_app_valid;

static void on_retry_tick(void *arg)
{
    (void)arg;
    uint32_t idle_ms = (uint32_t)((esp_timer_get_time() - s_touch_us) / 1000);
    if (!rcv_update_busy() && rcv_retry_due(s_reason, s_app_valid, idle_ms, s_retry_count)) {
        if (rcv_retry_counts(s_reason)) {
            s_retry_count++;
            ESP_LOGI(TAG, "no client for %u s: trying the application again (%u of %u)", (unsigned)(idle_ms / 1000),
                     (unsigned)s_retry_count, (unsigned)RCV_RETRY_MAX);
        } else {
            ESP_LOGI(TAG, "no client for %u s since recovery was requested: starting the application again",
                     (unsigned)(idle_ms / 1000));
        }
        rcv_update_touch();
        if (rcv_update_boot_app() == ESP_ERR_NOT_FOUND) {
            s_app_valid = false;         /* a check that could not run leaves it for the next retry */
        }
    }
}

void rcv_update_start_retry(rcv_reason_t reason, bool app_valid)
{
    if (s_retry_magic != RETRY_MAGIC) {
        s_retry_magic = RETRY_MAGIC;
        s_retry_count = 0;
    }
    s_reason = reason;
    s_app_valid = app_valid;
    rcv_update_touch();
    static esp_timer_handle_t t;
    if (t) {
        return;
    }
    const esp_timer_create_args_t a = { .callback = on_retry_tick, .name = "rcv_retry" };
    if (esp_timer_create(&a, &t) == ESP_OK) {
        esp_timer_start_periodic(t, 60ull * 1000 * 1000);
    }
}
