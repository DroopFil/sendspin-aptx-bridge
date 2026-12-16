/* ota_dev.c - see ota_dev.h. */

#include "ota_dev.h"

#include <string.h>

#include "esp_chip_info.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "psa/crypto.h"

static const char *TAG = "ota_dev";

/* --- Worker -------------------------------------------------------------------------- */

typedef struct {
    ota_job_fn_t fn;
    void *arg;
    SemaphoreHandle_t done;      /* NULL: nobody waits */
    esp_err_t *result;
} job_t;

static QueueHandle_t s_queue;
static TaskHandle_t s_task;
static SemaphoreHandle_t s_lock;          /* creation and deletion of the task */
static volatile bool s_running_job;
static volatile bool s_keep;
static uint32_t s_stack_free = UINT32_MAX;

static void worker(void *unused)
{
    (void)unused;
    for (;;) {
        job_t j;
        if (xQueueReceive(s_queue, &j, pdMS_TO_TICKS(OTA_WORKER_IDLE_MS)) == pdTRUE) {
            s_running_job = true;
            esp_err_t r = j.fn(j.arg);
            s_running_job = false;
            UBaseType_t hwm = uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t);
            if (hwm < s_stack_free) {
                s_stack_free = hwm;
            }
            if (j.done) {
                *j.result = r;
                xSemaphoreGive(j.done);
            }
            continue;
        }
        /* Idle: leave unless asked to stay; a job queued meanwhile wins. */
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (!s_keep && uxQueueMessagesWaiting(s_queue) == 0) {
            s_task = NULL;
            xSemaphoreGive(s_lock);
            vTaskDelete(NULL);           /* does not return */
        }
        xSemaphoreGive(s_lock);
    }
}

/* Creates the queue once and the task whenever it is not running, and
 * queues the job under the same lock the idle worker takes before it
 * deletes itself, so a job is never left in a queue nobody reads. */
esp_err_t ota_worker_run(ota_job_fn_t fn, void *arg, bool wait)
{
    if (!s_lock) {
        /* The first call happens at start-up, before other users exist. */
        s_lock = xSemaphoreCreateMutex();
        s_queue = xQueueCreate(4, sizeof(job_t));
        if (!s_lock || !s_queue) {
            return ESP_ERR_NO_MEM;
        }
    }
    esp_err_t result = ESP_FAIL;
    job_t j = { .fn = fn, .arg = arg, .done = NULL, .result = &result };
    if (wait) {
        j.done = xSemaphoreCreateBinary();
        if (!j.done) {
            return ESP_ERR_NO_MEM;
        }
    }
    esp_err_t err = ESP_OK;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_task) {
        /* xTaskCreate() takes the stack from internal RAM. */
        if (xTaskCreate(worker, "ota_worker", OTA_WORKER_STACK, NULL, 5, &s_task) != pdPASS) {
            s_task = NULL;
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err == ESP_OK && xQueueSend(s_queue, &j, pdMS_TO_TICKS(1000)) != pdTRUE) {
        err = ESP_ERR_TIMEOUT;
    }
    xSemaphoreGive(s_lock);
    if (err != ESP_OK || !wait) {
        if (j.done) {
            vSemaphoreDelete(j.done);
        }
        return err;
    }
    xSemaphoreTake(j.done, portMAX_DELAY);
    vSemaphoreDelete(j.done);
    return result;
}

uint32_t ota_worker_stack_free(void)
{
    return s_stack_free == UINT32_MAX ? 0 : s_stack_free;
}

bool ota_worker_busy(void)
{
    return s_running_job || (s_queue && uxQueueMessagesWaiting(s_queue) > 0);
}

void ota_worker_keep(bool keep)
{
    s_keep = keep;
}

/* --- SHA-256 ------------------------------------------------------------------------------ */

static psa_hash_operation_t s_hash;

static void sha_init(void *ctx)
{
    (void)ctx;
    psa_crypto_init();
    s_hash = psa_hash_operation_init();
    if (psa_hash_setup(&s_hash, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        ESP_LOGE(TAG, "SHA-256 setup failed");
    }
}

static void sha_update(void *ctx, const void *data, size_t len)
{
    (void)ctx;
    psa_hash_update(&s_hash, data, len);
}

static void sha_finish(void *ctx, uint8_t out[32])
{
    (void)ctx;
    size_t n = 0;
    if (psa_hash_finish(&s_hash, out, 32, &n) != PSA_SUCCESS || n != 32) {
        /* A digest that cannot match: the image is refused. */
        memset(out, 0, 32);
        out[0] = 0xA5;
    }
}

static const ota_sha256_ops_t SHA_OPS = { sha_init, sha_update, sha_finish, NULL };

const ota_sha256_ops_t *ota_dev_sha256(void)
{
    return &SHA_OPS;
}

/* --- Result record ------------------------------------------------------------------------------- */

esp_err_t ota_dev_last_store(const char *text)
{
    char t[OTA_LAST_MAX];
    strlcpy(t, text, sizeof(t));
    nvs_handle_t h;
    esp_err_t err = nvs_open(OTA_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(h, OTA_NVS_LAST, t);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

void ota_dev_last_load(char *out, size_t len)
{
    out[0] = '\0';
    nvs_handle_t h;
    if (nvs_open(OTA_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    size_t n = len;
    if (nvs_get_str(h, OTA_NVS_LAST, out, &n) != ESP_OK) {
        out[0] = '\0';
    }
    nvs_close(h);
}

/* --- Chip ----------------------------------------------------------------------------------- */

unsigned ota_dev_chip_rev(void)
{
    esp_chip_info_t info;
    esp_chip_info(&info);
    return info.revision;                /* major * 100 + minor */
}
