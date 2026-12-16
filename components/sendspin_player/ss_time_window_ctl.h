/*
 * Switch and counters of the time-sync exchange inside the Wi-Fi window
 * (ss_time_window.cpp, SENDSPIN_PLAYER_TIME_WINDOW), for the console and
 * the clock gate.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t bursts;            /* bursts opened while tick-tock ran */
    uint32_t bursts_in_window;  /* ... of them inside a window */
    uint32_t uplink;            /* measurements taken from the uplink leg */
    uint32_t uplink_late;       /* ... not taken: above the envelope (the request waited a window) */
    uint32_t uplink_out;        /* ... not taken: outside the full exchange's bound */
    uint32_t fed;               /* bursts' best measurements into the filter while tick-tock ran */
    uint32_t held;              /* ... kept out (round trip longer than the window) */
    /* per message, by where it was sent: early in the window, late in it,
     * outside, without tick-tock */
    uint32_t replies[4];
    uint64_t rtt_sum_us[4];
    uint32_t rtt_min_us[4];
    uint64_t err_sum_us[4];     /* the library's max_error (half the round trip as it measures it) */
    uint32_t short_rtt[4];      /* round trip within the window's length */
} ss_tw_counters_t;

/* The burst's best measurement goes into the filter (called by the clock gate's wrapper). */
bool ss_tw_filter_accept(int64_t max_error_us);

#ifdef __cplusplus
}

/* Until the next reboot (CONFIG_SENDSPIN_PLAYER_TIME_WINDOW_START_ON gives the start). */
void ss_tw_set(bool on);
bool ss_tw_on(void);
void ss_tw_set_log(bool on);
void ss_tw_text(char *buf, size_t len);
#endif
