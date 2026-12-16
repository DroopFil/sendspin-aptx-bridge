/* The settings' rows (cfg_table.def) and the value rules and words they
 * point at; see cfg_table.h. */

#include "cfg_table.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "cfg_nvs_keys.h"

/* ENUM rows keep their value in a 4-byte cache field of an enum type. */
_Static_assert(sizeof(cfg_codec_t) == sizeof(uint32_t), "enum fields are 4 bytes");
_Static_assert(sizeof(cfg_transport_t) == sizeof(uint32_t), "enum fields are 4 bytes");
_Static_assert(sizeof(cfg_ldac_q_t) == sizeof(uint32_t), "enum fields are 4 bytes");

static bool rate_valid(uint32_t hz)
{
    return hz == CFG_RATE_44K || hz == CFG_RATE_48K;
}

static bool bits_valid(uint32_t bits)
{
    return bits == 16 || bits == 24;
}

static bool aac_br_valid(uint32_t kbps)
{
    return kbps == 0 || (kbps >= CFG_AAC_BR_MIN_KBPS && kbps <= CFG_AAC_BR_MAX_KBPS);
}

static bool sbc_valid(uint32_t v)
{
    uint8_t bp = CFG_SBC_BP(v);
    return CFG_SBC_MODE(v) <= CFG_SBC_MODE_MAX && (v & ~(uint32_t)0xFF1Fu) == 0 &&
           (bp == 0 || (bp >= CFG_SBC_BP_MIN && bp <= CFG_SBC_BP_MAX));
}

static bool sendspin_buf_valid(uint32_t kb)
{
    return kb == 0 || (kb >= CFG_SENDSPIN_BUF_MIN_KB && kb <= CFG_SENDSPIN_BUF_MAX_KB);
}

/* --- Words of the ENUM rows ---------------------------------------------- */

static const char *codec_text(uint32_t v, char *buf, size_t len)
{
    (void)buf, (void)len;
    return cfg_codec_name((cfg_codec_t)v);
}

static bool codec_parse(const char *s, uint32_t *v)
{
    cfg_codec_t c;
    if (!cfg_codec_parse(s, &c)) {
        return false;
    }
    *v = (uint32_t)c;
    return true;
}

static const char *transport_text(uint32_t v, char *buf, size_t len)
{
    (void)buf, (void)len;
    return cfg_transport_name((cfg_transport_t)v);
}

static bool transport_parse(const char *s, uint32_t *v)
{
    cfg_transport_t t;
    if (!cfg_transport_parse(s, &t)) {
        return false;
    }
    *v = (uint32_t)t;
    return true;
}

static const char *ldac_q_text(uint32_t v, char *buf, size_t len)
{
    (void)buf, (void)len;
    return cfg_ldac_q_name((cfg_ldac_q_t)v);
}

static bool ldac_q_parse(const char *s, uint32_t *v)
{
    cfg_ldac_q_t q;
    if (!cfg_ldac_q_parse(s, &q)) {
        return false;
    }
    *v = (uint32_t)q;
    return true;
}

static const char *rate_max_text(uint32_t v, char *buf, size_t len)
{
    (void)buf, (void)len;
    return cfg_rate_max_name((cfg_rate_max_t)v);
}

static bool rate_max_parse(const char *s, uint32_t *v)
{
    cfg_rate_max_t m;
    if (!cfg_rate_max_parse(s, &m)) {
        return false;
    }
    *v = (uint32_t)m;
    return true;
}

static const char *rate_mode_text(uint32_t v, char *buf, size_t len)
{
    (void)buf, (void)len;
    return cfg_rate_mode_name((cfg_rate_mode_t)v);
}

static bool rate_mode_parse(const char *s, uint32_t *v)
{
    cfg_rate_mode_t m;
    if (!cfg_rate_mode_parse(s, &m)) {
        return false;
    }
    *v = (uint32_t)m;
    return true;
}

static const char *console_text(uint32_t v, char *buf, size_t len)
{
    (void)buf, (void)len;
    return v == CFG_CONSOLE_ON ? "on" : (v == CFG_CONSOLE_OFF ? "off" : "default");
}

static bool console_parse(const char *value, uint32_t *v)
{
    if (value[0] == '\0' || strcmp(value, "default") == 0) {
        *v = CFG_CONSOLE_DEFAULT;
    } else if (strcmp(value, "on") == 0) {
        *v = CFG_CONSOLE_ON;
    } else if (strcmp(value, "off") == 0) {
        *v = CFG_CONSOLE_OFF;
    } else {
        return false;
    }
    return true;
}

/* --- Words of the BOOL rows: index 0 is false, 1 is true ----------------- */

static const char *on_off_text(uint32_t v, char *buf, size_t len)
{
    (void)buf, (void)len;
    return v ? "on" : "off";
}

static bool on_off_parse(const char *s, uint32_t *v)
{
    bool on;
    if (!cfg_parse_bool(s, &on)) {
        return false;
    }
    *v = on;
    return true;
}

static const char *afh_text(uint32_t v, char *buf, size_t len)
{
    (void)buf, (void)len;
    return v ? "auto" : "off";
}

static bool afh_parse(const char *s, uint32_t *v)
{
    if (strcasecmp(s, "auto") == 0 || strcasecmp(s, "off") == 0) {
        *v = strcasecmp(s, "auto") == 0;
        return true;
    }
    return false;
}

static const char *coex_text(uint32_t v, char *buf, size_t len)
{
    (void)buf, (void)len;
    return v ? "stock" : "auto";
}

static bool coex_parse(const char *s, uint32_t *v)
{
    if (strcasecmp(s, "auto") == 0 || strcasecmp(s, "stock") == 0) {
        *v = strcasecmp(s, "stock") == 0;
        return true;
    }
    return false;
}

static const char *ap_text(uint32_t v, char *buf, size_t len)
{
    (void)buf, (void)len;
    return v ? "on" : "auto";
}

static bool ap_parse(const char *s, uint32_t *v)
{
    if (strcmp(s, "on") == 0 || strcmp(s, "auto") == 0) {
        *v = strcmp(s, "on") == 0;
        return true;
    }
    return false;
}

/* --- Numbers with words --------------------------------------------------- */

static const char *aac_br_text(uint32_t v, char *buf, size_t len)
{
    if (v == 0) {
        return "auto";
    }
    snprintf(buf, len, "%lu", (unsigned long)v);
    return buf;
}

static bool aac_br_parse(const char *s, uint32_t *v)
{
    *v = 0;
    return strcasecmp(s, "auto") == 0 || cfg_parse_uint(s, CFG_AAC_BR_MIN_KBPS, CFG_AAC_BR_MAX_KBPS, v);
}

static const char *sbc_text(uint32_t v, char *buf, size_t len)
{
    return cfg_sbc_text(v, buf, len);
}

static bool sbc_parse(const char *s, uint32_t *v)
{
    *v = 0;
    return cfg_sbc_parse(s, 0, v);
}

/* --- The rows ------------------------------------------------------------- */

const cfg_desc_t cfg_desc[K_COUNT] = {
#define CFG_ROW(id, txt, ...) [id] = { .text = txt, __VA_ARGS__ },
#define CFG_ROW_RO CFG_ROW
#include "cfg_table.def"
#undef CFG_ROW
#undef CFG_ROW_RO
};
