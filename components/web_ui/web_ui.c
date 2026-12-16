/*
 * web_ui.c - the status page on the Sendspin server's port; see web_ui.h.
 *
 * Memory: the answer buffer, the request body, the snapshots and the
 * pending change are in external RAM (EXT_RAM_BSS_ATTR), the page in flash.
 * Internal RAM holds the few pointers and flags below and the semaphore the
 * POST handler waits on (a FreeRTOS object, kept out of external RAM).
 * Secrets in the body and the pending change are wiped once used.
 */

#include "web_ui.h"
#include "web_job.h"

#include <stdio.h>
#include <string.h>

#include "cfg_ap.h"
#include "cfg_settings.h"
#include "cfg_wifi.h"
#include "esp_attr.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/tcp.h"
#include "lwip/tcpip.h"
#include "ota_access.h"
#include "ota_app.h"
#include "ota_trigger.h"
#include "sendspin_player.h"

static const char *TAG = "web";

#define WEB_PORT  8928     /* the Sendspin library's server */
#define REALM     "Basic realm=\"bridge\", charset=\"UTF-8\""
#define AUTH_HDR_MAX 200   /* "Basic " and base64 of a user name and a key; a longer header is a wrong key */

_Static_assert(WEB_SSID_MAX == CFG_SSID_MAX && WEB_PASS_MAX == CFG_PASSWORD_MAX && WEB_KEY_MAX == CFG_AP_KEY_MAX &&
                   WEB_SET_VALUE_MAX == CFG_PLAYER_NAME_MAX && WEB_WIFI_CH_MAX == CFG_WIFI_CH_MAX &&
                   OTA_KEY_MAX < WEB_KEY_MAX,
               "web_json.h sizes follow the settings");

#define OUT_BUF    4096          /* the JSON documents (one at a time: the server has one task); the
                                  * state about 900 bytes, the speaker's about 2 KB, the search list
                                  * leaves out the devices that do not fit */
#define JOB_WAIT_MS 250          /* the application task stores a setting in tens of ms; this task also
                                  * receives the audio, so a slower store is answered as accepted */

extern const char page_start[] asm("_binary_web_page_html_start");
extern const char page_end[] asm("_binary_web_page_html_end");

typedef enum {
    JOB_SET = 0,      /* a setting: set */
    JOB_SEARCH,       /* the device search: force */
    JOB_CHOOSE,       /* a found device as the target speaker: addr */
    JOB_WIFI,         /* a trial of another network: ssid, secret */
    JOB_KEY,          /* a new access key: secret */
    JOB_AP_KEY,       /* a new key of the own access point: secret */
} job_kind_t;

typedef struct {
    job_kind_t kind;
    web_set_t set;
    bool force;
    uint8_t addr[6];
    char ssid[WEB_SSID_MAX];
    char secret[WEB_PASS_MAX];   /* wiped by the application task once taken */
    int  status;
    char msg[112];
} job_t;

EXT_RAM_BSS_ATTR static char s_out[OUT_BUF];
EXT_RAM_BSS_ATTR static char s_body[WEB_SET_BODY_MAX + 1];   /* one request at a time: the server has one task */
EXT_RAM_BSS_ATTR static web_state_t s_state;
EXT_RAM_BSS_ATTR static web_config_t s_cfg;
#if CONFIG_BRIDGE_WEB_UI_SEARCH
EXT_RAM_BSS_ATTR static web_speaker_t s_spk;
EXT_RAM_BSS_ATTR static web_search_t s_search;
EXT_RAM_BSS_ATTR static web_known_list_t s_known;
#endif
#if CONFIG_BRIDGE_WEB_UI_SPEAKER_CTL
EXT_RAM_BSS_ATTR static web_spkctl_t s_spkctl;   /* server task only */
#endif
EXT_RAM_BSS_ATTR static job_t s_job;    /* the change handed over */
EXT_RAM_BSS_ATTR static job_t s_req;    /* the request being parsed; server task only */

static const web_ui_ops_t *s_ops;
static SemaphoreHandle_t s_done;
static StaticSemaphore_t s_done_buf;
static web_job_ctl_t s_ctl;               /* the hand-over (web_job.h), under s_ctl_mux */
static portMUX_TYPE s_ctl_mux = portMUX_INITIALIZER_UNLOCKED;
static TickType_t s_wait_until;           /* after a wrong key: no check before this tick; server task only */
static uint32_t s_fails;                  /* wrong keys in a row; server task only */

/* The connection closes after the answer: the server has only a few
 * session slots, and the audio connection needs one. */
static esp_err_t send_and_close(httpd_req_t *req, const char *body, size_t len)
{
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, body, (ssize_t)len);
    httpd_sess_trigger_close(req->handle, httpd_req_to_sockfd(req));
    return err;
}

static const char *status_line(int status)
{
    switch (status) {
    case 200: return "200 OK";
    case 202: return "202 Accepted";
    case 400: return "400 Bad Request";
    case 401: return "401 Unauthorized";
    case 403: return "403 Forbidden";
    case 404: return "404 Not Found";
    case 409: return "409 Conflict";
    case 413: return "413 Payload Too Large";
    case 415: return "415 Unsupported Media Type";
    case 429: return "429 Too Many Requests";
    case 503: return "503 Service Unavailable";
    default: return "500 Internal Server Error";
    }
}

static esp_err_t answer(httpd_req_t *req, int status, const char *msg)
{
    char buf[192];
    web_jb_t b;
    web_jb_init(&b, buf, sizeof(buf));
    const bool ok = status == 200 || status == 202;
    web_jb_raw(&b, "{\"ok\":%s,\"accepted\":%s,\"msg\":", ok ? "true" : "false", status == 202 ? "true" : "false");
    web_jb_str(&b, msg);
    web_jb_raw(&b, "}");
    if (b.overflow) {
        snprintf(buf, sizeof(buf), "{\"ok\":%s,\"accepted\":false,\"msg\":\"\"}", ok ? "true" : "false");
    }
    httpd_resp_set_status(req, status_line(status));
    httpd_resp_set_type(req, "application/json");
    return send_and_close(req, buf, strlen(buf));
}

/* --- Access: one check in front of every handler ------------------------- */

/* Whether the request arrived on the own access point's interface. */
static bool req_via_ap(httpd_req_t *req)
{
#if CONFIG_BRIDGE_SETUP_AP
    wifi_ap_info_t ai;
    wifi_get_ap_info(&ai);
    if (!ai.on || ai.ip == 0) {
        return false;
    }
    struct sockaddr_storage ss;
    socklen_t sl = sizeof(ss);
    if (getsockname(httpd_req_to_sockfd(req), (struct sockaddr *)&ss, &sl) != 0) {
        return false;
    }
    if (ss.ss_family == AF_INET) {
        return ((struct sockaddr_in *)&ss)->sin_addr.s_addr == ai.ip;
    }
#if LWIP_IPV6
    if (ss.ss_family == AF_INET6) {
        uint32_t v4;   /* an IPv4-mapped address of the interface */
        memcpy(&v4, &((const struct sockaddr_in6 *)&ss)->sin6_addr.s6_addr[12], 4);
        return v4 == ai.ip;
    }
#endif
#else
    (void)req;
#endif
    return false;
}

/*
 * The page is protected as a whole: every handler, reads included, starts
 * with this check. The password of the browser's own prompt (HTTP Basic;
 * the user name is not looked at) must be the access key, the setting
 * ota_key of the update port; the device keeps only a salted digest of it
 * in RAM, so the check reads no NVS on this task. Open while no key is
 * stored (the first set-up), and through the own access point when the
 * update port's rule trusts it (ota_access_ap_trusted()). After a wrong
 * key the update port's growing wait applies: answered 429 meanwhile, the
 * key is not checked. A request without a password is answered with the
 * prompt and not counted.
 */
static bool allowed(httpd_req_t *req, esp_err_t *ret)
{
    web_auth_in_t in = { .key_set = ota_key_is_set() };
    const bool via_ap = in.key_set && req_via_ap(req);
    in.ap_trusted = ota_access_ap_trusted(via_ap, cfg_ap_protected(), in.key_set);
    in.locked = (int32_t)(xTaskGetTickCount() - s_wait_until) < 0;
    if (in.key_set && !in.ap_trusted && !in.locked) {
        const size_t hl = httpd_req_get_hdr_value_len(req, "Authorization");
        if (hl > 0) {
            char hdr[AUTH_HDR_MAX], pw[WEB_KEY_MAX + 1];
            in.given = true;
            in.key_ok = hl < sizeof(hdr) &&
                        httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) == ESP_OK &&
                        web_basic_password(hdr, pw, sizeof(pw)) && ota_key_matches(pw);
            memset(hdr, 0, sizeof(hdr));
            memset(pw, 0, sizeof(pw));
        }
    }
    const web_auth_t a = web_auth_decide(&in);
    if (a == WEB_AUTH_OPEN || a == WEB_AUTH_OK) {
        if (a == WEB_AUTH_OK) {
            s_fails = 0;
        }
        return true;
    }
    if (a == WEB_AUTH_LOCKED) {
        char ra[12];
        const TickType_t left = s_wait_until - xTaskGetTickCount();
        snprintf(ra, sizeof(ra), "%u", (unsigned)(pdTICKS_TO_MS(left) / 1000 + 1));
        httpd_resp_set_hdr(req, "Retry-After", ra);
        *ret = answer(req, 429, "a wrong access key was given; wait before the next try");
        return false;
    }
    if (a == WEB_AUTH_WRONG) {
        s_fails++;
        s_wait_until = xTaskGetTickCount() + pdMS_TO_TICKS(ota_trig_penalty_ms(s_fails));
        ESP_LOGW(TAG, "wrong access key on the page (%u in a row)", (unsigned)s_fails);
    }
    httpd_resp_set_hdr(req, "WWW-Authenticate", REALM);
    *ret = answer(req, 401, a == WEB_AUTH_WRONG ? "wrong access key" : "the access key is needed (as the password)");
    return false;
}

#define GUARD(req)                     \
    do {                               \
        esp_err_t ret_;                \
        if (!allowed((req), &ret_)) {  \
            return ret_;               \
        }                              \
    } while (0)

static esp_err_t page_get(httpd_req_t *req)
{
    GUARD(req);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    /* EMBED_TXTFILES appends a NUL. */
    return send_and_close(req, page_start, (size_t)(page_end - page_start) - 1u);
}

static esp_err_t state_get(httpd_req_t *req)
{
    GUARD(req);
    memset(&s_state, 0, sizeof(s_state));
    s_ops->collect(&s_state);
    size_t n = web_json_state(&s_state, s_out, sizeof(s_out));
    if (n == 0) {
        return answer(req, 500, "state does not fit the answer buffer");
    }
    httpd_resp_set_type(req, "application/json");
    return send_and_close(req, s_out, n);
}

#if CONFIG_BRIDGE_WEB_UI_SEARCH
static esp_err_t speaker_get(httpd_req_t *req)
{
    GUARD(req);
    memset(&s_spk, 0, sizeof(s_spk));
    s_ops->collect_speaker(&s_spk);
    s_spk.search = true;
    size_t n = web_json_speaker(&s_spk, s_out, sizeof(s_out));
    if (n == 0) {
        return answer(req, 500, "the speaker's data do not fit the answer buffer");
    }
    httpd_resp_set_type(req, "application/json");
    return send_and_close(req, s_out, n);
}

static esp_err_t known_get(httpd_req_t *req)
{
    GUARD(req);
    memset(&s_known, 0, sizeof(s_known));
    s_ops->collect_known(&s_known);
    size_t n = web_json_known(&s_known, s_out, sizeof(s_out));
    if (n == 0) {
        return answer(req, 500, "the list of known speakers does not fit the answer buffer");
    }
    httpd_resp_set_type(req, "application/json");
    return send_and_close(req, s_out, n);
}

static esp_err_t search_get(httpd_req_t *req)
{
    GUARD(req);
    memset(&s_search, 0, sizeof(s_search));
    s_ops->collect_search(&s_search);
    size_t n = web_json_search(&s_search, s_out, sizeof(s_out));
    if (n == 0) {
        return answer(req, 500, "the search list does not fit the answer buffer");
    }
    httpd_resp_set_type(req, "application/json");
    return send_and_close(req, s_out, n);
}
#endif

/* --- GET /api/config ------------------------------------------------------ */

static bool src_wifi(char ssid[WEB_SSID_MAX], char pass[WEB_PASS_MAX])
{
    return cfg_get_wifi(ssid, pass);
}

static bool src_ap_key(char key[WEB_KEY_MAX])
{
    return cfg_get_ap_key(key);
}

static void src_name(char name[WEB_SET_VALUE_MAX])
{
    cfg_get_player_name(name);
}

static void src_host(char host[33])
{
    cfg_get_hostname(host);
}

static void src_link(web_config_t *c)
{
    wifi_link_info_t li;
    wifi_get_link_info(&li);
    c->wifi_up = li.ready;
    c->ip = li.ip;
    c->rssi = li.rssi;
    c->channel = li.channel;
    c->last_reason = li.last_reason;
    c->wifi_ch = (unsigned)cfg_get_wifi_ch();
    wifi_trial_get(&c->trial);
    c->ap_on = cfg_ap_running();
    cfg_ap_ssid(c->hostname, c->ap_ssid);
    c->port = WEB_PORT;
}

static const web_config_src_t CONFIG_SRC = {
    .get_wifi = src_wifi,
    .get_ap_key = src_ap_key,
    .key_is_set = ota_key_is_set,
    .get_name = src_name,
    .get_hostname = src_host,
    .get_link = src_link,
};

static esp_err_t config_get(httpd_req_t *req)
{
    GUARD(req);
    web_config_collect(&s_cfg, &CONFIG_SRC);
    s_cfg.via_ap = req_via_ap(req);
    s_cfg.ap_trusted = ota_access_ap_trusted(s_cfg.via_ap, cfg_ap_protected(), s_cfg.key_set);
    size_t n = web_json_config(&s_cfg, s_out, sizeof(s_out));
    if (n == 0) {
        return answer(req, 500, "the configuration does not fit the answer buffer");
    }
    httpd_resp_set_type(req, "application/json");
    return send_and_close(req, s_out, n);
}

/* Reads a JSON body of at most WEB_SET_BODY_MAX bytes into s_body. Returns
 * ESP_OK, or the handler's result after an answer or a failed receive. */
static esp_err_t read_body(httpd_req_t *req, char body[WEB_SET_BODY_MAX + 1], size_t *got_out, bool *answered)
{
    *answered = true;
    if (req->content_len == 0 || req->content_len > WEB_SET_BODY_MAX) {
        return answer(req, 413, "the body must be one short JSON object");
    }
    char ct[48];
    if (httpd_req_get_hdr_value_str(req, "Content-Type", ct, sizeof(ct)) != ESP_OK || !web_content_type_json(ct)) {
        return answer(req, 415, "Content-Type must be application/json");
    }
    size_t got = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r <= 0) {
            /* Also after one receive timeout: this task also receives the
             * audio, so a slow sender is not waited for again. */
            memset(body, 0, WEB_SET_BODY_MAX + 1);
            return ESP_FAIL;          /* the server closes the connection */
        }
        got += (size_t)r;
    }
    body[got] = '\0';
    *got_out = got;
    *answered = false;
    return ESP_OK;
}

static esp_err_t submit(httpd_req_t *req, const job_t *job);

/* The secrets' requests: the body and the parsed copy are wiped whatever
 * the outcome; the change itself carries them to the application task,
 * which wipes them there. */
static esp_err_t secret_post(httpd_req_t *req, job_kind_t kind)
{
    GUARD(req);
    size_t got = 0;
    bool answered;
    esp_err_t err = read_body(req, s_body, &got, &answered);
    if (answered) {
        return err;
    }
    job_t *job = &s_req;
    memset(job, 0, sizeof(*job));
    job->kind = kind;
    web_set_result_t pr;
    if (kind == JOB_WIFI) {
        pr = web_parse_wifi(s_body, got, job->ssid, job->secret);
    } else {
        char key[WEB_KEY_MAX];
        pr = web_parse_new_key(s_body, got, kind == JOB_AP_KEY, key);
        memcpy(job->secret, key, sizeof(key));
        memset(key, 0, sizeof(key));
    }
    memset(s_body, 0, sizeof(s_body));
    if (pr != WEB_SET_OK) {
        memset(job, 0, sizeof(*job));
        return answer(req, 400, web_set_result_text(pr));
    }
    err = submit(req, job);
    memset(job, 0, sizeof(*job));
    return err;
}

static esp_err_t wifi_post(httpd_req_t *req)
{
    return secret_post(req, JOB_WIFI);
}

static esp_err_t key_post(httpd_req_t *req)
{
    return secret_post(req, JOB_KEY);
}

static esp_err_t ap_key_post(httpd_req_t *req)
{
    return secret_post(req, JOB_AP_KEY);
}

static esp_err_t settings_post(httpd_req_t *req)
{
    GUARD(req);
    char *body = s_body;
    size_t got = 0;
    bool answered;
    esp_err_t err = read_body(req, body, &got, &answered);
    if (answered) {
        return err;
    }
    job_t *job = &s_req;
    memset(job, 0, sizeof(*job));
    job->kind = JOB_SET;
    web_set_result_t pr = web_parse_set(body, got, &job->set);
    if (pr != WEB_SET_OK) {
        return answer(req, 400, web_set_result_text(pr));
    }
    return submit(req, job);
}

#if CONFIG_BRIDGE_WEB_UI_SEARCH
static esp_err_t search_post(httpd_req_t *req)
{
    GUARD(req);
    char *body = s_body;
    size_t got = 0;
    bool answered;
    esp_err_t err = read_body(req, body, &got, &answered);
    if (answered) {
        return err;
    }
    job_t *job = &s_req;
    memset(job, 0, sizeof(*job));
    job->kind = JOB_SEARCH;
    if (web_parse_search(body, got, &job->force) != WEB_SET_OK) {
        return answer(req, 400, "the body must be {} or {\"force\":true}");
    }
    return submit(req, job);
}
#endif

#if CONFIG_BRIDGE_WEB_UI_SEARCH
static esp_err_t choose_post(httpd_req_t *req)
{
    GUARD(req);
    char *body = s_body;
    size_t got = 0;
    bool answered;
    esp_err_t err = read_body(req, body, &got, &answered);
    if (answered) {
        return err;
    }
    job_t *job = &s_req;
    memset(job, 0, sizeof(*job));
    job->kind = JOB_CHOOSE;
    if (web_parse_choose(body, got, job->addr) != WEB_SET_OK) {
        return answer(req, 400, "the body must be {\"addr\":\"aa:bb:cc:dd:ee:ff\"}");
    }
    return submit(req, job);
}
#endif

/* --- GET/POST /api/speaker/ctl -------------------------------------------- */

/*
 * The speaker's own settings. Neither handler waits for the radio: the GET
 * reads what the speaker component and the application's worker keep in
 * RAM, the POST checks the value against the driver's description and
 * queues it for that worker (a single slot), whose result the next GET
 * shows. Without CONFIG_BRIDGE_WEB_UI_SPEAKER_CTL both answer at once that
 * the image has no speaker control.
 */
static esp_err_t spkctl_get(httpd_req_t *req)
{
    GUARD(req);
#if CONFIG_BRIDGE_WEB_UI_SPEAKER_CTL
    memset(&s_spkctl, 0, sizeof(s_spkctl));
    s_ops->spk_collect(&s_spkctl);
    s_spkctl.compiled = true;
    size_t n = web_json_spkctl(&s_spkctl, s_out, sizeof(s_out));
    if (n == 0) {
        return answer(req, 500, "the speaker's settings do not fit the answer buffer");
    }
    httpd_resp_set_type(req, "application/json");
    return send_and_close(req, s_out, n);
#else
    static const char off[] = "{\"compiled\":false}";
    httpd_resp_set_type(req, "application/json");
    return send_and_close(req, off, sizeof(off) - 1);
#endif
}

static esp_err_t spkctl_post(httpd_req_t *req)
{
    GUARD(req);
#if CONFIG_BRIDGE_WEB_UI_SPEAKER_CTL
    size_t got = 0;
    bool answered;
    esp_err_t err = read_body(req, s_body, &got, &answered);
    if (answered) {
        return err;
    }
    memset(&s_spkctl, 0, sizeof(s_spkctl));
    s_ops->spk_collect(&s_spkctl);
    web_spk_req_t r;
    const web_spk_req_result_t pr = web_parse_spk_set(s_body, got, s_spkctl.set, &r);
    if (pr != WEB_SPK_REQ_OK) {
        return answer(req, pr == WEB_SPK_REQ_NOT_SETTABLE ? 404 : 400, web_spk_req_text(pr));
    }
    switch (s_ops->spk_submit(&r)) {
    case WEB_SPK_ACCEPTED:
        return answer(req, 202, "accepted; the speaker's answer follows at GET /api/speaker/ctl");
    case WEB_SPK_BUSY:
        return answer(req, 409, "an earlier change of the speaker is still running; try again");
    default:
        return answer(req, 503, "the device is busy; try again");
    }
#else
    return answer(req, 404, "this image has no speaker control");
#endif
}

/* Hands a change to the application task and answers with its result, or
 * 202 when it takes longer than JOB_WAIT_MS. */
static esp_err_t submit(httpd_req_t *req, const job_t *job)
{
    portENTER_CRITICAL(&s_ctl_mux);
    const uint32_t seq = web_job_begin(&s_ctl);
    portEXIT_CRITICAL(&s_ctl_mux);
    if (seq == 0) {
        return answer(req, 503, "an earlier change is still being stored; try again");
    }
    /* Preparing: the application task does not read the change yet. */
    s_job.kind = job->kind;
    s_job.set = job->set;
    s_job.force = job->force;
    memcpy(s_job.addr, job->addr, sizeof(s_job.addr));
    memcpy(s_job.ssid, job->ssid, sizeof(s_job.ssid));
    memcpy(s_job.secret, job->secret, sizeof(s_job.secret));
    s_job.status = 500;
    s_job.msg[0] = '\0';
    portENTER_CRITICAL(&s_ctl_mux);
    web_job_ready(&s_ctl, seq);
    portEXIT_CRITICAL(&s_ctl_mux);
    bool done = false;
    if (!s_ops->post_job()) {
        /* Not posted; an earlier message may have taken it up meanwhile, then it is waited for. */
        portENTER_CRITICAL(&s_ctl_mux);
        done = web_job_take(&s_ctl, seq);
        const bool cancelled = !done && web_job_cancel(&s_ctl, seq);
        portEXIT_CRITICAL(&s_ctl_mux);
        if (cancelled) {
            memset(s_job.secret, 0, sizeof(s_job.secret));
            return answer(req, 503, "the device is busy; try again");
        }
    }
    /* Wake-ups for an earlier change (its handler gave up) are skipped: the result names its change. */
    const TickType_t start = xTaskGetTickCount(), wait = pdMS_TO_TICKS(JOB_WAIT_MS);
    while (!done) {
        const TickType_t spent = xTaskGetTickCount() - start;
        const bool woken = spent < wait && xSemaphoreTake(s_done, wait - spent) == pdTRUE;
        portENTER_CRITICAL(&s_ctl_mux);
        done = web_job_take(&s_ctl, seq);
        if (!done && !woken) {
            web_job_give_up(&s_ctl, seq);
        }
        portEXIT_CRITICAL(&s_ctl_mux);
        if (!woken) {
            break;
        }
    }
    if (!done) {
        return answer(req, 202, "accepted; it is being stored, reload to see the stored value");
    }
    /* Taken: no other change starts before this task's next request, so the result stays as written. */
    return answer(req, s_job.status, s_job.msg);
}

void web_ui_run_job(void)
{
    portENTER_CRITICAL(&s_ctl_mux);
    const uint32_t seq = web_job_claim(&s_ctl);
    portEXIT_CRITICAL(&s_ctl_mux);
    if (seq == 0) {
        return;   /* nothing ready, or a message left over from a change already stored */
    }
    /* Copies on this (internal) stack: nothing the flash write might touch
     * lies in external RAM. */
    char key[16], value[WEB_SET_VALUE_MAX], msg[sizeof(s_job.msg)];
    snprintf(key, sizeof(key), "%s", s_job.set.key != NULL ? s_job.set.key : "");
    snprintf(value, sizeof(value), "%s", s_job.set.value);
    const job_kind_t kind = s_job.kind;
    const bool force = s_job.force;
    uint8_t addr[6];
    memcpy(addr, s_job.addr, sizeof(addr));
    char ssid[WEB_SSID_MAX], secret[WEB_PASS_MAX];
    memcpy(ssid, s_job.ssid, sizeof(ssid));
    memcpy(secret, s_job.secret, sizeof(secret));
    memset(s_job.secret, 0, sizeof(s_job.secret));
    ssid[sizeof(ssid) - 1] = secret[sizeof(secret) - 1] = '\0';
    int status;
    if (kind == JOB_WIFI) {
        /* Not stored here: the trial stores the network only once it gives an address. */
        esp_err_t err = wifi_trial_start(ssid, secret);
        status = err == ESP_OK ? 202 : err == ESP_ERR_INVALID_ARG ? 400 : err == ESP_ERR_NO_MEM ? 503 : 409;
        snprintf(msg, sizeof(msg), "%s",
                 err == ESP_OK                ? "trying the network; the page loses its connection now"
                 : err == ESP_ERR_INVALID_ARG ? "the network name or password is not valid"
                 : err == ESP_ERR_NO_MEM      ? "no memory to try the network now; try again"
                                              : "a move to another network is already being tried");
    } else if (kind == JOB_KEY) {
        esp_err_t err = ota_set_key(secret);
        status = err == ESP_OK ? 200 : err == ESP_ERR_INVALID_ARG ? 400 : err == ESP_ERR_NOT_SUPPORTED ? 404
               : err == ESP_ERR_NO_MEM ? 503 : 500;
        snprintf(msg, sizeof(msg), "%s",
                 err == ESP_OK ? "access key stored; the browser asks for the new one"
                 : status == 400 ? "the key must be 8..63 printable ASCII characters"
                 : status == 404 ? "this image has no access key (no update support)"
                 : status == 503 ? "no memory to store the key now; try again"
                                 : "storage error");
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "access key changed from the page");
        }
    } else if (kind == JOB_AP_KEY) {
        esp_err_t err = cfg_set_ap_key(secret);
        status = err == ESP_OK ? 200 : err == ESP_ERR_INVALID_ARG ? 400 : err == ESP_ERR_NO_MEM ? 503 : 500;
        snprintf(msg, sizeof(msg), "%s",
                 err != ESP_OK ? (status == 400   ? "the key must be empty or 8..63 printable ASCII characters"
                                  : status == 503 ? "no memory to store the key now; try again"
                                                  : "storage error")
                 : secret[0] ? "access point key stored; the access point now asks for it"
                             : "access point key cleared; the access point is open");
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "access point key changed from the page");
        }
    } else if (kind == JOB_SEARCH && s_ops->search != NULL) {
        status = s_ops->search(force, msg, sizeof(msg));
    } else if (kind == JOB_CHOOSE && s_ops->choose != NULL) {
        status = s_ops->choose(addr, msg, sizeof(msg));
        if (status == 200) {
            ESP_LOGI(TAG, "from the page: %s", msg);
        }
    } else if (kind == JOB_SET) {
        esp_err_t err = cfg_set_by_key(key, value, msg, sizeof(msg));
        status = err == ESP_OK                                              ? 200
               : (err == ESP_ERR_INVALID_ARG || err == ESP_ERR_NOT_FOUND) ? 400
               : err == ESP_ERR_NO_MEM                                      ? 503
                                                                            : 500;
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "stored from the page: %s", msg);
        }
    } else {
        status = 404;
        snprintf(msg, sizeof(msg), "not in this image");
    }
    memset(secret, 0, sizeof(secret));
    memcpy(s_job.msg, msg, sizeof(msg));
    s_job.status = status;
    portENTER_CRITICAL(&s_ctl_mux);
    (void)web_job_finish(&s_ctl, seq);
    portEXIT_CRITICAL(&s_ctl_mux);
    xSemaphoreGive(s_done);
}

static void register_handlers(void *server)
{
    httpd_handle_t h = (httpd_handle_t)server;
    static const httpd_uri_t uris[] = {
        { .uri = "/", .method = HTTP_GET, .handler = page_get },
        { .uri = "/api/state", .method = HTTP_GET, .handler = state_get },
        { .uri = "/api/settings", .method = HTTP_POST, .handler = settings_post },
        { .uri = "/api/config", .method = HTTP_GET, .handler = config_get },
        { .uri = "/api/wifi", .method = HTTP_POST, .handler = wifi_post },
        { .uri = "/api/key", .method = HTTP_POST, .handler = key_post },
        { .uri = "/api/ap_key", .method = HTTP_POST, .handler = ap_key_post },
        { .uri = "/api/speaker/ctl", .method = HTTP_GET, .handler = spkctl_get },
        { .uri = "/api/speaker/ctl", .method = HTTP_POST, .handler = spkctl_post },
#if CONFIG_BRIDGE_WEB_UI_SEARCH
        { .uri = "/api/speaker", .method = HTTP_GET, .handler = speaker_get },
        { .uri = "/api/search", .method = HTTP_GET, .handler = search_get },
        { .uri = "/api/search", .method = HTTP_POST, .handler = search_post },
        { .uri = "/api/speaker", .method = HTTP_POST, .handler = choose_post },
        { .uri = "/api/speaker/known", .method = HTTP_GET, .handler = known_get },
#endif
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(h, &uris[i]);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "%s: %s", uris[i].uri, esp_err_to_name(err));
        }
    }
}

/* --- Port 80 on the own access point: a pointer to the page ---------------- */

#if CONFIG_BRIDGE_SETUP_AP
/*
 * Someone on the set-up access point who opens http://192.168.4.1/ gets a
 * redirect to the page's port. No server and no task: a listening lwIP
 * connection bound to the access point's address only, answered from the
 * network stack's own task with one fixed reply, then closed. A connection
 * that sends nothing is dropped after a few seconds.
 */
#define R80_ADDR "192.168.4.1"
static const char R80_REPLY[] = "HTTP/1.1 302 Found\r\nLocation: http://" R80_ADDR ":8928/\r\n"
                                "Content-Length: 0\r\nConnection: close\r\n\r\n";

static err_t r80_done(struct tcp_pcb *pcb)
{
    tcp_arg(pcb, NULL);
    tcp_recv(pcb, NULL);
    tcp_poll(pcb, NULL, 0);
    tcp_err(pcb, NULL);
    if (tcp_close(pcb) != ERR_OK) {
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    return ERR_OK;
}

static err_t r80_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)arg;
    if (p == NULL || err != ERR_OK) {
        if (p != NULL) {
            pbuf_free(p);
        }
        return r80_done(pcb);
    }
    tcp_recved(pcb, p->tot_len);
    pbuf_free(p);
    /* The request is not looked at: whatever it asks, the answer is the page. */
    tcp_write(pcb, R80_REPLY, sizeof(R80_REPLY) - 1, TCP_WRITE_FLAG_COPY);
    tcp_output(pcb);
    return r80_done(pcb);
}

static err_t r80_poll(void *arg, struct tcp_pcb *pcb)
{
    (void)arg;
    tcp_abort(pcb);
    return ERR_ABRT;
}

static err_t r80_accept(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || pcb == NULL) {
        return ERR_VAL;
    }
    tcp_recv(pcb, r80_recv);
    tcp_poll(pcb, r80_poll, 10);   /* 5 s */
    return ERR_OK;
}

static void r80_start(void *arg)
{
    (void)arg;
    ip_addr_t a;
    if (!ipaddr_aton(R80_ADDR, &a)) {
        return;
    }
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (pcb == NULL) {
        return;
    }
    if (tcp_bind(pcb, &a, 80) != ERR_OK) {
        tcp_close(pcb);
        return;
    }
    struct tcp_pcb *l = tcp_listen_with_backlog(pcb, 2);
    if (l == NULL) {
        tcp_close(pcb);
        return;
    }
    tcp_accept(l, r80_accept);
}
#endif

esp_err_t web_ui_start(const web_ui_ops_t *ops)
{
    if (ops == NULL || ops->collect == NULL || ops->post_job == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
#if CONFIG_BRIDGE_WEB_UI_SEARCH
    if (ops->collect_speaker == NULL || ops->collect_search == NULL || ops->collect_known == NULL ||
        ops->search == NULL || ops->choose == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
#endif
#if CONFIG_BRIDGE_WEB_UI_SPEAKER_CTL
    if (ops->spk_collect == NULL || ops->spk_submit == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
#endif
    if (s_done == NULL) {
        s_done = xSemaphoreCreateBinaryStatic(&s_done_buf);
    }
    s_ops = ops;
    sendspin_player_set_httpd_cb(register_handlers);
#if CONFIG_BRIDGE_SETUP_AP
    static bool r80;
    if (!r80) {
        r80 = tcpip_callback(r80_start, NULL) == ERR_OK;
        if (!r80) {
            ESP_LOGW(TAG, "port 80 pointer on the access point not started");
        }
    }
#endif
    return ESP_OK;
}
