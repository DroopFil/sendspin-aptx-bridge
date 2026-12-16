/* ota_access.c - see ota_access.h. */

#include "ota_access.h"

#include <string.h>

bool ota_key_valid(const char *key)
{
    if (!key) {
        return false;
    }
    size_t n = 0;
    for (; key[n]; n++) {
        unsigned char c = (unsigned char)key[n];
        if (c < 0x20 || c > 0x7E || n >= OTA_KEY_MAX) {
            return false;
        }
    }
    return n >= OTA_KEY_MIN;
}

bool ota_key_equal(const char *given, const char *stored)
{
    if (!given || !stored) {
        return false;
    }
    size_t n = strlen(stored);
    unsigned diff = 0;
    size_t i = 0;
    /* Walks the stored key in full; a shorter guess is compared against its
     * terminating NUL and then against NULs, without reading past it. */
    bool ended = false;
    for (; i < n; i++) {
        char g = ended ? '\0' : given[i];
        if (g == '\0') {
            ended = true;
        }
        diff |= (unsigned)(unsigned char)g ^ (unsigned)(unsigned char)stored[i];
    }
    if (!ended && given[n] != '\0') {
        diff |= 1;                       /* guess longer than the key */
    }
    return diff == 0 && n > 0;
}

ota_access_t ota_access_check(bool via_ap, const char *header, const char *stored)
{
    if (via_ap) {
        return OTA_ACCESS_OK;
    }
    if (!header || !header[0]) {
        return OTA_ACCESS_NO_KEY;
    }
    if (!ota_key_valid(stored) || !ota_key_equal(header, stored)) {
        return OTA_ACCESS_WRONG_KEY;
    }
    return OTA_ACCESS_OK;
}

ota_access_t ota_access_check_by(bool via_ap, const char *header, bool (*matches)(const char *given))
{
    if (via_ap) {
        return OTA_ACCESS_OK;
    }
    if (!header || !header[0]) {
        return OTA_ACCESS_NO_KEY;
    }
    if (matches == NULL || !matches(header)) {
        return OTA_ACCESS_WRONG_KEY;
    }
    return OTA_ACCESS_OK;
}

bool ota_access_ap_trusted(bool via_ap, bool ap_protected, bool key_stored)
{
    return via_ap && (ap_protected || !key_stored);
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

bool ota_form_get(const char *body, size_t len, const char *name, char *out, size_t cap)
{
    if (!body || !name || !out || cap == 0) {
        return false;
    }
    size_t nlen = strlen(name);
    size_t pos = 0;
    while (pos < len) {
        size_t end = pos;
        while (end < len && body[end] != '&') {
            end++;
        }
        if (end - pos > nlen && memcmp(&body[pos], name, nlen) == 0 && body[pos + nlen] == '=') {
            size_t o = 0;
            for (size_t i = pos + nlen + 1; i < end; i++) {
                char c = body[i];
                if (c == '+') {
                    c = ' ';
                } else if (c == '%') {
                    if (i + 2 >= end) {
                        return false;
                    }
                    int hi = hexval(body[i + 1]);
                    int lo = hexval(body[i + 2]);
                    if (hi < 0 || lo < 0) {
                        return false;
                    }
                    c = (char)((hi << 4) | lo);
                    i += 2;
                }
                if (c == '\0' || o + 1 >= cap) {
                    return false;
                }
                out[o++] = c;
            }
            out[o] = '\0';
            return true;
        }
        if (end - pos == nlen && memcmp(&body[pos], name, nlen) == 0) {
            out[0] = '\0';               /* "name" without '=': empty value */
            return true;
        }
        pos = end + 1;
    }
    return false;
}
