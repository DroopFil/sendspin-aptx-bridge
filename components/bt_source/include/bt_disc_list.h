/*
 * bt_disc_list.h - the list of a device search started for display (status
 * page), header only, no ESP-IDF; host tested (test/host/bt_source).
 *
 * A search for display only lists what answers an inquiry: it never
 * changes the target speaker, the stored address, the bonds or the codec
 * record (that is what the console's "bt scan" does, which searches for
 * the target name and connects to the first match). The list is bounded:
 * a device is kept once by its address, a later report updates its signal
 * level, its class and, when it brings one, its name; devices beyond the
 * bound are counted only.
 *
 * States: idle (never searched), searching, refused (the last request was
 * not started, with the reason), finished (with how it ended). A refused
 * request leaves the result of the search before it in place.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define BT_DISC_LIST_MAX 16
#define BT_DISC_NAME_MAX 64     /* bytes with the terminating NUL; longer names are cut at a character */

typedef enum {
    BT_DISC_IDLE = 0,
    BT_DISC_SEARCHING,
    BT_DISC_REFUSED,
    BT_DISC_FINISHED,
} bt_disc_state_t;

typedef enum {
    BT_DISC_WHY_NONE = 0,       /* finished: the inquiry ran its length */
    BT_DISC_WHY_STREAMING,      /* refused: audio is streaming and the request did not say to go ahead */
    BT_DISC_WHY_CONNECTING,     /* refused: a connection attempt or the search for the target runs */
    BT_DISC_WHY_RUNNING,        /* refused: a search is already running */
    BT_DISC_WHY_NOT_READY,      /* refused: Bluetooth is not up */
    BT_DISC_WHY_START_FAILED,   /* refused: the stack did not start the inquiry */
    BT_DISC_WHY_INTERRUPTED,    /* finished early: a speaker connected or a stream started */
    BT_DISC_WHY_TIME_LIMIT,     /* finished: stopped at the time limit (the stack did not end it) */
} bt_disc_why_t;

typedef struct {
    uint8_t  addr[6];
    char     name[BT_DISC_NAME_MAX];   /* "" when no report carried one */
    int8_t   rssi;                     /* dBm; -128 unknown */
    uint32_t cod;                      /* class of device; 0 unknown */
} bt_disc_dev_t;

typedef struct {
    bt_disc_state_t state;
    bt_disc_why_t   why;
    uint32_t        seq;               /* searches started since boot */
    unsigned        n;
    uint32_t        dropped;           /* reports of new devices that found the list full */
    bt_disc_dev_t   dev[BT_DISC_LIST_MAX];
} bt_disc_list_t;

/* What the requester and the connection manager say at a request. */
typedef struct {
    bool ready;        /* Bluetooth is up */
    bool streaming;    /* audio is streaming to the speaker */
    bool connecting;   /* a page, the target search or a disconnect is in progress */
    bool force;        /* the request accepts the disturbance of a running stream */
} bt_disc_req_t;

/* Copies at most cap - 1 bytes of src without cutting a UTF-8 sequence. */
static inline void bt_disc_copy_name(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xC0u) == 0x80u) {
            n--;
        }
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/*
 * A request: BT_DISC_WHY_NONE when the search may start, which empties the
 * list and sets searching (the caller then starts the inquiry, and calls
 * bt_disc_refuse(l, BT_DISC_WHY_START_FAILED) if the stack refuses).
 * Otherwise the reason; the state becomes refused, except while a search
 * runs, which goes on.
 */
static inline bt_disc_why_t bt_disc_begin(bt_disc_list_t *l, const bt_disc_req_t *r)
{
    bt_disc_why_t why = !r->ready                    ? BT_DISC_WHY_NOT_READY
                      : l->state == BT_DISC_SEARCHING ? BT_DISC_WHY_RUNNING
                      : r->connecting                 ? BT_DISC_WHY_CONNECTING
                      : r->streaming && !r->force     ? BT_DISC_WHY_STREAMING
                                                      : BT_DISC_WHY_NONE;
    if (why == BT_DISC_WHY_RUNNING) {
        return why;
    }
    if (why != BT_DISC_WHY_NONE) {
        l->state = BT_DISC_REFUSED;
        l->why = why;
        return why;
    }
    l->state = BT_DISC_SEARCHING;
    l->why = BT_DISC_WHY_NONE;
    l->seq++;
    l->n = 0;
    l->dropped = 0;
    memset(l->dev, 0, sizeof(l->dev));
    return why;
}

/* The inquiry could not start after bt_disc_begin() allowed it. */
static inline void bt_disc_refuse(bt_disc_list_t *l, bt_disc_why_t why)
{
    l->state = BT_DISC_REFUSED;
    l->why = why;
}

/*
 * A report of the running search: a device seen before (same address) is
 * updated, a new one is added while there is room, else counted in
 * dropped. Reports outside a search are ignored. Returns the entry, or -1.
 */
static inline int bt_disc_add(bt_disc_list_t *l, const uint8_t addr[6], const char *name, int8_t rssi, uint32_t cod)
{
    if (l->state != BT_DISC_SEARCHING) {
        return -1;
    }
    for (unsigned i = 0; i < l->n; i++) {
        bt_disc_dev_t *d = &l->dev[i];
        if (memcmp(d->addr, addr, 6) == 0) {
            if (rssi != -128) {
                d->rssi = rssi;
            }
            if (cod != 0) {
                d->cod = cod;
            }
            if (name != NULL && name[0] != '\0') {
                bt_disc_copy_name(d->name, sizeof(d->name), name);
            }
            return (int)i;
        }
    }
    if (l->n >= BT_DISC_LIST_MAX) {
        l->dropped++;
        return -1;
    }
    bt_disc_dev_t *d = &l->dev[l->n];
    memcpy(d->addr, addr, 6);
    bt_disc_copy_name(d->name, sizeof(d->name), name != NULL ? name : "");
    d->rssi = rssi;
    d->cod = cod;
    return (int)l->n++;
}

/* The search ended (why: NONE, INTERRUPTED or TIME_LIMIT); only a running one. */
static inline bool bt_disc_end(bt_disc_list_t *l, bt_disc_why_t why)
{
    if (l->state != BT_DISC_SEARCHING) {
        return false;
    }
    l->state = BT_DISC_FINISHED;
    l->why = why;
    return true;
}

/* The entry of an address, or NULL. */
static inline const bt_disc_dev_t *bt_disc_find(const bt_disc_list_t *l, const uint8_t addr[6])
{
    for (unsigned i = 0; i < l->n; i++) {
        if (memcmp(l->dev[i].addr, addr, 6) == 0) {
            return &l->dev[i];
        }
    }
    return NULL;
}

/*
 * Whether a class of device looks like an audio sink: major class audio/
 * video with the rendering or audio service bit, or one of the minor
 * classes of loudspeakers, headphones, headsets, car and hi-fi audio.
 */
static inline bool bt_disc_cod_is_sink(uint32_t cod)
{
    const uint32_t major = (cod >> 8) & 0x1fu, minor = (cod >> 2) & 0x3fu;
    if (major != 0x04u) {
        return false;
    }
    if (cod & ((1u << 18) | (1u << 21))) {   /* rendering, audio */
        return true;
    }
    switch (minor) {
    case 1:  /* wearable headset */
    case 2:  /* hands-free */
    case 5:  /* loudspeaker */
    case 6:  /* headphones */
    case 7:  /* portable audio */
    case 8:  /* car audio */
    case 10: /* hi-fi audio */
        return true;
    default:
        return false;
    }
}

static inline const char *bt_disc_state_name(bt_disc_state_t s)
{
    switch (s) {
    case BT_DISC_IDLE: return "idle";
    case BT_DISC_SEARCHING: return "searching";
    case BT_DISC_REFUSED: return "refused";
    case BT_DISC_FINISHED: return "finished";
    default: return "?";
    }
}

static inline const char *bt_disc_why_text(bt_disc_why_t w)
{
    switch (w) {
    case BT_DISC_WHY_NONE: return "";
    case BT_DISC_WHY_STREAMING: return "audio is streaming; a search disturbs playback";
    case BT_DISC_WHY_CONNECTING: return "a connection attempt is in progress; try again shortly";
    case BT_DISC_WHY_RUNNING: return "a search is already running";
    case BT_DISC_WHY_NOT_READY: return "Bluetooth is not ready";
    case BT_DISC_WHY_START_FAILED: return "the Bluetooth stack did not start the search";
    case BT_DISC_WHY_INTERRUPTED: return "stopped early: a speaker connected or a stream started";
    case BT_DISC_WHY_TIME_LIMIT: return "stopped at the time limit";
    default: return "?";
    }
}
