/*
 * Whether the sender keeps holding a packet the stack's full queue refused
 * (header only, host tested).
 *
 * The sender holds a refused packet and offers it again when the stack
 * takes one from its queue, so a short deficit loses nothing. The hold
 * must also end on a stop request or a refusal, not only when the sender's
 * own queue reaches the wait depth: a peer that stops acknowledging
 * without a disconnect (a dead battery, out of range) keeps the stack's
 * queue full until the link times out, and once the stream task stops
 * queueing, the depth is never reached. The sender would then hold the
 * last packet indefinitely and never reach the end marker the stopping
 * stream task waits for, so the stream task would not stop and the next
 * stream would find it still in the old one.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * After a refused offer: true to hold the packet and offer it again later.
 * queued: packets in the sender's queue; depth: the wait depth; refused:
 * the stack has no started stream; stop: the stream task was asked to
 * stop.
 */
static inline bool bt_tx_keep_holding(uint32_t queued, uint32_t depth, bool refused, bool stop)
{
    return !refused && !stop && queued < depth;
}
