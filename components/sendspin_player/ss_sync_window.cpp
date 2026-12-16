/*
 * Windowed hand-off of a decoded audio chunk; see ss_sync_window.h.
 */

#include "ss_sync_window.h"

#include <cstring>

#include "audio_utils.h"  // sendspin-cpp's sample conversion, as its soft sync uses it

namespace ss_win {

bool Chunk::begin(const Source &src, const uint8_t *in, size_t len, uint32_t frame_bytes, uint32_t channels,
                  uint32_t max_frames)
{
    reset();
    if (frame_bytes == 0 || frame_bytes > sizeof(prev_) || channels == 0 || frame_bytes % channels != 0 ||
        (size_t)(src.window + 1u) * frame_bytes > st_cap_) {
        return false;
    }
    uint32_t frames = 0;
    if (!src.begin(src.ctx, in, len, &frames) || frames == 0 || frames > max_frames) {
        return false;
    }
    src_ = src;
    in_ = in;
    len_ = len;
    fb_ = frame_bytes;
    ch_ = channels;
    known_ = frames;
    max_ = max_frames;
    rem_ = (size_t)frames * frame_bytes;
    active_ = true;
    return true;
}

size_t Chunk::available() const
{
    return active_ ? rem_ : 0;
}

void Chunk::drop_front(size_t bytes)
{
    if (!active_ || emitting_ || bytes == 0) {
        return;
    }
    if (bytes > rem_) {
        bytes = rem_;
    }
    front_ += (uint32_t)(bytes / fb_);
    rem_ -= bytes;
}

int32_t Chunk::soft_drop()
{
    if (!active_ || emitting_ || rem_ < 2u * fb_ || blend_drop_ || insert_) {
        return 0;
    }
    blend_drop_ = true;
    blend_at_ = front_;
    front_++;
    rem_ -= fb_;
    return -1;
}

int32_t Chunk::soft_insert()
{
    if (!active_ || emitting_ || rem_ < 2u * fb_ || blend_drop_ || insert_) {
        return 0;
    }
    insert_ = true;
    rem_ += fb_;
    return 1;
}

void Chunk::blend(const uint8_t *a, const uint8_t *b, uint8_t *out) const
{
    const uint32_t bps = fb_ / ch_;
    for (uint32_t c = 0; c < ch_; c++) {
        const size_t off = (size_t)c * bps;
        const int32_t sa = sendspin::unpack_audio_sample_to_q31(a + off, bps);
        const int32_t sb = sendspin::unpack_audio_sample_to_q31(b + off, bps);
        sendspin::pack_q31_as_audio_sample(sa / 2 + sb / 2, out + off, bps);
    }
}

void Chunk::fail()
{
    failures_++;
    done_ = true;
    rem_ = 0;
}

bool Chunk::fill()
{
    while (!done_) {
        uint32_t n = 0;
        if (!src_.next(src_.ctx, st_, &n) || n == 0) {
            fail();
            break;
        }
        const uint32_t a = decoded_;
        decoded_ += n;
        bool last = false;
        if (decoded_ >= known_) {
            size_t used = 0;
            if (!src_.end(src_.ctx, &used)) {
                fail();
                break;
            }
            pos_ += used;
            if (pos_ < len_) {
                // A chunk of several coded frames: the next one starts before this window is
                // handed over, so that the octets left never read 0 between the two.
                multi_ = true;
                uint32_t m = 0;
                if (!src_.begin(src_.ctx, in_ + pos_, len_ - pos_, &m) || m > max_ - known_) {
                    fail();
                    break;
                }
                known_ += m;
                rem_ += (size_t)m * fb_;
            } else {
                last = true;
            }
        }
        // The window's last frame as decoded, for a blend with the next window's first.
        uint8_t keep[sizeof(prev_)];
        memcpy(keep, st_ + (size_t)(n - 1u) * fb_, fb_);
        if (blend_drop_ && blend_at_ + 1u >= a && blend_at_ + 1u < a + n) {
            uint8_t *second = st_ + (size_t)(blend_at_ + 1u - a) * fb_;
            const uint8_t *first = blend_at_ >= a ? st_ + (size_t)(blend_at_ - a) * fb_ : prev_;
            blend(first, second, second);
        }
        uint32_t count = n;
        if (insert_ && last) {
            // the last frame moves one on; the frame before it is blended from the two
            uint8_t *lastf = st_ + (size_t)(n - 1u) * fb_;
            const uint8_t *second_last = n >= 2u ? lastf - fb_ : prev_;
            memcpy(lastf + fb_, lastf, fb_);
            blend(second_last, lastf + fb_, lastf);
            count++;
        }
        memcpy(prev_, keep, fb_);
        if (last) {
            done_ = true;
        }
        const uint32_t skip = front_ > a ? (front_ - a < n ? front_ - a : n) : 0u;
        st_off_ = (size_t)skip * fb_;
        st_end_ = (size_t)count * fb_;
        if (st_off_ < st_end_) {
            return true;
        }
    }
    st_off_ = st_end_ = 0;
    return false;
}

size_t Chunk::emit(SinkFn sink, void *sink_ctx)
{
    if (!active_) {
        return 0;
    }
    emitting_ = true;
    size_t total = 0;
    while (rem_ > 0) {
        if (st_off_ == st_end_ && !fill()) {
            rem_ = 0;  // the frames were lost, or the count was off: nothing more to hand over
            break;
        }
        const size_t len = st_end_ - st_off_ < rem_ ? st_end_ - st_off_ : rem_;
        const size_t took = sink(sink_ctx, st_ + st_off_, len);
        st_off_ += took;
        rem_ -= took;
        total += took;
        if (took < len) {
            break;
        }
    }
    return total;
}

void Chunk::reset()
{
    src_ = Source{};
    in_ = nullptr;
    len_ = pos_ = 0;
    fb_ = ch_ = 0;
    active_ = done_ = false;
    known_ = decoded_ = front_ = max_ = 0;
    multi_ = false;
    blend_drop_ = insert_ = emitting_ = false;
    blend_at_ = 0;
    rem_ = 0;
    st_off_ = st_end_ = 0;
}

}  // namespace ss_win
