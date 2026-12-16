/*
 * web_json.c - see web_json.h.
 */

#include "web_json.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "cfg_settings.h"
#include "cfg_values.h"

/* --- Bounded writer ----------------------------------------------------- */

void web_jb_init(web_jb_t *b, char *buf, size_t cap)
{
    b->buf = buf;
    b->cap = cap;
    b->len = 0;
    b->overflow = cap == 0;
    if (cap > 0) {
        buf[0] = '\0';
    }
}

void web_jb_raw(web_jb_t *b, const char *fmt, ...)
{
    if (b->overflow) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b->buf + b->len, b->cap - b->len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= b->cap - b->len) {
        b->overflow = true;
        b->buf[b->len] = '\0';   /* no partial item */
        return;
    }
    b->len += (size_t)n;
}

static void put_char(web_jb_t *b, char c)
{
    if (b->overflow) {
        return;
    }
    if (b->len + 1 >= b->cap) {
        b->overflow = true;
        return;
    }
    b->buf[b->len++] = c;
    b->buf[b->len] = '\0';
}

void web_jb_str(web_jb_t *b, const char *s)
{
    if (s == NULL) {
        web_jb_raw(b, "null");
        return;
    }
    const size_t mark = b->len;
    put_char(b, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0' && !b->overflow; p++) {
        if (*p == '"' || *p == '\\') {
            put_char(b, '\\');
            put_char(b, (char)*p);
        } else if (*p < 0x20 || *p == 0x7f) {
            web_jb_raw(b, "\\u%04x", (unsigned)*p);
        } else {
            put_char(b, (char)*p);
        }
    }
    put_char(b, '"');
    if (b->overflow && b->cap > 0) {
        b->len = mark;           /* no partial string */
        b->buf[mark] = '\0';
    }
}

/* --- GET /api/state ----------------------------------------------------- */

static const char *str_or(const char *s, const char *dflt)
{
    return s != NULL ? s : dflt;
}

/* A list of the words a setting accepts, from the setting's row. */
static void choices(web_jb_t *b, const char *key)
{
    web_jb_raw(b, "[");
    const char *w;
    for (unsigned i = 0; (w = cfg_choice_by_key(key, i)) != NULL; i++) {
        if (i) {
            web_jb_raw(b, ",");
        }
        web_jb_str(b, w);
    }
    web_jb_raw(b, "]");
}

size_t web_json_state(const web_state_t *s, char *buf, size_t cap)
{
    web_jb_t b;
    web_jb_init(&b, buf, cap);

    web_jb_raw(&b, "{\"name\":");
    web_jb_str(&b, s->name);
    web_jb_raw(&b, ",\"version\":");
    web_jb_str(&b, s->version);
    web_jb_raw(&b, ",\"uptime_s\":%" PRIu64, s->uptime_s);

    web_jb_raw(&b, ",\"wifi\":{\"up\":%s,\"rssi\":%d,\"channel\":%u}", s->wifi_up ? "true" : "false", s->rssi,
               s->channel);

    web_jb_raw(&b, ",\"speaker\":{\"state\":");
    web_jb_str(&b, str_or(s->speaker_state, "?"));
    web_jb_raw(&b, ",\"name\":");
    web_jb_str(&b, s->speaker_name);
    web_jb_raw(&b, "},\"stream\":");
    web_jb_str(&b, str_or(s->stream, "?"));

    web_jb_raw(&b, ",\"codec\":{\"in_use\":");
    web_jb_str(&b, str_or(s->codec, "none"));
    web_jb_raw(&b, ",\"rate_hz\":%" PRIu32 ",\"bits\":%u", s->rate_hz, s->bits);
    if (s->has_level) {
        web_jb_raw(&b, ",\"level\":");
        web_jb_str(&b, str_or(s->level, "?"));
        web_jb_raw(&b, ",\"kbps\":%u", s->level_kbps);
    }
    if (s->enc_us != 0) {
        web_jb_raw(&b, ",\"enc_us\":%" PRIu32 ",\"enc_max_us\":%" PRIu32, s->enc_us, s->enc_max_us);
    }
    if (s->enc_mem != NULL) {
        web_jb_raw(&b, ",\"enc_mem\":");
        web_jb_str(&b, s->enc_mem);
    }
    web_jb_raw(&b, "}");

    web_jb_raw(&b,
               ",\"counters\":{\"underruns\":%" PRIu32 ",\"underrun_ms\":%" PRIu64 ",\"qfull\":%" PRIu32
               ",\"late\":%" PRIu32 ",\"resyncs\":%" PRIu32 "}",
               s->underruns, s->underrun_ms, s->qfull, s->late, s->resyncs);

    if (s->idle_valid) {
        web_jb_raw(&b, ",\"idle_pct\":[%u.%u,%u.%u]", s->idle_permille[0] / 10u, s->idle_permille[0] % 10u,
                   s->idle_permille[1] / 10u, s->idle_permille[1] % 10u);
    } else {
        web_jb_raw(&b, ",\"idle_pct\":null");
    }
    web_jb_raw(&b, ",\"heap\":{\"free\":%" PRIu32 ",\"min\":%" PRIu32 "}", s->heap_free, s->heap_min);

    web_jb_raw(&b, ",\"settings\":{\"codec\":");
    web_jb_str(&b, s->pref_codec);
    web_jb_raw(&b, ",\"ldac_q\":");
    web_jb_str(&b, s->pref_ldac_q);
    web_jb_raw(&b, ",\"rate_max\":");
    web_jb_str(&b, s->pref_rate_max);
    web_jb_raw(&b, ",\"choices\":{\"codec\":");
    choices(&b, "codec");
    web_jb_raw(&b, ",\"ldac_q\":");
    choices(&b, "ldac_q");
    web_jb_raw(&b, ",\"rate_max\":");
    choices(&b, "rate_max");
    web_jb_raw(&b, "},\"has_ldac\":%s,\"has_aac\":%s}}", s->has_ldac ? "true" : "false",
               s->has_aac ? "true" : "false");

    return b.overflow ? 0 : b.len;
}

/* --- GET /api/speaker ---------------------------------------------------- */

static const char *const s_codec_id[WEB_CODEC_COUNT] = { "none", "sbc", "aptx", "aptxhd", "ldac", "aac" };
static const char *const s_codec_label[WEB_CODEC_COUNT] = { "none", "SBC", "aptX", "aptX HD", "LDAC", "AAC" };
/* Order of the codec list on the page. */
static const uint8_t s_codec_order[] = { WEB_CODEC_LDAC, WEB_CODEC_AAC, WEB_CODEC_APTX_HD, WEB_CODEC_APTX, WEB_CODEC_SBC };

void web_bdaddr_text(const uint8_t a[6], char out[18])
{
    snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x", a[0], a[1], a[2], a[3], a[4], a[5]);
}

static void put_addr(web_jb_t *b, const uint8_t a[6])
{
    char t[18];
    web_bdaddr_text(a, t);
    web_jb_str(b, t);
}

static const char *bool_s(bool v)
{
    return v ? "true" : "false";
}

/* Position in the preference's ranking; SBC and codecs it leaves out rank after all of them. */
static unsigned rank_of(const web_speaker_t *s, unsigned c)
{
    for (unsigned i = 0; i < s->n_rank && i < WEB_CODEC_COUNT; i++) {
        if (s->ranking[i] == c) {
            return i;
        }
    }
    return WEB_CODEC_COUNT;
}

static bool caps_usable(const web_speaker_t *s)
{
    return s->caps_known && !s->caps_stale;
}

web_codec_why_t web_codec_why(const web_speaker_t *s, unsigned c)
{
    if (c >= WEB_CODEC_COUNT || c == WEB_CODEC_NONE) {
        return WEB_WHY_UNKNOWN;
    }
    if (s->in_use == c) {
        return WEB_WHY_IN_USE;
    }
    if (!(s->build & WEB_CODEC_BIT(c))) {
        return WEB_WHY_NOT_BUILT;
    }
    if (c == WEB_CODEC_SBC) {
        return s->in_use == WEB_CODEC_NONE ? WEB_WHY_NO_LINK : WEB_WHY_FALLBACK;
    }
    if (rank_of(s, c) >= WEB_CODEC_COUNT) {
        return WEB_WHY_PREF;
    }
    if (caps_usable(s) && (s->probed & WEB_CODEC_BIT(c)) && !(s->has & WEB_CODEC_BIT(c))) {
        return WEB_WHY_ABSENT;
    }
    if (s->in_use == WEB_CODEC_NONE) {
        return WEB_WHY_NO_LINK;
    }
    if (rank_of(s, s->in_use) < rank_of(s, c)) {
        return WEB_WHY_RANKED_BELOW;
    }
    if (!caps_usable(s) || !(s->probed & WEB_CODEC_BIT(c))) {
        return WEB_WHY_UNKNOWN;
    }
    return WEB_WHY_NOT_CHOSEN;
}

const char *web_codec_why_text(web_codec_why_t w)
{
    switch (w) {
    case WEB_WHY_IN_USE: return "in use";
    case WEB_WHY_NOT_BUILT: return "not in this image";
    case WEB_WHY_ABSENT: return "the speaker does not offer it at this rate";
    case WEB_WHY_UNKNOWN: return "not known yet: no link has offered it to the speaker";
    case WEB_WHY_PREF: return "left out by the codec preference";
    case WEB_WHY_RANKED_BELOW: return "a codec ranked higher is in use";
    case WEB_WHY_NO_LINK: return "no link now";
    case WEB_WHY_NOT_CHOSEN: return "ranked higher but not used on this link (see the log)";
    case WEB_WHY_FALLBACK: return "used only when no other codec is";
    default: return "?";
    }
}

static const char *why_id(web_codec_why_t w)
{
    static const char *const ids[] = { "in_use", "not_built", "absent", "unknown", "pref",
                                       "ranked_below", "no_link", "not_chosen", "fallback" };
    return (unsigned)w < sizeof(ids) / sizeof(ids[0]) ? ids[w] : "?";
}

/* LDAC rate bits (value octet 0) as a list, highest first. */
static void ldac_rates(web_jb_t *b, uint8_t sf)
{
    static const struct { uint8_t bit; uint32_t hz; } r[] = {
        { 0x01, 192000 }, { 0x02, 176400 }, { 0x04, 96000 }, { 0x08, 88200 }, { 0x10, 48000 }, { 0x20, 44100 },
    };
    web_jb_raw(b, "[");
    bool first = true;
    for (size_t i = 0; i < sizeof(r) / sizeof(r[0]); i++) {
        if (sf & r[i].bit) {
            web_jb_raw(b, "%s%" PRIu32, first ? "" : ",", r[i].hz);
            first = false;
        }
    }
    web_jb_raw(b, "]");
}

static void names_of_bits(web_jb_t *b, unsigned v, const unsigned *bits, const char *const *names, size_t n)
{
    web_jb_raw(b, "[");
    bool first = true;
    for (size_t i = 0; i < n; i++) {
        if (v & bits[i]) {
            web_jb_raw(b, "%s\"%s\"", first ? "" : ",", names[i]);
            first = false;
        }
    }
    web_jb_raw(b, "]");
}

/* What the stored record says of one codec, beyond present or not. */
static void codec_details(web_jb_t *b, const web_speaker_t *s, unsigned c)
{
    if (!caps_usable(s) || !(s->has & WEB_CODEC_BIT(c))) {
        return;
    }
    switch (c) {
    case WEB_CODEC_LDAC: {
        static const unsigned bits[] = { 0x01, 0x02, 0x04 };
        static const char *const names[] = { "stereo", "dual", "mono" };
        web_jb_raw(b, ",\"rates\":");
        ldac_rates(b, s->ldac_value[0]);
        web_jb_raw(b, ",\"channels\":");
        names_of_bits(b, s->ldac_value[1], bits, names, 3);
        web_jb_raw(b, ",\"bits\":[16,24,32]");   /* the source chooses; the sink does not list depths */
        break;
    }
    case WEB_CODEC_AAC: {
        const uint8_t *v = s->aac_value;
        static const unsigned tbits[] = { 0x80, 0x40, 0x20, 0x10, 0x0e };
        static const char *const tnames[] = { "mpeg2-lc", "mpeg4-lc", "mpeg4-ltp", "mpeg4-scalable", "other" };
        web_jb_raw(b, ",\"types\":");
        names_of_bits(b, v[0], tbits, tnames, 5);
        web_jb_raw(b, ",\"rates\":[");
        bool first = true;
        if (v[2] & 0x80) {
            web_jb_raw(b, "48000");
            first = false;
        }
        if (v[1] & 0x01) {
            web_jb_raw(b, "%s44100", first ? "" : ",");
        }
        static const unsigned cbits[] = { 0x04, 0x08 };
        static const char *const cnames[] = { "stereo", "mono" };
        web_jb_raw(b, "],\"channels\":");
        names_of_bits(b, v[2], cbits, cnames, 2);
        const uint32_t br = ((uint32_t)(v[3] & 0x7f) << 16) | ((uint32_t)v[4] << 8) | v[5];
        web_jb_raw(b, ",\"vbr\":%s,\"max_bps\":%" PRIu32, bool_s(v[3] & 0x80), br);
        break;
    }
    case WEB_CODEC_APTX:
    case WEB_CODEC_APTX_HD:
        /* The record keeps presence at the learned rate only; the codec has one depth. */
        web_jb_raw(b, ",\"rates\":[%" PRIu32 "],\"channels\":[\"stereo\"],\"bits\":[%u]", s->caps_rate_hz,
                   c == WEB_CODEC_APTX_HD ? 24u : 16u);
        break;
    default:
        break;
    }
}

static void codec_list(web_jb_t *b, uint8_t mask, const uint8_t *order, size_t n)
{
    web_jb_raw(b, "[");
    bool first = true;
    for (size_t i = 0; i < n; i++) {
        if (order[i] < WEB_CODEC_COUNT && (mask & WEB_CODEC_BIT(order[i]))) {
            web_jb_raw(b, "%s\"%s\"", first ? "" : ",", s_codec_id[order[i]]);
            first = false;
        }
    }
    web_jb_raw(b, "]");
}

size_t web_json_speaker(const web_speaker_t *s, char *buf, size_t cap)
{
    web_jb_t b;
    web_jb_init(&b, buf, cap);

    web_jb_raw(&b, "{\"pairing\":{\"target\":{\"addr\":");
    if (s->has_addr) {
        put_addr(&b, s->addr);
    } else {
        web_jb_raw(&b, "null");
    }
    web_jb_raw(&b, ",\"name\":");
    web_jb_str(&b, s->name);
    web_jb_raw(&b, ",\"bonded\":%s}", s->has_addr ? bool_s(s->bonded) : "null");
    web_jb_raw(&b, ",\"bonds\":%u,\"state\":", s->bonds);
    web_jb_str(&b, str_or(s->state, "?"));
    web_jb_raw(&b, ",\"link\":{\"up\":%s,\"addr\":", bool_s(s->link_up));
    if (s->link_up) {
        put_addr(&b, s->link_addr);
    } else {
        web_jb_raw(&b, "null");
    }
    web_jb_raw(&b, ",\"role\":%s}",
               !s->link_up || s->link_role > 1 ? "null" : s->link_role == 0 ? "\"master\"" : "\"slave\"");
    web_jb_raw(&b, ",\"last_disconnect\":%s",
               s->last_disc == 1 ? "\"normal\"" : s->last_disc == 2 ? "\"link loss\"" : "null");
    web_jb_raw(&b, ",\"connects\":%" PRIu32 ",\"disconnects\":%" PRIu32 ",\"role_setting\":", s->connects,
               s->disconnects);
    web_jb_str(&b, str_or(s->role_setting, "?"));
    web_jb_raw(&b, ",\"pairing_window_s\":%" PRIu32 ",\"sendspin\":", s->pairing_window_s);
    web_jb_str(&b, str_or(s->sendspin, "?"));
    web_jb_raw(&b, ",\"guest\":%s}", bool_s(s->guest_allowed));

    web_jb_raw(&b, ",\"codecs\":{\"known\":%s,\"stale\":%s,\"addr\":", bool_s(s->caps_known), bool_s(s->caps_stale));
    if (s->caps_known) {
        put_addr(&b, s->caps_addr);
    } else {
        web_jb_raw(&b, "null");
    }
    web_jb_raw(&b, ",\"learned_at_hz\":%" PRIu32 ",\"list\":[", s->caps_known ? s->caps_rate_hz : 0u);
    for (size_t i = 0; i < sizeof(s_codec_order); i++) {
        const unsigned c = s_codec_order[i];
        const bool probed = caps_usable(s) && (s->probed & WEB_CODEC_BIT(c));
        const char *spk = c == WEB_CODEC_SBC                   ? "yes"   /* mandatory for every sink */
                        : probed && (s->has & WEB_CODEC_BIT(c)) ? "yes"
                        : probed                               ? "no"
                                                               : "unknown";
        const web_codec_why_t w = web_codec_why(s, c);
        web_jb_raw(&b, "%s{\"id\":\"%s\",\"name\":\"%s\",\"in_build\":%s,\"speaker\":\"%s\",\"in_use\":%s,\"why\":\"%s\","
                       "\"why_text\":",
                   i ? "," : "", s_codec_id[c], s_codec_label[c], bool_s(s->build & WEB_CODEC_BIT(c)), spk,
                   bool_s(w == WEB_WHY_IN_USE), why_id(w));
        web_jb_str(&b, web_codec_why_text(w));
        codec_details(&b, s, c);
        web_jb_raw(&b, "}");
    }
    web_jb_raw(&b, "]}");

    web_jb_raw(&b, ",\"ours\":{\"build\":");
    codec_list(&b, s->build, s_codec_order, sizeof(s_codec_order));
    web_jb_raw(&b, ",\"ranking\":[");
    for (unsigned i = 0; i < s->n_rank && i < WEB_CODEC_COUNT; i++) {
        const unsigned c = s->ranking[i] < WEB_CODEC_COUNT ? s->ranking[i] : WEB_CODEC_NONE;
        web_jb_raw(&b, "\"%s\",", s_codec_id[c]);
    }
    web_jb_raw(&b, "\"sbc\"],\"pref\":");
    web_jb_str(&b, str_or(s->pref, "?"));
    web_jb_raw(&b, ",\"ldac_rates\":");
    ldac_rates(&b, s->ldac_endpoint_sf);
    web_jb_raw(&b, "},\"link\":{\"codec\":\"%s\",\"rate_hz\":%" PRIu32 ",\"bits\":%u}",
               s_codec_id[s->in_use < WEB_CODEC_COUNT ? s->in_use : WEB_CODEC_NONE],
               s->in_use != WEB_CODEC_NONE ? s->rate_hz : 0u, s->in_use != WEB_CODEC_NONE ? s->bits : 0u);
    web_jb_raw(&b, ",\"features\":{\"search\":%s}}", bool_s(s->search));
    return b.overflow ? 0 : b.len;
}

/* --- GET /api/search ----------------------------------------------------- */

#define SEARCH_TAIL (sizeof("],\"truncated\":false}") - 1)   /* room kept for the end of the document */

size_t web_json_search(const web_search_t *s, char *buf, size_t cap)
{
    web_jb_t b;
    web_jb_init(&b, buf, cap);
    const bt_disc_list_t *l = &s->list;
    web_jb_raw(&b, "{\"state\":\"%s\",\"why\":", bt_disc_state_name(l->state));
    web_jb_str(&b, bt_disc_why_text(l->why));
    web_jb_raw(&b, ",\"seq\":%" PRIu32 ",\"dropped\":%" PRIu32 ",\"target\":", l->seq, l->dropped);
    if (s->has_target) {
        put_addr(&b, s->target);
    } else {
        web_jb_raw(&b, "null");
    }
    web_jb_raw(&b, ",\"devices\":[");
    if (b.overflow || b.cap - b.len <= SEARCH_TAIL) {
        return 0;
    }
    bool truncated = false;
    const size_t full = b.cap;
    b.cap = full - SEARCH_TAIL;   /* devices may not take the end's room */
    const unsigned n = l->n < BT_DISC_LIST_MAX ? l->n : BT_DISC_LIST_MAX;
    for (unsigned i = 0; i < n; i++) {
        const bt_disc_dev_t *d = &l->dev[i];
        const size_t mark = b.len;
        char nm[BT_DISC_NAME_MAX];
        bt_disc_copy_name(nm, sizeof(nm), d->name);   /* terminated even if the copy was not */
        web_jb_raw(&b, "%s{\"addr\":", i ? "," : "");
        put_addr(&b, d->addr);
        web_jb_raw(&b, ",\"name\":");
        web_jb_str(&b, nm);
        if (d->rssi == -128) {
            web_jb_raw(&b, ",\"rssi\":null");
        } else {
            web_jb_raw(&b, ",\"rssi\":%d", d->rssi);
        }
        if (d->cod == 0) {
            web_jb_raw(&b, ",\"cod\":null");
        } else {
            web_jb_raw(&b, ",\"cod\":\"0x%06" PRIx32 "\"", d->cod & 0xffffffu);
        }
        web_jb_raw(&b, ",\"sink\":%s,\"target\":%s,\"bonded\":%s}", bool_s(bt_disc_cod_is_sink(d->cod)),
                   bool_s(s->has_target && memcmp(s->target, d->addr, 6) == 0), bool_s((s->bonded >> i) & 1u));
        if (b.overflow) {
            b.len = mark;
            b.buf[mark] = '\0';
            b.overflow = false;
            truncated = true;
            break;
        }
    }
    b.cap = full;
    web_jb_raw(&b, "],\"truncated\":%s}", bool_s(truncated));
    return b.overflow ? 0 : b.len;
}

/* --- GET /api/speaker/known --------------------------------------------- */

#define KNOWN_TAIL (sizeof("],\"truncated\":false}") - 1)

size_t web_json_known(const web_known_list_t *k, char *buf, size_t cap)
{
    static const char *const ctl[] = { "null", "\"no\"", "\"yes\"" };
    web_jb_t b;
    web_jb_init(&b, buf, cap);
    web_jb_raw(&b, "{\"max\":%u,\"state\":", (unsigned)WEB_KNOWN_MAX);
    web_jb_str(&b, str_or(k->state, "?"));
    web_jb_raw(&b, ",\"target\":");
    if (k->has_target) {
        put_addr(&b, k->target);
    } else {
        web_jb_raw(&b, "null");
    }
    web_jb_raw(&b, ",\"list\":[");
    if (b.overflow || b.cap - b.len <= KNOWN_TAIL) {
        return 0;
    }
    bool truncated = false;
    const size_t full = b.cap;
    b.cap = full - KNOWN_TAIL;
    const unsigned n = k->n < WEB_KNOWN_MAX ? k->n : WEB_KNOWN_MAX;
    for (unsigned i = 0; i < n; i++) {
        const web_known_t *e = &k->e[i];
        const size_t mark = b.len;
        char nm[WEB_KNOWN_NAME_MAX];
        memcpy(nm, e->name, sizeof(nm));
        nm[sizeof(nm) - 1] = '\0';
        const unsigned c = e->codec < WEB_CODEC_COUNT ? e->codec : WEB_CODEC_NONE;
        web_jb_raw(&b, "%s{\"addr\":", i ? "," : "");
        put_addr(&b, e->addr);
        web_jb_raw(&b, ",\"name\":");
        web_jb_str(&b, nm);
        if (c == WEB_CODEC_NONE) {
            web_jb_raw(&b, ",\"codec\":null");
        } else {
            web_jb_raw(&b, ",\"codec\":\"%s\"", s_codec_id[c]);
        }
        web_jb_raw(&b, ",\"control\":%s,\"order\":%" PRIu32 ",\"target\":%s,\"link\":%s}",
                   ctl[e->control <= WEB_KNOWN_CTL_MATCHED ? e->control : WEB_KNOWN_CTL_UNKNOWN], e->order,
                   bool_s(k->has_target && memcmp(k->target, e->addr, 6) == 0),
                   bool_s(k->link_up && memcmp(k->link_addr, e->addr, 6) == 0));
        if (b.overflow) {
            b.len = mark;
            b.buf[mark] = '\0';
            b.overflow = false;
            truncated = true;
            break;
        }
    }
    b.cap = full;
    web_jb_raw(&b, "],\"truncated\":%s}", bool_s(truncated));
    return b.overflow ? 0 : b.len;
}

/* --- POST /api/settings ------------------------------------------------- */

typedef struct {
    const char *p;
    const char *end;
} cur_t;

static void skip_ws(cur_t *c)
{
    while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n')) {
        c->p++;
    }
}

static bool take(cur_t *c, char ch)
{
    skip_ws(c);
    if (c->p < c->end && *c->p == ch) {
        c->p++;
        return true;
    }
    return false;
}

/* A string without escapes or control characters, at most cap - 1 bytes. */
static bool take_str(cur_t *c, char *out, size_t cap)
{
    if (!take(c, '"')) {
        return false;
    }
    size_t n = 0;
    while (c->p < c->end && *c->p != '"') {
        const unsigned char ch = (unsigned char)*c->p;
        if (ch == '\\' || ch < 0x20 || n + 1 >= cap) {
            return false;
        }
        out[n++] = (char)ch;
        c->p++;
    }
    if (c->p >= c->end) {
        return false;
    }
    c->p++;   /* closing quote */
    out[n] = '\0';
    return true;
}

static void put_utf8(char *out, size_t *n, uint32_t cp)
{
    if (cp < 0x80) {
        out[(*n)++] = (char)cp;
    } else if (cp < 0x800) {
        out[(*n)++] = (char)(0xC0 | (cp >> 6));
        out[(*n)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        out[(*n)++] = (char)(0xE0 | (cp >> 12));
        out[(*n)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[(*n)++] = (char)(0x80 | (cp & 0x3F));
    }
}

static int hex4(const char *p)
{
    int v = 0;
    for (int i = 0; i < 4; i++) {
        const char ch = p[i];
        const int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
                    : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
        if (d < 0) {
            return -1;
        }
        v = v << 4 | d;
    }
    return v;
}

/*
 * A JSON string with its escapes (\" \\ \/ \b \f \n \r \t \uXXXX of the
 * basic plane, no surrogates, no \u0000) into out, at most cap - 1 bytes.
 * Raw control characters are refused. On failure out holds nothing.
 */
static bool take_jstr(cur_t *c, char *out, size_t cap)
{
    if (!take(c, '"')) {
        return false;
    }
    size_t n = 0;
    bool ok = false;
    while (c->p < c->end) {
        const unsigned char ch = (unsigned char)*c->p++;
        if (ch == '"') {
            ok = true;
            break;
        }
        if (ch < 0x20 || n + 1 >= cap) {   /* room for one byte and the NUL */
            break;
        }
        if (ch != '\\') {
            out[n++] = (char)ch;
            continue;
        }
        if (c->p >= c->end) {
            break;
        }
        const char e = *c->p++;
        static const char esc[] = "\"\\/bfnrt";
        static const char map[] = "\"\\/\b\f\n\r\t";
        const char *simple = e != '\0' ? strchr(esc, e) : NULL;
        if (simple != NULL) {
            out[n++] = map[simple - esc];
        } else if (e == 'u' && c->end - c->p >= 4) {
            const int cp = hex4(c->p);
            c->p += 4;
            if (cp <= 0 || (cp >= 0xD800 && cp <= 0xDFFF) || n + (cp < 0x80 ? 1 : cp < 0x800 ? 2 : 3) >= cap) {
                break;
            }
            put_utf8(out, &n, (uint32_t)cp);
        } else {
            break;
        }
    }
    if (!ok) {
        memset(out, 0, cap);
        return false;
    }
    out[n] = '\0';
    return true;
}

web_set_result_t web_parse_set(const char *body, size_t len, web_set_t *out)
{
    memset(out, 0, sizeof(*out));
    if (body == NULL || len == 0 || len > WEB_SET_BODY_MAX) {
        return WEB_SET_BAD_JSON;
    }
    if (memchr(body, '\0', len) != NULL) {
        return WEB_SET_BAD_JSON;
    }
    cur_t c = { body, body + len };
    char key[16], val[24], name[WEB_SET_VALUE_MAX + 4];
    if (!take(&c, '{') || !take_str(&c, key, sizeof(key)) || !take(&c, ':')) {
        return WEB_SET_BAD_JSON;
    }
    bool free_text = false;
    const char *web_key = cfg_web_key(key, &free_text);
    const bool is_text = web_key != NULL && free_text;
    /* A free text value may hold quotes and other escaped characters; no
     * accepted value of the other settings has an escape, so theirs are
     * refused. */
    if (!(is_text ? take_jstr(&c, name, sizeof(name)) : take_str(&c, val, sizeof(val))) || !take(&c, '}')) {
        return is_text && c.p < c.end ? WEB_SET_BAD_VALUE : WEB_SET_BAD_JSON;
    }
    skip_ws(&c);
    if (c.p != c.end) {
        return WEB_SET_BAD_JSON;
    }
    if (web_key == NULL) {
        return WEB_SET_UNKNOWN_KEY;
    }
    if (!cfg_canon_by_key(web_key, is_text ? name : val, out->value, sizeof(out->value))) {
        return WEB_SET_BAD_VALUE;
    }
    out->key = web_key;
    return WEB_SET_OK;
}

/* Literal true or false. */
static bool take_bool(cur_t *c, bool *v)
{
    skip_ws(c);
    if ((size_t)(c->end - c->p) >= 4 && memcmp(c->p, "true", 4) == 0) {
        c->p += 4;
        *v = true;
        return true;
    }
    if ((size_t)(c->end - c->p) >= 5 && memcmp(c->p, "false", 5) == 0) {
        c->p += 5;
        *v = false;
        return true;
    }
    return false;
}

static bool body_ok(const char *body, size_t len)
{
    return body != NULL && len > 0 && len <= WEB_SET_BODY_MAX && memchr(body, '\0', len) == NULL;
}

static bool at_end(cur_t *c)
{
    skip_ws(c);
    return c->p == c->end;
}

web_set_result_t web_parse_search(const char *body, size_t len, bool *force)
{
    *force = false;
    if (!body_ok(body, len)) {
        return WEB_SET_BAD_JSON;
    }
    cur_t c = { body, body + len };
    if (!take(&c, '{')) {
        return WEB_SET_BAD_JSON;
    }
    if (take(&c, '}')) {
        return at_end(&c) ? WEB_SET_OK : WEB_SET_BAD_JSON;
    }
    char key[16];
    bool v = false;
    if (!take_str(&c, key, sizeof(key)) || !take(&c, ':')) {
        return WEB_SET_BAD_JSON;
    }
    if (strcmp(key, "force") != 0) {
        return WEB_SET_UNKNOWN_KEY;
    }
    if (!take_bool(&c, &v)) {
        return WEB_SET_BAD_VALUE;
    }
    if (!take(&c, '}') || !at_end(&c)) {
        return WEB_SET_BAD_JSON;
    }
    *force = v;
    return WEB_SET_OK;
}

static int hexval(char ch)
{
    return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
}

web_set_result_t web_parse_choose(const char *body, size_t len, uint8_t addr[6])
{
    memset(addr, 0, 6);
    if (!body_ok(body, len)) {
        return WEB_SET_BAD_JSON;
    }
    cur_t c = { body, body + len };
    char key[16], val[24];
    if (!take(&c, '{') || !take_str(&c, key, sizeof(key)) || !take(&c, ':') || !take_str(&c, val, sizeof(val)) ||
        !take(&c, '}') || !at_end(&c)) {
        return WEB_SET_BAD_JSON;
    }
    if (strcmp(key, "addr") != 0) {
        return WEB_SET_UNKNOWN_KEY;
    }
    if (strlen(val) != 17) {
        return WEB_SET_BAD_VALUE;
    }
    uint8_t a[6];
    for (int i = 0; i < 6; i++) {
        const int hi = hexval(val[3 * i]), lo = hexval(val[3 * i + 1]);
        if (hi < 0 || lo < 0 || (i < 5 && val[3 * i + 2] != ':')) {
            return WEB_SET_BAD_VALUE;
        }
        a[i] = (uint8_t)(hi << 4 | lo);
    }
    memcpy(addr, a, 6);
    return WEB_SET_OK;
}

/* --- GET/POST /api/speaker/ctl ------------------------------------------- */

static const char *const k_spk_cap_names[WEB_SPK_CAPS] = {
    "model", "firmware", "battery", "volume", "eq_preset", "eq_curve", "hq_codec", "firmware2", "noise_mode",
};

const char *web_spk_cap_name(unsigned cap)
{
    return cap < WEB_SPK_CAPS ? k_spk_cap_names[cap] : NULL;
}

static const char *spk_query_name(unsigned q)
{
    switch (q) {
    case WEB_SPK_Q_NONE: return "none";
    case WEB_SPK_Q_OK: return "ok";
    case WEB_SPK_Q_NO_DRIVER: return "no-driver";
    case WEB_SPK_Q_NO_SERVICE: return "no-service";
    case WEB_SPK_Q_TIMEOUT: return "timeout";
    case WEB_SPK_Q_NO_LINK: return "no-link";
    case WEB_SPK_Q_IDENTIFYING: return "identifying";
    default: return "failed";
    }
}

static void put_age(web_jb_t *b, uint32_t age_s)
{
    if (age_s == WEB_SPK_AGE_NONE) {
        web_jb_raw(b, "null");
    } else {
        web_jb_raw(b, "%" PRIu32, age_s);
    }
}

static void put_i16_list(web_jb_t *b, const int16_t *v, unsigned n)
{
    web_jb_raw(b, "[");
    for (unsigned i = 0; i < n; i++) {
        web_jb_raw(b, "%s%d", i ? "," : "", v[i]);
    }
    web_jb_raw(b, "]");
}

static void spk_value(web_jb_t *b, unsigned c, const web_spk_value_t *v)
{
    web_jb_raw(b, "{\"v\":");
    if (c == WEB_SPK_MODEL || c == WEB_SPK_FIRMWARE || c == WEB_SPK_FIRMWARE2) {
        web_jb_str(b, v->text);
    } else if (c == WEB_SPK_BATTERY) {
        web_jb_raw(b, "[");
        for (unsigned i = 0; i < v->n_cells && i < WEB_SPK_CELLS_MAX; i++) {
            web_jb_raw(b, "%s{\"cell\":", i ? "," : "");
            web_jb_str(b, str_or(v->cells[i].name, "?"));
            web_jb_raw(b, ",\"pct\":%u", (unsigned)v->cells[i].percent);
            if (v->cells[i].charging >= 0) {
                web_jb_raw(b, ",\"charging\":%s", bool_s(v->cells[i].charging > 0));
            }
            web_jb_raw(b, "}");
        }
        web_jb_raw(b, "]");
    } else if (c == WEB_SPK_EQ_CURVE) {
        put_i16_list(b, v->list, v->n < WEB_SPK_BANDS_MAX ? v->n : WEB_SPK_BANDS_MAX);
    } else {
        web_jb_raw(b, "%d", v->v);
    }
    if (v->has_range) {
        web_jb_raw(b, ",\"min\":%d,\"max\":%d", v->min, v->max);
    }
    if (v->name != NULL) {
        web_jb_raw(b, ",\"name\":");
        web_jb_str(b, v->name);
    }
    web_jb_raw(b, ",\"age\":");
    put_age(b, v->age_s);
    web_jb_raw(b, "}");
}

static void spk_setting(web_jb_t *b, const web_spk_setting_t *s)
{
    if (s->kind == WEB_SPK_KIND_CHOICE) {
        web_jb_raw(b, "{\"kind\":\"choice\",\"choices\":[");
        const unsigned n = s->n_choices < WEB_SPK_CHOICES_MAX ? s->n_choices : WEB_SPK_CHOICES_MAX;
        for (unsigned i = 0; i < n; i++) {
            web_jb_raw(b, "%s{\"id\":%d,\"name\":", i ? "," : "", s->choices[i].id);
            web_jb_str(b, s->choices[i].name);
            web_jb_raw(b, "}");
        }
        web_jb_raw(b, "]%s}", s->restarts ? ",\"restarts\":true" : "");
        return;
    }
    const bool bands = s->kind == WEB_SPK_KIND_BANDS;
    web_jb_raw(b, "{\"kind\":\"%s\"", bands ? "bands" : "int");
    if (bands) {
        const unsigned n = s->n_bands < WEB_SPK_BANDS_MAX ? s->n_bands : WEB_SPK_BANDS_MAX;
        web_jb_raw(b, ",\"hz\":[");
        for (unsigned i = 0; i < n; i++) {
            web_jb_raw(b, "%s%u", i ? "," : "", (unsigned)s->band_hz[i]);
        }
        web_jb_raw(b, "]");
    }
    web_jb_raw(b, ",\"min\":%d,\"max\":%d,\"step\":%d,\"unit\":", s->min, s->max, s->step);
    if (bands) {
        web_jb_str(b, "dB/10");   /* the interface's unit of a gain */
    } else {
        web_jb_str(b, s->unit);
    }
    web_jb_raw(b, "%s}", s->restarts ? ",\"restarts\":true" : "");
}

size_t web_json_spkctl(const web_spkctl_t *s, char *buf, size_t cap)
{
    web_jb_t b;
    web_jb_init(&b, buf, cap);
    if (!s->compiled) {
        web_jb_raw(&b, "{\"compiled\":false}");
        return b.overflow ? 0 : b.len;
    }
    web_jb_raw(&b, "{\"compiled\":true,\"writes\":%s,\"link\":%s,\"driver\":", bool_s(s->writes), bool_s(s->link_up));
    if (s->driver != NULL && s->driver[0] != '\0') {
        web_jb_str(&b, s->driver);
    } else {
        web_jb_raw(&b, "null");
    }
    web_jb_raw(&b, ",\"query\":{\"result\":\"%s\",\"running\":%s,\"age\":", spk_query_name(s->query),
               bool_s(s->query_running));
    put_age(&b, s->query_age_s);
    web_jb_raw(&b, "},\"refresh_s\":%" PRIu32 ",\"caps\":{", s->refresh_s);
    bool first = true;
    for (unsigned c = 0; c < WEB_SPK_CAPS; c++) {
        if (s->cap[c].valid) {
            web_jb_raw(&b, "%s\"%s\":", first ? "" : ",", k_spk_cap_names[c]);
            spk_value(&b, c, &s->cap[c]);
            first = false;
        }
    }
    web_jb_raw(&b, "},\"set\":{");
    first = true;
    for (unsigned c = 0; c < WEB_SPK_CAPS; c++) {
        const unsigned k = s->set[c].kind;
        if (k == WEB_SPK_KIND_INT || k == WEB_SPK_KIND_CHOICE || k == WEB_SPK_KIND_BANDS) {
            web_jb_raw(&b, "%s\"%s\":", first ? "" : ",", k_spk_cap_names[c]);
            spk_setting(&b, &s->set[c]);
            first = false;
        }
    }
    web_jb_raw(&b, "},\"last\":");
    if (s->has_last && s->last_cap < WEB_SPK_CAPS) {
        web_jb_raw(&b, "{\"cap\":\"%s\",\"result\":", k_spk_cap_names[s->last_cap]);
        web_jb_str(&b, s->last_pending ? "pending" : str_or(s->last_result, "?"));
        if (!s->last_pending && s->last_reason != NULL) {
            web_jb_raw(&b, ",\"reason\":");
            web_jb_str(&b, s->last_reason);
        }
        web_jb_raw(&b, ",\"age\":");
        put_age(&b, s->last_age_s);
        web_jb_raw(&b, "}}");
    } else {
        web_jb_raw(&b, "null}");
    }
    return b.overflow ? 0 : b.len;
}

static bool in_steps(const web_spk_setting_t *s, int16_t v)
{
    return s->step >= 1 && s->min <= s->max && v >= s->min && v <= s->max && (v - s->min) % s->step == 0;
}

bool web_spk_check(const web_spk_setting_t *s, const web_spk_req_t *r)
{
    if (s == NULL || r == NULL) {
        return false;
    }
    switch (s->kind) {
    case WEB_SPK_KIND_INT:
        return r->n == 1 && in_steps(s, r->v[0]);
    case WEB_SPK_KIND_CHOICE:
        if (r->n != 1) {
            return false;
        }
        for (unsigned i = 0; i < s->n_choices && i < WEB_SPK_CHOICES_MAX; i++) {
            if (s->choices[i].id == r->v[0]) {
                return true;
            }
        }
        return false;
    case WEB_SPK_KIND_BANDS:
        if (s->n_bands == 0 || s->n_bands > WEB_SPK_BANDS_MAX || r->n != s->n_bands) {
            return false;
        }
        for (unsigned i = 0; i < r->n; i++) {
            if (!in_steps(s, r->v[i])) {
                return false;
            }
        }
        return true;
    default:
        return false;
    }
}

/* A JSON integer (no fraction, no exponent, no leading zero) within int16_t. */
static bool take_i16(cur_t *c, int16_t *out)
{
    skip_ws(c);
    const char *p = c->p;
    const bool neg = p < c->end && *p == '-';
    if (neg) {
        p++;
    }
    const char *d0 = p;
    int32_t v = 0;
    while (p < c->end && *p >= '0' && *p <= '9') {
        v = v * 10 + (*p - '0');
        if (v > 32768) {
            return false;
        }
        p++;
    }
    if (p == d0 || (*d0 == '0' && p - d0 > 1) || (p < c->end && (*p == '.' || *p == 'e' || *p == 'E'))) {
        return false;
    }
    v = neg ? -v : v;
    if (v < INT16_MIN || v > INT16_MAX) {
        return false;
    }
    *out = (int16_t)v;
    c->p = p;
    return true;
}

/* An integer, or a list of at most WEB_SPK_BANDS_MAX integers. */
static bool take_spk_value(cur_t *c, web_spk_req_t *r, bool *list)
{
    *list = take(c, '[');
    if (!*list) {
        r->n = 1;
        return take_i16(c, &r->v[0]);
    }
    if (take(c, ']')) {
        return true;
    }
    for (;;) {
        if (r->n >= WEB_SPK_BANDS_MAX || !take_i16(c, &r->v[r->n])) {
            return false;
        }
        r->n++;
        if (take(c, ']')) {
            return true;
        }
        if (!take(c, ',')) {
            return false;
        }
    }
}

web_spk_req_result_t web_parse_spk_set(const char *body, size_t len, const web_spk_setting_t set[WEB_SPK_CAPS],
                                       web_spk_req_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!body_ok(body, len)) {
        return WEB_SPK_REQ_BAD_JSON;
    }
    cur_t c = { body, body + len };
    char name[16] = "";
    web_spk_req_t r;
    memset(&r, 0, sizeof(r));
    bool got_cap = false, got_value = false, list = false, value_ok = false;
    if (!take(&c, '{')) {
        return WEB_SPK_REQ_BAD_JSON;
    }
    for (int m = 0; m < 2; m++) {
        char key[8];
        if ((m == 1 && !take(&c, ',')) || !take_str(&c, key, sizeof(key)) || !take(&c, ':')) {
            return WEB_SPK_REQ_BAD_JSON;
        }
        if (strcmp(key, "cap") == 0 && !got_cap) {
            if (!take_str(&c, name, sizeof(name))) {
                return WEB_SPK_REQ_BAD_JSON;
            }
            got_cap = true;
        } else if (strcmp(key, "value") == 0 && !got_value) {
            value_ok = take_spk_value(&c, &r, &list);
            if (!value_ok) {
                break;   /* refused below, once the capability is known to be one */
            }
            got_value = true;
        } else {
            return WEB_SPK_REQ_BAD_JSON;
        }
    }
    if (value_ok && (!take(&c, '}') || !at_end(&c))) {
        return WEB_SPK_REQ_BAD_JSON;
    }
    unsigned cap = WEB_SPK_CAPS;
    for (unsigned i = 0; i < WEB_SPK_CAPS; i++) {
        if (got_cap && strcmp(name, k_spk_cap_names[i]) == 0) {
            cap = i;
        }
    }
    if (!got_cap) {
        return WEB_SPK_REQ_BAD_VALUE;   /* the value came first and was not one */
    }
    if (cap == WEB_SPK_CAPS) {
        return WEB_SPK_REQ_UNKNOWN_CAP;
    }
    const web_spk_setting_t *s = &set[cap];
    if (s->kind != WEB_SPK_KIND_INT && s->kind != WEB_SPK_KIND_CHOICE && s->kind != WEB_SPK_KIND_BANDS) {
        return WEB_SPK_REQ_NOT_SETTABLE;
    }
    if (!value_ok || list != (s->kind == WEB_SPK_KIND_BANDS) || !web_spk_check(s, &r)) {
        return WEB_SPK_REQ_BAD_VALUE;
    }
    r.cap = (uint8_t)cap;
    *out = r;
    return WEB_SPK_REQ_OK;
}

const char *web_spk_req_text(web_spk_req_result_t r)
{
    switch (r) {
    case WEB_SPK_REQ_OK: return "ok";
    case WEB_SPK_REQ_BAD_JSON: return "the body must be {\"cap\":\"..\",\"value\":..}";
    case WEB_SPK_REQ_UNKNOWN_CAP: return "not a speaker capability this page knows";
    case WEB_SPK_REQ_NOT_SETTABLE: return "the speaker's driver describes no such setting (or no speaker is identified yet)";
    case WEB_SPK_REQ_BAD_VALUE: return "the value is outside what the speaker's driver describes";
    default: return "?";
    }
}

/* --- Requests with secrets ---------------------------------------------- */

/* Members of a flat object of strings, each named in f; unknown, repeated
 * or missing ones are refused. On any refusal every output is wiped. */
typedef struct {
    const char *name;
    char       *out;
    size_t      cap;
    bool        got;
} field_t;

static web_set_result_t take_fields(const char *body, size_t len, field_t *f, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        memset(f[i].out, 0, f[i].cap);
        f[i].got = false;
    }
    web_set_result_t r = WEB_SET_BAD_JSON;
    cur_t c = { body, body + len };
    if (!body_ok(body, len) || !take(&c, '{')) {
        goto out;
    }
    for (size_t m = 0;; m++) {
        if (m == 0 && take(&c, '}')) {
            break;
        }
        char key[16];
        if (!take_str(&c, key, sizeof(key)) || !take(&c, ':')) {
            goto out;
        }
        field_t *t = NULL;
        for (size_t i = 0; i < n; i++) {
            if (strcmp(f[i].name, key) == 0) {
                t = &f[i];
            }
        }
        if (t == NULL) {
            r = WEB_SET_UNKNOWN_KEY;
            goto out;
        }
        if (t->got) {
            goto out;
        }
        if (!take_jstr(&c, t->out, t->cap)) {
            r = c.p < c.end ? WEB_SET_BAD_VALUE : WEB_SET_BAD_JSON;   /* too long, or a bad escape */
            goto out;
        }
        t->got = true;
        if (take(&c, '}')) {
            break;
        }
        if (!take(&c, ',')) {
            goto out;
        }
    }
    if (!at_end(&c)) {
        goto out;
    }
    r = WEB_SET_OK;
    for (size_t i = 0; i < n; i++) {
        if (!f[i].got) {
            r = WEB_SET_BAD_VALUE;
        }
    }
out:
    if (r != WEB_SET_OK) {
        for (size_t i = 0; i < n; i++) {
            memset(f[i].out, 0, f[i].cap);
        }
    }
    return r;
}

web_set_result_t web_parse_wifi(const char *body, size_t len, char ssid[WEB_SSID_MAX], char pass[WEB_PASS_MAX])
{
    field_t f[] = { { "ssid", ssid, WEB_SSID_MAX, false }, { "password", pass, WEB_PASS_MAX, false } };
    web_set_result_t r = take_fields(body, len, f, 2);
    if (r == WEB_SET_OK && (!cfg_ssid_valid(ssid) || !cfg_password_valid(pass))) {
        memset(ssid, 0, WEB_SSID_MAX);
        memset(pass, 0, WEB_PASS_MAX);
        r = WEB_SET_BAD_VALUE;
    }
    return r;
}

web_set_result_t web_parse_new_key(const char *body, size_t len, bool allow_empty, char key[WEB_KEY_MAX])
{
    char confirm[WEB_KEY_MAX];
    field_t f[] = { { "key", key, WEB_KEY_MAX, false }, { "confirm", confirm, sizeof(confirm), false } };
    web_set_result_t r = take_fields(body, len, f, 2);
    if (r == WEB_SET_OK) {
        if (strcmp(key, confirm) != 0) {
            r = WEB_SET_MISMATCH;
        } else if (!cfg_ap_key_valid(key) || (!allow_empty && key[0] == '\0')) {
            r = WEB_SET_BAD_VALUE;   /* empty, or 8..63 printable ASCII: the rule of both keys */
        }
    }
    memset(confirm, 0, sizeof(confirm));
    if (r != WEB_SET_OK) {
        memset(key, 0, WEB_KEY_MAX);
    }
    return r;
}

/* --- Access ---------------------------------------------------------------- */

static int b64val(char ch)
{
    return ch >= 'A' && ch <= 'Z' ? ch - 'A' : ch >= 'a' && ch <= 'z' ? ch - 'a' + 26 : ch >= '0' && ch <= '9' ? ch - '0' + 52
         : ch == '+' ? 62 : ch == '/' ? 63 : -1;
}

bool web_basic_password(const char *hdr, char *out, size_t cap)
{
    if (cap == 0) {
        return false;
    }
    memset(out, 0, cap);
    if (hdr == NULL) {
        return false;
    }
    while (*hdr == ' ') {
        hdr++;
    }
    if (strncasecmp(hdr, "Basic ", 6) != 0) {
        return false;
    }
    hdr += 6;
    while (*hdr == ' ') {
        hdr++;
    }
    /* decoded "user:password"; the user is not looked at */
    char dec[WEB_KEY_MAX + 72];
    size_t n = 0;
    uint32_t acc = 0;
    int bits = 0;
    bool ok = true, pad = false;
    for (const char *p = hdr; *p != '\0' && *p != ' '; p++) {
        if (*p == '=') {
            pad = true;
            continue;
        }
        const int v = b64val(*p);
        if (v < 0 || pad) {
            ok = false;
            break;
        }
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n + 1 >= sizeof(dec)) {
                ok = false;
                break;
            }
            dec[n++] = (char)((acc >> bits) & 0xFF);
        }
    }
    dec[n] = '\0';
    const char *colon = ok ? memchr(dec, ':', n) : NULL;
    bool got = false;
    if (colon != NULL && memchr(dec, '\0', n) == NULL) {
        const size_t k = n - (size_t)(colon + 1 - dec);
        if (k > 0 && k < cap) {
            memcpy(out, colon + 1, k);
            out[k] = '\0';
            got = true;
        }
    }
    memset(dec, 0, sizeof(dec));
    return got;
}

web_auth_t web_auth_decide(const web_auth_in_t *in)
{
    if (!in->key_set || in->ap_trusted) {
        return WEB_AUTH_OPEN;
    }
    if (in->locked) {
        return WEB_AUTH_LOCKED;
    }
    if (!in->given) {
        return WEB_AUTH_ASK;
    }
    return in->key_ok ? WEB_AUTH_OK : WEB_AUTH_WRONG;
}

/* --- GET /api/config ----------------------------------------------------- */

static void ip_text(uint32_t ip, char out[16])
{
    const uint8_t *b = (const uint8_t *)&ip;   /* network order */
    snprintf(out, 16, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
}

void web_config_collect(web_config_t *c, const web_config_src_t *src)
{
    memset(c, 0, sizeof(*c));
    /* The getters fill a password and a key too: they stay in these locals. */
    char pass[WEB_PASS_MAX], apkey[WEB_KEY_MAX];
    c->wifi_set = src->get_wifi(c->ssid, pass);
    memset(pass, 0, sizeof(pass));
    c->ap_key_set = src->get_ap_key(apkey);
    memset(apkey, 0, sizeof(apkey));
    c->key_set = src->key_is_set();
    src->get_name(c->name);
    src->get_hostname(c->hostname);
    src->get_link(c);
}

size_t web_json_config(const web_config_t *s, char *buf, size_t cap)
{
    web_jb_t b;
    web_jb_init(&b, buf, cap);
    char ip[16];
    web_jb_raw(&b, "{\"access\":{\"key_set\":%s,\"via_ap\":%s,\"open\":%s}", bool_s(s->key_set), bool_s(s->via_ap),
               bool_s(!s->key_set || s->ap_trusted));
    web_jb_raw(&b, ",\"wifi\":{\"ssid\":");
    if (s->wifi_set) {
        web_jb_str(&b, s->ssid);
    } else {
        web_jb_raw(&b, "null");
    }
    ip_text(s->ip, ip);
    web_jb_raw(&b, ",\"up\":%s,\"ip\":", bool_s(s->wifi_up));
    if (s->wifi_up) {
        web_jb_str(&b, ip);
    } else {
        web_jb_raw(&b, "null");
    }
    web_jb_raw(&b, ",\"rssi\":%d,\"channel\":%u,\"wifi_ch\":%u,\"wifi_ch_max\":%u,\"last_reason\":%u}", s->rssi,
               s->channel, s->wifi_ch, (unsigned)WEB_WIFI_CH_MAX, s->last_reason);
    web_jb_raw(&b, ",\"trial\":{\"state\":\"%s\",\"seq\":%" PRIu32 ",\"ssid\":", cfg_wifi_trial_state_name(s->trial.state),
               s->trial.seq);
    web_jb_str(&b, s->trial.ssid);
    web_jb_raw(&b, ",\"why\":");
    web_jb_str(&b, cfg_wifi_trial_why_text(s->trial.why));
    ip_text(s->trial.ip, ip);
    web_jb_raw(&b, ",\"ip\":");
    if (s->trial.ip != 0) {
        web_jb_str(&b, ip);
    } else {
        web_jb_raw(&b, "null");
    }
    web_jb_raw(&b, ",\"limit_s\":%u}", (unsigned)(CFG_WIFI_TRIAL_MS / 1000));
    web_jb_raw(&b, ",\"ap\":{\"ssid\":");
    web_jb_str(&b, s->ap_ssid);
    web_jb_raw(&b, ",\"on\":%s,\"key_set\":%s,\"address\":\"192.168.4.1\"}", bool_s(s->ap_on), bool_s(s->ap_key_set));
    web_jb_raw(&b, ",\"name\":");
    web_jb_str(&b, s->name);
    web_jb_raw(&b, ",\"hostname\":");
    web_jb_str(&b, s->hostname);
    web_jb_raw(&b, ",\"port\":%u}", s->port);
    return b.overflow ? 0 : b.len;
}

const char *web_set_result_text(web_set_result_t r)
{
    switch (r) {
    case WEB_SET_OK: return "ok";
    case WEB_SET_BAD_JSON: return "the body must be one JSON member, {\"codec\":\"auto\"}";
    case WEB_SET_UNKNOWN_KEY: return "not a setting this page changes";
    case WEB_SET_BAD_VALUE: return "the setting does not accept this value";
    case WEB_SET_MISMATCH: return "the two entries differ";
    default: return "?";
    }
}

bool web_content_type_json(const char *ct)
{
    static const char want[] = "application/json";
    if (ct == NULL) {
        return false;
    }
    while (*ct == ' ' || *ct == '\t') {
        ct++;
    }
    for (size_t i = 0; i < sizeof(want) - 1; i++) {
        if (tolower((unsigned char)ct[i]) != want[i]) {
            return false;   /* also at a short value: its NUL differs */
        }
    }
    const char *rest = ct + sizeof(want) - 1;
    while (*rest == ' ' || *rest == '\t') {
        rest++;
    }
    return *rest == '\0' || *rest == ';';
}
