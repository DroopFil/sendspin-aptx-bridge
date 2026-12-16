/*
 * Pieces of the Bluetooth stack's log lines that bt_logtap.c counts.
 *
 * The stack reports these events only as log lines, so the tap recognises
 * them by a piece of the format string. Each line names the trace macro
 * that prints it and the file under components/bt of ESP-IDF;
 * tools/ci/check-logtap-strings.sh reads this file and fails when a string
 * or its macro is gone from the pinned tree, because the counter would then
 * stay at zero without notice. Keep one #define per line in this form.
 */

#ifndef BT_LOGTAP_STRINGS_H
#define BT_LOGTAP_STRINGS_H

/* L2CAP: a packet is held back because the channel is congested (once per packet). */
#define BT_LOGTAP_STR_CONG       "l2cab is_cong_cback_context"  /* check: L2CAP_TRACE_ERROR host/bluedroid/stack/l2cap/l2c_link.c */
/* External codec source: the stack's audio transmit queue was full when a packet was sent. */
#define BT_LOGTAP_STR_TXQ        "audio tx queue overflow"      /* check: APPL_TRACE_WARNING host/bluedroid/btc/profile/std/a2dp/btc_a2dp_source_ext_codec.c */
/* Media packets dropped by the audio call-out or by AVDTP while congested. */
#define BT_LOGTAP_STR_DROP_CO    "bta_av_co_audio_drop"         /* check: APPL_TRACE_ERROR host/bluedroid/btc/profile/std/a2dp/bta_av_co.c */
#define BT_LOGTAP_STR_DROP_AVDT  "Dropped media packet"         /* check: AVDT_TRACE_WARNING host/bluedroid/stack/avdt/avdt_scb_act.c */

#endif /* BT_LOGTAP_STRINGS_H */
