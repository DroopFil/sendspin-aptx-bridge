/*
 * The sync task's windowed hand-off of FLAC chunks (ss_sync_window.h), as
 * sync_override/sync_task.cpp calls it (CONFIG_SENDSPIN_PLAYER_SYNC_OVERRIDE):
 * one chunk at a time, on the sync task. The chunk's ring item stays out
 * until the chunk is handed over or dropped; the hand-off gives it back
 * through the function the sync task passes.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace ss_sync_bridge {

using ReturnFn = void (*)(void *owner, void *item);
using SinkFn = size_t (*)(void *ctx, const uint8_t *data, size_t len);

/* Takes the FLAC chunk data[0, len) of ring item `item`: true when it will
 * be decoded window by window (the item then stays out until given back
 * through ret). False: decode it as the library does. */
bool take(void *item, const uint8_t *data, size_t len, uint32_t frame_bytes, uint32_t channels,
          uint32_t max_frames, ReturnFn ret, void *owner);

/* A chunk is taken and not yet handed over. */
bool active();

/* The item is the taken chunk's. */
bool holds(const void *item);

/* Octets of the taken chunk still to hand over (0 when none is taken). */
size_t available();

/* The sync decisions on the taken chunk (see ss_win::Chunk). */
void drop_front(size_t bytes);
int32_t soft_drop();
int32_t soft_insert();

/* Hands over what the sink takes; returns the octets taken. */
size_t emit(SinkFn sink, void *sink_ctx);

/* Drops what is left of the taken chunk and gives its item back. */
void end();

/* Frees the staging buffer (between streams). */
void release_storage();

/* Run-time switch (on by default) and status. */
void set_enabled(bool on);
bool enabled();
void status(char *buf, size_t len);

}  // namespace ss_sync_bridge
