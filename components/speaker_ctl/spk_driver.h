/*
 * spk_driver: what a speaker driver is (layer 3). A driver is constant data
 * in flash: its request table (read rows, and write rows with their
 * setting description, encoder and confirming read), the rules that
 * recognise its speakers, and functions that build requests, cut frames
 * out of the received stream and turn replies into the uniform state of
 * spk_cap.h. It has no RAM state.
 * Pure C, no ESP-IDF headers. See docs/SPEAKER_PROTOCOL.md.
 */

#ifndef SPK_DRIVER_H
#define SPK_DRIVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "spk_cap.h"
#include "spk_frame.h"

/*
 * SPK_WRITE: 1 compiles the drivers' write rows, 0 leaves them out and
 * makes the sending layer refuse every write (a read-only build). The
 * component sets it from CONFIG_SPEAKER_CTL_WRITE.
 */
#ifndef SPK_WRITE
#define SPK_WRITE 1
#endif

/* Zero is "write", so a row whose direction was left out is a write, which needs an encoder. */
typedef enum { SPK_REQ_WRITE = 0, SPK_REQ_READ = 1 } spk_req_dir_t;

#define SPK_PAYLOAD_MAX 24u   /* longest payload an encoder may produce */

typedef struct spk_request spk_request_t;

struct spk_request {
    uint16_t op;          /* the driver's own request code */
    uint8_t dir;          /* spk_req_dir_t */
    uint32_t caps;        /* read: capabilities its reply carries (0: diagnostic read);
                           * write: SPK_CAP_BIT(setting->cap) */
    const char *label;    /* for the console */
    /* Write rows only. */
    const spk_setting_t *setting;   /* what may be set and its bounds */
    /* Turns v into the payload; checks v against rq->setting first. note: the state's driver notes
     * (spk_state_t.note), for fields the write carries over. 0: out of bounds, no room, or a field it
     * needs is not noted. */
    size_t (*encode)(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note, uint8_t *payload,
                     size_t cap);
    uint16_t confirm_op;  /* op of the read row whose reply shows the value set; 0: none */
    /* Optional: the reason the current state forbids writing v, or NULL when it may be written. Called with
     * the notes after the read before the write and after guard_op's reply. */
    const char *(*blocked)(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note);
    uint16_t guard_op;    /* op of a read row whose reply blocked() and encode() rely on; 0: none */
    /* Read rows only: sent once per link to find out whether the speaker has the capability; until a
     * reply decodes, its capabilities are not supported and a write row confirmed by it is not settable.
     * No reply, or one that does not decode, leaves them so for the link, with no retry. */
    bool optional;
};

/*
 * A rule matches when every criterion it sets holds; a rule that sets none
 * never matches. A probe rule only names its driver as a candidate: the
 * driver is chosen when its reply to the driver's identification read
 * (probe_op) is in its layout (see spk_registry.h).
 */
typedef struct {
    const char *model;               /* value of SPK_CAP_MODEL when this rule matches */
    const char *name_prefix;         /* NULL: not tested */
    uint16_t vid_source, vid, pid;   /* vid_source 0: not tested */
    const uint8_t *service_uuid_be;  /* 16 octets, network order; NULL: not tested */
    const uint8_t *uuid_mask_be;     /* with service_uuid_be: only the bits set here are compared; NULL: all */
    bool probe;                      /* a candidate only, confirmed by the driver's identification read */
} spk_match_t;

#define SPK_ID_UUIDS 6

/* What is known about the connected speaker before any control traffic. */
typedef struct {
    char name[32];                       /* "" when unknown */
    bool has_did;                        /* Device ID record seen */
    uint16_t vid_source, vid, pid;
    uint8_t n_uuid;
    uint8_t uuid_be[SPK_ID_UUIDS][16];   /* 128-bit service classes of the speaker's records */
} spk_identity_t;

typedef enum {
    SPK_TR_RFCOMM = 0,   /* place for further transports (for example GATT, L2CAP) */
} spk_transport_kind_t;

typedef struct spk_driver {
    const char *name;                     /* no spaces; console and status line */
    const spk_match_t *match;             /* n_match 0: never chosen automatically */
    uint8_t n_match;
    const spk_request_t *requests;
    uint8_t n_requests;
    uint8_t transport;                    /* spk_transport_kind_t */
    const uint8_t *service_uuid_be;       /* control service to look up */
    const uint16_t *eq_band_hz;           /* centre frequencies of the SPK_CAP_EQ_CURVE entries */
    uint8_t eq_bands;
    /* Writes the frame of rq with payload (plen octets; 0 for a read) into out; 0: cannot build.
     * Called only by spk_link_send(). */
    size_t (*build)(const spk_request_t *rq, const uint8_t *payload, size_t plen, uint8_t *out, size_t cap);
    /* Takes the next frame out of rx (see spk_frame_mcl.h for the contract). */
    spk_parse_t (*next)(spk_rx_t *rx, spk_frame_t *f, uint8_t *out, size_t cap);
    /* True when f is the reply to rq (for a write: the speaker's echo, if it sends one). */
    bool (*is_reply)(const spk_request_t *rq, const spk_frame_t *f);
    /* Updates st from f; false: not understood, st untouched. */
    bool (*decode)(const spk_frame_t *f, spk_state_t *st);
    /* Name of a value (for example a preset); NULL when unnamed. May be NULL. */
    const char *(*value_name)(spk_cap_t cap, int v);
    /* One line on the fields of f that no capability covers; 0 when none. May be NULL. */
    size_t (*explain)(const spk_frame_t *f, char *out, size_t cap);
    /* Identification for probe rules: the code of a read row of the driver's table, and whether f (its
     * reply) is in the driver's layout. 0 and NULL: the driver has no probe rule. */
    uint16_t probe_op;
    bool (*recognise)(const spk_frame_t *f);
} spk_driver_t;

/* Every driver built in, in matching order (drivers/spk_driver_list.c). */
extern const spk_driver_t *const spk_drivers[];
extern const size_t spk_drivers_n;

#endif /* SPK_DRIVER_H */
