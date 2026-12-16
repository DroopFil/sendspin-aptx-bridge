/*
 * Pure parts of the network console (components/netcon), without ESP-IDF,
 * built by the firmware and by the host tests (test/host/netcon):
 *
 *   nc_line   assembles received bytes into command lines: CR, LF and CRLF
 *             end a line, telnet negotiation is skipped, backspace edits,
 *             an over-long line is reported once and discarded.
 *   nc_ring   byte ring for the log lines on their way to the client: one
 *             producer (the console output hook), one consumer (the
 *             network task), no lock. A line that does not fit is dropped
 *             whole and counted; when the reader has emptied the ring it
 *             gets one line that says how many were dropped.
 *   nc_tap    cuts the console output stream into lines, applies the log
 *             filter and puts the lines that pass into the ring.
 *
 * The storage of all three is supplied by the caller (external RAM in the
 * firmware); the structures themselves are small control blocks.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Line assembler ----------------------------------------------------- */

typedef enum {
    NC_LINE_NONE = 0,   /* byte consumed, no line yet */
    NC_LINE_READY,      /* a line ended: nc_line_text() until the next feed */
    NC_LINE_TOO_LONG,   /* a line ended that did not fit; it was discarded */
} nc_line_ev_t;

typedef struct {
    char *buf;          /* cap bytes; the text is NUL-terminated */
    size_t cap;
    size_t len;
    size_t out_len;     /* length of the line last returned as READY */
    uint8_t telnet;     /* telnet parser state */
    bool after_cr;      /* the previous byte ended a line with CR */
    bool overflow;      /* the current line is longer than cap - 1 */
} nc_line_t;

/* buf holds cap bytes (cap >= 2); the longest line is cap - 1 bytes. */
void nc_line_init(nc_line_t *l, char *buf, size_t cap);
/* Feeds one received byte. */
nc_line_ev_t nc_line_feed(nc_line_t *l, uint8_t c);
/* The line after NC_LINE_READY; valid until the next nc_line_feed(). */
const char *nc_line_text(const nc_line_t *l);

/* ---- Ring --------------------------------------------------------------- */

/* Longest text nc_ring_read() writes for the dropped-lines notice. */
#define NC_RING_NOTE_MAX 80

typedef struct {
    char *buf;
    uint32_t size;          /* a power of two */
    uint32_t head;          /* written by the producer only (free-running) */
    uint32_t tail;          /* written by the consumer only (free-running) */
    uint32_t dropped;       /* lines dropped, producer only */
    uint32_t reported;      /* drops already reported, consumer only */
} nc_ring_t;

/* size must be a power of two of at least 64; false otherwise. */
bool nc_ring_init(nc_ring_t *r, char *storage, uint32_t size);
/* Producer: puts len bytes (one line) whole, or drops and counts it. */
bool nc_ring_put(nc_ring_t *r, const char *data, size_t len);
/* Producer: counts a line dropped without trying to put it. */
void nc_ring_count_drop(nc_ring_t *r);
/*
 * Consumer: copies up to max bytes out. When the ring is empty and lines
 * were dropped since the last notice, writes one notice line instead
 * ("W netcon: N log lines dropped (client too slow)\n") if max holds
 * NC_RING_NOTE_MAX bytes. Returns the bytes written, 0 when there is
 * nothing.
 */
size_t nc_ring_read(nc_ring_t *r, char *out, size_t max);
/* Consumer: discards what is buffered and the pending notice. */
void nc_ring_discard(nc_ring_t *r);
/* Bytes buffered (either side; a snapshot). */
uint32_t nc_ring_used(const nc_ring_t *r);
/* Lines dropped since start (either side; a snapshot). */
uint32_t nc_ring_dropped(const nc_ring_t *r);

/* ---- Log filter and tap ------------------------------------------------- */

typedef enum {
    NC_LOG_AUTO = 0,    /* everything while idle, the summary while a stream plays */
    NC_LOG_ALL,         /* everything */
    NC_LOG_SUMMARY,     /* warnings, errors and the periodic summary lines */
    NC_LOG_OFF,         /* no log lines (command output still goes out) */
} nc_log_mode_t;

/* "auto", "all", "summary", "off"; false for anything else. */
bool nc_log_mode_parse(const char *s, nc_log_mode_t *out);
const char *nc_log_mode_name(nc_log_mode_t m);

/*
 * Whether one console output line (with or without its newline) is
 * forwarded. The summary keeps lines of level W or E and the periodic
 * statistics lines of the bridge (message starting with STATS, LATE, BT,
 * SS, CX, CXD, CXT, CXE, TASKS, STACKS or DIAG followed by a space); a
 * colour escape at the start of a line is skipped.
 */
bool nc_log_pass(const char *line, size_t len, nc_log_mode_t mode, bool streaming);

typedef struct {
    char *buf;          /* cap bytes: the line being assembled */
    size_t cap;
    size_t len;
    bool cont;          /* the current line was already cut once */
    bool cont_pass;     /* filter decision for its continuation */
} nc_tap_t;

/* buf holds cap bytes (cap >= 16); longer lines go out in pieces. */
void nc_tap_init(nc_tap_t *t, char *buf, size_t cap);
/* Cuts data into lines; each complete line that passes the filter goes
 * into the ring (each line one put; dropped whole when it does not fit). */
void nc_tap_feed(nc_tap_t *t, const char *data, size_t n, nc_ring_t *r, nc_log_mode_t mode, bool streaming);

/*
 * Copies text into out (capacity max), turning every LF that is not
 * preceded by CR into CRLF. *used receives how many input bytes were
 * consumed (the copy stops before a byte that does not fit). Returns the
 * bytes written. prev_cr carries whether the last byte of the previous call
 * was a CR; it may be NULL.
 */
size_t nc_crlf(const char *in, size_t n, char *out, size_t max, size_t *used, bool *prev_cr);

#ifdef __cplusplus
}
#endif
