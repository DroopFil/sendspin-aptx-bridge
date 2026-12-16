/* rcv_status.c - see rcv_status.h. */

#include "rcv_status.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"

#include "cfg_wifi.h"

static rcv_reason_t s_reason;
static bool s_app_valid;
static char s_app_version[32];
static char s_last[48];
static char s_ap_ssid[33];
/* Written by the worker or the HTTP task, read by any; each field is one
 * word, and a status that mixes two moments is harmless. */
static volatile rcv_phase_t s_phase;
static volatile uint32_t s_done, s_total;

void rcv_status_progress(rcv_phase_t phase, uint32_t done, uint32_t total)
{
    s_phase = phase;
    s_done = done;
    s_total = total;
}

void rcv_status_set_last(const char *text)
{
    snprintf(s_last, sizeof(s_last), "%s", text);
}

void rcv_status_app_gone(void)
{
    s_app_valid = false;
    s_app_version[0] = '\0';
}

void rcv_status_init(rcv_reason_t reason, const esp_partition_t *app, bool app_valid)
{
    s_reason = reason;
    s_app_valid = app_valid;
    s_app_version[0] = '\0';
    if (app_valid && app != NULL) {
        esp_app_desc_t d;
        if (esp_ota_get_partition_description(app, &d) == ESP_OK) {
            snprintf(s_app_version, sizeof(s_app_version), "%s", d.version);
        }
    }
    s_last[0] = '\0';   /* the caller sets the stored result (rcv_status_set_last()) */
}

void rcv_status_set_ap_ssid(const char *ssid)
{
    snprintf(s_ap_ssid, sizeof(s_ap_ssid), "%s", ssid);
}

const char *rcv_reason_name(rcv_reason_t reason)
{
    switch (reason) {
    case RCV_REASON_NO_APP: return "no_app";
    case RCV_REASON_APP_ABORTED: return "app_aborted";
    case RCV_REASON_REQUESTED: return "requested";
    }
    return "?";
}

const char *rcv_reason_text(rcv_reason_t reason)
{
    switch (reason) {
    case RCV_REASON_NO_APP: return "No valid application is installed.";
    case RCV_REASON_APP_ABORTED: return "The application did not confirm itself after its last start.";
    case RCV_REASON_REQUESTED: return "Recovery was requested.";
    }
    return "?";
}

const char *rcv_phase_name(rcv_phase_t p)
{
    switch (p) {
    case RCV_PHASE_IDLE: return "idle";
    case RCV_PHASE_RECEIVE: return "receive";
    case RCV_PHASE_WRITE: return "write";
    case RCV_PHASE_CHECK: return "check";
    case RCV_PHASE_SELECT: return "select";
    case RCV_PHASE_DONE: return "done";
    }
    return "?";
}

static void ip_str(uint32_t ip, char out[16])
{
    esp_ip4_addr_t a = { .addr = ip };
    if (ip == 0) {
        out[0] = '\0';
    } else {
        snprintf(out, 16, IPSTR, IP2STR(&a));
    }
}

void rcv_status_get(rcv_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->reason = s_reason;
    out->recovery_version = esp_app_get_description()->version;
    out->app_valid = s_app_valid;
    memcpy(out->app_version, s_app_version, sizeof(out->app_version));
    memcpy(out->last, s_last, sizeof(out->last));

    wifi_link_info_t li;
    wifi_get_link_info(&li);
    out->sta_up = li.ready;
    out->sta_configured = li.configured;
    ip_str(li.ready ? li.ip : 0, out->sta_ip);

    wifi_ap_info_t ai;
    wifi_get_ap_info(&ai);
    out->ap_on = ai.on;
    out->ap_clients = ai.clients;
    ip_str(ai.on ? ai.ip : 0, out->ap_ip);
    memcpy(out->ap_ssid, s_ap_ssid, sizeof(out->ap_ssid));
    out->phase = s_phase;
    out->done = s_done;
    out->total = s_total;
}

const char *rcv_status_mode(const rcv_status_t *st)
{
    if (st->sta_up && st->ap_on) {
        return "both";
    }
    if (st->sta_up) {
        return "station";
    }
    return st->ap_on ? "access-point" : "none";
}

/* Appends to a JSON buffer; *used grows, an overflow sets *used past len. */
static void put(char *buf, size_t len, size_t *used, const char *fmt, ...)
{
    if (*used >= len) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *used, len - *used, fmt, ap);
    va_end(ap);
    *used += n < 0 ? len : (size_t)n;
}

/* A JSON string; the values are versions, addresses and SSIDs, so control
 * characters are dropped rather than escaped. */
static void put_str(char *buf, size_t len, size_t *used, const char *key, const char *val)
{
    put(buf, len, used, "\"%s\":\"", key);
    for (const char *p = val; *p; ++p) {
        if ((unsigned char)*p < 0x20) {
            continue;
        }
        if (*p == '"' || *p == '\\') {
            put(buf, len, used, "\\%c", *p);
        } else {
            put(buf, len, used, "%c", *p);
        }
    }
    put(buf, len, used, "\",");
}

size_t rcv_status_json(char *buf, size_t len)
{
    rcv_status_t st;
    rcv_status_get(&st);
    size_t used = 0;
    put(buf, len, &used, "{");
    put_str(buf, len, &used, "recovery", st.recovery_version);
    put_str(buf, len, &used, "app", st.app_version);
    put(buf, len, &used, "\"app_valid\":%s,", st.app_valid ? "true" : "false");
    put_str(buf, len, &used, "reason", rcv_reason_name(st.reason));
    put_str(buf, len, &used, "mode", rcv_status_mode(&st));
    put_str(buf, len, &used, "ip", st.sta_ip);
    put_str(buf, len, &used, "ap_ip", st.ap_ip);
    put(buf, len, &used, "\"ap_clients\":%u,", st.ap_clients);
    put_str(buf, len, &used, "last", st.last);
    put_str(buf, len, &used, "phase", rcv_phase_name(st.phase));
    put(buf, len, &used, "\"done\":%" PRIu32 ",\"total\":%" PRIu32 ",", st.done, st.total);
    put(buf, len, &used, "\"heap\":%u,\"heap_min\":%u,\"uptime\":%" PRIu32 "}",
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
        (uint32_t)(esp_timer_get_time() / 1000000));
    if (used >= len) {
        if (len > 0) {
            buf[0] = '\0';
        }
        return 0;
    }
    return used;
}
