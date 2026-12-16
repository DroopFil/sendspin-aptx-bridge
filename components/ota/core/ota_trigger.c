/* ota_trigger.c - see ota_trigger.h. */

#include "ota_trigger.h"

#include <string.h>

#include "ota_app_logic.h"

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

/* Case-insensitive "name:" at the start of [s, end); returns the value start. */
static const char *header_value(const char *s, const char *end, const char *name)
{
    size_t n = strlen(name);
    if ((size_t)(end - s) <= n || s[n] != ':') {
        return NULL;
    }
    for (size_t i = 0; i < n; i++) {
        if (lower((unsigned char)s[i]) != name[i]) {
            return NULL;
        }
    }
    s += n + 1;
    while (s < end && (*s == ' ' || *s == '\t')) {
        s++;
    }
    return s;
}

/* Value end without trailing blanks and CR. */
static const char *trim_end(const char *v, const char *end)
{
    while (end > v && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) {
        end--;
    }
    return end;
}

void ota_trig_init(ota_trig_req_t *r)
{
    memset(r, 0, sizeof(*r));
}

static ota_trig_parse_t parse_head(ota_trig_req_t *r)
{
    const char *s = r->buf;
    const char *end = r->buf + r->head_len;
    const char *eol = memchr(s, '\n', (size_t)(end - s));
    if (!eol) {
        return OTA_TRIG_MALFORMED;
    }
    /* Request line: METHOD SP PATH SP HTTP/1.x */
    const char *sp1 = memchr(s, ' ', (size_t)(eol - s));
    if (!sp1 || sp1 == s || (size_t)(sp1 - s) >= sizeof(r->method)) {
        return OTA_TRIG_MALFORMED;
    }
    const char *p = sp1 + 1;
    const char *sp2 = memchr(p, ' ', (size_t)(eol - p));
    if (!sp2 || sp2 == p) {
        return OTA_TRIG_MALFORMED;
    }
    const char *ver = sp2 + 1;
    if ((size_t)(trim_end(ver, eol) - ver) != 8 || memcmp(ver, "HTTP/1.", 7) != 0) {
        return OTA_TRIG_MALFORMED;
    }
    memcpy(r->method, s, (size_t)(sp1 - s));
    size_t pl = (size_t)(sp2 - p);
    const char *q = memchr(p, '?', pl);
    if (q) {
        pl = (size_t)(q - p);                /* parameters only in the body */
    }
    if (pl >= sizeof(r->path)) {
        pl = sizeof(r->path) - 1;            /* longer paths are not ours anyway */
    }
    memcpy(r->path, p, pl);

    bool has_len = false;
    for (const char *line = eol + 1; line < end; ) {
        const char *le = memchr(line, '\n', (size_t)(end - line));
        if (!le) {
            break;
        }
        const char *v;
        if ((v = header_value(line, le, "content-length")) != NULL) {
            const char *ve = trim_end(v, le);
            size_t n = 0;
            int digits = 0;
            for (; v < ve && *v >= '0' && *v <= '9'; v++) {
                if (++digits > 9) {
                    return OTA_TRIG_TOO_LARGE;
                }
                n = n * 10 + (size_t)(*v - '0');
            }
            if (digits == 0 || v != ve || (has_len && n != r->content_len)) {
                return OTA_TRIG_MALFORMED;
            }
            has_len = true;
            r->content_len = n;
        } else if ((v = header_value(line, le, "x-sha256")) != NULL) {
            const char *ve = trim_end(v, le);
            r->has_sha = true;
            r->sha_bad = (ve - v) != 64;
            for (int i = 0; !r->sha_bad && i < 64; i++) {
                int c = lower((unsigned char)v[i]);
                int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
                if (d < 0) {
                    r->sha_bad = true;
                } else if (i & 1) {
                    r->sha256[i / 2] |= (uint8_t)d;
                } else {
                    r->sha256[i / 2] = (uint8_t)(d << 4);
                }
            }
        } else if ((v = header_value(line, le, "x-force")) != NULL) {
            r->force = trim_end(v, le) - v == 1 && *v == '1';
        } else if (header_value(line, le, "transfer-encoding") != NULL) {
            return OTA_TRIG_MALFORMED;
        } else if ((v = header_value(line, le, "x-ota-key")) != NULL) {
            const char *ve = trim_end(v, le);
            size_t n = (size_t)(ve - v);
            if (r->has_key) {
                return OTA_TRIG_MALFORMED;   /* two keys: no guessing in one request */
            }
            r->has_key = true;
            if (n >= sizeof(r->key)) {
                r->key_too_long = true;
            } else {
                memcpy(r->key, v, n);
                r->key[n] = '\0';
            }
        }
        line = le + 1;
    }
    r->has_len = has_len;
    r->is_image = strcmp(r->path, OTA_TRIG_IMG_PATH) == 0;
    if (r->is_image) {
        return OTA_TRIG_IMAGE_HEAD;          /* the caller reads the body */
    }
    if (r->content_len > OTA_TRIG_BODY_MAX) {
        return OTA_TRIG_TOO_LARGE;
    }
    return OTA_TRIG_MORE;
}

ota_trig_parse_t ota_trig_feed(ota_trig_req_t *r, const uint8_t *data, size_t len)
{
    r->taken = 0;
    if (r->is_image) {
        return OTA_TRIG_IMAGE_HEAD;
    }
    if (r->head_len && r->len >= r->head_len + r->content_len) {
        return OTA_TRIG_READY;
    }
    size_t cap = r->head_len ? r->head_len + r->content_len : OTA_TRIG_HEAD_MAX;
    size_t room = cap - r->len;
    size_t take = len < room ? len : room;
    size_t old = r->len;
    memcpy(r->buf + r->len, data, take);
    r->len += take;
    if (!r->head_len) {
        size_t from = old >= 3 ? old - 3 : 0;
        for (size_t i = from; i + 1 < r->len; i++) {
            size_t hl = 0;
            if (r->buf[i] == '\n' && r->buf[i + 1] == '\n') {
                hl = i + 2;
            } else if (i + 3 < r->len && memcmp(r->buf + i, "\r\n\r\n", 4) == 0) {
                hl = i + 4;
            }
            if (hl) {
                r->head_len = hl;
                ota_trig_parse_t p = parse_head(r);
                if (p == OTA_TRIG_IMAGE_HEAD) {
                    /* Body octets of this read: those in buf stay (ota_trig_body),
                     * the rest is left to the caller (taken tells where). */
                    r->taken = take;
                    return p;
                }
                if (p != OTA_TRIG_MORE) {
                    return p;
                }
                /* Body octets that came with the head; anything beyond is dropped. */
                size_t have = r->len - hl;
                if (have > r->content_len) {
                    r->len = hl + r->content_len;
                }
                size_t extra = len - take;     /* the rest of this read */
                size_t want = hl + r->content_len - r->len;
                size_t more = extra < want ? extra : want;
                memcpy(r->buf + r->len, data + take, more);
                r->len += more;
                take += more;
                break;
            }
        }
        if (!r->head_len) {
            r->taken = take;
            return r->len >= OTA_TRIG_HEAD_MAX ? OTA_TRIG_TOO_LARGE : OTA_TRIG_MORE;
        }
    }
    r->taken = take;
    if (r->len >= r->head_len + r->content_len) {
        r->buf[r->len] = '\0';
        return OTA_TRIG_READY;
    }
    return OTA_TRIG_MORE;
}

const char *ota_trig_body(const ota_trig_req_t *r, size_t *len)
{
    *len = r->len - r->head_len;
    return r->buf + r->head_len;
}

bool ota_trig_should_listen(const char *stored_key)
{
    return stored_key && ota_key_valid(stored_key);
}

uint32_t ota_trig_penalty_ms(uint32_t n)
{
    if (n == 0) {
        return 0;
    }
    if (n > 6) {
        n = 6;
    }
    return 1000u << (n - 1);
}

/* Whether the form body has a field of that name (decodable or not). */
static bool field_present(const char *body, size_t len, const char *name)
{
    size_t n = strlen(name);
    for (size_t i = 0; i + n < len; i++) {
        if ((i == 0 || body[i - 1] == '&') && memcmp(body + i, name, n) == 0 && body[i + n] == '=') {
            return true;
        }
    }
    return false;
}

/* 1: field read into out; 0: absent or empty; -1: present but too long or badly encoded. */
static int field(const char *body, size_t len, const char *name, char *out, size_t cap)
{
    if (ota_form_get(body, len, name, out, cap)) {
        return out[0] ? 1 : 0;
    }
    return field_present(body, len, name) ? -1 : 0;
}

static void set(ota_trig_out_t *o, int status, const char *text)
{
    o->status = status;
    o->text = text;
}

void ota_trig_decide(const ota_trig_in_t *in, ota_trig_out_t *out)
{
    memset(out, 0, sizeof(*out));
    if (in->parsed == OTA_TRIG_TOO_LARGE) {
        set(out, 413, "request too large");
        return;
    }
    if (in->parsed != OTA_TRIG_READY || !in->req) {
        set(out, 400, "not an HTTP request");
        return;
    }
    const ota_trig_req_t *r = in->req;
    if (strcmp(r->path, OTA_TRIG_PATH) != 0) {
        set(out, 404, "only POST " OTA_TRIG_PATH " is served here");
        return;
    }
    if (strcmp(r->method, "POST") != 0) {
        set(out, 405, "only POST " OTA_TRIG_PATH " is served here");
        return;
    }
    /* The key before anything about the device's state is revealed. */
    const char *given = r->has_key && !r->key_too_long ? r->key : (r->has_key ? "\x01" : NULL);
    ota_access_t a = in->key_match != NULL ? ota_access_check_by(false, given, in->key_match)
                                           : ota_access_check(false, given, in->stored_key);
    if (a != OTA_ACCESS_OK) {
        set(out, 403, a == OTA_ACCESS_NO_KEY ? "access key needed (X-OTA-Key)" : "wrong access key");
        out->auth_failed = true;
        return;
    }

    size_t blen;
    const char *body = ota_trig_body(r, &blen);
    char force[8];
    int ff = field(body, blen, "force", force, sizeof(force));
    if (ff < 0) {
        set(out, 400, "a form field is too long or badly encoded");
        return;
    }
    out->forced = ff > 0 && (strcmp(force, "1") == 0 || strcmp(force, "true") == 0 || strcmp(force, "yes") == 0);

    ota_app_cmd_verdict_t v = ota_app_cmd_check(OTA_CMD_RECOVERY, in->available,
                                                in->recovery_valid, in->on_probation, in->busy);
    switch (v) {
    case OTA_CMD_OK:
        break;
    case OTA_CMD_NO_RECOVERY:
        if (in->recovery_unchecked) {
            set(out, 503, ota_app_cmd_verdict_text(OTA_CMD_NO_MEMORY));
            return;
        }
        set(out, 503, ota_app_cmd_verdict_text(v));
        return;
    case OTA_CMD_UNAVAILABLE:
        set(out, 503, ota_app_cmd_verdict_text(v));
        return;
    default:
        set(out, 409, ota_app_cmd_verdict_text(v));
        return;
    }
    if (in->playing && !out->forced) {
        set(out, 409, "refused: a stream is playing and the restart would cut it; send force=1 to interrupt it");
        return;
    }
    out->act = true;
    set(out, 202, "restarting into recovery; upload the image on its page or with tools/ota.sh upload");
}

void ota_trig_fail_answer(ota_trig_fail_t why, bool image, ota_trig_out_t *out)
{
    memset(out, 0, sizeof(*out));
    switch (why) {
    case OTA_TRIG_FAIL_BUSY:
        set(out, 409, "a request is already being carried out");
        return;
    case OTA_TRIG_FAIL_NO_MEMORY:
        set(out, 503, image ? "no memory to receive the image now; try again"
                            : "no memory to select recovery now; try again");
        return;
    case OTA_TRIG_FAIL_TIMEOUT:
        set(out, 503, "the device did not take the request up in time; try again");
        return;
    case OTA_TRIG_FAIL_OTHER:
        break;
    }
    set(out, 500, image ? "recovery image not received" : "recovery not selected");
}

void ota_trig_decide_image(const ota_trig_img_in_t *in, ota_trig_out_t *out)
{
    memset(out, 0, sizeof(*out));
    const ota_trig_req_t *r = in->req;
    if (!r || !r->is_image) {
        set(out, 400, "not a recovery-image request");
        return;
    }
    if (strcmp(r->method, "POST") != 0) {
        set(out, 405, "only POST " OTA_TRIG_IMG_PATH " is served here");
        return;
    }
    const char *given = r->has_key && !r->key_too_long ? r->key : (r->has_key ? "\x01" : NULL);
    ota_access_t a = in->key_match != NULL ? ota_access_check_by(false, given, in->key_match)
                                           : ota_access_check(false, given, in->stored_key);
    if (a != OTA_ACCESS_OK) {
        set(out, 403, a == OTA_ACCESS_NO_KEY ? "access key needed (X-OTA-Key)" : "wrong access key");
        out->auth_failed = true;
        return;
    }
    if (!r->has_len || r->content_len == 0) {
        set(out, 411, "Content-Length with the image size needed");
        return;
    }
    if (!r->has_sha || r->sha_bad) {
        set(out, 400, "X-SHA256 with the image file's SHA-256 (64 hex digits) needed");
        return;
    }
    if (!in->available || in->part_size == 0) {
        set(out, 503, "no recovery partition in this layout");
        return;
    }
    if (r->content_len > in->part_size) {
        set(out, 413, "image larger than the recovery partition");
        return;
    }
    if (in->busy) {
        set(out, 409, "an update request is already being carried out");
        return;
    }
    out->forced = r->force;
    if (in->playing && !r->force) {
        set(out, 409, "refused: a stream is playing and writing the flash would interrupt it; send X-Force: 1");
        return;
    }
    out->act = true;
    set(out, 200, "receiving");
}
