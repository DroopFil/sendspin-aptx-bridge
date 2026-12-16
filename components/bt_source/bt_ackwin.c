/*
 * Completion record of the Bluetooth send path (development images,
 * CONFIG_BT_SOURCE_ACKWIN; bt_ackwin.h, console "bt ackwin").
 *
 * The host's HCI send (esp_vhci_host_send_packet) and the registration of
 * the host's receive callback (esp_vhci_host_register_callback, to see the
 * controller's Number Of Completed Packets events) are wrapped at link
 * time; the wraps are listed in this component's CMakeLists.txt and
 * checked in the linked image (board_wrap_checks() in
 * tools/cmake/board.cmake). The record only watches: it changes neither
 * the packets nor their timing beyond its own bookkeeping.
 *
 * Off (the default at every start) each HCI packet and each event from
 * the controller costs one flag test in the IRAM entry of its wrapper. On,
 * the record lives in internal RAM, allocated at the first "bt ackwin on",
 * and each ACL packet and each completion event adds a timestamp, the
 * window position from the coexistence policy's tick-tock (coex_tt_where(),
 * a weak reference: without it every packet counts as one without a
 * position) and a few counters under a spinlock.
 */

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_bt.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#include "bt_ackwin.h"
#include "bt_source_diag.h"
#include "cfg_console.h"

extern bool coex_tt_where(int64_t now_us, uint32_t *pos_us, uint32_t *win_us, uint32_t *period_us)
    __attribute__((weak));

static ackw_t *s_a;                    /* internal RAM, allocated on first use */
static volatile bool s_on;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static esp_vhci_host_callback_t s_orig, s_mine;

static bool where(int64_t now, uint32_t *pos, uint32_t *win, uint32_t *per)
{
    return coex_tt_where != NULL && coex_tt_where(now, pos, win, per);
}

/* --- HCI wraps --------------------------------------------------------------- */

void __real_esp_vhci_host_send_packet(uint8_t *data, uint16_t len);
esp_err_t __real_esp_vhci_host_register_callback(const esp_vhci_host_callback_t *callback);

/* An H4 ACL packet the host hands over: its first fragment counts. */
static __attribute__((noinline)) void record_sent(const uint8_t *data, uint16_t len)
{
    if (len < 5 || data[0] != 0x02 || ((data[2] >> 4) & 0x3u) == 0x1u) {
        return; /* not ACL, or a continuation fragment (packet boundary 01) */
    }
    int64_t now = esp_timer_get_time();
    uint32_t pos = 0, win = 0, per = 0;
    bool have = where(now, &pos, &win, &per);
    uint16_t handle = (uint16_t)((data[1] | (data[2] << 8)) & 0x0fffu);
    uint16_t acl_len = (uint16_t)(data[3] | (data[4] << 8));
    portENTER_CRITICAL(&s_mux);
    if (s_a != NULL) {
        ackw_sent(s_a, handle, acl_len, (uint32_t)now, have, pos, win, per);
    }
    portEXIT_CRITICAL(&s_mux);
}

/* H4 event 0x04, Number Of Completed Packets 0x13: n, then n x (handle, count). */
static __attribute__((noinline)) void record_done(const uint8_t *data, uint16_t len)
{
    if (len < 4 || data[0] != 0x04 || data[1] != 0x13) {
        return;
    }
    int64_t now = esp_timer_get_time();
    uint32_t pos = 0, win = 0, per = 0;
    bool have = where(now, &pos, &win, &per);
    uint32_t n = data[3];
    portENTER_CRITICAL(&s_mux);
    if (s_a != NULL) {
        for (uint32_t i = 0; i < n && 4u + 4u * i + 3u < len; i++) {
            const uint8_t *e = data + 4u + 4u * i;
            uint16_t h = (uint16_t)((e[0] | (e[1] << 8)) & 0x0fffu);
            uint16_t c = (uint16_t)(e[2] | (e[3] << 8));
            ackw_done(s_a, h, c, (uint32_t)now, have, pos, win, per);
        }
    }
    portEXIT_CRITICAL(&s_mux);
}

/* The host's send and the controller's events are on the Bluetooth path
 * whose code is in IRAM: the entries stay there, so that the record off
 * costs a flag test and no flash fetch. */
void IRAM_ATTR __wrap_esp_vhci_host_send_packet(uint8_t *data, uint16_t len)
{
    if (s_on) {
        record_sent(data, len);
    }
    __real_esp_vhci_host_send_packet(data, len);
}

static int IRAM_ATTR vhci_recv(uint8_t *data, uint16_t len)
{
    if (s_on) {
        record_done(data, len);
    }
    return s_orig.notify_host_recv != NULL ? s_orig.notify_host_recv(data, len) : 0;
}

esp_err_t __wrap_esp_vhci_host_register_callback(const esp_vhci_host_callback_t *callback)
{
    if (callback == NULL) {
        return __real_esp_vhci_host_register_callback(callback);
    }
    s_orig = *callback;
    s_mine.notify_host_send_available = callback->notify_host_send_available;
    s_mine.notify_host_recv = vhci_recv;
    return __real_esp_vhci_host_register_callback(&s_mine);
}

/* --- Console ------------------------------------------------------------------ */

/* Prints the record as indented lines, then the answer line. */
static void print_record(void)
{
    /* A copy for printing, made only for the print. */
    ackw_stats_t *cp = heap_caps_malloc(sizeof(*cp), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (cp == NULL) {
        cp = heap_caps_malloc(sizeof(*cp), MALLOC_CAP_8BIT);
    }
    if (cp == NULL) {
        cfg_console_reply(false, "bt ackwin: no memory for the copy");
        return;
    }
    portENTER_CRITICAL(&s_mux);
    *cp = s_a->st;
    uint32_t edge_ms = s_a->edge_ms;
    portEXIT_CRITICAL(&s_mux);
    const ackw_stats_t *st = cp;
    printf("  edge(%" PRIu32 "ms): n=%" PRIu32 " after_open=%" PRIu32 " next_bt=%" PRIu32 "   mid: n=%" PRIu32
           " after_open=%" PRIu32 " next_bt=%" PRIu32 "\n",
           edge_ms, st->edge_n, st->edge_after, st->edge_next_bt, st->mid_n, st->mid_after, st->mid_next_bt);
    printf("  lat_ms:");
    for (unsigned i = 0; i < ACKW_LAT_BINS; i++) {
        printf(" %" PRIu32 "+:%" PRIu32, ackw_lat_edge_ms(i), st->lat_hist[i]);
    }
    printf("\n  per_bt_window:");
    for (unsigned i = 0; i < ACKW_PERWIN; i++) {
        if (st->perwin[i]) {
            printf(" %u%s:%" PRIu32, i, i + 1u == ACKW_PERWIN ? "+" : "", st->perwin[i]);
        }
    }
    printf("\n  by_part_ms (parts done/part busy_parts done/busy_part):");
    for (unsigned i = 0; i < ACKW_LENS; i++) {
        const ackw_len_t *l = &st->lens[i];
        if (l->parts != 0) {
            printf(" %" PRIu32 ":%" PRIu32 " %" PRIu32 ".%02" PRIu32 " %" PRIu32 " %" PRIu32 ".%02" PRIu32, l->len_ms,
                   l->parts, l->done / l->parts, l->done % l->parts * 100u / l->parts, l->busy_parts,
                   l->busy_parts ? l->busy_done / l->busy_parts : 0u,
                   l->busy_parts ? l->busy_done % l->busy_parts * 100u / l->busy_parts : 0u);
        }
    }
    if (st->lens_other) {
        printf(" other:%" PRIu32, st->lens_other);
    }
    printf("\n  windows=%" PRIu32 " end_gap_ms with_backlog:", st->windows);
    for (unsigned i = 0; i < ACKW_GAP_BINS; i++) {
        if (st->end_gap_backlog[i]) {
            printf(" %u:%" PRIu32, i, st->end_gap_backlog[i]);
        }
    }
    printf("\n  end_gap_ms empty:");
    for (unsigned i = 0; i < ACKW_GAP_BINS; i++) {
        if (st->end_gap_empty[i]) {
            printf(" %u:%" PRIu32, i, st->end_gap_empty[i]);
        }
    }
    printf("\n  first_ms:");
    for (unsigned i = 0; i < ACKW_GAP_BINS; i++) {
        if (st->first_gap[i]) {
            printf(" %u:%" PRIu32, i, st->first_gap[i]);
        }
    }
    printf("\n  depth_at_handover:");
    for (unsigned i = 0; i < ACKW_DEPTH_BINS; i++) {
        if (st->depth[i]) {
            printf(" %u:%" PRIu32, i, st->depth[i]);
        }
    }
    printf("\n  kth n/mean_interval_us/mean_depth:");
    for (unsigned i = 0; i < ACKW_K; i++) {
        if (st->k_n[i]) {
            printf(" %u:%" PRIu32 "/%" PRIu32 "/%" PRIu32, i + 1u, st->k_n[i], st->k_int_us[i] / st->k_n[i],
                   st->k_depth[i] / st->k_n[i]);
        }
    }
    printf("\n  pos bin=%" PRIu32 "ms n/mean_lat_ms/after_open/next_bt:", st->pos_bin_ms);
    for (unsigned i = 0; i < ACKW_POS_BINS; i++) {
        const ackw_bin_t *b = &st->pos[i];
        if (b->n != 0) {
            printf(" %u:%" PRIu32 "/%" PRIu32 "/%" PRIu32 "/%" PRIu32, i, b->n, b->lat_ms_sum / b->n, b->after_open,
                   b->into_next_bt);
        }
    }
    printf("\n");
    cfg_console_reply(true,
                      "bt ackwin %s sent=%" PRIu32 "/%" PRIu32 " done=%" PRIu32 "/%" PRIu32 " no_pos=%" PRIu32
                      " fifo_full=%" PRIu32 " unmatched=%" PRIu32 " stale=%" PRIu32 " in_wifi=%" PRIu32
                      " done_in_wifi=%" PRIu32 " lat_max=%" PRIu32 "us",
                      s_on ? "on" : "off", st->sent_media, st->sent, st->done_media, st->done, st->no_pos,
                      st->fifo_full, st->unmatched, st->stale, st->in_wifi_n, st->done_in_wifi, st->lat_max_us);
    heap_caps_free(cp);
}

int bt_source_ackwin_cmd(int argc, char **argv)
{
    const char *sub = argc >= 3 ? argv[2] : "";
    if (argc == 3 && (strcmp(sub, "on") == 0 || strcmp(sub, "clear") == 0)) {
        if (s_a == NULL) {
            ackw_t *a = heap_caps_malloc(sizeof(*a), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            if (a == NULL) {
                cfg_console_reply(false, "bt ackwin: no internal RAM for %u octets", (unsigned)sizeof(*a));
                return 0;
            }
            ackw_init(a, ACKW_EDGE_MS);
            portENTER_CRITICAL(&s_mux);
            s_a = a;
            portEXIT_CRITICAL(&s_mux);
        }
        portENTER_CRITICAL(&s_mux);
        ackw_clear(s_a);
        if (sub[0] == 'o' && !s_on) {
            ackw_forget(s_a);
        }
        portEXIT_CRITICAL(&s_mux);
        if (sub[0] == 'o') {
            s_on = true;
        }
        cfg_console_reply(true, "bt ackwin %s (%u octets of internal RAM)", sub, (unsigned)sizeof(*s_a));
        return 0;
    }
    if (argc == 3 && strcmp(sub, "off") == 0) {
        s_on = false;
        cfg_console_reply(true, "bt ackwin off");
        return 0;
    }
    if (argc == 2) {
        if (s_a == NULL) {
            cfg_console_reply(true, "bt ackwin off (no record yet)");
            return 0;
        }
        print_record();
        return 0;
    }
    cfg_console_reply(false, "usage: bt ackwin [on|off|clear]");
    return 0;
}
