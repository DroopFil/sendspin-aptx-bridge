/*
 * spk_set: the sequence of one write (speaker_ctl_set()): the read before
 * the write, the write, the read-back and the result, apart from the
 * service's locks, channel and timers, which it reaches through spk_set_ops_t.
 * Pure C, no ESP-IDF headers: the host tests run it with a fake channel,
 * including one that closes in the middle. Every request still goes
 * through the service's request function, which sends only through
 * spk_link_send(). See docs/SPEAKER_PROTOCOL.md, "Settings".
 */

#ifndef SPK_SET_H
#define SPK_SET_H

#include <stdint.h>

#include "spk_driver.h"

/* What became of one request. */
typedef enum {
    SPK_IO_OK = 0,       /* sent; its reply (a write: the speaker's echo) came */
    SPK_IO_TIMEOUT,      /* sent; no reply within the time */
    SPK_IO_CLOSED,       /* sent; the channel closed before a reply */
    SPK_IO_NO_CHANNEL,   /* not sent: the channel is not open */
    SPK_IO_REFUSED,      /* not sent: the gate refused the row */
    SPK_IO_RANGE,        /* not sent: the value is outside the row's bounds */
    SPK_IO_FAILED,       /* not sent: the frame could not be built, or the transport failed */
} spk_io_t;

#define SPK_SET_REPLY_MS    3000u   /* a read's reply */
#define SPK_SET_ECHO_MS     300u    /* a write's echo, when the speaker sends one */
#define SPK_SET_RECHECK_MS  500u    /* before the second read-back of a write that does not show yet */

typedef struct {
    void *ctx;
    /* Sends rq (v for a write, NULL for a read) and waits up to timeout_ms for its reply. */
    spk_io_t (*request)(void *ctx, const spk_request_t *rq, const spk_setval_t *v, uint32_t timeout_ms);
    /* Marks cap as holding no value, so a reply that does not decode leaves no older value standing. */
    void (*invalidate)(void *ctx, spk_cap_t cap);
    /* spk_setting_compare() against the current state. */
    int (*compare)(void *ctx, const spk_setting_t *s, const spk_setval_t *v);
    void (*delay)(void *ctx, uint32_t ms);
    /* SPK_SET_F_CODECS: called just before the write is sent. May be NULL. */
    void (*codecs_change)(void *ctx);
    /* After SPK_SET_RESTARTING: asks the channel to close, without waiting. May be NULL. */
    void (*drop_channel)(void *ctx);
    /* After the read before the write: reads the row's guard_op if it has one and asks the row's blocked()
     * (spk_request_t). The reason the write must not be sent, or NULL. May be NULL. */
    const char *(*blocked)(void *ctx, const spk_request_t *row, const spk_setval_t *v);
} spk_set_ops_t;

/*
 * Runs one write of row (a complete write row) with v, confirmed by the read
 * row rd (NULL: none). Nothing is sent when v does not fit row's setting,
 * or when rd gets no reply or holds no value in the known layout. After
 * the write: no echo is normal; the read-back decides (once more after
 * SPK_SET_RECHECK_MS when it shows another value). For a setting with
 * SPK_SET_F_RESTARTS, a channel that closes or falls silent after the
 * write was sent gives SPK_SET_RESTARTING, and the channel is dropped;
 * with SPK_SET_F_ACK_RESTARTS as well, so does the speaker's
 * acknowledgement, without a read-back. A row whose blocked() gives a
 * reason after the read before the write gets SPK_SET_BLOCKED, nothing
 * sent; *why (may be NULL) receives the reason.
 */
spk_set_result_t spk_set_sequence(const spk_set_ops_t *ops, const spk_request_t *row, const spk_request_t *rd,
                                  const spk_setval_t *v, const char **why);

#endif /* SPK_SET_H */
