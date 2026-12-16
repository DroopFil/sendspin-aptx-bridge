/*
 * ota_trigger.h - the application's network trigger for an update (with
 * CONFIG_BRIDGE_OTA), apart from the sockets: reading one HTTP request and
 * deciding what to answer. Pure logic, tested on the host.
 *
 * The application listens on its own TCP port (setting ota_port, 0 = the
 * build's CONFIG_BRIDGE_OTA_TRIGGER_PORT) for two requests, both with the
 * recovery image's access key in X-OTA-Key:
 *
 *   POST /api/recovery            body (form, optional): force=1
 *       Restart into recovery (the stock boot selection of the recovery
 *       slot); the image is then uploaded to recovery's page or with
 *       tools/ota.sh upload.
 *   POST /api/recovery-image      X-SHA256: <sha256sum of the file>, optional
 *                                 X-Force: 1; body: a recovery image
 *       Replace the recovery image while the application keeps running and
 *       stays selected (ota_stream.h).
 *
 * Answers are plain text with the status codes of the recovery API: 202
 * restarting, 200 written, 400/404/405/411/413 for a request that is not
 * one of the above, 403 for a missing or wrong key, 409 when refused for the
 * moment (a stream plays and force is not given, a request is already being
 * carried out), 503 when updates are not possible (another layout, no valid
 * recovery image).
 *
 * ota_trig_feed() stops after its head (OTA_TRIG_IMAGE_HEAD); the caller
 * decides with ota_trig_decide_image() before it reads the body itself.
 *
 * Without a valid stored key the listener does not run (ota_trig_should_listen).
 * After a refused key the caller waits ota_trig_penalty_ms() before it reads
 * the next request, so guessing costs time.
 */

#ifndef OTA_TRIGGER_H
#define OTA_TRIGGER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ota_access.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OTA_TRIG_PATH      "/api/recovery"
#define OTA_TRIG_IMG_PATH  "/api/recovery-image"
#define OTA_TRIG_HEAD_MAX  1024u     /* request line and headers */
#define OTA_TRIG_BODY_MAX  512u      /* form body */

typedef enum {
    OTA_TRIG_MORE = 0,           /* not complete yet */
    OTA_TRIG_READY,              /* head and body complete */
    OTA_TRIG_MALFORMED,          /* not an HTTP/1.x request, bad Content-Length, a transfer coding */
    OTA_TRIG_TOO_LARGE,          /* head or announced body above the limits */
    OTA_TRIG_IMAGE_HEAD,         /* head of a recovery-image request complete; the body follows */
} ota_trig_parse_t;

typedef struct {
    char     buf[OTA_TRIG_HEAD_MAX + OTA_TRIG_BODY_MAX + 1];
    size_t   len;
    size_t   head_len;           /* 0 until the head is complete */
    char     method[8];
    char     path[48];
    bool     has_key;
    bool     key_too_long;
    char     key[OTA_KEY_MAX + 1];
    size_t   content_len;
    bool     has_len;
    bool     is_image;           /* OTA_TRIG_IMG_PATH */
    bool     has_sha;
    bool     sha_bad;            /* X-SHA256 present but not 64 hex digits */
    uint8_t  sha256[32];
    bool     force;              /* X-Force: 1 */
    size_t   taken;              /* octets of the last ota_trig_feed() call that were used */
} ota_trig_req_t;

void ota_trig_init(ota_trig_req_t *r);

/* Appends received octets; octets after a READY request are ignored. */
ota_trig_parse_t ota_trig_feed(ota_trig_req_t *r, const uint8_t *data, size_t len);

/* The body of a READY request (NUL-terminated within buf). */
const char *ota_trig_body(const ota_trig_req_t *r, size_t *len);

typedef struct {
    ota_trig_parse_t parsed;     /* READY, MALFORMED or TOO_LARGE (MORE at the end of the connection: MALFORMED) */
    const ota_trig_req_t *req;
    const char *stored_key;      /* the device's access key (when key_match is NULL) */
    bool (*key_match)(const char *given);   /* else: true when given is the stored key */
    bool available;              /* layout B, running from the application slot */
    bool recovery_valid;
    bool recovery_unchecked;     /* the recovery image could not be checked now (no memory): not "not installed" */
    bool on_probation;
    bool busy;                   /* a request is already being carried out */
    bool playing;                /* an audio stream is being played */
} ota_trig_in_t;

typedef struct {
    int         status;          /* HTTP status */
    const char *text;            /* reason, for the answer */
    bool        act;             /* 202: select recovery, restart */
    bool        auth_failed;     /* 403: count it and wait ota_trig_penalty_ms() */
    bool        forced;          /* act although a stream plays */
} ota_trig_out_t;

void ota_trig_decide(const ota_trig_in_t *in, ota_trig_out_t *out);

typedef struct {
    const ota_trig_req_t *req;   /* after OTA_TRIG_IMAGE_HEAD */
    const char *stored_key;
    bool (*key_match)(const char *given);   /* as in ota_trig_in_t */
    size_t part_size;            /* recovery partition; 0: none */
    bool available;
    bool busy;
    bool playing;
} ota_trig_img_in_t;

/* Gate of a recovery-image request: 403 key, 411 no length, 413 longer
 * than the partition, 400 no or bad X-SHA256, 503 no recovery partition
 * or single-factory layout, 409 busy or playing without X-Force; act with
 * 200 later. Same key handling as ota_trig_decide(). */
void ota_trig_decide_image(const ota_trig_img_in_t *in, ota_trig_out_t *out);

/* Why a request that passed the gate could not be carried out. */
typedef enum {
    OTA_TRIG_FAIL_BUSY,          /* another update job runs */
    OTA_TRIG_FAIL_NO_MEMORY,     /* a step found no memory */
    OTA_TRIG_FAIL_TIMEOUT,       /* the task that runs the step did not take it up in time */
    OTA_TRIG_FAIL_OTHER,         /* the step itself failed */
} ota_trig_fail_t;

/* The answer for such a request: 409 busy, 503 no memory or no time, 500
 * otherwise; `image`: a recovery-image request, else the restart. */
void ota_trig_fail_answer(ota_trig_fail_t why, bool image, ota_trig_out_t *out);

/* Whether the listener may run: only with a usable stored key. */
bool ota_trig_should_listen(const char *stored_key);

/* Wait after the n-th refused key in a row (n >= 1): 1 s doubling up to 32 s. */
uint32_t ota_trig_penalty_ms(uint32_t n);

#ifdef __cplusplus
}
#endif

#endif /* OTA_TRIGGER_H */
