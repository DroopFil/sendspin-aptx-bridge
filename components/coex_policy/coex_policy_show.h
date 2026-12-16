/*
 * Text of the coexistence policy's glue core, for its readers only: the
 * console handler, the status field and the statistics printer in
 * coex_policy.c, and the host tests. Each function formats numbers the core
 * handed over (a note, a snapshot, the details of the decision in force)
 * into the caller's buffer; nothing here holds text or touches the core's
 * state, so a reader formats after it has released the policy's lock.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "coex_policy_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* "HQ", "SQ", "Q0", "Q1", "MQ"; "-" otherwise. */
const char *cxg_level_name(uint8_t level);

/* "install:busy", "check:getters", "behaviour:bt", "watch:stream", "libs";
 * "" for none. */
size_t cxg_guard_text(const cxg_guard_t *gd, char *buf, size_t len);

/* The log line of a note, and whether it is a warning. */
size_t cxg_note_text(const cxg_note_t *n, char *buf, size_t len);
bool cxg_note_warn(const cxg_note_t *n);

/* Why `coex hold` was refused: s is the snapshot after the refusal, level
 * the level asked for. */
size_t cxg_hold_text(cxg_hold_res_t r, const cxg_snap_t *s, uint8_t level, char *buf, size_t len);

/* "window/3/12 ldac=HQ", "stock ldac=SQ(wifi)", "off(guard:libs)". */
size_t cxg_status_text(const cxg_snap_t *s, char *buf, size_t len);

/* The CX line without "CX ". */
size_t cxg_cx_text(const cxg_snap_t *s, char *buf, size_t len);

/* Candidates of the level in force, one per call: i = 0..CXP_N_MAX-1;
 * returns 0 past the last. "cand <level> N=...". */
size_t cxg_cand_line(const cxg_detail_t *d, unsigned i, char *buf, size_t len);
/*
 * The levels the decision in force refused: from the best one the setting
 * and the link allow down to the one above the level in force, each
 * evaluated with the inputs the decision was taken with. count: how many
 * (0 at the best level, without a stream or levels); for k < count the
 * level's line ("level HQ none(wifi) need=84 r=1977 g=1.5 tf=6.9 c=221")
 * with cand = -1, its candidates with cand = 0..CXP_N_MAX-1. The line of
 * the level in force: cxg_level_line with k = count.
 */
unsigned cxg_refused_levels(const cxg_detail_t *d);
size_t cxg_level_line(const cxg_detail_t *d, unsigned k, int cand, char *buf, size_t len);
/* The record of the sink of the stream. */
size_t cxg_record_line(const cxg_detail_t *d, char *buf, size_t len);

#ifdef __cplusplus
}
#endif
