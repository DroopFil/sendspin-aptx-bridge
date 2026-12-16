/*
 * Pieces of the Sendspin library's log lines that the time-sync counters
 * count (ss_sync_track.c recognises them, ss_sync.c taps the log).
 *
 * The library reports an unanswered time message and a loss of sync only
 * as warning lines, so the counters recognise them by their tag and a piece
 * of the format string. tools/ci/check-logtap-strings.sh reads this file
 * and fails when a tag, a string or its log macro is gone from the library
 * version the build fetched, because the counters would then stay at zero
 * without notice. Keep one #define per line in this form.
 *
 * The unanswered line's piece is its whole format: the tap reads the
 * message's index and the burst's size from its two arguments, so a change
 * of the arguments must fail the check as well.
 */

#ifndef SS_LOGTAP_STRINGS_H
#define SS_LOGTAP_STRINGS_H

/* Tags of the counted lines; each is the TAG constant of the file named. */
#define SS_LOGTAP_TAG_BURST      "sendspin.time_burst"             /* tag: src/time_burst.cpp */
#define SS_LOGTAP_TAG_SYNC       "sendspin.sync_task"              /* tag: src/sync_task.cpp */

/* A time message of a burst got no reply before its deadline (once per message). */
#define SS_LOGTAP_STR_UNANSWERED "Time message %u/%u got no reply" /* check: SS_LOGW src/time_burst.cpp */
/* Playback lost its alignment to the server clock (once per loss). */
#define SS_LOGTAP_STR_LOST_SYNC  "Lost sync ("                     /* check: SS_LOGW src/sync_task.cpp */

#endif /* SS_LOGTAP_STRINGS_H */
