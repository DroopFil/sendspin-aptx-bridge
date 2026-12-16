/*
 * Size and place of the stream task's PCM buffer (header only, host
 * tested).
 *
 * The PCM buffer is working memory of the encoder and belongs in internal
 * RAM: in external RAM every packet costs noticeably more processor time.
 * It holds one packet. A codec with levels (LDAC) packs more PCM frames
 * into a packet at a lower level, so a buffer sized for the level in force
 * at the start may have to grow while the stream runs, when the link drops
 * to a lower level. With the Bluetooth link and a stream running, the free
 * internal heap sits near a steady value, so a growth rule that demands a
 * fixed amount of free heap above that value refuses every growth and
 * sends the buffer to external RAM for the rest of the stream.
 *
 * The rules here: at the start of a stream the buffer is sized for the
 * packet of the next lower level as well (the usual first step down packs
 * half again as many frames, so one and a half packets of the level in
 * force, at most the largest packet any level the link can carry needs)
 * when that still leaves the reserve free; otherwise for the level in
 * force. Sizing for the lowest level at once would hold
 * internal RAM the stream rarely uses. The buffer, at the start as on a
 * growth, is placed in internal RAM when one block of its size exists and
 * the reserve stays free after it; only a real shortage sends it to
 * external RAM.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>

/* Internal heap left to the radio stacks after the PCM buffer is placed. */
#define BT_PCM_INT_RESERVE (20 * 1024)

/*
 * Whether a PCM buffer of need octets goes to internal RAM. free_int and
 * largest_int are the free internal heap and its largest block, measured
 * with the old buffer already given back.
 */
static inline bool bt_pcm_fits_internal(size_t need, size_t free_int, size_t largest_int, size_t reserve)
{
    return need > 0 && largest_int >= need && free_int >= need && free_int - need >= reserve;
}

/*
 * Octets to allocate at the start of a stream: room for one level down
 * (in_force and a half, at most max_all, the largest packet of any level
 * the link can carry) when it fits internal RAM with the reserve kept,
 * otherwise the packet of the level in force (in_force).
 */
static inline size_t bt_pcm_start_bytes(size_t in_force, size_t max_all, size_t free_int, size_t largest_int,
                                        size_t reserve)
{
    size_t want = in_force + in_force / 2;
    if (want > max_all) {
        want = max_all;
    }
    if (want > in_force && bt_pcm_fits_internal(want, free_int, largest_int, reserve)) {
        return want;
    }
    return in_force;
}
