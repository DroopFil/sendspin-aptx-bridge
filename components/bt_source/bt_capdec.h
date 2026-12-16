/*
 * Pure part of the capability probe (bt_capprobe.c): text of a remote
 * stream endpoint's AVDTP capabilities, the probe's endpoint sets and
 * identity profiles, the sweep plan and the codec choice of one pass.
 * No ESP-IDF headers: built and tested on the host as well.
 *
 * A codec element is given as the stack keeps it in tAVDT_CFG.codec_info:
 *   [0] LOSC (0: the element was longer than the stack's buffer and cut)
 *   [1] media type << 4
 *   [2] codec type (0 SBC, 1 MPEG-1,2, 2 MPEG-2,4 AAC, 4 ATRAC, 8 USAC, 0xff vendor)
 *   [3..] codec information element
 */

#ifndef BT_CAPDEC_H
#define BT_CAPDEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Codec kinds. The first five are the codecs an endpoint set can carry. */
typedef enum {
    CAPDEC_SBC = 0,
    CAPDEC_APTX,
    CAPDEC_APTX_HD,
    CAPDEC_LDAC,
    CAPDEC_AAC,
    CAPDEC_SET_KINDS,           /* count of the kinds above */
    CAPDEC_MPEG12 = CAPDEC_SET_KINDS,
    CAPDEC_ATRAC,
    CAPDEC_USAC,
    CAPDEC_VENDOR,              /* another vendor codec */
    CAPDEC_OTHER,               /* another codec type */
    CAPDEC_BAD,                 /* too short, or cut by the stack */
} capdec_kind_t;

#define CAPDEC_BIT(k) ((uint8_t)(1u << (k)))
#define CAPDEC_SLOTS 3          /* local endpoints (ESP_A2D_MAX_SEPS) */

capdec_kind_t capdec_kind(const uint8_t *ci, size_t n);
const char *capdec_kind_name(capdec_kind_t k);

/*
 * Decoded text of a codec element (n octets available at ci): codec, then
 * its parameters. Always NUL-terminated; returns the length written.
 */
size_t capdec_codec_text(const uint8_t *ci, size_t n, char *out, size_t len);

/* Octets of ci as hex ("02 00 FF ..."), the LOSC + 1 octets the element holds, at most n. */
size_t capdec_hex(const uint8_t *ci, size_t n, char *out, size_t len);

/* Content protection element ([0] LOSC, [1..2] type LSB first, value): text; num 0 = none. */
size_t capdec_protect_text(const uint8_t *pi, size_t n, unsigned num, char *out, size_t len);

/* Service capabilities other than codec and protection (AVDT_PSC_* mask). */
size_t capdec_psc_text(uint16_t psc, char *out, size_t len);

/*
 * Whether this bridge's encoder for the element's codec has a
 * configuration at rate_hz: SBC the rate; AAC MPEG-2 LC, the rate and two
 * channels; aptX and aptX HD the rate and stereo; LDAC the rate and
 * stereo. false for other codecs.
 */
bool capdec_rate_ok(const uint8_t *ci, size_t n, uint32_t rate_hz);

/*
 * The codec a pass would end on with the bridge's ranking: the first of
 * rank[] (best first) that was offered (CAPDEC_BIT mask) and the speaker
 * listed usable; SBC otherwise.
 */
capdec_kind_t capdec_choose(const uint8_t *rank, unsigned n, uint8_t offered, uint8_t usable);

/*
 * Endpoint set "aac,sbc" etc. (names: sbc aac aptx aptxhd ldac), one to
 * CAPDEC_SLOTS codecs; the slots after the list carry SBC. A set without
 * SBC gets it on the last slot (A2DP's mandatory endpoint). Codecs not in
 * have (CAPDEC_BIT mask) are refused. Returns false on a bad list.
 */
bool capdec_set_parse(const char *s, uint8_t have, uint8_t out[CAPDEC_SLOTS]);
size_t capdec_set_text(const uint8_t set[CAPDEC_SLOTS], char *out, size_t len);

/* --- identity profiles ------------------------------------------------------------ */

#define CAPDEC_NAME_MAX 32

#define CAPDEC_EIR_NAME   0x01
#define CAPDEC_EIR_UUID   0x02
#define CAPDEC_EIR_TXPWR  0x04
#define CAPDEC_EIR_FEC    0x08

typedef enum { CAPDEC_ID_DEFAULT = 0, CAPDEC_ID_ANDROID, CAPDEC_ID_IOS, CAPDEC_ID_CUSTOM, CAPDEC_ID_COUNT } capdec_id_t;

typedef struct {
    uint8_t profile;            /* capdec_id_t the fields started from */
    char name[CAPDEC_NAME_MAX]; /* empty: the bridge's own name */
    uint32_t cod;               /* class of device, 24 bits */
    uint8_t eir;                /* CAPDEC_EIR_* */
    uint8_t eir_flags;          /* EIR flags field; 0: none */
    bool di;                    /* a Device ID record */
    uint16_t di_source, di_vendor, di_product, di_version;
    uint8_t order[CAPDEC_SLOTS]; /* endpoint order a device of this kind presents */
    bool has_order;             /* false: the bridge's normal endpoint set */
} capdec_ident_t;

/* The bridge's own class of device (as bt_source_init() sets it). */
#define CAPDEC_COD_BRIDGE 0x280428u

bool capdec_ident_preset(const char *name, uint8_t have, capdec_ident_t *out);
const char *capdec_ident_name(uint8_t profile);
/* One "key=value": name cod eir flags di order. false: unknown key or bad value. */
bool capdec_ident_set(capdec_ident_t *id, const char *kv, uint8_t have);
size_t capdec_ident_text(const capdec_ident_t *id, char *out, size_t len);

/* --- sweep plan ---------------------------------------------------------------------- */

typedef struct {
    uint8_t ident;              /* capdec_id_t (preset) */
    uint32_t rate_hz;
    uint8_t set[CAPDEC_SLOTS];
} capdec_pass_t;

/*
 * Passes of a sweep for a build with the codecs in have: every identity
 * preset at 44.1 and 48 kHz with the sets "AAC alone with SBC", "AAC and
 * LDAC", "aptX HD and aptX" and the Android order (SBC, AAC, aptX), and
 * LDAC alone at 88.2 and 96 kHz. Codecs the build lacks become SBC; a set
 * equal to one before it at the same identity and rate is left out.
 * Returns the count written (at most max).
 */
unsigned capdec_plan(uint8_t have, capdec_pass_t *out, unsigned max);

#endif /* BT_CAPDEC_H */
