/*
 * spk_link: the sending layer. spk_link_send() is the only function of the
 * component that builds a frame and hands octets to a transport. It sends
 * only rows of the driver's own request table: a read row as it is, a
 * write row only with a value that passed the row's bounds, turned into
 * the payload by the row's own encoder. Pure C, no ESP-IDF headers: the
 * host tests build it as it is. See docs/SPEAKER_PROTOCOL.md.
 */

#ifndef SPK_LINK_H
#define SPK_LINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "spk_driver.h"
#include "spk_transport.h"

#define SPK_TX_MAX 48u

typedef struct {
    const spk_driver_t *drv;        /* NULL: nothing can be sent */
    const spk_transport_t *tr;
    uint32_t refused;               /* requests the gate turned down */
    uint8_t last_tx[SPK_TX_MAX];    /* the frame sent last, for the console */
    size_t last_tx_len;
    uint8_t note[SPK_NOTE_MAX];     /* the state's driver notes, for a write's encoder (spk_state_t.note) */
} spk_link_t;

typedef enum {
    SPK_SEND_OK = 0,
    SPK_SEND_REFUSED = -1,   /* not a row of the driver's table, or not a complete row for its direction */
    SPK_SEND_BUILD = -2,     /* the driver could not build the frame */
    SPK_SEND_IO = -3,        /* the transport failed; its code is in *tr_err */
    SPK_SEND_RANGE = -4,     /* write: the value is outside the row's setting, or its encoder refused it */
} spk_send_t;

/*
 * Sends rq when, in this order: the link has a driver; rq points at an
 * element of that driver's request table (a copy of a row is refused);
 * for a read row, v is NULL; for a write row, the build has writes
 * (SPK_WRITE), the row has a setting for exactly the capability it names
 * and an encoder, v is not NULL, v fits the setting and the encoder turns
 * it into a payload. Then builds the frame and hands it to the transport.
 * *tr_err (may be NULL) receives the transport's code after IO. Every
 * refusal and every RANGE is counted in l->refused.
 */
spk_send_t spk_link_send(spk_link_t *l, const spk_request_t *rq, const spk_setval_t *v, int *tr_err);

/*
 * Puts into out (at most max) the read rows whose capabilities intersect
 * caps, and with diagnostic also the read rows with no capability. Write
 * rows are never returned. Returns the number of rows.
 */
size_t spk_link_plan(const spk_driver_t *d, uint32_t caps, bool diagnostic, const spk_request_t **out,
                     size_t max);

/* Capabilities of the read rows (supported) and of the complete write rows (settable). */
void spk_link_caps(const spk_driver_t *d, uint32_t *supported, uint32_t *settable);

/* The complete write row that sets cap, or NULL (always NULL without SPK_WRITE). */
const spk_request_t *spk_link_write_row(const spk_driver_t *d, spk_cap_t cap);

/* The read row with code op, or NULL. */
const spk_request_t *spk_link_read_row(const spk_driver_t *d, uint16_t op);

/*
 * Optional reads (spk_request_t.optional). opt_ok holds one bit per row of
 * the driver's table (bit i: row i), set for the optional reads that have
 * answered on this link; SPK_OPT_ALL treats every one as answered. A row is
 * available when it is not an optional read, or one that answered; a write
 * row when its confirming read is available.
 */
#define SPK_OPT_ALL     0xFFFFFFFFu
#define SPK_ROWS_MAX    32u   /* rows an opt_ok mask covers; later rows count as answered */

/* The index of rq in d's table, or -1. */
int spk_link_row_index(const spk_driver_t *d, const spk_request_t *rq);

bool spk_link_available(const spk_driver_t *d, const spk_request_t *rq, uint32_t opt_ok);

/* spk_link_caps() of the available rows. */
void spk_link_caps_avail(const spk_driver_t *d, uint32_t opt_ok, uint32_t *supported, uint32_t *settable);

/* spk_link_write_row() when that row is available, else NULL. */
const spk_request_t *spk_link_write_row_avail(const spk_driver_t *d, spk_cap_t cap, uint32_t opt_ok);

/* The optional reads of one link: sent once each, answered or not. Zeroed when a link opens. */
typedef struct {
    uint32_t tried;
    uint32_t ok;
} spk_opt_t;

typedef enum {
    SPK_OPT_SEND,        /* an ordinary read, or an optional read already answered: send it */
    SPK_OPT_FIRST,       /* an optional read not yet tried on this link: send it, then spk_opt_record() */
    SPK_OPT_SKIP,        /* an optional read that did not answer on this link: do not send it again */
} spk_opt_step_t;

spk_opt_step_t spk_opt_step(const spk_driver_t *d, const spk_request_t *rq, const spk_opt_t *o);

/* Record the first try of rq: answered when a reply came and decoded into the state. */
void spk_opt_record(const spk_driver_t *d, const spk_request_t *rq, spk_opt_t *o, bool answered);

#endif /* SPK_LINK_H */
