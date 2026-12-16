/* rcv_http.c - see rcv_http.h. */

#include "rcv_http.h"

#include <stdio.h>
#include <string.h>

#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/sockets.h"

#include "cfg_settings.h"
#include "cfg_values.h"
#include "cfg_wifi.h"
#include "ota_access.h"
#include "ota_trigger.h"
#include "cfg_ap.h"
#include "rcv_key.h"
#include "rcv_status.h"
#include "rcv_update.h"

static const char *TAG = "rcv_http";

/* One server task: the handlers share this buffer. */
static char s_buf[768];

static const char PAGE_HEAD[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>Recovery</title><style>"
    "body{font-family:sans-serif;max-width:36em;margin:1em auto;padding:0 1em}"
    "th{text-align:left;padding-right:1em;font-weight:normal;color:#555}"
    "</style></head><body><h1>Recovery</h1>";

/* Forms and a small script: the key (needed on the local network, not on
 * the access point) goes in a header and is kept in the browser's local
 * storage, the upload shows its progress, and
 * the status line follows the install through GET /api/status. */
static const char PAGE_TAIL[] =
    "<p id=s></p>"
    "<h2>Install</h2>"
    "<p>Access key <input id=k type=password size=16> (not needed on the access point)</p>"
    "<p><input id=f type=file accept=.bin> SHA-256 <input id=h size=20 placeholder=optional><br>"
    "<button onclick=up()>Upload and install</button></p>"
    "<h2>Application</h2><p><button onclick=\"go('/api/boot-app','')\">Start the application</button></p>"
    "<h2>Network</h2><p>SSID <input id=n size=16> password <input id=p type=password size=16> "
    "<button onclick=\"go('/api/wifi','ssid='+e(v('n'))+'&password='+e(v('p')))\">Store</button></p>"
    "<p><a href=\"/api/status\">Status as JSON</a></p>"
    "<script>"
    "function v(i){return document.getElementById(i).value}"
    "var e=encodeURIComponent,S=document.getElementById('s'),K=document.getElementById('k');"
    "try{K.value=localStorage.getItem('k')||''}catch(_){}"
    "function x(m,u,b,h,p){try{localStorage.setItem('k',K.value)}catch(_){}"
    "var r=new XMLHttpRequest();r.open(m,u);r.setRequestHeader('X-OTA-Key',K.value);"
    "for(var n in h)r.setRequestHeader(n,h[n]);if(p)r.upload.onprogress=p;"
    "r.onload=function(){S.textContent=r.status+' '+r.responseText};r.send(b)}"
    "function go(u,b){x('POST',u,b,{'Content-Type':'application/x-www-form-urlencoded'})}"
    "function up(){var f=document.getElementById('f').files[0];if(!f)return;"
    "var h={'Content-Type':'application/octet-stream'};if(v('h'))h['X-SHA256']=v('h');"
    "x('POST','/api/update',f,h,function(p){S.textContent='upload '+p.loaded+' / '+p.total})}"
    "setInterval(function(){fetch('/api/status').then(function(r){return r.json()}).then(function(j){"
    "if(j.phase!='idle')S.textContent=j.phase+' '+j.done+' / '+j.total;"
    "else if(j.last)S.textContent='last: '+j.last}).catch(function(){})},1000)"
    "</script></body></html>";

/* Appends s to the buffer with the HTML special characters escaped. */
static void put_html(size_t *used, const char *s)
{
    for (; *s && *used + 7 < sizeof(s_buf); ++s) {
        const char *rep = NULL;
        switch (*s) {
        case '<': rep = "&lt;"; break;
        case '>': rep = "&gt;"; break;
        case '&': rep = "&amp;"; break;
        case '"': rep = "&quot;"; break;
        default: break;
        }
        if (rep != NULL) {
            size_t n = strlen(rep);
            memcpy(s_buf + *used, rep, n);
            *used += n;
        } else {
            s_buf[(*used)++] = *s;
        }
    }
    s_buf[*used] = '\0';
}

static void put_raw(size_t *used, const char *s)
{
    size_t n = strlen(s);
    if (*used + n < sizeof(s_buf)) {
        memcpy(s_buf + *used, s, n + 1);
        *used += n;
    }
}

static void put_row(size_t *used, const char *name, const char *value)
{
    put_raw(used, "<tr><th>");
    put_raw(used, name);
    put_raw(used, "</th><td>");
    put_html(used, value);
    put_raw(used, "</td></tr>");
}

/* The status block: recovery and application version, why recovery runs,
 * network mode and address, last update result. */
static size_t status_block(void)
{
    rcv_status_t st;
    rcv_status_get(&st);
    size_t used = 0;
    s_buf[0] = '\0';
    put_raw(&used, "<p><b>");
    put_html(&used, rcv_reason_text(st.reason));
    put_raw(&used, "</b></p><table>");
    put_row(&used, "Recovery", st.recovery_version);
    put_row(&used, "Application", st.app_valid ? (st.app_version[0] ? st.app_version : "valid") : "no valid application");
    char net[96];
    if (st.sta_up && st.ap_on) {
        snprintf(net, sizeof(net), "station %s, access point %s %s", st.sta_ip, st.ap_ssid, st.ap_ip);
    } else if (st.sta_up) {
        snprintf(net, sizeof(net), "station %s", st.sta_ip);
    } else if (st.ap_on) {
        snprintf(net, sizeof(net), "access point %s %s", st.ap_ssid, st.ap_ip);
    } else {
        snprintf(net, sizeof(net), "%s", st.sta_configured ? "connecting" : "none");
    }
    put_row(&used, "Network", net);
    put_row(&used, "Last update", st.last[0] ? st.last : "none");
    put_raw(&used, "</table>");
    return used;
}

static esp_err_t get_root(httpd_req_t *req)
{
    rcv_update_touch();
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send_chunk(req, PAGE_HEAD, sizeof(PAGE_HEAD) - 1);
    if (err == ESP_OK) {
        size_t n = status_block();
        err = httpd_resp_send_chunk(req, s_buf, (ssize_t)n);
    }
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, PAGE_TAIL, sizeof(PAGE_TAIL) - 1);
    }
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, NULL, 0);
    }
    return err;
}

static esp_err_t get_status(httpd_req_t *req)
{
    rcv_update_touch();   /* a client polling the status (tools/ota.sh between trigger and upload) holds recovery */
    size_t n = rcv_status_json(s_buf, sizeof(s_buf));
    if (n == 0) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, NULL);
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, s_buf, (ssize_t)n);
}


/* --- Access and jobs ---------------------------------------------------------------------- */

/* True when the request came in on the access point's interface. */
static bool via_ap(httpd_req_t *req)
{
    wifi_ap_info_t ai;
    wifi_get_ap_info(&ai);
    if (!ai.on || ai.ip == 0) {
        return false;
    }
    struct sockaddr_storage ss;
    socklen_t sl = sizeof(ss);
    int fd = httpd_req_to_sockfd(req);
    if (getsockname(fd, (struct sockaddr *)&ss, &sl) != 0) {
        return false;
    }
    if (ss.ss_family == AF_INET) {
        return ((struct sockaddr_in *)&ss)->sin_addr.s_addr == ai.ip;
    }
#if LWIP_IPV6
    if (ss.ss_family == AF_INET6) {
        const struct sockaddr_in6 *a6 = (const struct sockaddr_in6 *)&ss;
        /* IPv4-mapped address of the AP interface. */
        uint32_t v4;
        memcpy(&v4, &a6->sin6_addr.s6_addr[12], 4);
        return v4 == ai.ip;
    }
#endif
    return false;
}

static esp_err_t reply(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, text);
}

/* Every write endpoint needs the access key in X-OTA-Key, except through
 * an access point that has a key of its own or while no access key is
 * stored (ota_access.c decides). */
static uint32_t s_refused_in_row;
static int64_t s_locked_until_us;

/* The access key of a write request. A wrong key opens a window (1 s,
 * doubling up to 32 s, ota_trig_penalty_ms()) in which every key is
 * refused unchecked, so guessing costs time. The server is never held:
 * it has one task, and waiting in a handler would stall the page and the
 * status for everyone, the key holder included. A missing key is answered
 * without counting (a browser without the stored key is no guess). */
static bool allowed(httpd_req_t *req)
{
    rcv_update_touch();
    const bool ap = via_ap(req);
    const int64_t now = esp_timer_get_time();
    if (!ap && now < s_locked_until_us) {
        char text[80];
        snprintf(text, sizeof(text), "too many wrong keys; retry in %u s",
                 (unsigned)((s_locked_until_us - now) / 1000000 + 1));
        reply(req, "429 Too Many Requests", text);
        return false;
    }
    char key[OTA_KEY_MAX + 2];
    const char *hdr = httpd_req_get_hdr_value_str(req, "X-OTA-Key", key, sizeof(key)) == ESP_OK ? key : NULL;
    if (hdr && hdr[0] == '\0') {
        hdr = NULL;
    }
    const char *stored = rcv_key_get();
    ota_access_t a = ota_access_check(ota_access_ap_trusted(ap, cfg_ap_protected(), stored != NULL), hdr, stored);
    if (a == OTA_ACCESS_OK) {
        s_refused_in_row = 0;
        return true;
    }
    if (a == OTA_ACCESS_WRONG_KEY) {
        s_locked_until_us = now + (int64_t)ota_trig_penalty_ms(++s_refused_in_row) * 1000;
    }
    reply(req, "403 Forbidden",
          stored == NULL ? "no access key stored: set one in the application (its page or \"ota key <key>\"), or use the access point"
          : a == OTA_ACCESS_NO_KEY ? "access key needed (X-OTA-Key)" : "wrong access key");
    return false;
}

/* A small form body into s_buf (NUL-terminated); false after replying. */
static bool read_form(httpd_req_t *req, size_t *len)
{
    if (req->content_len >= sizeof(s_buf)) {
        reply(req, "413 Payload Too Large", "body too long");
        return false;
    }
    size_t got = 0;
    while (got < req->content_len) {
        int n = httpd_req_recv(req, s_buf + got, req->content_len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        got += (size_t)n;
    }
    s_buf[got] = '\0';
    *len = got;
    return true;
}

static bool hex_sha(const char *hex, uint8_t out[32])
{
    if (strlen(hex) != 64) {
        return false;
    }
    for (int i = 0; i < 64; i++) {
        int c = hex[i] | 0x20;
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (d < 0) {
            return false;
        }
        out[i / 2] = (uint8_t)(i & 1 ? out[i / 2] | d : d << 4);
    }
    return true;
}

static esp_err_t post_update(httpd_req_t *req)
{
    if (!allowed(req)) {
        return ESP_OK;
    }
    uint8_t sha[32];
    bool has_sha = false;
    char hex[72];
    if (httpd_req_get_hdr_value_str(req, "X-SHA256", hex, sizeof(hex)) == ESP_OK && hex[0]) {
        if (!hex_sha(hex, sha)) {
            return reply(req, "400 Bad Request", "X-SHA256: 64 hex digits");
        }
        has_sha = true;
    }
    if (req->content_len == 0) {
        return reply(req, "411 Length Required", "Content-Length needed");
    }
    return rcv_update_upload(req, has_sha, sha);
}

static esp_err_t post_boot_app(httpd_req_t *req)
{
    if (!allowed(req)) {
        return ESP_OK;
    }
    esp_err_t err = rcv_update_boot_app();
    if (err == ESP_ERR_NO_MEM) {
        return reply(req, "503 Service Unavailable", "no memory to start the application now; try again");
    }
    if (err != ESP_OK) {
        return reply(req, "409 Conflict",
                     err == ESP_ERR_NOT_FOUND ? "no valid application installed" : "busy");
    }
    return reply(req, "202 Accepted", "starting the application");
}

static esp_err_t post_wifi(httpd_req_t *req)
{
    size_t len;
    if (!allowed(req) || !read_form(req, &len)) {
        return ESP_OK;
    }
    char ssid[CFG_SSID_MAX], pass[CFG_PASSWORD_MAX];
    if (!ota_form_get(s_buf, len, "ssid", ssid, sizeof(ssid)) || !cfg_ssid_valid(ssid)) {
        return reply(req, "400 Bad Request", "SSID: 1..32 bytes");
    }
    if (!ota_form_get(s_buf, len, "password", pass, sizeof(pass))) {
        pass[0] = '\0';
    }
    if (!cfg_password_valid(pass)) {
        return reply(req, "400 Bad Request", "password: empty, 8..63 characters or 64 hex digits");
    }
    esp_err_t err = cfg_set_wifi(ssid, pass);
    memset(pass, 0, sizeof(pass));
    memset(s_buf, 0, sizeof(s_buf));
    return err == ESP_OK ? reply(req, "200 OK", "stored; connecting") : reply(req, "500 Internal Server Error", "storage error");
}

esp_err_t rcv_http_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    /* Few clients: a browser on the access point or the local network and
     * a script polling the status. The oldest idle connection gives way. */
    cfg.max_open_sockets = 4;
    cfg.lru_purge_enable = true;
    cfg.max_uri_handlers = 8;

    httpd_handle_t h = NULL;
    esp_err_t err = httpd_start(&h, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "start: %s", esp_err_to_name(err));
        return err;
    }
    static const httpd_uri_t uris[] = {
        { .uri = "/", .method = HTTP_GET, .handler = get_root },
        { .uri = "/api/status", .method = HTTP_GET, .handler = get_status },
        { .uri = "/api/update", .method = HTTP_POST, .handler = post_update },
        { .uri = "/api/boot-app", .method = HTTP_POST, .handler = post_boot_app },
        { .uri = "/api/wifi", .method = HTTP_POST, .handler = post_wifi },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); ++i) {
        err = httpd_register_uri_handler(h, &uris[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "%s: %s", uris[i].uri, esp_err_to_name(err));
            return err;
        }
    }
    ESP_LOGI(TAG, "listening on port %d", cfg.server_port);
    return ESP_OK;
}
