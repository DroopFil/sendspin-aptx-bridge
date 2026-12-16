/*
 * spk_set: see spk_set.h.
 */

#include "spk_set.h"

#include <stdbool.h>
#include <stddef.h>

/* Reads rd and compares: 1, 0, -1 as spk_setting_compare(); -2 when the read got no reply (*io says why). */
static int read_compare(const spk_set_ops_t *ops, const spk_request_t *rd, const spk_setting_t *s,
                        const spk_setval_t *v, spk_io_t *io)
{
    ops->invalidate(ops->ctx, (spk_cap_t)s->cap);
    *io = ops->request(ops->ctx, rd, NULL, SPK_SET_REPLY_MS);
    if (*io != SPK_IO_OK) {
        return -2;
    }
    return ops->compare(ops->ctx, s, v);
}

/* The channel went quiet or away after something was sent. */
static bool gone(spk_io_t io)
{
    return io == SPK_IO_TIMEOUT || io == SPK_IO_CLOSED || io == SPK_IO_NO_CHANNEL;
}

spk_set_result_t spk_set_sequence(const spk_set_ops_t *ops, const spk_request_t *row, const spk_request_t *rd,
                                  const spk_setval_t *v, const char **why)
{
    if (why) {
        *why = NULL;
    }
    if (ops == NULL || ops->request == NULL || ops->invalidate == NULL || ops->compare == NULL ||
        ops->delay == NULL || row == NULL || row->setting == NULL) {
        return SPK_SET_NOT_SUPPORTED;
    }
    const spk_setting_t *s = row->setting;
    if (!spk_setting_check(s, v)) {
        return SPK_SET_RANGE;
    }
    const bool restarts = (s->flags & SPK_SET_F_RESTARTS) != 0;
    spk_io_t io = SPK_IO_OK;

    /* The state before the write, in the layout the driver knows: a speaker
     * that does not answer it, or answers in another layout, gets no write. */
    if (rd != NULL) {
        int before = read_compare(ops, rd, s, v, &io);
        if (before == -2) {
            return io == SPK_IO_TIMEOUT ? SPK_SET_TIMEOUT : gone(io) ? SPK_SET_NO_LINK : SPK_SET_FAILED;
        }
        if (before == -1) {
            return SPK_SET_NO_STATE;
        }
    }
    if (ops->blocked != NULL) {
        const char *reason = ops->blocked(ops->ctx, row, v);
        if (reason != NULL) {
            if (why) {
                *why = reason;
            }
            return SPK_SET_BLOCKED;
        }
    }

    /* Before the frame leaves: the speaker may drop the link at once, and the
     * next link's endpoints must not be chosen from what no longer holds. */
    if ((s->flags & SPK_SET_F_CODECS) && ops->codecs_change != NULL) {
        ops->codecs_change(ops->ctx);
    }

    spk_set_result_t r;
    io = ops->request(ops->ctx, row, v, SPK_SET_ECHO_MS);
    switch (io) {
    case SPK_IO_RANGE: return SPK_SET_RANGE;
    case SPK_IO_REFUSED: return SPK_SET_NOT_SUPPORTED;
    case SPK_IO_NO_CHANNEL: return SPK_SET_NO_LINK;
    case SPK_IO_FAILED: return SPK_SET_FAILED;
    case SPK_IO_CLOSED:
        /* Sent; the channel closed before any echo. */
        r = restarts ? SPK_SET_RESTARTING : SPK_SET_TIMEOUT;
        goto done;
    case SPK_IO_OK:
        if (restarts && (s->flags & SPK_SET_F_ACK_RESTARTS)) {
            /* Acknowledged; the speaker restarts now and its state is read after it reconnects. */
            r = SPK_SET_RESTARTING;
            goto done;
        }
        break;
    case SPK_IO_TIMEOUT:   /* no echo is normal: the read-back decides */
    default:
        break;
    }
    if (rd == NULL) {
        r = SPK_SET_UNCONFIRMED;
        goto done;
    }
    int c = read_compare(ops, rd, s, v, &io);
    if (c == 0) {
        ops->delay(ops->ctx, SPK_SET_RECHECK_MS);
        c = read_compare(ops, rd, s, v, &io);
    }
    if (c == -2) {
        /* Sent; the read-back got no reply, or the channel closed meanwhile. */
        r = restarts && gone(io) ? SPK_SET_RESTARTING : gone(io) ? SPK_SET_TIMEOUT : SPK_SET_FAILED;
    } else {
        r = c == 1 ? SPK_SET_CONFIRMED : c == 0 ? SPK_SET_REFUSED : SPK_SET_UNCONFIRMED;
    }
done:
    if (r == SPK_SET_RESTARTING && ops->drop_channel != NULL) {
        ops->drop_channel(ops->ctx);
    }
    return r;
}
