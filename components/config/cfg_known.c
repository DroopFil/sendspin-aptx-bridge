/*
 * cfg_known: the list of known speakers and its stored form; see
 * include/cfg_known.h. Load and store are in cfg_settings.c, next to the
 * other users of the storage port.
 */

#include "cfg_known.h"

#include <string.h>

static const uint8_t k_zero[6];

/* Copies at most CFG_KNOWN_NAME_MAX - 1 bytes of src without cutting a UTF-8 sequence. */
static void copy_name(char dst[CFG_KNOWN_NAME_MAX], const char *src)
{
    size_t n = strnlen(src, CFG_KNOWN_NAME_MAX);
    if (n >= CFG_KNOWN_NAME_MAX) {
        n = CFG_KNOWN_NAME_MAX - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xC0u) == 0x80u) {
            n--;
        }
    }
    memcpy(dst, src, n);
    memset(dst + n, 0, CFG_KNOWN_NAME_MAX - n);
}

int cfg_known_find(const cfg_known_list_t *l, const uint8_t addr[6])
{
    for (unsigned i = 0; l != NULL && addr != NULL && i < l->n && i < CFG_KNOWN_MAX; i++) {
        if (memcmp(l->e[i].addr, addr, 6) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/* The next order; on the (theoretical) wrap the entries are numbered again from 1. */
static uint32_t next_order(cfg_known_list_t *l)
{
    if (l->order == UINT32_MAX) {
        for (unsigned i = 0; i < l->n; i++) {
            l->e[i].order = l->n - i;
        }
        l->order = l->n;
    }
    return ++l->order;
}

bool cfg_known_connected(cfg_known_list_t *l, const uint8_t addr[6], const char *name)
{
    if (l == NULL || addr == NULL || memcmp(addr, k_zero, 6) == 0) {
        return false;
    }
    if (l->n > CFG_KNOWN_MAX) {
        l->n = CFG_KNOWN_MAX;
    }
    int i = cfg_known_find(l, addr);
    if (i == 0) {
        if (name != NULL && name[0] != '\0') {
            copy_name(l->e[0].name, name);
        }
        return false;
    }
    cfg_known_t e;
    if (i > 0) {
        e = l->e[i];
        memmove(&l->e[1], &l->e[0], (size_t)i * sizeof(l->e[0]));
    } else {
        memset(&e, 0, sizeof(e));
        memcpy(e.addr, addr, 6);
        unsigned keep = l->n < CFG_KNOWN_MAX ? l->n : CFG_KNOWN_MAX - 1;   /* the least recent leaves */
        memmove(&l->e[1], &l->e[0], keep * sizeof(l->e[0]));
        l->n = (uint8_t)(keep + 1);
    }
    if (name != NULL && name[0] != '\0') {
        copy_name(e.name, name);
    }
    e.order = next_order(l);
    l->e[0] = e;
    return true;
}

void cfg_known_set_codec(cfg_known_list_t *l, const uint8_t addr[6], uint8_t codec)
{
    int i = cfg_known_find(l, addr);
    if (i >= 0 && codec < CFG_KNOWN_CODEC_COUNT) {
        l->e[i].codec = codec;
    }
}

void cfg_known_set_control(cfg_known_list_t *l, const uint8_t addr[6], uint8_t control)
{
    int i = cfg_known_find(l, addr);
    if (i >= 0 && control <= CFG_KNOWN_CTL_MATCHED) {
        l->e[i].control = control;
    }
}

bool cfg_known_migrate(cfg_known_list_t *l, bool have_addr, const uint8_t addr[6], const char *name, bool bonded)
{
    if (l == NULL || l->n != 0 || !have_addr || !bonded) {
        return false;
    }
    return cfg_known_connected(l, addr, name);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void cfg_known_encode(const cfg_known_list_t *l, uint8_t out[CFG_KNOWN_BLOB_LEN])
{
    memset(out, 0, CFG_KNOWN_BLOB_LEN);
    const unsigned n = l->n <= CFG_KNOWN_MAX ? l->n : CFG_KNOWN_MAX;
    out[0] = CFG_KNOWN_VERSION;
    out[1] = (uint8_t)n;
    put_u32(&out[4], l->order);
    for (unsigned i = 0; i < n; i++) {
        uint8_t *r = &out[CFG_KNOWN_HDR_LEN + i * CFG_KNOWN_REC_LEN];
        const cfg_known_t *e = &l->e[i];
        memcpy(r, e->addr, 6);
        r[6] = e->codec;
        r[7] = e->control;
        put_u32(&r[8], e->order);
        copy_name((char *)&r[12], e->name);
    }
}

bool cfg_known_decode(const uint8_t *in, size_t len, cfg_known_list_t *l)
{
    memset(l, 0, sizeof(*l));
    if (in == NULL || len != CFG_KNOWN_BLOB_LEN || in[0] != CFG_KNOWN_VERSION || in[1] > CFG_KNOWN_MAX) {
        return false;
    }
    l->order = get_u32(&in[4]);
    for (unsigned i = 0; i < in[1]; i++) {
        const uint8_t *r = &in[CFG_KNOWN_HDR_LEN + i * CFG_KNOWN_REC_LEN];
        if (memcmp(r, k_zero, 6) == 0 || cfg_known_find(l, r) >= 0) {
            continue;
        }
        cfg_known_t e;
        memset(&e, 0, sizeof(e));
        memcpy(e.addr, r, 6);
        e.codec = r[6] < CFG_KNOWN_CODEC_COUNT ? r[6] : CFG_KNOWN_CODEC_NONE;
        e.control = r[7] <= CFG_KNOWN_CTL_MATCHED ? r[7] : CFG_KNOWN_CTL_UNKNOWN;
        e.order = get_u32(&r[8]);
        char name[CFG_KNOWN_NAME_MAX];
        memcpy(name, &r[12], CFG_KNOWN_NAME_MAX);
        name[CFG_KNOWN_NAME_MAX - 1] = '\0';
        copy_name(e.name, name);
        /* Insertion by order, most recent first. */
        unsigned at = l->n;
        while (at > 0 && l->e[at - 1].order < e.order) {
            l->e[at] = l->e[at - 1];
            at--;
        }
        l->e[at] = e;
        l->n++;
        if (e.order > l->order) {
            l->order = e.order;   /* the counter never falls behind an entry */
        }
    }
    return true;
}
