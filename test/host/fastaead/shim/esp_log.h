/* Host stand-in for ESP-IDF's esp_log.h (fastaead's Noise seam). */
#ifndef FA_TEST_ESP_LOG_H
#define FA_TEST_ESP_LOG_H
#include <stdio.h>
#define ESP_LOGE(tag, fmt, ...) printf("E %s: " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) printf("W %s: " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) printf("I %s: " fmt "\n", tag, ##__VA_ARGS__)
#endif
