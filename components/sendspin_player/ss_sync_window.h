/*
 * Windowed hand-off of a decoded audio chunk, for the sync task of
 * sync_override/sync_task.cpp (CONFIG_SENDSPIN_PLAYER_SYNC_OVERRIDE).
 *
 * The library's sync task decodes each chunk whole into its decode buffer,
 * makes its timing decision on that buffer (drop a late prefix, insert
 * silence in front, or move by one frame: drop the first frame blended into
 * the second, or insert a frame blended from the last two) and then hands
 * the buffer to the sink. A FLAC chunk at a large block size makes that
 * buffer larger than the processor's cache, so every decoded byte goes out
 * to external RAM and back.
 *
 * Here the chunk is not decoded up front. Its length is read from the frame
 * header, the decisions are recorded against frame positions, and the
 * frames are decoded one window at a time into a small internal staging
 * buffer while they are handed to the sink, the recorded decisions applied
 * as each window passes: the sink receives the same bytes in the same order.
 * The blends use the library's own sample conversion.
 *
 * One chunk at a time, on the sync task only.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace ss_win {

/* Where the frames come from: a decoder of one coded frame at a time. */
struct Source {
    /* Starts the coded frame at in[0, len): its frame count. False: not taken. */
    bool (*begin)(void *ctx, const uint8_t *in, size_t len, uint32_t *frames);
    /* The next window of the frame, packed as the library packs it, into
     * out; its frame count, 0 at the end. False: the frame is malformed. */
    bool (*next)(void *ctx, uint8_t *out, uint32_t *frames);
    /* After the last window: the octets the frame took. False: malformed. */
    bool (*end)(void *ctx, size_t *consumed);
    /* Frames per window at most. */
    uint32_t window;
    void *ctx;
};

/* Writes octets to the sink; returns those it took (a short count: the sink is full). */
using SinkFn = size_t (*)(void *ctx, const uint8_t *data, size_t len);

class Chunk {
public:
    /* staging: (window + 1) * frame_bytes octets, internal RAM. */
    Chunk(uint8_t *staging, size_t staging_bytes) : st_(staging), st_cap_(staging_bytes) {}

    /* Takes the chunk in[0, len) (the caller keeps it in place until
     * reset()) when its first coded frame starts and holds at most
     * max_frames frames. False: not taken. */
    bool begin(const Source &src, const uint8_t *in, size_t len, uint32_t frame_bytes, uint32_t channels,
               uint32_t max_frames);

    bool active() const { return active_; }

    /* The library's decode_buffer.available(): octets still to hand over. */
    size_t available() const;

    /* decode_buffer.decrease_buffer_length() from the front, before any hand-over. */
    void drop_front(size_t bytes);

    /* soft_sync_drop_frame() / soft_sync_insert_frame(): +-1 frame, or 0 when too short. */
    int32_t soft_drop();
    int32_t soft_insert();

    /* Hands over what the sink takes; returns the octets it took. */
    size_t emit(SinkFn sink, void *sink_ctx);

    /* Ends the chunk (all handed over, or dropped); safe when not active. */
    void reset();

    /* Coded frames that failed after the chunk was taken (their audio from that point is lost). */
    uint32_t failures() const { return failures_; }

    /* The chunk held more than one coded frame. Its length counted only the
     * first until that one was decoded, so the decisions made before then
     * saw a shorter chunk than the library would have. */
    bool multi() const { return multi_; }

private:
    bool fill();
    void fail();
    void blend(const uint8_t *a, const uint8_t *b, uint8_t *out) const;

    uint8_t *st_;
    size_t st_cap_;
    Source src_{};
    const uint8_t *in_ = nullptr;
    size_t len_ = 0;
    size_t pos_ = 0;            // input octets of the coded frames already finished
    uint32_t fb_ = 0;           // octets per frame
    uint32_t ch_ = 0;           // channels
    bool active_ = false;
    bool done_ = false;         // every frame decoded (or the rest lost)
    size_t rem_ = 0;            // octets still to hand over
    uint32_t known_ = 0;        // frames of the coded frames started so far
    uint32_t max_ = 0;          // frames the chunk may hold
    bool multi_ = false;
    uint32_t decoded_ = 0;      // frames decoded so far
    uint32_t front_ = 0;        // first frame still to hand over
    bool blend_drop_ = false;   // frame blend_at_ + 1 := blend(F[blend_at_], F[blend_at_ + 1])
    uint32_t blend_at_ = 0;
    bool insert_ = false;       // blend(F[N-2], F[N-1]) between the last two frames
    bool emitting_ = false;     // a hand-over has started: no more decisions
    uint8_t prev_[8] = {};      // the last decoded frame of the previous window
    size_t st_off_ = 0;         // staged octets: [st_off_, st_end_)
    size_t st_end_ = 0;
    uint32_t failures_ = 0;
};

}  // namespace ss_win
