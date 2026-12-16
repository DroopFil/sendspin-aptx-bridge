/* Host shim: the tests drive the clock (radio_stubs.c). */
#pragma once
#include <stdint.h>
int64_t esp_timer_get_time(void);
