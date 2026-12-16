/* Pure parts of the network console; see netcon_text.h. */

#include "netcon_text.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

/* ---- Line assembler ----------------------------------------------------- */

/* Telnet command bytes (RFC 854). */
#define T_SE   240
#define T_SB   250
#define T_WILL 251
#define T_DONT 254
#define T_IAC  255

enum { TS_DATA, TS_IAC, TS_OPT, TS_SB, TS_SB_IAC };

void nc_line_init(nc_line_t *l, char *buf, size_t cap)
{
    memset(l, 0, sizeof(*l));
    l->buf = buf;
    l->cap = cap;
    if (cap) {
        buf[0] = '\0';
    }
}

static nc_line_ev_t end_line(nc_line_t *l)
{
    nc_line_ev_t ev = l->overflow ? NC_LINE_TOO_LONG : NC_LINE_READY;
    l->buf[l->overflow ? 0 : l->len] = '\0';
    l->out_len = l->overflow ? 0 : l->len;
    l->len = 0;
    l->overflow = false;
    return ev;
}

static void put_char(nc_line_t *l, char c)
{
    if (l->overflow) {
        return;
    }
    if (l->len + 1 >= l->cap) {
        l->overflow = true;
        return;
    }
    l->buf[l->len++] = c;
}

nc_line_ev_t nc_line_feed(nc_line_t *l, uint8_t c)
{
    switch (l->telnet) {
    case TS_IAC:
        if (c == T_IAC) {
            /* An escaped 0xFF data byte: not text a command can use. */
            l->telnet = TS_DATA;
        } else if (c == T_SB) {
            l->telnet = TS_SB;
        } else if (c >= T_WILL && c <= T_DONT) {
            l->telnet = TS_OPT;
        } else {
            l->telnet = TS_DATA;   /* NOP, GA, AYT, IP and the like: ignored */
        }
        return NC_LINE_NONE;
    case TS_OPT:
        l->telnet = TS_DATA;       /* the option code */
        return NC_LINE_NONE;
    case TS_SB:
        if (c == T_IAC) {
            l->telnet = TS_SB_IAC;
        }
        return NC_LINE_NONE;
    case TS_SB_IAC:
        l->telnet = c == T_SE ? TS_DATA : TS_SB;
        return NC_LINE_NONE;
    default:
        break;
    }
    if (c == T_IAC) {
        l->telnet = TS_IAC;
        return NC_LINE_NONE;
    }
    bool after_cr = l->after_cr;
    l->after_cr = false;
    if (c == '\r') {
        l->after_cr = true;
        return end_line(l);
    }
    if (c == '\n' || c == '\0') {
        /* LF or NUL right after CR belongs to that line end (CRLF, CR NUL). */
        if (after_cr) {
            return NC_LINE_NONE;
        }
        return c == '\n' ? end_line(l) : NC_LINE_NONE;
    }
    if (c == 0x08 || c == 0x7f) {
        if (!l->overflow && l->len > 0) {
            l->len--;
        }
        return NC_LINE_NONE;
    }
    if (c == '\t') {
        c = ' ';
    }
    if (c < 0x20) {
        return NC_LINE_NONE;       /* other control characters */
    }
    put_char(l, (char)c);
    return NC_LINE_NONE;
}

const char *nc_line_text(const nc_line_t *l)
{
    return l->buf;
}

/* ---- Ring --------------------------------------------------------------- */

#define LOAD_ACQ(p)     __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define STORE_REL(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)

bool nc_ring_init(nc_ring_t *r, char *storage, uint32_t size)
{
    memset(r, 0, sizeof(*r));
    if (storage == NULL || size < 64 || (size & (size - 1)) != 0) {
        return false;
    }
    r->buf = storage;
    r->size = size;
    return true;
}

void nc_ring_count_drop(nc_ring_t *r)
{
    STORE_REL(&r->dropped, r->dropped + 1);
}

bool nc_ring_put(nc_ring_t *r, const char *data, size_t len)
{
    if (r->buf == NULL) {
        return false;
    }
    uint32_t head = r->head;
    uint32_t tail = LOAD_ACQ(&r->tail);
    uint32_t free_bytes = r->size - (head - tail);
    if (len > free_bytes) {
        nc_ring_count_drop(r);
        return false;
    }
    uint32_t at = head & (r->size - 1);
    size_t first = r->size - at;
    if (first > len) {
        first = len;
    }
    memcpy(r->buf + at, data, first);
    memcpy(r->buf, data + first, len - first);
    STORE_REL(&r->head, head + (uint32_t)len);
    return true;
}

size_t nc_ring_read(nc_ring_t *r, char *out, size_t max)
{
    if (r->buf == NULL || max == 0) {
        return 0;
    }
    uint32_t tail = r->tail;
    uint32_t head = LOAD_ACQ(&r->head);
    uint32_t avail = head - tail;
    if (avail == 0) {
        uint32_t d = LOAD_ACQ(&r->dropped);
        if (d == r->reported || max < NC_RING_NOTE_MAX) {
            return 0;
        }
        int n = snprintf(out, max, "W netcon: %lu log lines dropped (client too slow)\n",
                         (unsigned long)(d - r->reported));
        r->reported = d;
        return n > 0 ? (size_t)n : 0;
    }
    size_t n = avail < max ? avail : max;
    uint32_t at = tail & (r->size - 1);
    size_t first = r->size - at;
    if (first > n) {
        first = n;
    }
    memcpy(out, r->buf + at, first);
    memcpy(out + first, r->buf, n - first);
    STORE_REL(&r->tail, tail + (uint32_t)n);
    return n;
}

void nc_ring_discard(nc_ring_t *r)
{
    STORE_REL(&r->tail, LOAD_ACQ(&r->head));
    r->reported = LOAD_ACQ(&r->dropped);
}

uint32_t nc_ring_used(const nc_ring_t *r)
{
    return LOAD_ACQ(&r->head) - LOAD_ACQ(&r->tail);
}

uint32_t nc_ring_dropped(const nc_ring_t *r)
{
    return LOAD_ACQ(&r->dropped);
}

/* ---- Log filter and tap ------------------------------------------------- */

static const char *const s_mode_names[] = {
    [NC_LOG_AUTO] = "auto",
    [NC_LOG_ALL] = "all",
    [NC_LOG_SUMMARY] = "summary",
    [NC_LOG_OFF] = "off",
};

bool nc_log_mode_parse(const char *s, nc_log_mode_t *out)
{
    for (unsigned i = 0; s != NULL && i < sizeof(s_mode_names) / sizeof(s_mode_names[0]); i++) {
        if (strcasecmp(s, s_mode_names[i]) == 0) {
            *out = (nc_log_mode_t)i;
            return true;
        }
    }
    return false;
}

const char *nc_log_mode_name(nc_log_mode_t m)
{
    return (unsigned)m < sizeof(s_mode_names) / sizeof(s_mode_names[0]) ? s_mode_names[m] : "?";
}

/* Message prefixes of the periodic summary lines (each followed by a space). */
static const char *const s_summary[] = {
    "STATS", "LATE", "BT", "SS", "CX", "CXD", "CXT", "CXE", "TASKS", "STACKS", "DIAG",
};

static bool is_summary(const char *line, size_t len)
{
    size_t i = 0;
    /* A colour escape ("\033[0;32m") before the level letter. */
    if (len > 0 && line[0] == '\033') {
        while (i < len && line[i] != 'm') {
            i++;
        }
        i++;
    }
    if (i + 1 >= len) {
        return false;
    }
    char level = line[i];
    if ((level == 'W' || level == 'E') && line[i + 1] == ' ') {
        return true;
    }
    /* "I (12345) tag: MESSAGE ..." */
    if (line[i + 1] != ' ' || i + 2 >= len || line[i + 2] != '(') {
        return false;
    }
    size_t j = i + 3;
    while (j < len && line[j] != ')') {
        j++;
    }
    /* After ") ", the tag up to ": ". */
    j++;
    while (j + 1 < len && !(line[j] == ':' && line[j + 1] == ' ')) {
        j++;
    }
    j += 2;
    if (j >= len) {
        return false;
    }
    for (size_t k = 0; k < sizeof(s_summary) / sizeof(s_summary[0]); k++) {
        size_t pl = strlen(s_summary[k]);
        if (j + pl < len && memcmp(line + j, s_summary[k], pl) == 0 && line[j + pl] == ' ') {
            return true;
        }
    }
    return false;
}

bool nc_log_pass(const char *line, size_t len, nc_log_mode_t mode, bool streaming)
{
    switch (mode) {
    case NC_LOG_OFF:
        return false;
    case NC_LOG_ALL:
        return true;
    case NC_LOG_AUTO:
        if (!streaming) {
            return true;
        }
        return is_summary(line, len);
    case NC_LOG_SUMMARY:
    default:
        return is_summary(line, len);
    }
}

void nc_tap_init(nc_tap_t *t, char *buf, size_t cap)
{
    memset(t, 0, sizeof(*t));
    t->buf = buf;
    t->cap = cap;
}

static void tap_emit(nc_tap_t *t, nc_ring_t *r, nc_log_mode_t mode, bool streaming, bool complete)
{
    bool pass = t->cont ? t->cont_pass : nc_log_pass(t->buf, t->len, mode, streaming);
    if (pass) {
        nc_ring_put(r, t->buf, t->len);
    }
    t->len = 0;
    t->cont = !complete;
    t->cont_pass = pass;
}

void nc_tap_feed(nc_tap_t *t, const char *data, size_t n, nc_ring_t *r, nc_log_mode_t mode, bool streaming)
{
    if (t->buf == NULL) {
        return;
    }
    for (size_t i = 0; i < n; i++) {
        char c = data[i];
        if (c == '\r') {
            continue;
        }
        t->buf[t->len++] = c;
        if (c == '\n') {
            tap_emit(t, r, mode, streaming, true);
        } else if (t->len + 1 >= t->cap) {
            /* Too long for one piece: this part ends with a newline, the
             * rest of the line follows with the same decision. */
            t->buf[t->len++] = '\n';
            tap_emit(t, r, mode, streaming, false);
        }
    }
}

size_t nc_crlf(const char *in, size_t n, char *out, size_t max, size_t *used, bool *prev_cr)
{
    size_t o = 0, i = 0;
    bool cr = prev_cr != NULL && *prev_cr;
    for (; i < n; i++) {
        char c = in[i];
        size_t need = (c == '\n' && !cr) ? 2 : 1;
        if (o + need > max) {
            break;
        }
        if (need == 2) {
            out[o++] = '\r';
        }
        out[o++] = c;
        cr = c == '\r';
    }
    if (used != NULL) {
        *used = i;
    }
    if (prev_cr != NULL) {
        *prev_cr = cr;
    }
    return o;
}
