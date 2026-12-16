/* Reference LATM writer and parser (aac_latm_ref.h). Test code. */

#include <string.h>

#include "aac_latm_ref.h"

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   bit;
    int      err;
} bw_t;

static void put(bw_t *w, unsigned n, uint32_t v)
{
    while (n-- > 0) {
        size_t byte = w->bit / 8;
        if (byte >= w->cap) {
            w->err = 1;
            return;
        }
        if ((v >> n) & 1u) {
            w->buf[byte] |= (uint8_t)(0x80u >> (w->bit % 8));
        } else {
            w->buf[byte] &= (uint8_t)~(0x80u >> (w->bit % 8));
        }
        w->bit++;
    }
}

/* LatmGetValue(): bytesForValue (2 bits), then that many plus one octets. */
static void put_value(bw_t *w, uint32_t v)
{
    unsigned bytes = v > 0xFFFFFFu ? 4 : v > 0xFFFFu ? 3 : v > 0xFFu ? 2 : 1;
    put(w, 2, bytes - 1);
    put(w, 8 * bytes, v);
}

size_t aac_latm_ref_hdr_len(size_t au_len)
{
    return 9u + au_len / 255u + 1u;
}

static size_t write_hdr(bw_t *w, unsigned sf_index, unsigned ch_cfg, size_t au_len)
{
    put(w, 1, 0);            /* useSameStreamMux */
    /* StreamMuxConfig */
    put(w, 1, 1);            /* audioMuxVersion */
    put(w, 1, 0);            /* audioMuxVersionA */
    put_value(w, 0xFF);      /* taraBufferFullness */
    put(w, 1, 1);            /* allStreamsSameTimeFraming */
    put(w, 6, 0);            /* numSubFrames - 1 */
    put(w, 4, 0);            /* numProgram - 1 */
    put(w, 3, 0);            /* numLayer - 1 */
    /* AudioSpecificConfig with its length: 16 bits for LC, filled up so
     * that length field and ASC end on an octet boundary (2 + 8 + 16 + 6). */
    const unsigned asc_bits = 16, fill = 6;
    put_value(w, asc_bits + fill);
    put(w, 5, 2);            /* audioObjectType: AAC LC */
    put(w, 4, sf_index);     /* samplingFrequencyIndex */
    put(w, 4, ch_cfg);       /* channelConfiguration */
    put(w, 1, 0);            /* GASpecificConfig: frameLengthFlag */
    put(w, 1, 0);            /*   dependsOnCoreCoder */
    put(w, 1, 0);            /*   extensionFlag */
    put(w, fill, 0);
    put(w, 3, 0);            /* frameLengthType */
    put(w, 8, 0xC0);         /* latmBufferFullness */
    put(w, 1, 0);            /* otherDataPresent */
    put(w, 1, 0);            /* crcCheckPresent */
    /* PayloadLengthInfo */
    size_t rem = au_len;
    while (rem >= 255) {
        put(w, 8, 255);
        rem -= 255;
    }
    put(w, 8, (uint32_t)rem);
    return w->bit / 8;
}

size_t aac_latm_ref_write_hdr(unsigned sf_index, unsigned ch_cfg, size_t au_len, uint8_t *out, size_t out_cap)
{
    bw_t w = { out, out_cap, 0, 0 };
    size_t n = write_hdr(&w, sf_index, ch_cfg, au_len);
    if (w.err || w.bit % 8 != 0) {
        return 0;
    }
    return n;
}

size_t aac_latm_ref_write(unsigned sf_index, unsigned ch_cfg, const uint8_t *au, size_t au_len,
                          uint8_t *out, size_t out_cap)
{
    size_t h = aac_latm_ref_write_hdr(sf_index, ch_cfg, au_len, out, out_cap);
    if (h == 0 || h + au_len > out_cap) {
        return 0;
    }
    memcpy(out + h, au, au_len);
    return h + au_len;
}

typedef struct {
    const uint8_t *buf;
    size_t         len;
    size_t         bit;
    int            err;
} br_t;

static uint32_t get(br_t *r, unsigned n)
{
    uint32_t v = 0;
    while (n-- > 0) {
        if (r->bit / 8 >= r->len) {
            r->err = 1;
            return 0;
        }
        v = (v << 1) | ((r->buf[r->bit / 8] >> (7 - r->bit % 8)) & 1u);
        r->bit++;
    }
    return v;
}

static uint32_t get_value(br_t *r)
{
    unsigned bytes = get(r, 2) + 1;
    return get(r, 8 * bytes);
}

int aac_latm_ref_parse(const uint8_t *in, size_t in_len, unsigned *sf_index, unsigned *ch_cfg,
                       size_t *au_off, size_t *au_len)
{
    br_t r = { in, in_len, 0, 0 };
    int bad = 0;
    bad |= get(&r, 1) != 0;          /* useSameStreamMux */
    bad |= get(&r, 1) != 1;          /* audioMuxVersion */
    bad |= get(&r, 1) != 0;          /* audioMuxVersionA */
    (void)get_value(&r);             /* taraBufferFullness */
    bad |= get(&r, 1) != 1;          /* allStreamsSameTimeFraming */
    bad |= get(&r, 6) != 0;
    bad |= get(&r, 4) != 0;
    bad |= get(&r, 3) != 0;
    uint32_t asc_len = get_value(&r);
    size_t asc_start = r.bit;
    bad |= get(&r, 5) != 2;          /* AAC LC */
    unsigned sf = get(&r, 4);
    unsigned ch = get(&r, 4);
    bad |= get(&r, 3) != 0;
    if (asc_len < 16) {
        return -1;
    }
    r.bit = asc_start + asc_len;     /* fill bits */
    bad |= get(&r, 3) != 0;          /* frameLengthType */
    (void)get(&r, 8);                /* latmBufferFullness */
    bad |= get(&r, 1) != 0;          /* otherDataPresent */
    bad |= get(&r, 1) != 0;          /* crcCheckPresent */
    size_t len = 0;
    uint32_t b;
    do {
        b = get(&r, 8);
        len += b;
    } while (b == 255 && !r.err);
    if (bad || r.err || r.bit % 8 != 0 || r.bit / 8 + len != in_len) {
        return -1;
    }
    *sf_index = sf;
    *ch_cfg = ch;
    *au_off = r.bit / 8;
    *au_len = len;
    return 0;
}

size_t aac_loas_wrap(const uint8_t *elem, size_t elem_len, uint8_t *out, size_t out_cap)
{
    if (elem_len > 0x1FFF || elem_len + 3 > out_cap) {
        return 0;
    }
    out[0] = 0x56;                                   /* syncword 0x2B7, 11 bits */
    out[1] = (uint8_t)(0xE0 | (elem_len >> 8));      /* then audioMuxLengthBytes, 13 bits */
    out[2] = (uint8_t)elem_len;
    memcpy(out + 3, elem, elem_len);
    return elem_len + 3;
}
