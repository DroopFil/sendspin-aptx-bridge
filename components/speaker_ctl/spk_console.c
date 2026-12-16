/*
 * spk_console: the "spk" console command and, in development images, the
 * capture of received frames. Everything it sends goes through the
 * service (speaker_ctl_priv.h, speaker_ctl_set()) and so through the gate
 * in spk_link.c: rows of the driver's table only, writes only with a value
 * inside the row's bounds. It has no way to send octets of its own; the
 * capture only receives and prints.
 *
 * id, info, set, eq and close are in every image. The diagnostics that
 * print raw frames or list service records (raw, listen, sdp, and the drv,
 * ch and uuid overrides of info) and the capture behind them exist only
 * with the development console commands (spk_diag.h).
 *
 * The capture keeps the last LOG_FRAMES frames for "spk raw". It is one
 * block in external RAM, allocated at the first open and kept, so it can be
 * read after the channel closed; when that allocation fails the capture is
 * off. Its entries are written by the stack's task under the service lock.
 */

#include <ctype.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "bt_source.h"
#include "cfg_console.h"
#include "speaker_ctl.h"
#include "speaker_ctl_priv.h"
#include "spk_diag.h"
#include "spk_link.h"
#include "spk_registry.h"
#include "spk_util.h"

static const char *TAG = "spk";

#define LOG_FRAMES     8
#define LOG_FRAME_MAX  256
#define HEX_MAX        (LOG_FRAME_MAX * 3 + 1)

typedef struct {
    uint32_t seq;            /* 1, 2, ...: order of arrival */
    int64_t t_us;
    uint32_t id;
    uint16_t frame_len;      /* whole frame, or the chunk */
    uint16_t stored;         /* octets kept in data (longer frames are cut) */
    uint16_t payload_off;    /* payload position in data */
    uint16_t payload_len;
    uint8_t status;          /* spk_parse_t */
    uint8_t codec_flags;
    bool framed;             /* false: an unframed chunk */
    uint8_t data[LOG_FRAME_MAX];
} logged_frame_t;

typedef struct {
    logged_frame_t log[LOG_FRAMES];
    uint32_t seq;            /* sequence number of the last entry */
    char hex[HEX_MAX];       /* stack task: log line of one frame */
    char out[HEX_MAX];       /* console task: printing */
    logged_frame_t snap;     /* console task: copy of one entry */
} capture_t;

/* Console task only; external RAM, as nothing here is time-critical. */
EXT_RAM_BSS_ATTR static spk_identity_t s_id;
EXT_RAM_BSS_ATTR static spk_ctl_result_t s_res;
EXT_RAM_BSS_ATTR static spk_state_t s_st;
#if SPK_DIAG
EXT_RAM_BSS_ATTR static uint8_t s_uuid[16];
#endif

static capture_t *s_cap;     /* written once, by the console task, before the first open */
static bool s_cap_failed;

/* --- Capture -------------------------------------------------------------------------------- */

void spk_capture_open(void)
{
    if (!SPK_DIAG || s_cap != NULL || s_cap_failed) {
        return;
    }
    capture_t *c = heap_caps_calloc(1, sizeof(*c), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (c == NULL) {
        s_cap_failed = true;
        ESP_LOGW(TAG, "no external RAM for the frame capture: 'spk raw' is off");
        return;
    }
    spk_ctl_lock();
    s_cap = c;
    spk_ctl_unlock();
}

void spk_capture_frame(const spk_frame_t *f, const uint8_t *raw, size_t raw_len, spk_parse_t r)
{
    if (s_cap == NULL) {
        ESP_LOGD(TAG, "rx id=%04" PRIx32 " len=%u", f ? f->id : 0, (unsigned)raw_len);
        return;
    }
    logged_frame_t *e = &s_cap->log[s_cap->seq % LOG_FRAMES];
    memset(e, 0, offsetof(logged_frame_t, data));
    e->seq = ++s_cap->seq;
    e->t_us = esp_timer_get_time();
    e->framed = f != NULL;
    e->frame_len = (uint16_t)raw_len;
    e->stored = (uint16_t)(raw_len < LOG_FRAME_MAX ? raw_len : LOG_FRAME_MAX);
    e->status = (uint8_t)r;
    if (f) {
        e->id = f->id;
        e->codec_flags = f->codec_flags;
        if (f->payload >= raw && f->payload <= raw + raw_len) {
            e->payload_off = (uint16_t)(f->payload - raw);
            e->payload_len = (uint16_t)f->payload_len;
        }
    }
    memcpy(e->data, raw, e->stored);
    spk_hex(e->data, e->stored, s_cap->hex, sizeof(s_cap->hex));
    if (f) {
        ESP_LOGI(TAG, "rx id=%04" PRIx32 " len=%u%s%s: %s", e->id, (unsigned)raw_len,
                 r == SPK_PARSE_BAD_CSUM ? " BAD-SUM" : "", e->stored < raw_len ? " (cut)" : "", s_cap->hex);
    } else {
        ESP_LOGI(TAG, "rx chunk len=%u%s: %s", (unsigned)raw_len, e->stored < raw_len ? " (cut)" : "", s_cap->hex);
    }
}

uint32_t spk_capture_seq(void)
{
    return s_cap ? s_cap->seq : 0;
}

/* The captured entry as a frame (payload within the stored octets). */
static spk_frame_t entry_frame(const logged_frame_t *e)
{
    spk_frame_t f = { .id = e->id, .frame_len = e->frame_len, .codec_flags = e->codec_flags };
    if (e->framed && (size_t)e->payload_off + e->payload_len <= e->stored) {
        f.payload = &e->data[e->payload_off];
        f.payload_len = e->payload_len;
    }
    return f;
}

/* Copies into snap the newest entry after seq `after` that answers rq; false when none. */
static bool find_reply(const spk_driver_t *drv, const spk_request_t *rq, uint32_t after)
{
    bool found = false;
    uint32_t best = 0;
    spk_ctl_lock();
    for (int i = 0; s_cap && i < LOG_FRAMES; i++) {
        const logged_frame_t *e = &s_cap->log[i];
        if (!e->framed || e->seq <= after || e->seq <= best ||
            (e->status != SPK_PARSE_OK && e->status != SPK_PARSE_BAD_CSUM)) {
            continue;
        }
        spk_frame_t f = entry_frame(e);
        if (drv->is_reply(rq, &f)) {
            s_cap->snap = *e;
            best = e->seq;
            found = true;
        }
    }
    spk_ctl_unlock();
    return found;
}

static void print_snap(const char *what)
{
    const logged_frame_t *e = &s_cap->snap;
    spk_hex(e->data, e->stored, s_cap->out, sizeof(s_cap->out));
    printf("spk: %s frame (%u octets%s%s%s): %s\n", what, e->frame_len,
           (e->codec_flags & 0x01u) ? ", last octet is the sum of the others" : "",
           e->status == SPK_PARSE_BAD_CSUM ? ", BAD SUM" : "", e->stored < e->frame_len ? ", cut" : "",
           s_cap->out);
}

/* --- Printing -------------------------------------------------------------------------------- */

/* Tenths of a dB as "+2.5", "-6", "+0". */
static void fmt_db10(int v, char *out, size_t cap)
{
    unsigned a = (unsigned)(v < 0 ? -v : v);
    if (a % 10) {
        snprintf(out, cap, "%c%u.%u", v < 0 ? '-' : '+', a / 10, a % 10);
    } else {
        snprintf(out, cap, "%c%u", v < 0 ? '-' : '+', a / 10);
    }
}

/* "80", "1k", "12k", "1.5k". */
static const char *fmt_hz(unsigned hz, char *buf, size_t cap)
{
    if (hz < 1000) {
        snprintf(buf, cap, "%u", hz);
    } else if (hz % 1000 == 0) {
        snprintf(buf, cap, "%uk", hz / 1000);
    } else {
        snprintf(buf, cap, "%u.%uk", hz / 1000, (hz % 1000) / 100);
    }
    return buf;
}

/* "[+|-]D[.D]" in dB into tenths of a dB; false when not of that form or out of -100..+100 dB. */
static bool parse_db10(const char *t, int16_t *out)
{
    int sign = 1;
    if (*t == '+' || *t == '-') {
        sign = *t == '-' ? -1 : 1;
        t++;
    }
    int whole = 0, digits = 0;
    for (; isdigit((unsigned char)*t) && digits < 4; t++, digits++) {
        whole = whole * 10 + (*t - '0');
    }
    int tenth = 0;
    if (*t == '.' && isdigit((unsigned char)t[1])) {
        tenth = t[1] - '0';
        t += 2;
    }
    if (digits == 0 || *t != '\0' || whole > 100) {
        return false;
    }
    *out = (int16_t)(sign * (whole * 10 + tenth));
    return true;
}

/* One line per capability that holds a value. */
static void print_state(const spk_driver_t *drv, const spk_state_t *st)
{
    char line[160];
    for (int c = 0; c < SPK_CAP_COUNT; c++) {
        if (!(st->valid & SPK_CAP_BIT(c))) {
            continue;
        }
        const spk_value_t *v = &st->v[c];
        int pos = snprintf(line, sizeof(line), "spk: %s=", spk_cap_name((spk_cap_t)c));
        if (v->kind == SPK_VAL_INT) {
            const char *nm = drv && drv->value_name ? drv->value_name((spk_cap_t)c, v->i.v) : NULL;
            if (nm == NULL) {
                const spk_request_t *row = spk_link_write_row(drv, (spk_cap_t)c);
                nm = row ? spk_setting_choice_name(row->setting, v->i.v) : NULL;
            }
            pos += snprintf(line + pos, sizeof(line) - pos, "%d (%d..%d)%s%s%s", v->i.v, v->i.min, v->i.max,
                            nm ? " \"" : "", nm ? nm : "", nm ? "\"" : "");
        } else if (v->kind == SPK_VAL_TEXT) {
            pos += snprintf(line + pos, sizeof(line) - pos, "\"%s\"", v->text);
        } else if (v->kind == SPK_VAL_LIST) {
            for (unsigned i = 0; i < v->n && i < SPK_VAL_LIST_MAX && pos < (int)sizeof(line) - 20; i++) {
                unsigned hz = drv && drv->eq_band_hz && i < drv->eq_bands ? drv->eq_band_hz[i] : 0;
                char db[12], hzt[12];
                fmt_db10(v->list[i], db, sizeof(db));
                if (hz) {
                    pos += snprintf(line + pos, sizeof(line) - pos, " %s:%s", fmt_hz(hz, hzt, sizeof(hzt)), db);
                } else {
                    pos += snprintf(line + pos, sizeof(line) - pos, " %s", db);
                }
            }
            if (c == SPK_CAP_EQ_CURVE && pos < (int)sizeof(line) - 4) {
                snprintf(line + pos, sizeof(line) - pos, " dB");
            }
        } else if (v->kind == SPK_VAL_CELLS) {
            for (unsigned i = 0; i < v->n && i < SPK_VAL_CELLS_MAX && pos < (int)sizeof(line) - 32; i++) {
                const spk_battery_cell_t *e = &v->cells[i];
                pos += snprintf(line + pos, sizeof(line) - pos, "%s%s %u%%%s", i ? ", " : "",
                                spk_cell_name((spk_cell_t)e->cell), e->percent,
                                e->charging == SPK_CHG_YES ? " charging" : e->charging == SPK_CHG_NO ? " not charging" : "");
            }
        }
        printf("%s\n", line);
    }
}

static void print_uuid(const char *pre, const uint8_t u[16])
{
    printf("%s%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x\n", pre, u[0], u[1], u[2],
           u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
}

/* Replies ERR for the errors every subcommand shares; true when it did. */
static bool reply_common_err(const char *sub, esp_err_t err)
{
    if (err == ESP_ERR_INVALID_STATE) {
        int st = 0;
        spk_ctl_peer(NULL, &st);
        cfg_console_reply(false, "spk: speaker not connected (state %s)", bt_source_state_name(st));
        return true;
    }
    if (err == ESP_ERR_NOT_SUPPORTED) {
        cfg_console_reply(false, "spk: no control for this speaker; 'spk id' and 'spk sdp' show what it offers");
        return true;
    }
    if (err == ESP_ERR_NOT_FINISHED) {
        cfg_console_reply(false, "spk %s: the speaker is not identified yet; tried again by the next query or "
                                 "'spk id'", sub);
        return true;
    }
    if (err == ESP_ERR_INVALID_ARG) {
        cfg_console_reply(false, "spk: channel open on another channel or transport; 'spk close' first");
        return true;
    }
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
        cfg_console_reply(false, "spk %s: control channel not opened: %s", sub, esp_err_to_name(err));
        return true;
    }
    return false;
}

/* --- Subcommands -------------------------------------------------------------------------------- */

static void cmd_id(void)
{
    spk_identity_t *id = &s_id;
    const spk_driver_t *drv = NULL;
    const spk_match_t *rule = NULL;
    const char *why = NULL;
    esp_err_t err = spk_ctl_identify(id, &drv, &rule, &why);
    if (err == ESP_ERR_INVALID_STATE) {
        reply_common_err("id", err);
        return;
    }
    printf("spk: name \"%s\"\n", id->name);
    if (id->has_did) {
        printf("spk: device id: source %u vendor 0x%04x product 0x%04x\n", id->vid_source, id->vid, id->pid);
    } else {
        printf("spk: device id: none\n");
    }
    for (unsigned i = 0; i < id->n_uuid && i < SPK_ID_UUIDS; i++) {
        print_uuid("spk: service class ", id->uuid_be[i]);
    }
    if (drv) {
        cfg_console_reply(true, "spk id: driver %s, model %s%s%s%s", drv->name, rule && rule->model ? rule->model : "?",
                          rule && rule->probe ? ", confirmed by its reply" : "", why ? "; " : "", why ? why : "");
    } else if (err == ESP_ERR_NOT_FINISHED) {
        cfg_console_reply(false, "spk id: not identified yet: %s; tried again by the next query",
                          why ? why : "no answer");
    } else {
        cfg_console_reply(true, "spk id: no control%s%s", why ? "; attempts ran out: " : "", why ? why : "");
    }
}

static void cmd_info(const spk_ctl_opts_t *o)
{
    spk_ctl_result_t *res = &s_res;
    esp_err_t err = spk_ctl_run(o, true, true, res);
    if (reply_common_err("info", err)) {
        return;
    }
    const spk_driver_t *drv = res->drv;
    unsigned answered = 0;
    char line[200];
    for (unsigned i = 0; i < res->n; i++) {
        if (res->err[i] != ESP_OK) {
            printf("spk: %s: %s\n", res->rq[i]->label, esp_err_to_name(res->err[i]));
            continue;
        }
        answered++;
        if (s_cap == NULL || !find_reply(drv, res->rq[i], res->start_seq)) {
            continue;
        }
        print_snap(res->rq[i]->label);
        spk_frame_t f = entry_frame(&s_cap->snap);
        if (drv->explain && f.payload && drv->explain(&f, line, sizeof(line)) > 0) {
            printf("spk: %s: %s\n", res->rq[i]->label, line);
        }
    }
    spk_ctl_get_state_of(drv, &s_st);
    print_state(drv, &s_st);
    if (answered) {
        cfg_console_reply(true, "spk info: driver %s, channel %u, %u of %u requests answered, skipped octets %" PRIu32
                          "%s", drv->name, res->channel, answered, res->n, res->skipped,
                          res->still_open ? "" : ", link closed");
    } else {
        cfg_console_reply(false, "spk info: no reply to %u request(s)%s", res->n,
                          SPK_DIAG ? "; 'spk raw' shows what arrived" : "");
    }
}

#if SPK_DIAG
/* Opens the channel without sending anything and captures what the speaker sends on its own. */
static void cmd_listen(const spk_ctl_opts_t *o, int secs)
{
    spk_ctl_result_t *res = &s_res;
    esp_err_t err = spk_ctl_run(o, false, false, res);
    if (err == ESP_ERR_NOT_SUPPORTED) {
        cfg_console_reply(false, "spk listen: no driver for this speaker: give 'ch N' or 'uuid U'");
        return;
    }
    if (reply_common_err("listen", err)) {
        return;
    }
    spk_ctl_counters_t c0, c1;
    spk_ctl_counters(&c0);
    printf("spk: channel %u open, listening %d s with %s; nothing is sent\n", res->channel, secs,
           res->drv ? res->drv->name : "no driver (unframed)");
    vTaskDelay(pdMS_TO_TICKS(secs * 1000));
    spk_ctl_counters(&c1);
    spk_ctl_idle_arm();
    cfg_console_reply(true, "spk listen: %" PRIu32 " frame(s) arrived unasked in %d s%s; 'spk raw' shows them",
                      c1.frames - c0.frames, secs, c1.open ? "" : ", link closed");
}

static void cmd_sdp(void)
{
    esp_err_t err = spk_ctl_sdp_list();
    if (err == ESP_ERR_INVALID_STATE) {
        reply_common_err("sdp", err);
    } else if (err == ESP_OK) {
        cfg_console_reply(true, "spk sdp: listing done");
    } else {
        cfg_console_reply(false, "spk sdp: %s", esp_err_to_name(err));
    }
}

static void cmd_raw(void)
{
    if (s_cap == NULL) {
        cfg_console_reply(true, "spk raw: nothing captured");
        return;
    }
    spk_ctl_lock();
    uint32_t last = s_cap->seq;
    spk_ctl_unlock();
    uint32_t first = last > LOG_FRAMES ? last - LOG_FRAMES + 1 : 1;
    int64_t now = esp_timer_get_time();
    unsigned shown = 0;
    for (uint32_t q = first; q <= last && last > 0; q++) {
        spk_ctl_lock();
        s_cap->snap = s_cap->log[(q - 1) % LOG_FRAMES];
        spk_ctl_unlock();
        const logged_frame_t *e = &s_cap->snap;
        if (e->seq != q) {
            continue;   /* overwritten meanwhile */
        }
        spk_hex(e->data, e->stored, s_cap->out, sizeof(s_cap->out));
        if (e->framed) {
            printf("spk: #%" PRIu32 " %.1f s ago id=%04" PRIx32 " len=%u%s%s%s: %s\n", q,
                   (double)(now - e->t_us) / 1e6, e->id, e->frame_len, (e->codec_flags & 0x01u) ? " sum-trailer" : "",
                   e->status == SPK_PARSE_BAD_CSUM ? " BAD-SUM" : "", e->stored < e->frame_len ? " (cut)" : "",
                   s_cap->out);
        } else {
            printf("spk: #%" PRIu32 " %.1f s ago chunk len=%u%s: %s\n", q, (double)(now - e->t_us) / 1e6,
                   e->frame_len, e->stored < e->frame_len ? " (cut)" : "", s_cap->out);
        }
        shown++;
    }
    cfg_console_reply(true, "spk raw: %u frame(s) shown, %" PRIu32 " captured since boot", shown, last);
}
#endif

static void cmd_close(void)
{
    esp_err_t err = spk_ctl_close();
    if (err == ESP_ERR_INVALID_STATE) {
        cfg_console_reply(true, "spk: control channel not open");
    } else if (err == ESP_OK) {
        cfg_console_reply(true, "spk: control channel closed");
    } else {
        cfg_console_reply(false, "spk close: %s", esp_err_to_name(err));
    }
}

/* --- Settings ---------------------------------------------------------------------------------- */

/* The setting of cap for the speaker, after identifying it; NULL with the reason replied. */
static const spk_setting_t *setting_for(const char *sub, spk_cap_t cap)
{
    const spk_driver_t *drv = NULL;
    esp_err_t err = spk_ctl_identify(NULL, &drv, NULL, NULL);
    if (err == ESP_ERR_INVALID_STATE) {
        reply_common_err(sub, err);
        return NULL;
    }
    if (drv == NULL) {
        reply_common_err(sub, err == ESP_ERR_NOT_FINISHED ? err : ESP_ERR_NOT_SUPPORTED);
        return NULL;
    }
    const spk_request_t *row = spk_link_write_row(drv, cap);
    if (row == NULL) {
        cfg_console_reply(false, "spk %s: %s is not settable on this speaker with driver %s%s", sub,
                          spk_cap_name(cap), drv->name, SPK_WRITE ? "" : " (build without writes)");
        return NULL;
    }
    return row->setting;
}

/* One line describing s. */
static void print_setting(const spk_setting_t *s)
{
    char line[200], a[12], b[12], st[12], hzt[12];
    int pos = snprintf(line, sizeof(line), "spk: %s: ", spk_cap_name((spk_cap_t)s->cap));
    if (s->kind == SPK_SET_KIND_INT) {
        pos += snprintf(line + pos, sizeof(line) - pos, "integer %d..%d, step %d%s%s", s->min, s->max, s->step,
                 s->unit ? " " : "", s->unit ? s->unit : "");
    } else if (s->kind == SPK_SET_KIND_CHOICE) {
        pos += snprintf(line + pos, sizeof(line) - pos, "one of");
        for (unsigned i = 0; i < s->n_choices && pos < (int)sizeof(line) - 24; i++) {
            pos += snprintf(line + pos, sizeof(line) - pos, " %d=%s", s->choices[i].id, s->choices[i].name);
        }
    } else if (s->kind == SPK_SET_KIND_BANDS) {
        fmt_db10(s->min, a, sizeof(a));
        fmt_db10(s->max, b, sizeof(b));
        fmt_db10(s->step, st, sizeof(st));
        pos += snprintf(line + pos, sizeof(line) - pos, "%u bands, %s..%s dB in steps of %s dB, at", s->n_bands, a, b,
                        st + 1);
        for (unsigned i = 0; s->band_hz && i < s->n_bands && pos < (int)sizeof(line) - 8; i++) {
            pos += snprintf(line + pos, sizeof(line) - pos, " %s", fmt_hz(s->band_hz[i], hzt, sizeof(hzt)));
        }
        if (pos < (int)sizeof(line) - 4) {
            pos += snprintf(line + pos, sizeof(line) - pos, " Hz");
        }
    }
    if ((s->flags & SPK_SET_F_RESTARTS) && pos >= 0 && pos < (int)sizeof(line)) {
        pos += snprintf(line + pos, sizeof(line) - pos, "; applying it restarts the speaker or drops its links");
    }
    if ((s->flags & SPK_SET_F_CODECS) && pos >= 0 && pos < (int)sizeof(line)) {
        snprintf(line + pos, sizeof(line) - pos, "; changes the codecs it offers");
    }
    printf("%s\n", line);
}

/* Parses argv[0..argc-1] into v for s; false with the reason replied. */
static bool parse_value(const char *sub, const spk_setting_t *s, int argc, char **argv, spk_setval_t *v)
{
    memset(v, 0, sizeof(*v));
    char *end;
    if (s->kind == SPK_SET_KIND_INT || s->kind == SPK_SET_KIND_CHOICE) {
        if (argc != 1) {
            cfg_console_reply(false, "spk %s: %s takes one value", sub, spk_cap_name((spk_cap_t)s->cap));
            return false;
        }
        v->n = 1;
        for (unsigned i = 0; s->kind == SPK_SET_KIND_CHOICE && i < s->n_choices; i++) {
            if (strcmp(argv[0], s->choices[i].name) == 0) {
                v->v[0] = s->choices[i].id;
                return true;
            }
        }
        long x = strtol(argv[0], &end, 0);
        if (*end != '\0' || x < INT16_MIN || x > INT16_MAX) {
            cfg_console_reply(false, "spk %s: '%s' is not a value of %s", sub, argv[0],
                              spk_cap_name((spk_cap_t)s->cap));
            return false;
        }
        v->v[0] = (int16_t)x;
        return true;
    }
    if (argc != s->n_bands) {
        cfg_console_reply(false, "spk %s: %s takes %u gains in dB, one per band", sub,
                          spk_cap_name((spk_cap_t)s->cap), s->n_bands);
        return false;
    }
    v->n = (uint8_t)argc;
    for (int i = 0; i < argc; i++) {
        if (!parse_db10(argv[i], &v->v[i])) {
            cfg_console_reply(false, "spk %s: '%s' is not a gain in dB with at most one decimal", sub, argv[i]);
            return false;
        }
    }
    return true;
}

/* Sets cap from the console arguments and prints the result and the state read back. */
static void do_set(const char *sub, spk_cap_t cap, int argc, char **argv)
{
    const spk_setting_t *s = setting_for(sub, cap);
    if (s == NULL) {
        return;
    }
    spk_setval_t v;
    if (!parse_value(sub, s, argc, argv, &v)) {
        return;
    }
    if (!spk_setting_check(s, &v)) {
        print_setting(s);
        cfg_console_reply(false, "spk %s: value out of range; nothing sent", sub);
        return;
    }
    spk_set_result_t r = speaker_ctl_set(cap, &v);
    const spk_driver_t *drv = NULL;
    spk_ctl_identify(NULL, &drv, NULL, NULL);
    speaker_ctl_get_state(&s_st);
    s_st.valid &= SPK_CAP_BIT(cap);
    print_state(drv, &s_st);
    static const char *const k_text[] = {
        [SPK_SET_CONFIRMED] = "done; the speaker's state read back shows it",
        [SPK_SET_UNCONFIRMED] = "sent; the state read back shows no value to compare",
        [SPK_SET_NOT_SUPPORTED] = "not supported by this speaker or build",
        [SPK_SET_RANGE] = "value out of range; nothing sent",
        [SPK_SET_NO_LINK] = "no link to the speaker or control channel not opened",
        [SPK_SET_NO_STATE] = "the speaker's state did not read in the known layout; nothing sent",
        [SPK_SET_TIMEOUT] = "no reply from the speaker",
        [SPK_SET_REFUSED] = "sent, but the speaker's state read back shows another value",
        [SPK_SET_FAILED] = "could not be sent",
        [SPK_SET_RESTARTING] = "sent; the speaker restarts or drops the link, the value is read again "
                               "after it reconnects",
        [SPK_SET_BLOCKED] = "the speaker's current state does not allow it; nothing sent",
    };
    const char *text = (unsigned)r < sizeof(k_text) / sizeof(k_text[0]) ? k_text[r] : "?";
    if (r == SPK_SET_BLOCKED && speaker_ctl_set_reason() != NULL) {
        text = speaker_ctl_set_reason();
    }
    cfg_console_reply(r == SPK_SET_CONFIRMED || r == SPK_SET_UNCONFIRMED || r == SPK_SET_RESTARTING,
                      "spk %s: %s %s: %s", sub,
                      spk_cap_name(cap), spk_set_result_name(r), text);
}

/* "spk set": lists what is settable; "spk set CAP VALUE...": sets it. */
static void cmd_set(int argc, char **argv)
{
    if (argc == 0) {
        const spk_driver_t *drv = NULL;
        esp_err_t err = spk_ctl_identify(NULL, &drv, NULL, NULL);
        if (err == ESP_ERR_INVALID_STATE || drv == NULL) {
            reply_common_err("set", drv == NULL && err == ESP_OK ? ESP_ERR_NOT_SUPPORTED : err);
            return;
        }
        unsigned n = 0;
        for (int c = 0; c < SPK_CAP_COUNT; c++) {
            const spk_request_t *row = spk_link_write_row(drv, (spk_cap_t)c);
            if (row) {
                print_setting(row->setting);
                n++;
            }
        }
        cfg_console_reply(true, "spk set: %u settable with driver %s%s", n, drv->name,
                          SPK_WRITE ? "" : " (build without writes)");
        return;
    }
    spk_cap_t cap = spk_cap_by_name(argv[0]);
    if (cap == SPK_CAP_COUNT) {
        cfg_console_reply(false, "spk set: no capability called '%s'; 'spk set' lists them", argv[0]);
        return;
    }
    do_set("set", cap, argc - 1, argv + 1);
}

/* "spk eq": presets, bands and current state; "spk eq preset NAME|ID"; "spk eq bands DB...". */
static void cmd_eq(int argc, char **argv)
{
    if (argc >= 1 && strcmp(argv[0], "preset") == 0) {
        do_set("eq", SPK_CAP_EQ_PRESET, argc - 1, argv + 1);
        return;
    }
    if (argc >= 1 && strcmp(argv[0], "bands") == 0) {
        do_set("eq", SPK_CAP_EQ_CURVE, argc - 1, argv + 1);
        return;
    }
    if (argc != 0) {
        cfg_console_reply(false, "usage: spk eq | spk eq preset NAME|ID | spk eq bands DB...");
        return;
    }
    esp_err_t err = speaker_ctl_query(SPK_CAP_BIT(SPK_CAP_EQ_PRESET) | SPK_CAP_BIT(SPK_CAP_EQ_CURVE), &s_st);
    if (reply_common_err("eq", err)) {
        return;
    }
    const spk_driver_t *drv = NULL;
    spk_ctl_identify(NULL, &drv, NULL, NULL);
    unsigned settable = 0;
    for (int c = SPK_CAP_EQ_PRESET; c <= SPK_CAP_EQ_CURVE; c++) {
        const spk_request_t *row = spk_link_write_row(drv, (spk_cap_t)c);
        if (row) {
            print_setting(row->setting);
            settable++;
        }
    }
    s_st.valid &= SPK_CAP_BIT(SPK_CAP_EQ_PRESET) | SPK_CAP_BIT(SPK_CAP_EQ_CURVE);
    print_state(drv, &s_st);
    if (err == ESP_ERR_TIMEOUT) {
        cfg_console_reply(false, "spk eq: no reply%s", SPK_DIAG ? "; 'spk raw' shows what arrived" : "");
    } else {
        cfg_console_reply(true, "spk eq: driver %s, %u EQ setting(s) settable%s", drv ? drv->name : "none", settable,
                          SPK_WRITE ? "" : " (build without writes)");
    }
}

#if SPK_DIAG
/* info and listen with the development overrides: a driver, a channel or a service UUID, the listening time. */
static void cmd_info_listen(const char *sub, int argc, char **argv)
{
    static const char k_usage[] = "usage: spk info|listen [drv NAME] [ch 1..30 | uuid UUID] [s 1..120]";
    spk_ctl_opts_t o = { 0 };
    int secs = 30;
    for (int i = 2; i < argc; i++) {
        char *end;
        if (strcmp(argv[i], "drv") == 0 && i + 1 < argc) {
            o.force_drv = spk_registry_by_name(spk_drivers, spk_drivers_n, argv[++i]);
            if (o.force_drv == NULL) {
                cfg_console_reply(false, "spk: no driver called '%s'", argv[i]);
                return;
            }
        } else if (strcmp(argv[i], "ch") == 0 && i + 1 < argc) {
            long v = strtol(argv[++i], &end, 10);
            if (*end != '\0' || v < 1 || v > 30) {
                cfg_console_reply(false, k_usage);
                return;
            }
            o.loc.channel = (uint8_t)v;
            o.have_loc = true;
        } else if (strcmp(argv[i], "uuid") == 0 && i + 1 < argc) {
            if (!spk_parse_uuid(argv[++i], s_uuid)) {
                cfg_console_reply(false, "spk: UUID: 4, 8 or 32 hex digits (dashes allowed)");
                return;
            }
            o.loc.service_uuid_be = s_uuid;
            o.have_loc = true;
        } else if (strcmp(argv[i], "s") == 0 && i + 1 < argc && sub[0] == 'l') {
            long v = strtol(argv[++i], &end, 10);
            if (*end != '\0' || v < 1 || v > 120) {
                cfg_console_reply(false, k_usage);
                return;
            }
            secs = (int)v;
        } else {
            cfg_console_reply(false, k_usage);
            return;
        }
    }
    if (sub[0] == 'i') {
        cmd_info(&o);
    } else {
        cmd_listen(&o, secs);
    }
}
#endif

static int cmd_spk(int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "";
#if SPK_DIAG
    if (strcmp(sub, "info") == 0 || strcmp(sub, "listen") == 0) {
        cmd_info_listen(sub, argc, argv);
    } else if (strcmp(sub, "sdp") == 0 && argc == 2) {
        cmd_sdp();
    } else if (strcmp(sub, "raw") == 0 && argc == 2) {
        cmd_raw();
    } else
#else
    if (strcmp(sub, "info") == 0 && argc == 2) {
        const spk_ctl_opts_t o = { 0 };
        cmd_info(&o);
    } else
#endif
    if (strcmp(sub, "id") == 0 && argc == 2) {
        cmd_id();
    } else if (strcmp(sub, "close") == 0 && argc == 2) {
        cmd_close();
    } else if (strcmp(sub, "set") == 0) {
        cmd_set(argc - 2, argv + 2);
    } else if (strcmp(sub, "eq") == 0) {
        cmd_eq(argc - 2, argv + 2);
    } else {
#if SPK_DIAG
        cfg_console_reply(false, "usage: spk id | spk sdp | spk info|listen [drv NAME] [ch N | uuid UUID] [s N] | "
                                 "spk set [CAP VALUE...] | spk eq [preset NAME|ID | bands DB...] | spk raw | "
                                 "spk close");
#else
        cfg_console_reply(false, "usage: spk id | spk info | spk set [CAP VALUE...] | "
                                 "spk eq [preset NAME|ID | bands DB...] | spk close");
#endif
    }
    return 0;
}

static const esp_console_cmd_t s_cmd = {
    .command = "spk",
#if SPK_DIAG
    .help = "Speaker control channel: id names the speaker and its driver; sdp lists its service records; info "
            "[drv NAME] [ch N | uuid U] reads its settings; listen [...] [s N] opens the channel and only listens; "
            "set lists what is settable, set CAP VALUE... sets it and reads it back; eq shows presets, bands and the "
            "current EQ, eq preset NAME|ID and eq bands DB... set them; raw shows the last frames; close drops the "
            "channel",
    .hint = "id | sdp | info [drv NAME] [ch N | uuid U] | listen [...] [s N] | set [CAP VALUE...] | "
            "eq [preset NAME|ID | bands DB...] | raw | close",
#else
    .help = "Speaker control channel: id names the speaker and its driver; info reads its settings; set lists what "
            "is settable, set CAP VALUE... sets it and reads it back; eq shows presets, bands and the current EQ, eq "
            "preset NAME|ID and eq bands DB... set them; close drops the channel",
    .hint = "id | info | set [CAP VALUE...] | eq [preset NAME|ID | bands DB...] | close",
#endif
    .func = cmd_spk,
};

esp_err_t spk_console_register(void)
{
    return cfg_console_register(&s_cmd);
}
