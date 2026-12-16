/*
 * Keeps an on-board cellular modem switched off (board option
 * CONFIG_BRIDGE_BOARD_LILYGO_T_A7670).
 *
 * Some ESP32 boards carry a cellular modem next to the ESP32. The bridge
 * does not use it, but nothing switches it off by itself: once powered it
 * survives software resets and reflashes of the ESP32, and while it is
 * searching for or registered with a network it transmits at high power
 * next to the 2.4 GHz band and draws current in bursts. Wi-Fi then loses
 * frames, round trips grow and the Bluetooth link congests without any
 * cause inside the bridge.
 *
 * board_modem_start() runs at start-up, before Wi-Fi and Bluetooth:
 * it puts the modem's control lines into their inactive levels, asks the
 * modem on its UART whether it is running and, only if it answers, sends
 * radio-off and power-down and checks that it stopped answering. The UART
 * is released afterwards and its pins are left as inputs with pull-downs.
 * Nothing in the sequence can switch a modem on.
 *
 * A single probe at start-up misses a modem that is itself still starting
 * (it answers only after some seconds) or whose UART was set to another
 * rate, and would report it as off while it transmits. So the probe is
 * repeated later in the background, with the other common rates tried when
 * the default one is silent, and on request from the console.
 *
 * The decision sequence (board_modem_off_sequence()) is independent of
 * ESP-IDF and tested on the host; the GPIO and UART part is target-only.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BM_REPLY_NONE,    /* nothing came back within the timeout */
    BM_REPLY_OK,
    BM_REPLY_ERROR,
} bm_reply_t;

typedef enum {
    BM_NOT_CHECKED,    /* board option off, or start-up has not run */
    BM_SILENT,         /* no answer to the probe: the modem is off */
    BM_SWITCHED_OFF,   /* it answered, was told to power down, then went silent */
    BM_STILL_ON,       /* it still answers after the power-down command */
} bm_result_t;

typedef struct {
    /* Sends an AT command line and waits up to timeout_ms for its final reply. */
    bm_reply_t (*cmd)(void *ctx, const char *line, uint32_t timeout_ms);
    void (*sleep_ms)(void *ctx, uint32_t ms);
    /* Switches the UART to another rate; 0 on success. May be NULL: then only
     * the default rate is used. */
    int (*set_rate)(void *ctx, uint32_t baud);
    void *ctx;
} bm_ops_t;

/* Timing of the sequence; the probe is what start-up costs with the modem off. */
#define BM_PROBE_TRIES          2u
#define BM_PROBE_TIMEOUT_MS     150u
#define BM_CFUN_TIMEOUT_MS      10000u
#define BM_POWEROFF_TIMEOUT_MS  10000u
#define BM_CHECK_ROUNDS         12u
#define BM_CHECK_TIMEOUT_MS     300u
#define BM_CHECK_PAUSE_MS       700u
#define BM_CHECK_SILENT_NEEDED  2u   /* consecutive unanswered probes that count as off */

/* UART rates. The modem's default is BM_RATE_DEFAULT; other firmware may have
 * stored another one, so the later probes also try the common rates. */
#define BM_RATE_DEFAULT         115200u
#define BM_SCAN_TIMEOUT_MS      120u  /* one "AT" per other rate */
#define BM_SCAN_RATES           { 9600u, 19200u, 38400u, 57600u, 230400u, 460800u, 921600u }

/* Probe; if the modem answers: radio off, power down, wait until it is silent. */
bm_result_t board_modem_off_sequence(const bm_ops_t *ops);

/*
 * One probe: the sequence at the default rate; if the modem is silent there
 * and scan_rates is set (and ops->set_rate given), one "AT" at each rate of
 * BM_SCAN_RATES, and the sequence at the first rate that answers. *rate_out
 * (may be NULL) is the rate of the result: the one that answered, or
 * BM_RATE_DEFAULT when the modem was silent everywhere.
 */
bm_result_t board_modem_probe(const bm_ops_t *ops, int scan_rates, uint32_t *rate_out);

/* What the probes found so far. The latest result is the modem's state;
 * answered counts the probes at which it was running. */
typedef struct {
    bm_result_t last;
    uint32_t last_rate;
    uint32_t last_ms;      /* time of the latest probe, ms since start */
    unsigned probes;
    unsigned answered;     /* probes that found the modem running (switched off or still on) */
} bm_history_t;

void bm_history_note(bm_history_t *h, bm_result_t r, uint32_t rate, uint32_t now_ms);

const char *board_modem_result_name(bm_result_t r);

/* Target only: the start-up step described above (a no-op without the board
 * option). It also starts a low-priority one-shot task that probes again at
 * BM_LATE_PROBE1_MS and BM_LATE_PROBE2_MS after start, with the rate scan,
 * so a modem that was still starting during the first probe, or that runs
 * at another UART rate, is found and switched off. */
#define BM_LATE_PROBE1_MS       10000u
#define BM_LATE_PROBE2_MS       40000u
void board_modem_start(void);
bm_result_t board_modem_result(void);
/* Target only: a probe now, with the rate scan (console). Serialised with the
 * late probes. */
bm_result_t board_modem_probe_now(void);
void board_modem_history(bm_history_t *out);

#ifdef __cplusplus
}
#endif
