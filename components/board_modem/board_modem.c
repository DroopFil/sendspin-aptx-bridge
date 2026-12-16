/*
 * Start-up step that keeps the on-board modem switched off (board_modem.h).
 *
 * Pins and levels follow the board vendor's published pin definitions and
 * example code for the LilyGO T-A7670 (ESP32 + A7670 modem):
 *   modem UART  ESP32 TX GPIO26 -> modem RX, ESP32 RX GPIO27, 115200 8N1
 *               (the later probes also try other rates, board_modem.h)
 *   power key   GPIO4, through an inverting transistor: the vendor switches
 *               the modem on with a high pulse, so low is "not pressed"
 *   reset       GPIO5, active high (the vendor's reset level); low is idle
 *   DTR         GPIO25; low is the vendor's idle level
 *   ring        GPIO33, an output of the modem: left as an input
 * The modem's power-enable line (GPIO12) is not touched: it is also a
 * strapping pin of the ESP32, and the vendor notes that on battery supply
 * some board revisions reset unless it is held high after start, so
 * driving it low is not a safe way to remove the modem's power.
 *
 * Only the AT commands in board_modem_seq.c are sent; nothing that reads
 * identifiers of the modem or the SIM. Replies are only classified, never
 * logged.
 */
#include "board_modem.h"

#include <string.h>

#include "sdkconfig.h"

#if CONFIG_BRIDGE_BOARD_LILYGO_T_A7670

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "modem";

#define BM_UART       UART_NUM_1
#define BM_PIN_TX     GPIO_NUM_26
#define BM_PIN_RX     GPIO_NUM_27
#define BM_PIN_PWRKEY GPIO_NUM_4
#define BM_PIN_RESET  GPIO_NUM_5
#define BM_PIN_DTR    GPIO_NUM_25
#define BM_PIN_RI     GPIO_NUM_33

static bm_history_t s_hist = { .last = BM_NOT_CHECKED };
static portMUX_TYPE s_hist_mux = portMUX_INITIALIZER_UNLOCKED;
/* Serialises the probes (start-up, late task, console): one owner of UART1. */
static SemaphoreHandle_t s_probe_lock;

static bm_reply_t uart_cmd(void *ctx, const char *line, uint32_t timeout_ms)
{
    (void)ctx;
    char buf[96];
    size_t o = 0;
    uart_flush_input(BM_UART);
    uart_write_bytes(BM_UART, line, strlen(line));
    uart_write_bytes(BM_UART, "\r", 1);
    const int64_t end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (esp_timer_get_time() < end) {
        int n = uart_read_bytes(BM_UART, (uint8_t *)buf + o, sizeof(buf) - 1 - o, pdMS_TO_TICKS(20));
        if (n > 0) {
            o += (size_t)n;
            buf[o] = '\0';
            if (strstr(buf, "OK\r") != NULL) {
                return BM_REPLY_OK;
            }
            if (strstr(buf, "ERROR") != NULL) {
                return BM_REPLY_ERROR;
            }
            if (o >= sizeof(buf) - 1) {
                /* Keep the tail, where the final reply arrives. */
                memmove(buf, buf + o - 8, 8);
                o = 8;
            }
        }
    }
    return BM_REPLY_NONE;
}

static void sleep_ms(void *ctx, uint32_t ms)
{
    (void)ctx;
    vTaskDelay(pdMS_TO_TICKS(ms));
}

static int set_rate(void *ctx, uint32_t baud)
{
    (void)ctx;
    if (uart_set_baudrate(BM_UART, baud) != ESP_OK) {
        return -1;
    }
    /* Drop what arrived at the old rate. */
    uart_flush_input(BM_UART);
    return 0;
}

static void set_output(gpio_num_t pin, int level)
{
    /* Level first, then direction: the pin never shows the other level. */
    gpio_set_level(pin, level);
    gpio_config_t c = { .pin_bit_mask = 1ULL << pin, .mode = GPIO_MODE_OUTPUT };
    gpio_config(&c);
}

static void set_input_pulldown(gpio_num_t pin)
{
    gpio_config_t c = { .pin_bit_mask = 1ULL << pin, .mode = GPIO_MODE_INPUT, .pull_down_en = GPIO_PULLDOWN_ENABLE };
    gpio_config(&c);
}

static void control_lines_inactive(void)
{
    set_output(BM_PIN_PWRKEY, 0);
    set_output(BM_PIN_RESET, 0);
    set_output(BM_PIN_DTR, 0);
    gpio_config_t ri = { .pin_bit_mask = 1ULL << BM_PIN_RI, .mode = GPIO_MODE_INPUT };
    gpio_config(&ri);
}

/* One probe on UART1 (installed for it, released afterwards); scan_rates as
 * in board_modem_probe(). */
static bm_result_t probe(int scan_rates, const char *when)
{
    if (s_probe_lock != NULL) {
        xSemaphoreTake(s_probe_lock, portMAX_DELAY);
    }
    control_lines_inactive();
    const uart_config_t uc = {
        .baud_rate = BM_RATE_DEFAULT,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    const int64_t t0 = esp_timer_get_time();
    bm_result_t r = BM_NOT_CHECKED;
    uint32_t rate = BM_RATE_DEFAULT;
    if (uart_driver_install(BM_UART, 256, 0, 0, NULL, 0) != ESP_OK) {
        ESP_LOGW(TAG, "UART unavailable; modem state not checked");
    } else {
        if (uart_param_config(BM_UART, &uc) == ESP_OK &&
            uart_set_pin(BM_UART, BM_PIN_TX, BM_PIN_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) == ESP_OK) {
            const bm_ops_t ops = { .cmd = uart_cmd, .sleep_ms = sleep_ms, .set_rate = set_rate, .ctx = NULL };
            r = board_modem_probe(&ops, scan_rates, &rate);
        } else {
            ESP_LOGW(TAG, "UART setup failed; modem state not checked");
        }
        uart_driver_delete(BM_UART);
    }
    set_input_pulldown(BM_PIN_TX);
    set_input_pulldown(BM_PIN_RX);

    const int64_t now = esp_timer_get_time();
    const long long ms = (long long)((now - t0) / 1000);
    portENTER_CRITICAL(&s_hist_mux);
    bm_history_note(&s_hist, r, rate, (uint32_t)(now / 1000));
    portEXIT_CRITICAL(&s_hist_mux);
    if (s_probe_lock != NULL) {
        xSemaphoreGive(s_probe_lock);
    }
    if (r == BM_STILL_ON) {
        ESP_LOGW(TAG, "%s: on-board modem still answers after the power-down command (%lu baud, %lld ms)", when,
                 (unsigned long)rate, ms);
    } else if (r == BM_SWITCHED_OFF) {
        ESP_LOGW(TAG, "%s: on-board modem was running (%lu baud), switched off (%lld ms)", when,
                 (unsigned long)rate, ms);
    } else {
        ESP_LOGI(TAG, "%s: on-board modem: %s (%lld ms)", when, board_modem_result_name(r), ms);
    }
    return r;
}

static void wait_until_ms(uint32_t at_ms)
{
    const int64_t now_ms = esp_timer_get_time() / 1000;
    if (now_ms < (int64_t)at_ms) {
        vTaskDelay(pdMS_TO_TICKS((uint32_t)((int64_t)at_ms - now_ms)));
    }
}

static void late_probe_task(void *arg)
{
    (void)arg;
    wait_until_ms(BM_LATE_PROBE1_MS);
    probe(1, "late probe");
    wait_until_ms(BM_LATE_PROBE2_MS);
    probe(1, "late probe");
    vTaskDelete(NULL);
}

void board_modem_start(void)
{
    s_probe_lock = xSemaphoreCreateMutex();
    /* The start-up probe stays short: the default rate only. */
    probe(0, "start-up");
    if (xTaskCreatePinnedToCore(late_probe_task, "modem", 3072, NULL, 1, NULL, 1) != pdPASS) {
        ESP_LOGW(TAG, "no memory for the late probes");
    }
}

bm_result_t board_modem_probe_now(void)
{
    return probe(1, "probe");
}

void board_modem_history(bm_history_t *out)
{
    portENTER_CRITICAL(&s_hist_mux);
    *out = s_hist;
    portEXIT_CRITICAL(&s_hist_mux);
}

bm_result_t board_modem_result(void)
{
    portENTER_CRITICAL(&s_hist_mux);
    const bm_result_t r = s_hist.last;
    portEXIT_CRITICAL(&s_hist_mux);
    return r;
}

#else

#include "esp_log.h"

/* A build for a board with a modem that forgot its board overlay leaves
 * the modem running, which disturbs both radios without failing anything;
 * this line makes the board choice visible in every start-up log. */
void board_modem_start(void)
{
    ESP_LOGI("modem", "board: generic, no on-board modem handled (overlay \"lilygo\" for the LilyGO T-A7670)");
}

bm_result_t board_modem_result(void)
{
    return BM_NOT_CHECKED;
}

bm_result_t board_modem_probe_now(void)
{
    return BM_NOT_CHECKED;
}

void board_modem_history(bm_history_t *out)
{
    *out = (bm_history_t){ .last = BM_NOT_CHECKED };
}

#endif
