/*
 * The audio buffer the Sendspin client asks for when the setting
 * sendspin_buf is 0 (header only, host tested).
 *
 * The buffer is what the server may send ahead of the playing position.
 * At the library's default it holds well under two seconds of a high-rate
 * stream; on a radio shared with Bluetooth the network delivers in bursts
 * with pauses of that order, and every pause longer than what is held is
 * heard. So when the client offers a rate above 48 kHz it asks for a
 * larger buffer, the largest first. Its ring is one block of external RAM
 * and may not fit (other users, the bank-switching reserve, a split
 * region): each start that fails moves one step down, to the library's
 * default at the end, and the step is kept until the next reboot so that
 * later restarts do not fail again first.
 */

#pragma once

#include <stdint.h>

#define SS_BUF_AUTO_STEPS 2

/* KiB for the given highest offered rate and step (failed starts so far);
 * 0: the library's default. */
static inline uint32_t ss_buf_auto_kb(uint32_t top_rate_hz, unsigned step)
{
    static const uint16_t kb[SS_BUF_AUTO_STEPS] = { 2048, 1536 };
    if (top_rate_hz <= 48000u || step >= SS_BUF_AUTO_STEPS) {
        return 0;
    }
    return kb[step];
}
