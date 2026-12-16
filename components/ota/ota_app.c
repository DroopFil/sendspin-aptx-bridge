/* ota_app.c - see ota_app.h. Decisions in core/ota_app_logic.c and
 * core/ota_stream.c (host-tested); this file is the device glue. */

#include "ota_app.h"

#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_console.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "lwip/sockets.h"
#include "psa/crypto.h"
#include "esp_random.h"
#include "nvs.h"

#include "cfg_console.h"
#include "cfg_nvs_keys.h"
#include "cfg_restart.h"
#include "cfg_settings.h"
#include "cfg_wifi.h"
#include "ota_access.h"
#include "ota_app_logic.h"
#include "ota_dev.h"
#include "ota_stream.h"
#include "ota_trigger.h"

static const char *TAG = "ota";

/* Survives software and watchdog restarts; a power cycle leaves arbitrary
 * data, which the magic turns into a fresh count (ota_health.h). */
static RTC_NOINIT_ATTR ota_bootloop_t s_loop;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static ota_probation_t s_prob;           /* under s_mux */
static ota_app_boot_t s_boot;
static esp_timer_handle_t s_timer;
static bool s_loop_cleared;
static int s_recovery_valid = -1;        /* -1: not checked yet */
/* Network trigger. */
static volatile bool s_streaming;
static volatile uint32_t s_trig_refused;  /* refused keys since start */
static volatile uint16_t s_trig_port;     /* 0 while not listening */
static const char *volatile s_trig_why = "not started";

/* --- Worker jobs ------------------------------------------------------------------------- */

static esp_err_t job_confirm(void *arg)
{
    (void)arg;
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "update confirmed");
        char last[OTA_LAST_MAX];
        snprintf(last, sizeof(last), "ok %s", esp_app_get_description()->version);
        (void)ota_dev_last_store(last);
    } else {
        ESP_LOGE(TAG, "confirmation: %s", esp_err_to_name(err));
    }
    return err;
}

static esp_err_t job_rollback(void *arg)
{
    (void)arg;
    ESP_LOGE(TAG, "update not healthy in time: back to recovery");
    (void)ota_dev_last_store("rolled_back");
    /* Marks this image INVALID and restarts; with no other valid entry the
     * bootloader starts recovery, which shows the aborted image. */
    esp_err_t err = esp_ota_mark_app_invalid_rollback_and_reboot();
    ESP_LOGE(TAG, "rollback: %s", esp_err_to_name(err));
    return err;
}

static esp_err_t job_noop(void *arg)
{
    (void)arg;
    return ESP_OK;
}

/* The recovery image's slot. */
static const esp_partition_t *rcv_part(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
}

static esp_err_t job_check_recovery(void *arg)
{
    (void)arg;
    const esp_partition_t *f = rcv_part();
    if (!f) {
        return ESP_ERR_NOT_FOUND;
    }
    const esp_partition_pos_t pos = { .offset = f->address, .size = f->size };
    esp_image_metadata_t meta;
    return esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, &meta);
}

/*
 * Where the update's flash steps run. Each needs a task whose stack is in
 * internal RAM (the flash cache is off while they write), and checking an
 * image hashes it on that stack. A task created for the purpose needs one
 * contiguous block of several KB at the moment of the request, which a
 * heap split by a stream's allocations often does not have: the request
 * would be refused although the update itself needs no memory. So the
 * steps run on a task that exists anyway:
 *   - inline on the recovery-image writer task, whose stack is sized for
 *     them (it is the only caller there);
 *   - else on the host task (ota_set_host(), the application's task),
 *     which runs the job and wakes the caller; one job at a time;
 *   - else (before a host is named, at start-up) on the update worker.
 */
static TaskHandle_t s_trig_req_task;
static volatile bool s_req_job;   /* a job runs on the writer or the host task (ota_busy()) */

#define OTA_HOST_WAIT_MS 15000    /* for the host to take a job up and run it */

static ota_host_post_t s_host_post;
static TaskHandle_t s_host_task;
static StaticSemaphore_t s_host_lock_buf, s_host_done_buf;
static SemaphoreHandle_t s_host_lock;    /* binary: one job at a time; given back by whoever ends the job */
static SemaphoreHandle_t s_host_done;    /* binary: the job ran */
static portMUX_TYPE s_host_mux = portMUX_INITIALIZER_UNLOCKED;
static struct {
    ota_job_fn_t fn;
    void *arg;
    esp_err_t result;
    bool pending;     /* posted, not run yet */
    bool orphan;      /* its caller stopped waiting: the host gives the lock back */
} s_hj;               /* under s_host_mux */

static esp_err_t run_inline(ota_job_fn_t fn, void *arg)
{
    s_req_job = true;
    const esp_err_t err = fn(arg);
    s_req_job = false;
    return err;
}

/* Runs fn on the host task and returns its result; ESP_ERR_TIMEOUT when the
 * host does not take it up in time (the job may still run later). */
static esp_err_t host_run(ota_job_fn_t fn, void *arg)
{
    if (xSemaphoreTake(s_host_lock, pdMS_TO_TICKS(OTA_HOST_WAIT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    (void)xSemaphoreTake(s_host_done, 0);
    taskENTER_CRITICAL(&s_host_mux);
    s_hj.fn = fn;
    s_hj.arg = arg;
    s_hj.result = ESP_FAIL;
    s_hj.pending = true;
    s_hj.orphan = false;
    taskEXIT_CRITICAL(&s_host_mux);
    if (!s_host_post()) {
        taskENTER_CRITICAL(&s_host_mux);
        const bool still = s_hj.pending;   /* an earlier wake-up may have run it meanwhile */
        s_hj.pending = false;
        taskEXIT_CRITICAL(&s_host_mux);
        if (still) {
            xSemaphoreGive(s_host_lock);
            return ESP_ERR_TIMEOUT;
        }
    }
    if (xSemaphoreTake(s_host_done, pdMS_TO_TICKS(OTA_HOST_WAIT_MS)) != pdTRUE) {
        taskENTER_CRITICAL(&s_host_mux);
        const bool left = s_hj.pending;
        s_hj.orphan = left;
        taskEXIT_CRITICAL(&s_host_mux);
        if (left) {
            return ESP_ERR_TIMEOUT;        /* the host gives the lock back when it has run it */
        }
        (void)xSemaphoreTake(s_host_done, portMAX_DELAY);   /* it ended just now */
    }
    const esp_err_t r = s_hj.result;
    xSemaphoreGive(s_host_lock);
    return r;
}

void ota_set_host(void *task, ota_host_post_t post)
{
    if (s_host_lock == NULL) {
        s_host_lock = xSemaphoreCreateBinaryStatic(&s_host_lock_buf);
        s_host_done = xSemaphoreCreateBinaryStatic(&s_host_done_buf);
        xSemaphoreGive(s_host_lock);
    }
    s_host_task = (TaskHandle_t)task;
    s_host_post = task != NULL ? post : NULL;
}

void ota_host_run(void)
{
    taskENTER_CRITICAL(&s_host_mux);
    const bool go = s_hj.pending;
    const ota_job_fn_t fn = s_hj.fn;
    void *const arg = s_hj.arg;
    taskEXIT_CRITICAL(&s_host_mux);
    if (!go) {
        return;   /* a wake-up whose job was withdrawn or already run */
    }
    const esp_err_t r = run_inline(fn, arg);
    taskENTER_CRITICAL(&s_host_mux);
    s_hj.result = r;
    s_hj.pending = false;
    const bool orphan = s_hj.orphan;
    taskEXIT_CRITICAL(&s_host_mux);
    xSemaphoreGive(orphan ? s_host_lock : s_host_done);
}

static esp_err_t run_job(ota_job_fn_t fn, void *arg)
{
    const TaskHandle_t me = xTaskGetCurrentTaskHandle();
    if ((s_trig_req_task != NULL && me == s_trig_req_task) || (s_host_task != NULL && me == s_host_task)) {
        return run_inline(fn, arg);
    }
    if (s_host_post != NULL) {
        return host_run(fn, arg);
    }
    return ota_worker_run(fn, arg, true);
}

bool ota_busy(void)
{
    return s_req_job || ota_worker_busy();
}

/*
 * The recovery image as checked now. Only a valid result is kept: a check
 * that failed is repeated at the next request, because a failure inside
 * the check (no memory for a flash mapping, for example) cannot be told
 * apart from a damaged image, and a kept "damaged" would refuse every
 * hand-over until a restart. A check that could not run says so.
 */
static ota_rcv_t rcv_check(void)
{
    if (s_recovery_valid != 1) {
        const esp_err_t err = run_job(job_check_recovery, NULL);
        if (err == ESP_ERR_NO_MEM) {
            return OTA_RCV_NO_MEMORY;
        }
        if (err == ESP_ERR_TIMEOUT) {
            return OTA_RCV_BUSY;
        }
        s_recovery_valid = err == ESP_OK;
    }
    return s_recovery_valid == 1 ? OTA_RCV_VALID : OTA_RCV_DAMAGED;
}

static bool recovery_valid(void)
{
    return rcv_check() == OTA_RCV_VALID;
}

static char s_rcvimg_last[48];           /* last recovery-image result, for ota status */

/* For ota status: the recovery image as last checked (no check started here). */
static const char *rcv_state_text(void)
{
    return s_recovery_valid < 0 ? "unchecked" : s_recovery_valid ? "valid" : "damaged";
}

/* The recovery slot is selected: the next restart starts recovery,
 * whatever the probation state says. */
static volatile bool s_leaving;

/* esp_ota_set_boot_partition() checks the recovery image and writes the
 * otadata entry that selects it (state NEW; recovery confirms itself at
 * its start). */
static esp_err_t job_select_recovery(void *arg)
{
    (void)arg;
    const esp_partition_t *f = rcv_part();
    esp_err_t err = f ? esp_ota_set_boot_partition(f) : ESP_ERR_NOT_FOUND;
    if (err == ESP_OK) {
        s_leaving = true;
    }
    return err;
}

/* Selects recovery (run_job()); the restart is the caller's, through
 * cfg_restart(). */
static esp_err_t prepare_recovery(void)
{
    if (!s_boot.available) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (ota_worker_busy()) {
        return ESP_ERR_INVALID_STATE;
    }
    return run_job(job_select_recovery, NULL);
}

esp_err_t ota_request_recovery(void)
{
    esp_err_t err = prepare_recovery();
    if (err != ESP_OK) {
        return err;
    }
    ESP_LOGI(TAG, "restarting into recovery");
    return cfg_restart(false);           /* the guard lets it pass (s_leaving) */
}

/* --- Health ------------------------------------------------------------------------------- */

void ota_health_report(ota_health_bit_t bit)
{
    taskENTER_CRITICAL(&s_mux);
    ota_probation_report(&s_prob, bit);
    taskEXIT_CRITICAL(&s_mux);
}

static void on_wifi(bool up, void *ctx)
{
    (void)ctx;
    if (up) {
        ota_health_report(OTA_HEALTH_WIFI);
    }
}

/* Every second until the verdict is out and the restart-loop count is
 * cleared; runs in the esp_timer task, which never touches flash itself. */
static void on_tick(void *arg)
{
    (void)arg;
    uint32_t up_s = (uint32_t)(esp_timer_get_time() / 1000000);
    taskENTER_CRITICAL(&s_mux);
    ota_verdict_t v = ota_probation_tick(&s_prob, up_s);
    bool pending = ota_probation_pending(&s_prob);
    taskEXIT_CRITICAL(&s_mux);
    if (v == OTA_VERDICT_CONFIRM) {
        (void)ota_worker_run(job_confirm, NULL, false);
    } else if (v == OTA_VERDICT_ROLLBACK) {
        (void)ota_worker_run(job_rollback, NULL, false);
    }
    if (!s_loop_cleared && up_s >= OTA_BOOTLOOP_STABLE_S) {
        ota_bootloop_stable(&s_loop);
        s_loop_cleared = true;
    }
    if (!pending && s_loop_cleared) {
        ota_worker_keep(false);
        esp_timer_stop(s_timer);
    }
}

/* --- Deliberate restarts (cfg_restart.h) ------------------------------------------------- */

static esp_err_t restart_guard(bool force)
{
    if (s_leaving) {
        return ESP_OK;
    }
    taskENTER_CRITICAL(&s_mux);
    ota_restart_t r = ota_probation_restart(&s_prob);
    taskEXIT_CRITICAL(&s_mux);
    if (r == OTA_RESTART_GO) {
        return ESP_OK;
    }
    if (r == OTA_RESTART_CONFIRM_THEN_GO) {
        if (ota_worker_run(job_confirm, NULL, true) == ESP_OK) {
            taskENTER_CRITICAL(&s_mux);
            ota_probation_confirmed(&s_prob);
            taskEXIT_CRITICAL(&s_mux);
            return ESP_OK;
        }
    }
    /* Not confirmed: a forced restart goes ahead and the bootloader
     * returns to recovery; otherwise the caller reports it. */
    return force ? ESP_OK : ESP_ERR_INVALID_STATE;
}

/* --- Status and console ------------------------------------------------------------------- */

void ota_get_status(ota_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->available = s_boot.available;
    taskENTER_CRITICAL(&s_mux);
    out->on_probation = ota_probation_pending(&s_prob);
    out->health = s_prob.health.have;
    taskEXIT_CRITICAL(&s_mux);
    esp_ota_img_states_t st;
    out->confirmed = esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK &&
                     st == ESP_OTA_IMG_VALID;
    snprintf(out->running, sizeof(out->running), "%s", esp_app_get_description()->version);
    ota_dev_last_load(out->last, sizeof(out->last));
    out->worker_stack_free = ota_worker_stack_free();
}

static void key_load(char *out, size_t len)
{
    out[0] = '\0';
    nvs_handle_t h;
    if (nvs_open(CFG_NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        size_t n = len;
        if (nvs_get_str(h, CFG_NVS_KEY_OTA_KEY, out, &n) != ESP_OK) {
            out[0] = '\0';
        }
        nvs_close(h);
    }
}

/*
 * The key for checks on any task (the status page checks every request on
 * the server's task, whose stack is in external RAM and must not read
 * NVS): a salted SHA-256 of it in RAM, not the key itself. Refreshed where
 * the key is read at start and where it is written.
 */
static portMUX_TYPE s_kd_mux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t s_kd_salt[16];
static uint8_t s_kd[32];
static bool s_kd_set;

/* false when the digest could not be formed; out is then zero (and never matches: see ota_key_matches()). */
static bool key_digest(const uint8_t salt[16], const char *key, uint8_t out[32])
{
    psa_crypto_init();
    psa_hash_operation_t op = psa_hash_operation_init();
    size_t n = 0;
    bool ok = psa_hash_setup(&op, PSA_ALG_SHA_256) == PSA_SUCCESS && psa_hash_update(&op, salt, 16) == PSA_SUCCESS &&
              psa_hash_update(&op, (const uint8_t *)key, strlen(key)) == PSA_SUCCESS &&
              psa_hash_finish(&op, out, 32, &n) == PSA_SUCCESS && n == 32;
    if (!ok) {
        psa_hash_abort(&op);
        memset(out, 0, 32);
    }
    return ok;
}

static void key_cache(const char *key)
{
    uint8_t salt[16], d[32];
    esp_fill_random(salt, sizeof(salt));
    const bool set = ota_key_valid(key);
    if (!set || !key_digest(salt, key, d)) {
        memset(d, 0, sizeof(d));   /* a stored key whose digest failed: set, and nothing matches */
    }
    taskENTER_CRITICAL(&s_kd_mux);
    memcpy(s_kd_salt, salt, sizeof(salt));
    memcpy(s_kd, d, sizeof(d));
    s_kd_set = set;
    taskEXIT_CRITICAL(&s_kd_mux);
    memset(d, 0, sizeof(d));
}

static void key_cache_load(void)
{
    char key[65];
    key_load(key, sizeof(key));
    key_cache(key);
    memset(key, 0, sizeof(key));
}

bool ota_key_is_set(void)
{
    return s_kd_set;
}

bool ota_key_matches(const char *given)
{
    if (given == NULL || given[0] == '\0' || strlen(given) > OTA_KEY_MAX) {
        return false;
    }
    uint8_t salt[16], want[32], got[32];
    bool set;
    taskENTER_CRITICAL(&s_kd_mux);
    set = s_kd_set;
    memcpy(salt, s_kd_salt, sizeof(salt));
    memcpy(want, s_kd, sizeof(want));
    taskEXIT_CRITICAL(&s_kd_mux);
    if (!set) {
        return false;
    }
    const bool formed = key_digest(salt, given, got);
    unsigned diff = formed ? 0 : 1;
    for (size_t i = 0; i < sizeof(got); i++) {
        diff |= (unsigned)(got[i] ^ want[i]);
    }
    memset(got, 0, sizeof(got));
    memset(want, 0, sizeof(want));
    return diff == 0;
}

static esp_err_t key_store(const char *key)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(CFG_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_str(h, CFG_NVS_KEY_OTA_KEY, key);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    return err;
}

static void trig_key_refresh(void);
static uint32_t trig_req_stack_free(void);

/* The class of a failed step, for its answer. */
static ota_trig_fail_t fail_of(esp_err_t err)
{
    return err == ESP_ERR_INVALID_STATE ? OTA_TRIG_FAIL_BUSY
         : err == ESP_ERR_NO_MEM        ? OTA_TRIG_FAIL_NO_MEMORY
         : err == ESP_ERR_TIMEOUT       ? OTA_TRIG_FAIL_TIMEOUT
                                        : OTA_TRIG_FAIL_OTHER;
}

static bool cmd_allowed(ota_app_cmd_t c)
{
    bool probation;
    taskENTER_CRITICAL(&s_mux);
    probation = ota_probation_pending(&s_prob);
    taskEXIT_CRITICAL(&s_mux);
    const ota_rcv_t rcv = s_boot.available ? rcv_check() : OTA_RCV_DAMAGED;
    ota_app_cmd_verdict_t v = ota_app_cmd_check_rcv(c, s_boot.available, rcv, probation, ota_worker_busy());
    if (v != OTA_CMD_OK) {
        cfg_console_reply(false, "%s", ota_app_cmd_verdict_text(v));
        return false;
    }
    return true;
}

static int cmd_ota(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "status") == 0) {
        ota_status_t s;
        ota_get_status(&s);
        if (s_trig_port) {
            cfg_console_reply(true, "image=app version=%s available=%d state=%s health=0x%x last=%s worker_stack_free=%u "
                              "request_stack_free=%u trigger=%u trigger_refused=%u recovery=%s recovery_last=%s",
                              s.running, s.available,
                              s.on_probation ? "probation" : (s.confirmed ? "confirmed" : "as_is"),
                              (unsigned)s.health, s.last[0] ? s.last : "-", (unsigned)s.worker_stack_free,
                              (unsigned)trig_req_stack_free(), (unsigned)s_trig_port, (unsigned)s_trig_refused,
                              rcv_state_text(),
                              s_rcvimg_last[0] ? s_rcvimg_last : "-");
        } else {
            cfg_console_reply(true, "image=app version=%s available=%d state=%s health=0x%x last=%s worker_stack_free=%u "
                              "request_stack_free=%u trigger=off (%s) trigger_refused=%u recovery=%s recovery_last=%s",
                              s.running, s.available,
                              s.on_probation ? "probation" : (s.confirmed ? "confirmed" : "as_is"),
                              (unsigned)s.health, s.last[0] ? s.last : "-", (unsigned)s.worker_stack_free,
                              (unsigned)trig_req_stack_free(), s_trig_why, (unsigned)s_trig_refused, rcv_state_text(),
                              s_rcvimg_last[0] ? s_rcvimg_last : "-");
        }
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "recovery") == 0) {
        if (!cmd_allowed(OTA_CMD_RECOVERY)) {
            return 0;
        }
        cfg_console_reply(true, "restarting into recovery");
        esp_err_t err = ota_request_recovery();
        ota_trig_out_t a;
        ota_trig_fail_answer(fail_of(err), false, &a);
        cfg_console_reply(false, "%s (%s)", a.text, esp_err_to_name(err));
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "key") == 0) {
        /* Whether one is stored, never the key: a console can be reachable
         * over the network. A forgotten key is replaced, not read back. */
        cfg_console_reply(true, "ota_key=%s", ota_key_is_set() ? "<set>" : "<none> (set one with: ota key <new-key>)");
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "key") == 0) {
        if (!ota_key_valid(argv[2])) {
            cfg_console_reply(false, "key must be 8..63 printable ASCII characters");
            return 0;
        }
        esp_err_t err = ota_set_key(argv[2]);
        if (err == ESP_OK) {
            cfg_console_reply(true, "stored");
        } else {
            cfg_console_reply(false, "%s: %s", cfg_store_fail_text(err), esp_err_to_name(err));
        }
        return 0;
    }
    cfg_console_reply(false, "usage: ota status|recovery|key [new-key]");
    return 0;
}

static const esp_console_cmd_t s_cmd = {
    .command = "ota",
    .help = "Update state; restart into recovery (for an upload on its page); "
            "show whether the access key of the page, the update port and recovery is set, or set it",
    .hint = "status|recovery|key [new-key]",
    .func = cmd_ota,
};

/* --- Network trigger (ota_trigger.h) ------------------------------------------------------ */

/*
 * The listener task does all socket work: it waits for the network, the
 * stored key and a connection, reads the request, checks the key against
 * the digest kept in RAM (ota_key_matches(), no NVS) and decides. It never
 * touches the flash itself, so its stack is in external RAM and the update
 * port holds no internal stack. The steps of a restart into recovery that
 * do touch the flash (the recovery image's check, its selection, the
 * restart) run through run_job() on the host task, whose stack exists
 * anyway: such a request takes no block from the internal heap and is
 * served however that heap is split. A new recovery image is written as it
 * arrives, for the whole transfer, which needs a writer with an internal
 * stack of its own: that request gets a task created for it and is refused
 * with "no memory" when the heap has no block for its stack. Requests are
 * served one at a time, and the pause after a refused key delays the next.
 */
#define TRIG_LISTEN_STACK 6144           /* external RAM: sockets, the parse, the key digest, the answer */
/* Internal RAM, only while a recovery image is received. Its deepest path
 * (the image's check at the end of the transfer, through the stream
 * checks, with a receive buffer and the answer text on the stack) needs
 * the depth of esp_image_verify() on top of the transfer's. */
#define TRIG_REQ_STACK    7168
#define TRIG_PRIO    2
#define TRIG_CORE    1
#define TRIG_IO_MS   5000                /* per receive; a request must be complete within 10 s */

static volatile bool s_trig_keyed;       /* a valid key is stored; set where it is read or written */
static TaskHandle_t s_trig_listener;
static ota_trig_req_t *s_trig_rq;        /* external RAM; the listener's, lent to the writer while it runs */
static uint32_t s_trig_fails_in_row;     /* refused keys in a row; the listener's */
static int s_trig_fd = -1;               /* the connection lent to the writer */
static const uint8_t *s_trig_rest;       /* body octets the listener read past the head */
static size_t s_trig_rest_len;
static volatile uint32_t s_trig_req_stack_free = UINT32_MAX; /* lowest free stack of a writer task */

static void trig_key_refresh(void)
{
    char key[65];
    key_load(key, sizeof(key));
    s_trig_keyed = ota_trig_should_listen(key);
    memset(key, 0, sizeof(key));
}

/* For ota status: 0 before the first recovery image. */
static uint32_t trig_req_stack_free(void)
{
    const uint32_t v = s_trig_req_stack_free;
    return v == UINT32_MAX ? 0 : v;
}

void ota_set_streaming(bool on)
{
    s_streaming = on;
}

static void trig_answer(int fd, int status, const char *text)
{
    const char *reason = status == 202 ? "Accepted" : status == 400 ? "Bad Request" : status == 403 ? "Forbidden"
                       : status == 404 ? "Not Found" : status == 405 ? "Method Not Allowed" : status == 200 ? "OK"
                       : status == 411 ? "Length Required" : status == 422 ? "Unprocessable Entity"
                       : status == 409 ? "Conflict" : status == 413 ? "Payload Too Large"
                       : status == 503 ? "Service Unavailable" : "Internal Server Error";
    char buf[320];
    int n = snprintf(buf, sizeof(buf),
                     "HTTP/1.1 %d %s\r\nContent-Type: text/plain\r\nConnection: close\r\nContent-Length: %u\r\n%s\r\n%s\n",
                     status, reason, (unsigned)strlen(text) + 1, status == 405 ? "Allow: POST\r\n" : "", text);
    if (n > 0) {
        send(fd, buf, (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1), 0);
    }
}

/* A refused key: counted, answered, and the next request waits. */
static void trig_refused(int fd, const ota_trig_out_t *out)
{
    s_trig_refused++;
    s_trig_fails_in_row++;
    trig_answer(fd, out->status, out->text);
    ESP_LOGW(TAG, "trigger: refused key (%u in a row)", (unsigned)s_trig_fails_in_row);
    vTaskDelay(pdMS_TO_TICKS(ota_trig_penalty_ms(s_trig_fails_in_row)));
}

/* --- New recovery image from the application (ota_stream.h) ------------------------------ */


typedef struct {
    const esp_partition_t *part;
    esp_ota_handle_t h;
} rcvimg_ctx_t;

static int ri_begin(void *c, uint32_t size)
{
    rcvimg_ctx_t *r = c;
    (void)size;
    s_recovery_valid = -1;               /* from here on: check again before any hand-over */
    /* Sequential writes: each sector is erased when the data reaches it. */
    return esp_ota_begin(r->part, OTA_WITH_SEQUENTIAL_WRITES, &r->h) == ESP_OK ? 0 : -1;
}

static int ri_write(void *c, const uint8_t *d, uint32_t len)
{
    return esp_ota_write(((rcvimg_ctx_t *)c)->h, d, len) == ESP_OK ? 0 : -1;
}

/* esp_ota_end() verifies the image, hashing on the caller's stack. */
static esp_err_t job_ota_end(void *arg)
{
    return esp_ota_end(*(esp_ota_handle_t *)arg);
}

/* On the writer, whose stack is sized for the check: inline (run_job()). */
static int ri_end(void *c)
{
    rcvimg_ctx_t *r = c;
    esp_err_t err = run_job(job_ota_end, &r->h);
    r->h = 0;
    return err == ESP_OK ? 0 : -1;
}

/* The writer's part: the request passed the gate on the listener. */
static void rcvimg_write(int fd, ota_trig_req_t *rq, const uint8_t *rest, size_t rest_len, bool forced)
{
    const esp_partition_t *f = rcv_part();
    esp_image_header_t hdr;
    const esp_partition_t *run = esp_ota_get_running_partition();
    if (esp_partition_read(run, 0, &hdr, sizeof(hdr)) != ESP_OK) {
        trig_answer(fd, 500, "running image header not readable");
        return;
    }
    rcvimg_ctx_t ctx = { .part = f };
    static const ota_stream_ops_t ops_tmpl = { NULL, ri_begin, ri_write, ri_end, NULL };
    ota_stream_ops_t ops = ops_tmpl;
    ops.ctx = &ctx;
    ota_stream_cfg_t cfg = {
        .project = "aptx_recovery", .caps = 0, .chip_rev = ota_dev_chip_rev(),
        .rev_min = hdr.min_chip_rev_full, .rev_max = hdr.max_chip_rev_full,
        .total = (uint32_t)rq->content_len, .part_size = f->size,
        .sha = ota_dev_sha256(), .has_sha = true,
    };
    memcpy(cfg.sha256, rq->sha256, 32);
    ota_stream_t st;
    ota_stream_start(&st, &cfg, &ops);
    ESP_LOGI(TAG, "recovery image: receiving %u octets%s", (unsigned)rq->content_len,
             forced ? " (forced while playing)" : "");
    size_t bl;
    const char *body = ota_trig_body(rq, &bl);
    ota_stream_err_t e = ota_stream_feed(&st, (const uint8_t *)body, bl);
    if (e == OTA_STREAM_OK && rest_len) {
        e = ota_stream_feed(&st, rest, rest_len);
    }
    uint8_t buf[1024];
    int64_t until = esp_timer_get_time() + 180 * 1000000LL;
    while (e == OTA_STREAM_OK && st.got < cfg.total && esp_timer_get_time() < until) {
        int n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            break;
        }
        e = ota_stream_feed(&st, buf, (size_t)n);
    }
    e = ota_stream_finish(&st);
    if (ctx.h) {
        esp_ota_abort(ctx.h);
    }
    char text[160];
    int status;
    if (e == OTA_STREAM_OK) {
        status = 200;
        snprintf(s_rcvimg_last, sizeof(s_rcvimg_last), "ok %.40s", st.info.version);
        snprintf(text, sizeof(text), "recovery image %.40s written and verified", st.info.version);
    } else {
        const char *why = e == OTA_STREAM_IMAGE ? ota_img_err_name(st.img_err) : ota_stream_err_name(e);
        status = ota_stream_touched(&st) ? 500 : 422;
        /* A transfer that failed after writing began may still have left a
         * complete image (a wrong file digest): the slot must not be used. */
        if (ota_stream_touched(&st)) {
            (void)esp_partition_erase_range(f, 0, f->erase_size);
        }
        snprintf(s_rcvimg_last, sizeof(s_rcvimg_last), "%s", why);
        snprintf(text, sizeof(text), "%s: %s", why,
                 ota_stream_touched(&st) ? "the recovery slot is damaged; the application stays; repeat the transfer"
                                         : "refused before anything was erased");
    }
    s_recovery_valid = -1;
    const ota_rcv_t rcv = rcv_check();
    ESP_LOGI(TAG, "recovery image: %s; recovery %s", text,
             rcv == OTA_RCV_VALID ? "valid" : rcv == OTA_RCV_DAMAGED ? "NOT valid" : "not checked (no memory)");
    trig_answer(fd, status, text);
}

static volatile bool s_trig_forced;

/* The writer: one recovery image, on its own internal stack. */
static void trig_req_task(void *arg)
{
    (void)arg;
    s_trig_req_task = xTaskGetCurrentTaskHandle();
    rcvimg_write(s_trig_fd, s_trig_rq, s_trig_rest, s_trig_rest_len, s_trig_forced);
    s_trig_req_task = NULL;
    const uint32_t hwm = uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t);
    if (hwm < s_trig_req_stack_free) {
        s_trig_req_stack_free = hwm;
    }
    xTaskNotifyGive(s_trig_listener);
    vTaskDelete(NULL);
}

/* The gate of a recovery-image request, on the listener; a request that
 * passes is written by a writer task, which the listener waits for. */
static void rcvimg_gate(int fd, ota_trig_req_t *rq, const uint8_t *rest, size_t rest_len)
{
    const esp_partition_t *f = rcv_part();
    ota_trig_img_in_t in = {
        .req = rq, .key_match = ota_key_matches, .part_size = f ? f->size : 0,
        .available = s_boot.available, .busy = ota_busy(), .playing = s_streaming,
    };
    ota_trig_out_t out;
    ota_trig_decide_image(&in, &out);
    if (out.auth_failed) {
        trig_refused(fd, &out);
        return;
    }
    s_trig_fails_in_row = 0;
    if (out.act) {
        bool probation;
        taskENTER_CRITICAL(&s_mux);
        probation = ota_probation_pending(&s_prob);
        taskEXIT_CRITICAL(&s_mux);
        ota_app_cmd_verdict_t v = ota_app_cmd_check(OTA_CMD_RECOVERY_IMAGE, s_boot.available, true, probation, false);
        if (v != OTA_CMD_OK) {
            out.act = false;
            out.status = 409;
            out.text = ota_app_cmd_verdict_text(v);
        }
    }
    if (!out.act) {
        ESP_LOGI(TAG, "recovery image: %d %s", out.status, out.text);
        trig_answer(fd, out.status, out.text);
        return;
    }
    s_trig_fd = fd;
    s_trig_rest = rest;
    s_trig_rest_len = rest_len;
    s_trig_forced = out.forced;
    (void)ulTaskNotifyTake(pdTRUE, 0);   /* no stale notification */
    if (xTaskCreatePinnedToCore(trig_req_task, "ota_req", TRIG_REQ_STACK, NULL, TRIG_PRIO, NULL, TRIG_CORE) !=
        pdPASS) {
        ESP_LOGW(TAG, "recovery image: no internal block of %u B for the writer's stack (largest %u B)",
                 (unsigned)TRIG_REQ_STACK,
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        ota_trig_fail_answer(OTA_TRIG_FAIL_NO_MEMORY, true, &out);
        trig_answer(fd, out.status, out.text);
    } else {
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
    s_trig_fd = -1;
    s_trig_rest = NULL;
    s_trig_rest_len = 0;
}

/* --- Restart into recovery ---------------------------------------------------------------- */

static esp_err_t job_restart(void *arg)
{
    (void)arg;
    return cfg_restart(false);           /* passes: recovery is selected (s_leaving) */
}

/* One connection, on the listener: read one request, decide, answer; a
 * 202 restarts the device. Closes fd. */
static void trig_serve(int fd)
{
    const struct timeval tv = { .tv_sec = TRIG_IO_MS / 1000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    ota_trig_req_t *rq = s_trig_rq;
    ota_trig_init(rq);
    ota_trig_parse_t p = OTA_TRIG_MORE;
    uint8_t chunk[256];
    int n = 0;
    int64_t until = esp_timer_get_time() + 2 * (int64_t)TRIG_IO_MS * 1000;
    while (p == OTA_TRIG_MORE && esp_timer_get_time() < until) {
        n = recv(fd, chunk, sizeof(chunk), 0);
        if (n <= 0) {
            break;
        }
        p = ota_trig_feed(rq, chunk, (size_t)n);
    }
    if (p == OTA_TRIG_IMAGE_HEAD) {
        rcvimg_gate(fd, rq, chunk + rq->taken, (size_t)n - rq->taken);
        close(fd);
        return;
    }
    ota_trig_in_t in = {
        .parsed = p == OTA_TRIG_MORE ? OTA_TRIG_MALFORMED : p,
        .req = rq,
        .key_match = ota_key_matches,
        .available = s_boot.available,
        .playing = s_streaming,
        .busy = ota_busy(),
    };
    taskENTER_CRITICAL(&s_mux);
    in.on_probation = ota_probation_pending(&s_prob);
    taskEXIT_CRITICAL(&s_mux);
    /* The full check of the recovery image (about a second, once) only for
     * a request that passed the key. */
    if (p == OTA_TRIG_READY && rq->has_key && !rq->key_too_long && ota_key_matches(rq->key) && s_boot.available) {
        const ota_rcv_t rcv = rcv_check();
        in.recovery_valid = rcv == OTA_RCV_VALID;
        in.recovery_unchecked = rcv == OTA_RCV_NO_MEMORY;
        in.busy = in.busy || rcv == OTA_RCV_BUSY;
    }
    ota_trig_out_t out;
    ota_trig_decide(&in, &out);
    if (out.auth_failed) {
        trig_refused(fd, &out);
        close(fd);
        return;
    }
    if (out.status != 403) {
        s_trig_fails_in_row = 0;
    }
    if (!out.act) {
        ESP_LOGI(TAG, "trigger: %d %s", out.status, out.text);
        trig_answer(fd, out.status, out.text);
        close(fd);
        return;
    }
    esp_err_t err = prepare_recovery();
    if (err != ESP_OK) {
        ota_trig_fail_answer(fail_of(err), false, &out);
        ESP_LOGW(TAG, "trigger: %d %s (%s)", out.status, out.text, esp_err_to_name(err));
        trig_answer(fd, out.status, out.text);
        close(fd);
        return;
    }
    ESP_LOGI(TAG, "trigger: %s%s (internal heap %u B free, largest block %u B)", out.text,
             out.forced ? " (forced while playing)" : "",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    trig_answer(fd, 202, out.text);
    shutdown(fd, SHUT_RDWR);
    close(fd);
    /* Recovery is selected: the next start is recovery's whatever happens
     * now; the restart itself runs on an internal stack too. */
    err = run_job(job_restart, NULL);
    ESP_LOGE(TAG, "trigger: restart not carried out: %s", esp_err_to_name(err));
}

static void trig_task(void *arg)
{
    (void)arg;
    for (;;) {
        wifi_link_info_t li;
        wifi_get_link_info(&li);
        bool keyed = s_trig_keyed;
        if (!li.ready || !keyed) {
            s_trig_port = 0;
            s_trig_why = !keyed ? "no access key (set one with: ota key <key>)" : "no network";
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }
        uint32_t port = cfg_get_ota_port();
        if (port == 0) {
            port = CONFIG_BRIDGE_OTA_TRIGGER_PORT;
        }
        int ls = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                                 .sin_addr.s_addr = htonl(INADDR_ANY) };
        int one = 1;
        if (ls >= 0) {
            setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        }
        if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(ls, 1) != 0) {
            s_trig_why = "port not available";
            if (ls >= 0) {
                close(ls);
            }
            vTaskDelay(pdMS_TO_TICKS(10000));
            continue;
        }
        const struct timeval tv = { .tv_sec = 5 };
        setsockopt(ls, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        s_trig_port = (uint16_t)port;
        s_trig_why = "listening";
        ESP_LOGI(TAG, "trigger: listening on port %u", (unsigned)port);
        /* Serve until the network, the key or the port changes. */
        for (;;) {
            int fd = accept(ls, NULL, NULL);
            if (fd >= 0) {
                trig_serve(fd);
            }
            wifi_get_link_info(&li);
            uint32_t want = cfg_get_ota_port();
            if (!li.ready || !s_trig_keyed || (want ? want : CONFIG_BRIDGE_OTA_TRIGGER_PORT) != port) {
                break;
            }
        }
        close(ls);
        s_trig_port = 0;
    }
}

static void trig_start(void)
{
    trig_key_refresh();
    s_trig_rq = heap_caps_malloc(sizeof(*s_trig_rq), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_trig_rq) {
        s_trig_why = "no external RAM for the request buffer";
        return;
    }
    /* External RAM for the listener's stack; internal only if that fails
     * (the application refuses to start without external RAM anyway). */
    if (xTaskCreatePinnedToCoreWithCaps(trig_task, "ota_trig", TRIG_LISTEN_STACK, NULL, TRIG_PRIO, &s_trig_listener,
                                        TRIG_CORE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS &&
        xTaskCreatePinnedToCore(trig_task, "ota_trig", TRIG_LISTEN_STACK, NULL, TRIG_PRIO, &s_trig_listener,
                                TRIG_CORE) != pdPASS) {
        s_trig_why = "task not created";
    }
}

/* --- Start-up ------------------------------------------------------------------------------ */

static ota_run_state_t run_state(esp_err_t err, esp_ota_img_states_t st)
{
    if (err != ESP_OK) {
        return OTA_RUN_NONE;
    }
    switch (st) {
    case ESP_OTA_IMG_NEW: return OTA_RUN_NEW;
    case ESP_OTA_IMG_PENDING_VERIFY: return OTA_RUN_PENDING_VERIFY;
    case ESP_OTA_IMG_VALID: return OTA_RUN_VALID;
    case ESP_OTA_IMG_INVALID: return OTA_RUN_INVALID;
    case ESP_OTA_IMG_ABORTED: return OTA_RUN_ABORTED;
    default: return OTA_RUN_UNDEFINED;
    }
}

esp_err_t ota_set_key(const char *key)
{
    if (!ota_key_valid(key)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = key_store(key);
    key_cache_load();   /* what is stored now, also after a failed write */
    trig_key_refresh();
    return err;
}

esp_err_t ota_init(void)
{
    key_cache_load();

    const esp_partition_t *run = esp_ota_get_running_partition();
    ota_app_boot_in_t in = { 0 };
    in.layout_b = run && run->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0 && rcv_part() &&
                  esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, NULL);
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    esp_err_t st_err = run ? esp_ota_get_state_partition(run, &st) : ESP_ERR_NOT_FOUND;
    in.state = run_state(st_err, st);
    in.bootloop_limit = in.layout_b && ota_bootloop_enter(&s_loop);
    ota_app_boot_decide(&in, &s_boot);

    if (!s_boot.available) {
        ESP_LOGI(TAG, "updates not available in this flash layout (one serial migration needed)");
        return ESP_OK;
    }
    if (s_boot.to_recovery) {
        ESP_LOGE(TAG, "restart loop: %u starts without %u s of uptime", (unsigned)OTA_BOOTLOOP_LIMIT,
                 (unsigned)OTA_BOOTLOOP_STABLE_S);
        if (recovery_valid()) {
            esp_err_t err = ota_request_recovery();            /* restarts on success */
            ESP_LOGE(TAG, "restart-loop guard: %s", esp_err_to_name(err));
        } else {
            ESP_LOGE(TAG, "restart-loop guard: no valid recovery image, staying");
        }
    }

    /* Called before the station starts: the stored SSID says whether the
     * Wi-Fi bit is required. */
    const bool wifi_configured = cfg_get_wifi(NULL, NULL);
    ota_probation_start(&s_prob, s_boot.on_probation, wifi_configured);
#if !CONFIG_BRIDGE_SETUP_AP
    /* An image without the set-up access point cannot
     * be reached while no network is stored: recovery serves the same
     * access point, with a Wi-Fi form, and starts the application again
     * from its page once the network is entered. Not on probation: a fresh
     * install confirms itself first. */
    if (!wifi_configured && !s_boot.on_probation && recovery_valid()) {
        ESP_LOGW(TAG, "no Wi-Fi credentials stored and no set-up access point in this image: "
                      "restarting into recovery, which offers it");
        esp_err_t rerr = ota_request_recovery();               /* restarts on success */
        ESP_LOGE(TAG, "restart into recovery: %s", esp_err_to_name(rerr));
    }
#endif
    if (s_boot.on_probation) {
        ESP_LOGW(TAG, "fresh install on probation: confirms after %u s once healthy, rolls back after %u s",
                 (unsigned)OTA_HEALTH_CONFIRM_MIN_S, (unsigned)OTA_HEALTH_ROLLBACK_S);
        /* The worker is created now, while internal RAM is plentiful, and
         * kept until the verdict is out. */
        ota_worker_keep(true);
        (void)ota_worker_run(job_noop, NULL, true);
    }
    (void)wifi_register_state_cb(on_wifi, NULL);
    (void)cfg_restart_add_guard(restart_guard);
    (void)cfg_console_register(&s_cmd);
    trig_start();

    const esp_timer_create_args_t a = { .callback = on_tick, .name = "ota_health" };
    esp_err_t err = esp_timer_create(&a, &s_timer);
    if (err == ESP_OK) {
        err = esp_timer_start_periodic(s_timer, 1000000);
    }
    return err;
}
