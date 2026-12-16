/*
 * Lock-up watch (include/panic_note.h, panic_watch_start()).
 *
 * The task watchdog watches the idle tasks: a task that spins starves
 * them and ends in a panic. A lock-up in which the tasks block instead
 * (a deadlock, or a thread waiting for something that never comes) keeps
 * the idle tasks running, and the device could stay without network and
 * console with no restart. Two more checks end such a state in a panic
 * restart with a record (panic_note.c):
 *
 *   - the timer task feeds a task watchdog user once a second, so a timer
 *     task that stops ends in the watchdog's panic;
 *   - each tick posts a call to the TCP/IP thread; when the thread has not
 *     run one for PW_TCPIP_LIMIT_S, the timer task aborts, with the age in
 *     the panic reason;
 *   - the network watch (core/net_watch.h): every task may run while the
 *     station has no network (no address and no frame, or no frame while
 *     its own transmissions fail). It restarts the Wi-Fi driver first and
 *     asks for a recorded restart only when that does not help, spaced by
 *     a growing interval kept across restarts.
 */
#include <stdio.h>

#include "esp_log.h"
#include "sdkconfig.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "lwip/tcpip.h"
#include "panic_note.h"

#include <string.h>

#include "cfg_console.h"
#include "cfg_wifi.h"
#include "esp_attr.h"
#include "esp_netif.h"
#include "esp_private/wifi.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "net_watch.h"

#define PW_TICK_US 1000000
#define PW_TCPIP_LIMIT_S 30

static const char *TAG = "panic_watch";
static esp_task_wdt_user_handle_t s_user;
static esp_timer_handle_t s_timer;
static volatile int64_t s_tcpip_seen_us;

static void tcpip_seen(void *arg)
{
    (void)arg;
    s_tcpip_seen_us = esp_timer_get_time();
}

/* --- network watch ------------------------------------------------------------------- */

/*
 * Frames the station received and transmissions it could not hand to the
 * driver, counted where the Wi-Fi glue passes them (linker wraps, see
 * CMakeLists.txt): two increments per frame, no polling.
 */
esp_err_t __real_esp_netif_receive(esp_netif_t *esp_netif, void *buffer, size_t len, void *eb);
int __real_esp_wifi_internal_tx(wifi_interface_t wifi_if, void *buffer, uint16_t len);
esp_err_t __real_esp_wifi_internal_tx_by_ref(wifi_interface_t ifx, void *buffer, size_t len, void *netstack_buf);

static esp_netif_t *volatile s_sta_netif;
static volatile uint32_t s_rx, s_tx_fail;

esp_err_t __wrap_esp_netif_receive(esp_netif_t *esp_netif, void *buffer, size_t len, void *eb)
{
    if (esp_netif == s_sta_netif) {
        s_rx++;
    }
    return __real_esp_netif_receive(esp_netif, buffer, len, eb);
}

int __wrap_esp_wifi_internal_tx(wifi_interface_t wifi_if, void *buffer, uint16_t len)
{
    int r = __real_esp_wifi_internal_tx(wifi_if, buffer, len);
    if (r != 0 && wifi_if == WIFI_IF_STA) {
        s_tx_fail++;
    }
    return r;
}

esp_err_t __wrap_esp_wifi_internal_tx_by_ref(wifi_interface_t ifx, void *buffer, size_t len, void *netstack_buf)
{
    esp_err_t r = __real_esp_wifi_internal_tx_by_ref(ifx, buffer, len, netstack_buf);
    if (r != ESP_OK && ifx == WIFI_IF_STA) {
        s_tx_fail++;
    }
    return r;
}

/* Kept across the watch's own restarts (not across a power cycle). */
#define NW_REC_MAGIC 0x4e575731u
typedef struct {
    uint32_t magic;
    uint32_t row;          /* restarts in a row by the network watch */
    uint32_t last_cause;   /* nw_cause_t of the last restart */
    uint32_t check;
} nw_rec_t;
static RTC_NOINIT_ATTR nw_rec_t s_nwrec;

static nw_watch_t s_nw;
static bool (*s_update_busy)(void);

static void nw_rec_save(void)
{
    s_nwrec.magic = NW_REC_MAGIC;
    s_nwrec.check = NW_REC_MAGIC ^ s_nwrec.row ^ (s_nwrec.last_cause << 8);
}

static void nw_rec_load(void)
{
    if (s_nwrec.magic != NW_REC_MAGIC || s_nwrec.check != (NW_REC_MAGIC ^ s_nwrec.row ^ (s_nwrec.last_cause << 8))) {
        s_nwrec.row = 0;
        s_nwrec.last_cause = NW_CAUSE_NONE;
        nw_rec_save();
    }
}

void panic_watch_set_update_check(bool (*busy)(void))
{
    s_update_busy = busy;
}

static void net_status(char *buf, size_t len, void *ctx)
{
    (void)ctx;
    const nw_cause_t last = s_nw.last_cause != NW_CAUSE_NONE ? s_nw.last_cause : (nw_cause_t)s_nwrec.last_cause;
    snprintf(buf, len, "netw=%s/%s/%u/%u", nw_state_name(s_nw.st), nw_cause_name(last), (unsigned)s_nw.wifi_restarts,
             (unsigned)s_nwrec.row);
}

static void wifi_restart_task(void *arg)
{
    (void)arg;
    (void)esp_wifi_stop();
    (void)esp_wifi_start();   /* the station connects again on its start event (cfg_wifi.c) */
    vTaskDelete(NULL);
}

static void net_tick(uint32_t uptime_s)
{
    if (s_sta_netif == NULL) {
        s_sta_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    }
    /* Flags kept by the Wi-Fi glue only: this runs in the timer task, which
     * must not wait for the driver or the network interface. */
    bool configured, ready;
    wifi_get_link_flags(&configured, &ready);
    nw_in_t in = {
        .configured = configured, .has_addr = ready, .rx = s_rx, .tx_fail = s_tx_fail,
        .update = s_update_busy != NULL && s_update_busy(), .uptime_s = uptime_s,
    };
#if CONFIG_BRIDGE_SETUP_AP
    bool ap_on;
    unsigned ap_clients;
    wifi_get_ap_flags(&ap_on, &ap_clients);
    in.ap_up = ap_on;
    in.ap_clients = ap_clients > 0;
#endif
    uint32_t row = s_nwrec.row;
    const nw_action_t a = nw_step(&s_nw, &in, &row);
    if (row != s_nwrec.row) {
        s_nwrec.row = row;
        nw_rec_save();
    }
    if (a == NW_ACT_WIFI_RESTART) {
        ESP_LOGW(TAG, "network watch: %s for too long; restarting the Wi-Fi driver", nw_cause_name(s_nw.cause));
        /* Not in the timer task: stopping the driver waits for its tasks. */
        if (xTaskCreate(wifi_restart_task, "nw_wifi", 2560, NULL, 5, NULL) != pdPASS) {
            ESP_LOGW(TAG, "network watch: no memory for the Wi-Fi restart; the next remedy follows");
        }
    } else if (a == NW_ACT_RESTART) {
        static char why[80];
        s_nwrec.row++;
        s_nwrec.last_cause = s_nw.cause;
        nw_rec_save();
        snprintf(why, sizeof(why), "network watch: %s, Wi-Fi restart did not help (restart %u in a row)",
                 nw_cause_name(s_nw.cause), (unsigned)s_nwrec.row);
        esp_system_abort(why);
    }
}

static void tick(void *arg)
{
    (void)arg;
    if (s_user != NULL) {
        esp_task_wdt_reset_user(s_user);
    }
    const int64_t now = esp_timer_get_time();
    const int64_t age_s = (now - s_tcpip_seen_us) / 1000000;
    if (age_s >= PW_TCPIP_LIMIT_S) {
        static char why[64];
        snprintf(why, sizeof(why), "TCP/IP thread ran no call for %lld s", (long long)age_s);
        esp_system_abort(why);
    }
    /* Not blocking: a full queue only skips this tick. */
    (void)tcpip_try_callback(tcpip_seen, NULL);
    net_tick((uint32_t)(now / 1000000));
}

static void panic_watch_register_test(void);

void panic_watch_start(void)
{
    if (s_timer != NULL) {
        return;
    }
    panic_watch_register_test();
    s_tcpip_seen_us = esp_timer_get_time();
    nw_rec_load();
    nw_init(&s_nw, (uint32_t)(s_tcpip_seen_us / 1000000));
    (void)cfg_status_register(net_status, NULL);
    if (esp_task_wdt_add_user("timer_tick", &s_user) != ESP_OK) {
        s_user = NULL;
        ESP_LOGW(TAG, "no task watchdog user for the timer task");
    }
    const esp_timer_create_args_t a = { .callback = tick, .name = "panic_watch" };
    if (esp_timer_create(&a, &s_timer) != ESP_OK || esp_timer_start_periodic(s_timer, PW_TICK_US) != ESP_OK) {
        ESP_LOGW(TAG, "lock-up watch not started");
    }
}

#if CONFIG_BRIDGE_DEV_COMMANDS
/*
 * Development images (CONFIG_BRIDGE_DEV_COMMANDS) only: "panic_note
 * abort" and "panic_note block" end the run the two ways the record and the
 * watch must cover, a panic and a TCP/IP thread that stops running calls.
 */
#include <string.h>

#include "cfg_console.h"
#include "esp_console.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static void tcpip_block(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

static int cmd_panic_note(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "abort") == 0) {
        cfg_console_reply(true, "aborting");
        vTaskDelay(pdMS_TO_TICKS(200));
        abort();
    }
    if (argc == 2 && strcmp(argv[1], "block") == 0) {
        cfg_console_reply(true, "blocking the TCP/IP thread; the watch restarts in %d s", PW_TCPIP_LIMIT_S);
        vTaskDelay(pdMS_TO_TICKS(200));
        (void)tcpip_try_callback(tcpip_block, NULL);
        return 0;
    }
    cfg_console_reply(false, "usage: panic_note abort|block");
    return 0;
}

static const esp_console_cmd_t s_cmd = {
    .command = "panic_note",
    .help = "Development images: end the run by abort() or by blocking the TCP/IP thread, to test the panic "
            "record and the lock-up watch",
    .func = cmd_panic_note,
};

static void panic_watch_register_test(void)
{
    cfg_console_register(&s_cmd);
}
#else
static void panic_watch_register_test(void)
{
}
#endif
