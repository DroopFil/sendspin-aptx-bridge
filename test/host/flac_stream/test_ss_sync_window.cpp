/*
 * The windowed hand-off of components/sendspin_player/ss_sync_window.cpp
 * against the library's sync task: the same FLAC chunks, the same timing
 * decisions and the same sink, once as sendspin-cpp does it (the whole
 * chunk decoded into a buffer with a spare frame, its decode buffer
 * operations and soft-sync functions copied here verbatim) and once window
 * by window. The octets the sink receives, the octets left after each
 * decision, and the soft-sync results must be the same.
 *
 * Decisions per chunk, as handle_synchronize_audio() makes them: any number
 * of hard drops of a late prefix (each after a round of silence, as after
 * an underrun), then at most one soft drop or soft insert. The sink takes
 * a random amount per transfer, sometimes nothing, sometimes part of a
 * frame; some chunks are abandoned part way (stream clear).
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "audio_utils.h"
#include "flac_stream.h"
#include "micro_flac/flac_decoder.h"
#include "micro_flac/flac_encoder.h"
#include "ss_sync_window.h"

using sendspin::pack_q31_as_audio_sample;
using sendspin::unpack_audio_sample_to_q31;

static int g_fail;

#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            std::fprintf(stderr, __VA_ARGS__);                                                                         \
            std::fprintf(stderr, "\n");                                                                                \
            g_fail++;                                                                                                  \
            return false;                                                                                              \
        }                                                                                                              \
    } while (0)

static uint64_t g_rng = 88172645463325252ULL;
static uint64_t rnd(uint64_t n)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return n ? g_rng % n : 0;
}

/* --- the stream --------------------------------------------------------------------------- */

struct Stream {
    std::vector<uint8_t> data;
    std::vector<size_t> frame_at;  // start of each frame, and the end
    flac_stream_format_t fmt{};
    uint32_t fb = 0;
};

static bool make_stream(Stream &s, unsigned ch, unsigned bits, uint32_t block, size_t frames)
{
    std::vector<uint8_t> packed;
    const unsigned bytes = (bits + 7) / 8;
    const unsigned sh = bits % 8 ? 8 - bits % 8 : 0;
    const double maxv = static_cast<double>((1LL << (bits - 1)) - 1);
    for (size_t i = 0; i < frames; i++) {
        for (unsigned c = 0; c < ch; c++) {
            double t = static_cast<double>(i);
            double v = 0.45 * std::sin(t * (0.011 + 0.003 * c)) + 0.3 * std::sin(t * 0.093) * std::sin(t * 0.0007) +
                       0.1 * (static_cast<double>(rnd(20001)) / 20000.0 - 0.5);
            uint32_t u = static_cast<uint32_t>(static_cast<int32_t>(v * maxv)) << sh;
            for (unsigned b = 0; b < bytes; b++) {
                packed.push_back(static_cast<uint8_t>(u >> (8 * b)));
            }
        }
    }
    micro_flac::PcmFormat pf(48000, ch, bits);
    micro_flac::FLACEncoderOptions o;
    o.block_size = block;
    o.lpc = true;
    o.max_lpc_order = 8;
    o.max_rice_partition_order = 4;
    micro_flac::FLACEncoder enc(pf, o);
    std::vector<uint8_t> out(enc.get_max_output_bytes() + 64);
    size_t w = 0;
    if (enc.write_header(out.data(), out.size(), w) != micro_flac::FLAC_ENCODER_SUCCESS) {
        return false;
    }
    s.data.assign(out.begin(), out.begin() + static_cast<long>(w));
    size_t at = 0;
    const size_t blk = enc.get_input_block_bytes();
    while (packed.size() - at >= blk) {
        size_t c = 0;
        w = 0;
        if (enc.encode(packed.data() + at, packed.size() - at, out.data(), out.size(), c, w) !=
            micro_flac::FLAC_ENCODER_SUCCESS) {
            return false;
        }
        at += c;
        s.data.insert(s.data.end(), out.begin(), out.begin() + static_cast<long>(w));
    }
    w = 0;
    if (enc.finish(packed.data() + at, packed.size() - at, out.data(), out.size(), w) !=
        micro_flac::FLAC_ENCODER_SUCCESS) {
        return false;
    }
    s.data.insert(s.data.end(), out.begin(), out.begin() + static_cast<long>(w));

    micro_flac::FLACDecoder lib;
    size_t consumed = 0, samples = 0;
    if (lib.decode(s.data.data(), s.data.size(), static_cast<uint8_t *>(nullptr), 0, consumed, samples) !=
        micro_flac::FLAC_DECODER_HEADER_READY) {
        return false;
    }
    const auto &si = lib.get_stream_info();
    s.fmt.sample_rate = si.sample_rate();
    s.fmt.channels = si.num_channels();
    s.fmt.bits_per_sample = si.bits_per_sample();
    s.fmt.max_block_size = si.max_block_size();
    s.fb = ch * bytes;
    // frame boundaries, with the library
    std::vector<uint8_t> o2(static_cast<size_t>(s.fmt.max_block_size) * s.fb);
    size_t pos = consumed;
    while (pos < s.data.size()) {
        size_t c = 0, n = 0;
        if (lib.decode(s.data.data() + pos, s.data.size() - pos, o2.data(), o2.size(), c, n) !=
            micro_flac::FLAC_DECODER_SUCCESS) {
            break;
        }
        s.frame_at.push_back(pos);
        pos += c;
    }
    s.frame_at.push_back(pos);
    return s.frame_at.size() > 3;
}

/* --- the library's side ------------------------------------------------------------------- */

/* sendspin-cpp's TransferBuffer, the operations the sync task uses. */
struct RefBuffer {
    std::vector<uint8_t> buffer_;
    uint8_t *data_start_ = nullptr;
    size_t buffer_length_ = 0;
    uint8_t *get_buffer_start() { return data_start_; }
    uint8_t *get_buffer_end() { return data_start_ + buffer_length_; }
    size_t available() const { return buffer_length_; }
    size_t free() const
    {
        return buffer_.size() - buffer_length_ - static_cast<size_t>(data_start_ - buffer_.data());
    }
    void decrease_buffer_length(size_t bytes)
    {
        this->buffer_length_ -= bytes;
        if (this->buffer_length_ > 0) {
            this->data_start_ += bytes;
        } else {
            this->data_start_ = this->buffer_.data();
        }
    }
    void increase_buffer_length(size_t bytes) { this->buffer_length_ += bytes; }
};

struct RefContext {
    RefBuffer decode_buffer;
    uint32_t bytes_per_frame;
    uint32_t channels;
};

/* soft_sync_drop_frame() of sendspin-cpp 0.10.0, verbatim but for the context type. */
static int32_t soft_sync_drop_frame(RefContext &sync_context)
{
    const uint32_t num_channels = sync_context.channels;
    const uint32_t bytes_per_sample = sync_context.bytes_per_frame / num_channels;

    if (sync_context.decode_buffer.available() >= 2 * sync_context.bytes_per_frame) {
        uint8_t *first_frame = sync_context.decode_buffer.get_buffer_start();
        uint8_t *second_frame = first_frame + sync_context.bytes_per_frame;
        for (uint32_t chan = 0; chan < num_channels; ++chan) {
            const size_t chan_offset = static_cast<size_t>(chan) * static_cast<size_t>(bytes_per_sample);
            const int32_t first_sample = unpack_audio_sample_to_q31(first_frame + chan_offset, bytes_per_sample);
            const int32_t second_sample = unpack_audio_sample_to_q31(second_frame + chan_offset, bytes_per_sample);
            const int32_t blended_sample = first_sample / 2 + second_sample / 2;
            pack_q31_as_audio_sample(blended_sample, second_frame + chan_offset, bytes_per_sample);
        }

        sync_context.decode_buffer.decrease_buffer_length(sync_context.bytes_per_frame);
        return -1;
    }
    return 0;
}

/* soft_sync_insert_frame() of sendspin-cpp 0.10.0, verbatim but for the context type. */
static int32_t soft_sync_insert_frame(RefContext &sync_context)
{
    if ((sync_context.decode_buffer.available() < 2 * sync_context.bytes_per_frame) ||
        (sync_context.decode_buffer.free() < sync_context.bytes_per_frame)) {
        return 0;
    }

    const uint32_t num_channels = sync_context.channels;
    const uint32_t bytes_per_sample = sync_context.bytes_per_frame / num_channels;

    uint8_t *last_frame = sync_context.decode_buffer.get_buffer_end() - sync_context.bytes_per_frame;
    uint8_t *second_last_frame = last_frame - sync_context.bytes_per_frame;
    uint8_t *spare_frame = sync_context.decode_buffer.get_buffer_end();

    std::memcpy(spare_frame, last_frame, sync_context.bytes_per_frame);
    for (uint32_t chan = 0; chan < num_channels; ++chan) {
        const size_t chan_offset = static_cast<size_t>(chan) * static_cast<size_t>(bytes_per_sample);
        const int32_t second_last_sample =
            unpack_audio_sample_to_q31(second_last_frame + chan_offset, bytes_per_sample);
        const int32_t last_sample = unpack_audio_sample_to_q31(last_frame + chan_offset, bytes_per_sample);
        const int32_t blended_sample = second_last_sample / 2 + last_sample / 2;
        pack_q31_as_audio_sample(blended_sample, last_frame + chan_offset, bytes_per_sample);
    }
    sync_context.decode_buffer.increase_buffer_length(sync_context.bytes_per_frame);
    return 1;
}

/* --- the windowed side -------------------------------------------------------------------- */

static bool src_begin(void *ctx, const uint8_t *in, size_t len, uint32_t *frames)
{
    return flac_stream_frame_begin(static_cast<flac_stream_t *>(ctx), in, len, frames) == FLAC_STREAM_OK;
}
static bool src_next(void *ctx, uint8_t *out, uint32_t *frames)
{
    return flac_stream_frame_next(static_cast<flac_stream_t *>(ctx), out, frames) == FLAC_STREAM_OK;
}
static bool src_end(void *ctx, size_t *consumed)
{
    return flac_stream_frame_end(static_cast<flac_stream_t *>(ctx), consumed) == FLAC_STREAM_OK;
}

/* A sink with room for `room` octets per transfer. */
struct Sink {
    std::vector<uint8_t> got;
    size_t room = 0;
};
static size_t sink_write(void *ctx, const uint8_t *data, size_t len)
{
    Sink *s = static_cast<Sink *>(ctx);
    const size_t n = len < s->room ? len : s->room;
    s->got.insert(s->got.end(), data, data + n);
    s->room -= n;
    return n;
}

/* --- one chunk both ways ------------------------------------------------------------------ */

struct Plan {
    std::vector<uint32_t> drops;  // hard drops, in frames (each after a round of silence)
    int soft = 0;                 // -1 soft drop, +1 soft insert
    std::vector<size_t> rooms;    // the sink's room per transfer
    int abort_after = -1;         // stream clear after this many transfers
};

struct Stats {
    size_t chunks = 0, drops = 0, softs = 0, aborts = 0, multi = 0, bytes = 0;
};

static bool run_chunk(const Stream &st, size_t first, size_t nframes, uint32_t window, const Plan &p, flac_stream_t *d,
                      std::vector<uint8_t> &staging, const char *name, Stats &stats)
{
    const uint8_t *in = st.data.data() + st.frame_at[first];
    const size_t len = st.frame_at[first + nframes] - st.frame_at[first];
    const uint32_t fb = st.fb;
    const uint32_t ch = st.fmt.channels;
    const bool multi = nframes > 1;

    // the library: the whole chunk into the buffer, with the spare frame past it
    RefContext ref{};
    ref.bytes_per_frame = fb;
    ref.channels = ch;
    {
        flac_stream_t rd{};
        flac_stream_config_t cfg = { 0, 0 };
        std::vector<uint64_t> scr(flac_stream_scratch_bytes_cfg(&st.fmt, &cfg) / 8 + 1);
        CHECK(flac_stream_open_cfg(&rd, &st.fmt, &cfg, scr.data(), scr.size() * 8, false), "%s: open", name);
        ref.decode_buffer.buffer_.assign(static_cast<size_t>(st.fmt.max_block_size) * nframes * fb + fb, 0xA5);
        ref.decode_buffer.data_start_ = ref.decode_buffer.buffer_.data();
        size_t pos = 0;
        while (pos < len) {
            size_t c = 0, n = 0;
            CHECK(flac_stream_decode(&rd, in + pos, len - pos, ref.decode_buffer.get_buffer_end(),
                                     ref.decode_buffer.free() - fb, &c, &n) == FLAC_STREAM_OK,
                  "%s: reference decode", name);
            ref.decode_buffer.increase_buffer_length(n / ch * fb);
            pos += c;
        }
    }

    ss_win::Chunk win(staging.data(), staging.size());
    const ss_win::Source src = { src_begin, src_next, src_end, window, d };
    const uint32_t max_frames = st.fmt.max_block_size * static_cast<uint32_t>(nframes);
    CHECK(win.begin(src, in, len, fb, ch, max_frames), "%s: begin refused", name);
    if (!multi) {
        CHECK(win.available() == ref.decode_buffer.available(), "%s: length %zu, library %zu", name,
              win.available(), ref.decode_buffer.available());
    }

    for (uint32_t k : p.drops) {
        const size_t late = static_cast<size_t>(k) * fb;
        size_t a1 = std::min(late, ref.decode_buffer.available());
        ref.decode_buffer.decrease_buffer_length(a1);
        size_t a2 = std::min(late, win.available());
        win.drop_front(a2);
        stats.drops++;
        if (!multi) {
            CHECK(a1 == a2 && win.available() == ref.decode_buffer.available(),
                  "%s: drop of %u frames: left %zu, library %zu", name, k, win.available(),
                  ref.decode_buffer.available());
        }
        if (ref.decode_buffer.available() == 0) {
            stats.chunks++;
            win.reset();
            return true;  // the whole chunk was late
        }
    }
    if (p.soft != 0) {
        const int32_t r1 = p.soft < 0 ? soft_sync_drop_frame(ref) : soft_sync_insert_frame(ref);
        const int32_t r2 = p.soft < 0 ? win.soft_drop() : win.soft_insert();
        CHECK(r1 == r2, "%s: soft sync %d: %d, library %d", name, p.soft, r2, r1);
        stats.softs++;
    }

    Sink s1, s2;
    size_t round = 0;
    while (ref.decode_buffer.available() > 0 || win.available() > 0) {
        if (p.abort_after >= 0 && round == static_cast<size_t>(p.abort_after)) {
            stats.aborts++;
            ref.decode_buffer.decrease_buffer_length(ref.decode_buffer.available());
            win.reset();
            break;
        }
        const size_t room = round < p.rooms.size() ? p.rooms[round] : SIZE_MAX;
        round++;
        s1.room = room;
        const size_t w1 = sink_write(&s1, ref.decode_buffer.get_buffer_start(), ref.decode_buffer.available());
        ref.decode_buffer.decrease_buffer_length(w1);
        s2.room = room;
        const size_t w2 = win.emit(sink_write, &s2);
        CHECK(w1 == w2, "%s: transfer %zu: took %zu, library %zu", name, round, w2, w1);
        CHECK(win.available() == ref.decode_buffer.available() || (multi && win.available() > 0),
              "%s: after transfer %zu: left %zu, library %zu", name, round, win.available(),
              ref.decode_buffer.available());
        CHECK(round < 100000, "%s: no progress", name);
    }
    CHECK(s1.got == s2.got,
          "%s: output differs (%zu vs %zu octets)", name, s2.got.size(), s1.got.size());
    CHECK(win.failures() == 0, "%s: decode failures", name);
    stats.multi += multi ? 1 : 0;
    stats.chunks++;
    stats.bytes += s1.got.size();
    win.reset();
    return true;
}

static Plan random_plan(uint32_t frames, uint32_t fb, bool multi, uint32_t first_frames)
{
    Plan p;
    const int kind = static_cast<int>(rnd(8));
    const uint32_t lim = multi ? first_frames : frames;
    if (kind == 1 || kind == 2 || kind == 3) {
        // late prefixes: one, or several after rounds of silence
        for (uint64_t n = 1 + rnd(kind == 3 ? 3 : 1); n > 0; n--) {
            uint32_t k;
            switch (rnd(6)) {
            case 0: k = 0; break;
            case 1: k = 1; break;
            case 2: k = lim - 1; break;
            case 3: k = multi ? lim - 1 : lim; break;
            case 4: k = multi ? lim - 2 : lim + 1 + static_cast<uint32_t>(rnd(100)); break;
            default: k = static_cast<uint32_t>(rnd(lim)); break;
            }
            p.drops.push_back(k);
        }
    }
    if (kind >= 4 && kind <= 6) {
        p.soft = rnd(2) ? 1 : -1;
        if (kind == 6) {
            // after a drop that leaves one, two or three frames
            p.drops.push_back(lim - 1 - static_cast<uint32_t>(rnd(3)));
        }
    }
    if (multi) {
        // the windowed path counts the first coded frame only until it is decoded: decisions
        // within it (a soft sync needs two of its frames left)
        uint32_t left = first_frames - (p.soft != 0 ? 2u : 1u);
        for (auto &k : p.drops) {
            k = std::min(k, left);
            left -= k;
        }
    }
    // the sink
    const int sk = static_cast<int>(rnd(4));
    for (int i = 0; i < 64; i++) {
        switch (sk) {
        case 0: p.rooms.push_back(SIZE_MAX); break;
        case 1: p.rooms.push_back(rnd(4) == 0 ? 0 : rnd(3 * fb * 300)); break;
        case 2: p.rooms.push_back(fb * (1 + rnd(512))); break;
        default: p.rooms.push_back(1 + rnd(fb * 7)); break;
        }
    }
    if (rnd(10) == 0) {
        p.abort_after = static_cast<int>(rnd(4));
    }
    return p;
}

static bool run_stream(unsigned ch, unsigned bits, uint32_t block, uint32_t window, size_t chunks, Stats &stats)
{
    char name[96];
    std::snprintf(name, sizeof(name), "ch%u bits%u block%u window%u", ch, bits, block, window);
    Stream st;
    if (!make_stream(st, ch, bits, block, static_cast<size_t>(block) * 40 + block / 3)) {
        std::fprintf(stderr, "%s: no stream\n", name);
        g_fail++;
        return false;
    }
    flac_stream_t d{};
    flac_stream_config_t cfg = { window, 0 };
    std::vector<uint64_t> scr(flac_stream_scratch_bytes_cfg(&st.fmt, &cfg) / 8 + 1);
    if (!flac_stream_open_cfg(&d, &st.fmt, &cfg, scr.data(), scr.size() * 8, false)) {
        std::fprintf(stderr, "%s: open\n", name);
        g_fail++;
        return false;
    }
    std::vector<uint8_t> staging(static_cast<size_t>(d.window + 1) * st.fb);
    const size_t nf = st.frame_at.size() - 1;
    for (size_t i = 0; i < chunks; i++) {
        const bool multi = rnd(6) == 0;
        size_t n = multi ? 2 + rnd(2) : 1;
        size_t first = rnd(nf - n + 1);
        uint32_t first_frames = 0;
        uint32_t frames = 0;
        {
            // frames of the chunk
            flac_stream_t td{};
            std::vector<uint64_t> s2(scr.size());
            flac_stream_open_cfg(&td, &st.fmt, &cfg, s2.data(), s2.size() * 8, false);
            const uint8_t *p = st.data.data() + st.frame_at[first];
            for (size_t k = 0; k < n; k++) {
                uint32_t m = 0;
                flac_stream_frame_begin(&td, p, st.frame_at[first + k + 1] - st.frame_at[first + k], &m);
                if (k == 0) {
                    first_frames = m;
                }
                frames += m;
                p += st.frame_at[first + k + 1] - st.frame_at[first + k];
            }
        }
        Plan p = random_plan(frames, st.fb, n > 1, first_frames);
        char cn[200];
        std::snprintf(cn, sizeof(cn), "%s chunk %zu (frame %zu, %zu coded)", name, i, first, n);
        if (!run_chunk(st, first, n, window, p, &d, staging, cn, stats)) {
            return false;
        }
    }
    return true;
}

int main()
{
    Stats stats;
    struct Case {
        unsigned ch, bits;
        uint32_t block, window;
        size_t chunks;
    };
    static const Case cases[] = {
        { 2, 24, 4096, 256, 300 }, { 2, 24, 8192, 256, 200 }, { 2, 24, 1024, 256, 400 },
        { 2, 24, 4096, 1, 40 },    { 2, 24, 4096, 7, 150 },   { 2, 24, 1152, 4096, 200 },
        { 2, 16, 4096, 256, 200 }, { 1, 24, 4096, 100, 200 }, { 2, 24, 16, 256, 300 },
        { 2, 24, 300, 32, 300 },
    };
    for (const Case &c : cases) {
        if (!run_stream(c.ch, c.bits, c.block, c.window, c.chunks, stats)) {
            break;
        }
    }
    std::printf("sync window: %zu chunks (%zu of several coded frames), %zu hard drops, %zu soft syncs, %zu "
                "stream clears, %zu octets handed over\n",
                stats.chunks, stats.multi, stats.drops, stats.softs, stats.aborts, stats.bytes);
    return g_fail ? 1 : 0;
}
