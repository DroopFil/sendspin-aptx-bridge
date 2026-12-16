/*
 * spk_util: see spk_util.h.
 */

#include "spk_util.h"

#include <string.h>

size_t spk_hex(const uint8_t *data, size_t len, char *out, size_t cap)
{
    static const char digits[] = "0123456789abcdef";
    size_t pos = 0;
    size_t i = 0;
    if (cap == 0) {
        return 0;
    }
    for (; i < len; i++) {
        size_t need = (i == 0 ? 2u : 3u);
        if (pos + need + 1 > cap) {
            break;
        }
        if (i > 0) {
            out[pos++] = ' ';
        }
        out[pos++] = digits[data[i] >> 4];
        out[pos++] = digits[data[i] & 0x0F];
    }
    out[pos] = '\0';
    return i;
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

bool spk_parse_uuid(const char *text, uint8_t out[16])
{
    /* Bluetooth base UUID 00000000-0000-1000-8000-00805F9B34FB. */
    static const uint8_t k_base[16] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                                        0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB };
    if (text == NULL || out == NULL) {
        return false;
    }
    uint8_t d[16];
    size_t nd = 0;           /* hex digits read */
    size_t len = strlen(text);
    bool dashed = len == 36;
    for (size_t i = 0; i < len; i++) {
        if (dashed && (i == 8 || i == 13 || i == 18 || i == 23)) {
            if (text[i] != '-') {
                return false;
            }
            continue;
        }
        int v = hexval(text[i]);
        if (v < 0 || nd >= 32) {
            return false;
        }
        if ((nd & 1) == 0) {
            d[nd / 2] = (uint8_t)(v << 4);
        } else {
            d[nd / 2] |= (uint8_t)v;
        }
        nd++;
    }
    if (nd == 32) {
        memcpy(out, d, 16);
        return true;
    }
    if (dashed || (nd != 4 && nd != 8)) {
        return false;
    }
    memcpy(out, k_base, 16);
    memcpy(out + (nd == 4 ? 2 : 0), d, nd / 2);
    return true;
}
