/*
 * cfg_known: the speakers this bridge has had an established audio link
 * with, most recent first, and their stored form.
 *
 * The list is bounded by CFG_KNOWN_MAX, the number of bonds the Bluetooth
 * stack keeps (CONFIG_BT_SMP_MAX_BONDS in the product configuration): a
 * speaker that reached a link is bonded, and an entry beyond the stack's
 * bonds would name a speaker whose link key is gone. When the list is full,
 * the least recently connected entry leaves.
 *
 * Only a link that came up enters the list; a device seen by a search does
 * not. An entry carries the address, the name as last seen, the order of
 * its last connection (a counter, not wall time), the codec last used and
 * whether a speaker-control driver matched it.
 *
 * Stored as one blob (CFG_NVS_KEY_SPK_KNOWN in the settings namespace,
 * layout below), written only when an entry is added or the order changes;
 * the codec, the control flag and a changed name of the most recent entry
 * ride along with the next such write. The single-target settings
 * (speaker_addr, speaker_name) are separate and unchanged. A removal would
 * be a new function on the same list and layout.
 *
 * Stored layout, version 1, little-endian, always CFG_KNOWN_BLOB_LEN bytes:
 *   0   1  version (1)
 *   1   1  number of entries n (0..CFG_KNOWN_MAX)
 *   2   2  zero
 *   4   4  order counter: the order given to the last connection
 *   8      CFG_KNOWN_MAX records of CFG_KNOWN_REC_LEN bytes, the first n used,
 *          most recent first, the rest zero:
 *          0  6  address
 *          6  1  codec last used (CFG_KNOWN_CODEC_*)
 *          7  1  control driver (CFG_KNOWN_CTL_*)
 *          8  4  order of its last connection
 *         12 64  name, NUL-padded, at most 63 bytes
 *
 * The list functions are pure (host tested in test/host/config); load and
 * store go through the settings' storage port and must run on a task whose
 * stack is in internal RAM.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CFG_KNOWN_MAX       15u    /* the stack's bonded-device limit in the product configuration */
#define CFG_KNOWN_NAME_MAX  64u    /* bytes with the terminating NUL; longer names are cut at a character */
#define CFG_KNOWN_VERSION   1u
#define CFG_KNOWN_HDR_LEN   8u
#define CFG_KNOWN_REC_LEN   (12u + CFG_KNOWN_NAME_MAX)
#define CFG_KNOWN_BLOB_LEN  (CFG_KNOWN_HDR_LEN + CFG_KNOWN_MAX * CFG_KNOWN_REC_LEN)

/* Codec last used on the speaker's link. */
enum {
    CFG_KNOWN_CODEC_NONE = 0,   /* not known */
    CFG_KNOWN_CODEC_SBC,
    CFG_KNOWN_CODEC_APTX,
    CFG_KNOWN_CODEC_APTX_HD,
    CFG_KNOWN_CODEC_LDAC,
    CFG_KNOWN_CODEC_AAC,
    CFG_KNOWN_CODEC_COUNT
};

/* Whether a speaker-control driver matched the speaker. */
enum {
    CFG_KNOWN_CTL_UNKNOWN = 0,   /* not looked at (an image without speaker control, or not yet) */
    CFG_KNOWN_CTL_NONE,          /* looked at: no driver */
    CFG_KNOWN_CTL_MATCHED,       /* a driver matched */
};

typedef struct {
    uint8_t  addr[6];
    uint8_t  codec;                     /* CFG_KNOWN_CODEC_* */
    uint8_t  control;                   /* CFG_KNOWN_CTL_* */
    uint32_t order;                     /* of its last connection; higher is more recent */
    char     name[CFG_KNOWN_NAME_MAX];  /* "" when none was seen */
} cfg_known_t;

typedef struct {
    uint8_t     n;
    uint32_t    order;                  /* the order given to the last connection */
    cfg_known_t e[CFG_KNOWN_MAX];       /* most recent first */
} cfg_known_list_t;

/* The entry of addr, or -1. */
int cfg_known_find(const cfg_known_list_t *l, const uint8_t addr[6]);

/*
 * An established audio link with addr. name (may be NULL or "") replaces the
 * stored name when given. Moves the entry to the front with the next order,
 * or adds it there (the least recent entry leaves when the list is full).
 * Returns true when the list must be stored: an entry was added or the order
 * changed. A link with the entry that is already the most recent only
 * updates the name in RAM and returns false.
 */
bool cfg_known_connected(cfg_known_list_t *l, const uint8_t addr[6], const char *name);

/* The codec of a link with addr, and whether a control driver matched it: RAM only. */
void cfg_known_set_codec(cfg_known_list_t *l, const uint8_t addr[6], uint8_t codec);
void cfg_known_set_control(cfg_known_list_t *l, const uint8_t addr[6], uint8_t control);

/*
 * First start with an empty list: the current target becomes the first
 * entry when it has an address and is bonded (it has reached a link).
 * Returns true when an entry was added (the list is then to be stored).
 */
bool cfg_known_migrate(cfg_known_list_t *l, bool have_addr, const uint8_t addr[6], const char *name, bool bonded);

/* The stored form; out holds CFG_KNOWN_BLOB_LEN bytes. */
void cfg_known_encode(const cfg_known_list_t *l, uint8_t out[CFG_KNOWN_BLOB_LEN]);

/*
 * Reads the stored form. false (and an empty list) for another length or
 * version or a count above the bound. Entries with an all-zero address or a
 * repeated one are dropped; the rest are put in order, most recent first.
 */
bool cfg_known_decode(const uint8_t *in, size_t len, cfg_known_list_t *l);

/*
 * Load and store through the settings' storage (after cfg_init()). Load:
 * ESP_ERR_NOT_FOUND when nothing is stored, ESP_ERR_INVALID_SIZE when
 * what is stored does not decode (l is then empty). Both need buf, a
 * scratch of CFG_KNOWN_BLOB_LEN bytes in internal RAM.
 */
esp_err_t cfg_known_load(cfg_known_list_t *l, uint8_t *buf);
esp_err_t cfg_known_store(const cfg_known_list_t *l, uint8_t *buf);

#ifdef __cplusplus
}
#endif
