/*
 * Capability probe, pure part; see bt_capdec.h.
 */

#include "bt_capdec.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Appends to out (NUL-terminated) and keeps *o at the end, never past len - 1. */
static void put(char *out, size_t len, size_t *o, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static void put(char *out, size_t len, size_t *o, const char *fmt, ...)
{
    if (*o >= len) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(out + *o, len - *o, fmt, ap);
    va_end(ap);
    if (r > 0) {
        *o += (size_t)r;
        if (*o >= len) {
            *o = len - 1;
        }
    }
}

/* --- codec elements --------------------------------------------------------------------- */

#define VND_APTX     0x0000004Fu
#define VND_QUALCOMM 0x000000D7u
#define VND_SONY     0x0000012Du
#define VND_CSR      0x0000000Au
#define VND_SAMSUNG  0x00000075u
#define VND_SAVITECH 0x0000053Au
#define VND_GOOGLE   0x000000E0u
#define VND_FHG      0x000008A9u

typedef struct {
    uint32_t vendor;
    uint16_t codec;     /* 0xffff: any codec of the vendor */
    const char *name;
    capdec_kind_t kind;
} vendor_codec_t;

static const vendor_codec_t s_vendor[] = {
    { VND_APTX, 0x0001, "aptX", CAPDEC_APTX },
    { VND_QUALCOMM, 0x0024, "aptX HD", CAPDEC_APTX_HD },
    { VND_SONY, 0x00AA, "LDAC", CAPDEC_LDAC },
    { VND_CSR, 0x0002, "aptX LL", CAPDEC_VENDOR },
    { VND_QUALCOMM, 0x00AD, "aptX Adaptive", CAPDEC_VENDOR },
    { VND_SAMSUNG, 0x0102, "Samsung scalable", CAPDEC_VENDOR },
    { VND_SAMSUNG, 0x0103, "Samsung scalable", CAPDEC_VENDOR },
    { VND_SAVITECH, 0xffff, "LHDC/LLAC", CAPDEC_VENDOR },
    { VND_GOOGLE, 0x0001, "Opus", CAPDEC_VENDOR },
    { VND_FHG, 0x0001, "LC3plus", CAPDEC_VENDOR },
};

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Octets of the element present: the LOSC + 1 it claims, at most n. */
static size_t elem_len(const uint8_t *ci, size_t n)
{
    if (ci == NULL || n == 0) {
        return 0;
    }
    size_t l = (size_t)ci[0] + 1;
    return l < n ? l : n;
}

static const vendor_codec_t *vendor_of(const uint8_t *ci, size_t n)
{
    if (elem_len(ci, n) < 9 || ci[2] != 0xff) {
        return NULL;
    }
    uint32_t v = le32(ci + 3);
    uint16_t c = (uint16_t)(ci[7] | (ci[8] << 8));
    for (size_t i = 0; i < sizeof(s_vendor) / sizeof(s_vendor[0]); i++) {
        if (s_vendor[i].vendor == v && (s_vendor[i].codec == c || s_vendor[i].codec == 0xffff)) {
            return &s_vendor[i];
        }
    }
    return NULL;
}

capdec_kind_t capdec_kind(const uint8_t *ci, size_t n)
{
    size_t l = elem_len(ci, n);
    if (l < 3 || ci[0] == 0) {
        return CAPDEC_BAD;
    }
    switch (ci[2]) {
    case 0x00: return l >= 7 ? CAPDEC_SBC : CAPDEC_BAD;
    case 0x01: return CAPDEC_MPEG12;
    case 0x02: return l >= 9 ? CAPDEC_AAC : CAPDEC_BAD;
    case 0x04: return CAPDEC_ATRAC;
    case 0x08: return CAPDEC_USAC;
    case 0xff: {
        if (l < 9) {
            return CAPDEC_BAD;
        }
        const vendor_codec_t *v = vendor_of(ci, n);
        return v != NULL ? v->kind : CAPDEC_VENDOR;
    }
    default: return CAPDEC_OTHER;
    }
}

const char *capdec_kind_name(capdec_kind_t k)
{
    switch (k) {
    case CAPDEC_SBC: return "SBC";
    case CAPDEC_APTX: return "aptX";
    case CAPDEC_APTX_HD: return "aptX-HD";
    case CAPDEC_LDAC: return "LDAC";
    case CAPDEC_AAC: return "AAC";
    case CAPDEC_MPEG12: return "MPEG-1,2";
    case CAPDEC_ATRAC: return "ATRAC";
    case CAPDEC_USAC: return "USAC";
    case CAPDEC_VENDOR: return "vendor";
    case CAPDEC_OTHER: return "other";
    default: return "bad";
    }
}

size_t capdec_hex(const uint8_t *ci, size_t n, char *out, size_t len)
{
    size_t o = 0;
    out[0] = '\0';
    size_t l = (ci != NULL && n > 0 && ci[0] == 0) ? n : elem_len(ci, n); /* a cut element: all octets kept */
    for (size_t i = 0; i < l; i++) {
        put(out, len, &o, "%s%02X", i ? " " : "", ci[i]);
    }
    return o;
}

/* Names of the set bits of v, from the highest bit down: names[0] for 0x80. */
static void bits(char *out, size_t len, size_t *o, uint8_t v, const char *const names[8])
{
    bool any = false;
    for (int b = 0; b < 8; b++) {
        if ((v & (0x80u >> b)) && names[b] != NULL) {
            put(out, len, o, "%s%s", any ? "," : "", names[b]);
            any = true;
        }
    }
    if (!any) {
        put(out, len, o, "-");
    }
}

static void sbc_text(const uint8_t *e, char *out, size_t len, size_t *o)
{
    static const char *const sf[8] = { "16000", "32000", "44100", "48000", NULL, NULL, NULL, NULL };
    static const char *const ch[8] = { NULL, NULL, NULL, NULL, "mono", "dual", "stereo", "joint" };
    static const char *const bl[8] = { "4", "8", "12", "16", NULL, NULL, NULL, NULL };
    static const char *const sb[8] = { NULL, NULL, NULL, NULL, "4", "8", NULL, NULL };
    static const char *const al[8] = { NULL, NULL, NULL, NULL, NULL, NULL, "snr", "loudness" };
    put(out, len, o, " rates ");
    bits(out, len, o, e[0] & 0xf0, sf);
    put(out, len, o, " ch ");
    bits(out, len, o, e[0] & 0x0f, ch);
    put(out, len, o, " blocks ");
    bits(out, len, o, e[1] & 0xf0, bl);
    put(out, len, o, " subbands ");
    bits(out, len, o, e[1] & 0x0c, sb);
    put(out, len, o, " alloc ");
    bits(out, len, o, e[1] & 0x03, al);
    put(out, len, o, " bitpool %u..%u", e[2], e[3]);
}

static void aac_text(const uint8_t *e, char *out, size_t len, size_t *o)
{
    static const char *const obj[8] = { "MPEG-2 LC", "MPEG-4 LC", "MPEG-4 LTP", "MPEG-4 scalable",
                                        "MPEG-4 HE", "MPEG-4 HEv2", "MPEG-4 ELDv2", "DRC" };
    static const char *const sf1[8] = { "8000", "11025", "12000", "16000", "22050", "24000", "32000", "44100" };
    static const char *const sf2[8] = { "48000", "64000", "88200", "96000", NULL, NULL, NULL, NULL };
    static const char *const ch[8] = { NULL, NULL, NULL, NULL, "1", "2", "6", "8" };
    put(out, len, o, " objects ");
    bits(out, len, o, e[0], obj);
    put(out, len, o, " rates ");
    if (e[1] != 0) {
        bits(out, len, o, e[1], sf1);
        if (e[2] & 0xf0) {
            put(out, len, o, ",");
        }
    }
    if ((e[2] & 0xf0) || e[1] == 0) {
        bits(out, len, o, e[2] & 0xf0, sf2);
    }
    put(out, len, o, " channels ");
    bits(out, len, o, e[2] & 0x0f, ch);
    uint32_t br = ((uint32_t)(e[3] & 0x7f) << 16) | ((uint32_t)e[4] << 8) | e[5];
    put(out, len, o, " vbr %s bitrate %lu%s", (e[3] & 0x80) ? "yes" : "no", (unsigned long)br,
        br == 0 ? " (not given)" : "");
}

static void aptx_text(const uint8_t *v, size_t vl, char *out, size_t len, size_t *o)
{
    static const char *const sf[8] = { "16000", "32000", "44100", "48000", NULL, NULL, NULL, NULL };
    static const char *const ch[8] = { NULL, NULL, NULL, NULL, NULL, NULL, "stereo", "mono" };
    if (vl < 1) {
        put(out, len, o, " (no value)");
        return;
    }
    put(out, len, o, " rates ");
    bits(out, len, o, v[0] & 0xf0, sf);
    put(out, len, o, " ch ");
    bits(out, len, o, v[0] & 0x0f, ch);
}

static void ldac_text(const uint8_t *v, size_t vl, char *out, size_t len, size_t *o)
{
    static const char *const sf[8] = { NULL, NULL, "44100", "48000", "88200", "96000", "176400", "192000" };
    static const char *const ch[8] = { NULL, NULL, NULL, NULL, NULL, "mono", "dual", "stereo" };
    if (vl < 2) {
        put(out, len, o, " (value too short)");
        return;
    }
    put(out, len, o, " rates ");
    bits(out, len, o, v[0] & 0x3f, sf);
    put(out, len, o, " ch ");
    bits(out, len, o, v[1] & 0x07, ch);
}

size_t capdec_codec_text(const uint8_t *ci, size_t n, char *out, size_t len)
{
    size_t o = 0;
    out[0] = '\0';
    if (ci != NULL && n >= 3 && ci[0] == 0) {
        put(out, len, &o, "codec type 0x%02X: element longer than the stack keeps (cut)", ci[2]);
        return o;
    }
    size_t l = elem_len(ci, n);
    if (l < 3) {
        put(out, len, &o, "no codec element");
        return o;
    }
    unsigned media = ci[1] >> 4;
    capdec_kind_t k = capdec_kind(ci, n);
    const uint8_t *e = ci + 3;
    switch (k) {
    case CAPDEC_SBC:
        put(out, len, &o, "SBC");
        sbc_text(e, out, len, &o);
        break;
    case CAPDEC_AAC:
        put(out, len, &o, "AAC");
        aac_text(e, out, len, &o);
        break;
    case CAPDEC_APTX:
    case CAPDEC_APTX_HD:
    case CAPDEC_LDAC:
    case CAPDEC_VENDOR: {
        const vendor_codec_t *v = vendor_of(ci, n);
        const uint8_t *val = ci + 9;
        size_t vl = l - 9;
        put(out, len, &o, "%s vendor 0x%08lX codec 0x%04X", v != NULL ? v->name : "vendor", (unsigned long)le32(ci + 3),
            (unsigned)(ci[7] | (ci[8] << 8)));
        if (k == CAPDEC_APTX || k == CAPDEC_APTX_HD) {
            aptx_text(val, vl, out, len, &o);
        } else if (k == CAPDEC_LDAC) {
            ldac_text(val, vl, out, len, &o);
        }
        if (vl > 0) {
            put(out, len, &o, " value");
            for (size_t i = 0; i < vl; i++) {
                put(out, len, &o, " %02X", val[i]);
            }
        }
        break;
    }
    case CAPDEC_BAD:
        put(out, len, &o, "codec type 0x%02X: element too short (%u octets)", ci[2], (unsigned)l);
        break;
    default:
        put(out, len, &o, "%s (codec type 0x%02X), %u element octets", capdec_kind_name(k), ci[2],
            (unsigned)(l - 3));
        break;
    }
    if (media != 0) {
        put(out, len, &o, " [media type %u, not audio]", media);
    }
    return o;
}

size_t capdec_protect_text(const uint8_t *pi, size_t n, unsigned num, char *out, size_t len)
{
    size_t o = 0;
    out[0] = '\0';
    if (num == 0 || pi == NULL || n < 3) {
        put(out, len, &o, "none");
        return o;
    }
    unsigned type = (unsigned)(pi[1] | (pi[2] << 8));
    put(out, len, &o, "%s (type 0x%04X, %u element%s)", type == 0x0002 ? "SCMS-T" : type == 0x0001 ? "DTCP" : "other",
        type, num, num == 1 ? "" : "s");
    return o;
}

size_t capdec_psc_text(uint16_t psc, char *out, size_t len)
{
    static const struct {
        uint16_t bit;
        const char *name;
    } k[] = {
        { 1u << 1, "transport" }, { 1u << 2, "reporting" }, { 1u << 3, "recovery" },
        { 1u << 5, "header-compression" }, { 1u << 6, "multiplexing" }, { 1u << 8, "delay-reporting" },
    };
    size_t o = 0;
    out[0] = '\0';
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        if (psc & k[i].bit) {
            put(out, len, &o, "%s%s", o ? "," : "", k[i].name);
        }
    }
    if (o == 0) {
        put(out, len, &o, "-");
    }
    return o;
}

bool capdec_rate_ok(const uint8_t *ci, size_t n, uint32_t rate_hz)
{
    capdec_kind_t k = capdec_kind(ci, n);
    size_t l = elem_len(ci, n);
    const uint8_t *e = ci + 3;
    switch (k) {
    case CAPDEC_SBC:
        return (rate_hz == 44100 && (e[0] & 0x20)) || (rate_hz == 48000 && (e[0] & 0x10));
    case CAPDEC_AAC: {
        bool r = (rate_hz == 44100 && (e[1] & 0x01)) || (rate_hz == 48000 && (e[2] & 0x80)) ||
                 (rate_hz == 88200 && (e[2] & 0x20)) || (rate_hz == 96000 && (e[2] & 0x10));
        return (e[0] & 0x80) && r && (e[2] & 0x04);
    }
    case CAPDEC_APTX:
    case CAPDEC_APTX_HD:
        return l >= 10 && ((rate_hz == 44100 && (ci[9] & 0x20)) || (rate_hz == 48000 && (ci[9] & 0x10))) &&
               (ci[9] & 0x02);
    case CAPDEC_LDAC: {
        if (l < 11) {
            return false;
        }
        uint8_t sf = rate_hz == 44100 ? 0x20 : rate_hz == 48000 ? 0x10 : rate_hz == 88200 ? 0x08
                   : rate_hz == 96000 ? 0x04 : 0;
        return (ci[9] & sf) != 0 && (ci[10] & 0x01);
    }
    default:
        return false;
    }
}

capdec_kind_t capdec_choose(const uint8_t *rank, unsigned n, uint8_t offered, uint8_t usable)
{
    for (unsigned i = 0; i < n; i++) {
        if (rank[i] < CAPDEC_SET_KINDS && (offered & usable & CAPDEC_BIT(rank[i]))) {
            return (capdec_kind_t)rank[i];
        }
    }
    return CAPDEC_SBC;
}

/* --- endpoint sets ----------------------------------------------------------------------- */

static const char *const s_set_names[CAPDEC_SET_KINDS] = { "sbc", "aptx", "aptxhd", "ldac", "aac" };

static int set_kind(const char *s, size_t n)
{
    for (int k = 0; k < CAPDEC_SET_KINDS; k++) {
        if (strlen(s_set_names[k]) == n && strncmp(s, s_set_names[k], n) == 0) {
            return k;
        }
    }
    return -1;
}

bool capdec_set_parse(const char *s, uint8_t have, uint8_t out[CAPDEC_SLOTS])
{
    uint8_t tmp[CAPDEC_SLOTS];
    unsigned n = 0;
    bool sbc = false;
    if (s == NULL || *s == '\0') {
        return false;
    }
    while (*s != '\0') {
        const char *e = strchr(s, ',');
        size_t l = e != NULL ? (size_t)(e - s) : strlen(s);
        int k = set_kind(s, l);
        if (k < 0 || n >= CAPDEC_SLOTS || !(have & CAPDEC_BIT(k))) {
            return false;
        }
        tmp[n++] = (uint8_t)k;
        sbc = sbc || k == CAPDEC_SBC;
        s += l;
        if (*s == ',') {
            s++;
            if (*s == '\0') {
                return false;
            }
        }
    }
    while (n < CAPDEC_SLOTS) {
        tmp[n++] = CAPDEC_SBC;
        sbc = true;
    }
    if (!sbc) {
        tmp[CAPDEC_SLOTS - 1] = CAPDEC_SBC;
    }
    memcpy(out, tmp, CAPDEC_SLOTS);
    return true;
}

size_t capdec_set_text(const uint8_t set[CAPDEC_SLOTS], char *out, size_t len)
{
    size_t o = 0;
    out[0] = '\0';
    for (unsigned i = 0; i < CAPDEC_SLOTS; i++) {
        put(out, len, &o, "%s%s", i ? "," : "", set[i] < CAPDEC_SET_KINDS ? s_set_names[set[i]] : "?");
    }
    return o;
}

/* --- identity profiles ----------------------------------------------------------------- */

static const char *const s_id_names[CAPDEC_ID_COUNT] = { "default", "android", "ios", "custom" };

const char *capdec_ident_name(uint8_t profile)
{
    return profile < CAPDEC_ID_COUNT ? s_id_names[profile] : "?";
}

/* An order list with what the build lacks dropped; SBC fills the rest. */
static void order_of(const uint8_t *want, unsigned n, uint8_t have, uint8_t out[CAPDEC_SLOTS])
{
    unsigned k = 0;
    for (unsigned i = 0; i < n && k < CAPDEC_SLOTS; i++) {
        if (have & CAPDEC_BIT(want[i])) {
            out[k++] = want[i];
        }
    }
    while (k < CAPDEC_SLOTS) {
        out[k++] = CAPDEC_SBC;
    }
}

bool capdec_ident_preset(const char *name, uint8_t have, capdec_ident_t *out)
{
    memset(out, 0, sizeof(*out));
    if (strcmp(name, "default") == 0) {
        /* The bridge as it starts: own name, audio/video class, the stack's EIR, no Device ID record. */
        out->profile = CAPDEC_ID_DEFAULT;
        out->cod = CAPDEC_COD_BRIDGE;
        out->eir = CAPDEC_EIR_NAME | CAPDEC_EIR_UUID | CAPDEC_EIR_FEC;
        return true;
    }
    if (strcmp(name, "android") == 0) {
        /* Phone, smartphone; networking, capturing, object transfer, telephony. */
        static const uint8_t ord[] = { CAPDEC_SBC, CAPDEC_AAC, CAPDEC_APTX, CAPDEC_APTX_HD, CAPDEC_LDAC };
        out->profile = CAPDEC_ID_ANDROID;
        strcpy(out->name, "Android");
        out->cod = 0x5A020C;
        out->eir = CAPDEC_EIR_NAME | CAPDEC_EIR_UUID | CAPDEC_EIR_TXPWR | CAPDEC_EIR_FEC;
        out->di = true;
        out->di_source = 0x0001;     /* Bluetooth SIG company identifiers */
        out->di_vendor = 0x00E0;     /* the platform vendor's company identifier */
        out->di_product = 0x0001;
        out->di_version = 0x0100;
        order_of(ord, sizeof(ord), have, out->order);
        out->has_order = true;
        return true;
    }
    if (strcmp(name, "ios") == 0) {
        /* As android, plus the audio service bit. */
        static const uint8_t ord[] = { CAPDEC_AAC, CAPDEC_SBC };
        out->profile = CAPDEC_ID_IOS;
        strcpy(out->name, "iPhone");
        out->cod = 0x7A020C;
        out->eir = CAPDEC_EIR_NAME | CAPDEC_EIR_UUID | CAPDEC_EIR_TXPWR | CAPDEC_EIR_FEC;
        out->di = true;
        out->di_source = 0x0001;
        out->di_vendor = 0x004C;     /* the platform vendor's company identifier */
        out->di_product = 0x0001;
        out->di_version = 0x0100;
        order_of(ord, sizeof(ord), have, out->order);
        out->has_order = true;
        return true;
    }
    return false;
}

static bool parse_u32(const char *s, uint32_t max, uint32_t *out)
{
    char *end = NULL;
    if (s == NULL || *s == '\0') {
        return false;
    }
    unsigned long v = strtoul(s, &end, 0);
    if (end == s || (*end != '\0' && *end != ':') || v > max) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

bool capdec_ident_set(capdec_ident_t *id, const char *kv, uint8_t have)
{
    const char *eq = strchr(kv, '=');
    if (eq == NULL) {
        return false;
    }
    size_t kl = (size_t)(eq - kv);
    const char *v = eq + 1;
    capdec_ident_t t = *id;
    if (kl == 4 && strncmp(kv, "name", 4) == 0) {
        if (strlen(v) >= sizeof(t.name)) {
            return false;
        }
        strcpy(t.name, v);
    } else if (kl == 3 && strncmp(kv, "cod", 3) == 0) {
        uint32_t c;
        if (!parse_u32(v, 0xFFFFFF, &c) || strchr(v, ':') != NULL) {
            return false;
        }
        t.cod = c;
    } else if (kl == 3 && strncmp(kv, "eir", 3) == 0) {
        uint8_t e = 0;
        if (strcmp(v, "none") != 0) {
            const char *s = v;
            while (*s != '\0') {
                const char *c = strchr(s, ',');
                size_t l = c != NULL ? (size_t)(c - s) : strlen(s);
                if (l == 4 && strncmp(s, "name", 4) == 0) {
                    e |= CAPDEC_EIR_NAME;
                } else if (l == 4 && strncmp(s, "uuid", 4) == 0) {
                    e |= CAPDEC_EIR_UUID;
                } else if (l == 5 && strncmp(s, "txpwr", 5) == 0) {
                    e |= CAPDEC_EIR_TXPWR;
                } else if (l == 3 && strncmp(s, "fec", 3) == 0) {
                    e |= CAPDEC_EIR_FEC;
                } else {
                    return false;
                }
                s += l;
                if (*s == ',') {
                    s++;
                }
            }
        }
        t.eir = e;
    } else if (kl == 5 && strncmp(kv, "flags", 5) == 0) {
        uint32_t f;
        if (!parse_u32(v, 0xFF, &f) || strchr(v, ':') != NULL) {
            return false;
        }
        t.eir_flags = (uint8_t)f;
    } else if (kl == 2 && strncmp(kv, "di", 2) == 0) {
        if (strcmp(v, "none") == 0) {
            t.di = false;
        } else {
            /* source:vendor:product:version */
            uint32_t f[4];
            const char *s = v;
            for (int i = 0; i < 4; i++) {
                if (!parse_u32(s, 0xFFFF, &f[i])) {
                    return false;
                }
                const char *c = strchr(s, ':');
                if ((i < 3) != (c != NULL)) {
                    return false;
                }
                s = c != NULL ? c + 1 : s;
            }
            t.di = true;
            t.di_source = (uint16_t)f[0];
            t.di_vendor = (uint16_t)f[1];
            t.di_product = (uint16_t)f[2];
            t.di_version = (uint16_t)f[3];
        }
    } else if (kl == 5 && strncmp(kv, "order", 5) == 0) {
        if (strcmp(v, "default") == 0) {
            t.has_order = false;
        } else {
            uint8_t o[CAPDEC_SLOTS];
            if (!capdec_set_parse(v, have, o)) {
                return false;
            }
            memcpy(t.order, o, sizeof(o));
            t.has_order = true;
        }
    } else {
        return false;
    }
    t.profile = CAPDEC_ID_CUSTOM;
    *id = t;
    return true;
}

size_t capdec_ident_text(const capdec_ident_t *id, char *out, size_t len)
{
    size_t o = 0;
    out[0] = '\0';
    put(out, len, &o, "%s name=\"%s\" cod=0x%06lX eir=", capdec_ident_name(id->profile),
        id->name[0] ? id->name : "(own)", (unsigned long)id->cod);
    if (id->eir == 0) {
        put(out, len, &o, "none");
    } else {
        put(out, len, &o, "%s%s%s%s", (id->eir & CAPDEC_EIR_NAME) ? "name," : "", (id->eir & CAPDEC_EIR_UUID) ? "uuid," : "",
            (id->eir & CAPDEC_EIR_TXPWR) ? "txpwr," : "", (id->eir & CAPDEC_EIR_FEC) ? "fec," : "");
        if (o > 0 && out[o - 1] == ',') {
            out[--o] = '\0';
        }
    }
    put(out, len, &o, " flags=0x%02X di=", id->eir_flags);
    if (id->di) {
        put(out, len, &o, "0x%04X:0x%04X:0x%04X:0x%04X", id->di_source, id->di_vendor, id->di_product, id->di_version);
    } else {
        put(out, len, &o, "none");
    }
    put(out, len, &o, " order=");
    if (id->has_order) {
        char s[40];
        capdec_set_text(id->order, s, sizeof(s));
        put(out, len, &o, "%s", s);
    } else {
        put(out, len, &o, "default");
    }
    return o;
}

/* --- sweep plan ---------------------------------------------------------------------------- */

unsigned capdec_plan(uint8_t have, capdec_pass_t *out, unsigned max)
{
    static const uint8_t sets[][CAPDEC_SLOTS] = {
        { CAPDEC_AAC, CAPDEC_SBC, CAPDEC_SBC },
        { CAPDEC_AAC, CAPDEC_LDAC, CAPDEC_SBC },
        { CAPDEC_APTX_HD, CAPDEC_APTX, CAPDEC_SBC },
        { CAPDEC_SBC, CAPDEC_AAC, CAPDEC_APTX },
    };
    static const uint32_t rates[] = { 44100, 48000 };
    unsigned n = 0;
    for (uint8_t id = CAPDEC_ID_DEFAULT; id <= CAPDEC_ID_IOS; id++) {
        for (unsigned r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
            unsigned first = n;
            for (unsigned s = 0; s < sizeof(sets) / sizeof(sets[0]); s++) {
                capdec_pass_t p = { .ident = id, .rate_hz = rates[r] };
                order_of(sets[s], CAPDEC_SLOTS, have, p.set);
                bool dup = false;
                for (unsigned j = first; j < n; j++) {
                    dup = dup || memcmp(out[j].set, p.set, CAPDEC_SLOTS) == 0;
                }
                if (!dup && n < max) {
                    out[n++] = p;
                }
            }
        }
    }
    if (have & CAPDEC_BIT(CAPDEC_LDAC)) {
        static const uint32_t hi[] = { 88200, 96000 };
        for (unsigned r = 0; r < 2 && n < max; r++) {
            capdec_pass_t p = { .ident = CAPDEC_ID_DEFAULT, .rate_hz = hi[r],
                                .set = { CAPDEC_LDAC, CAPDEC_SBC, CAPDEC_SBC } };
            out[n++] = p;
        }
    }
    return n;
}
