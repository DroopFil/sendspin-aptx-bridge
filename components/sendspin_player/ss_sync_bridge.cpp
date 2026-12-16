/*
 * The sync task's windowed hand-off of FLAC chunks; see ss_sync_bridge.h.
 */

#include "ss_sync_bridge.h"

#include <atomic>
#include <cstdio>
#include <new>

#include "esp_heap_caps.h"
#include "ss_flacdec.h"
#include "ss_sync_window.h"

namespace ss_sync_bridge {
namespace {

uint8_t *s_staging;
size_t s_staging_bytes;
ss_win::Chunk *s_chunk;
alignas(ss_win::Chunk) uint8_t s_chunk_mem[sizeof(ss_win::Chunk)];
void *s_item;
ReturnFn s_ret;
void *s_owner;

uint32_t s_lost_before;  // failures of the chunk objects before the current one
bool s_multi_seen;  // a chunk of this stream held several coded frames

std::atomic<bool> s_enabled{true};
std::atomic<uint32_t> s_taken{0};
std::atomic<uint32_t> s_refused{0};
std::atomic<uint32_t> s_lost{0};

// Chunks whose decoded audio fits well within the data cache (32 KB) are left to the library:
// its buffer then stays in the cache, and the calls per window cost more than they save.
constexpr size_t MIN_CHUNK_BYTES = 16 * 1024;

bool src_begin(void *, const uint8_t *in, size_t len, uint32_t *frames)
{
    return ss_flacdec_frame_begin(in, len, frames);
}

bool src_next(void *, uint8_t *out, uint32_t *frames)
{
    return ss_flacdec_frame_next(out, frames);
}

bool src_end(void *, size_t *consumed)
{
    return ss_flacdec_frame_end(consumed);
}

void give_back()
{
    if (s_chunk != nullptr) {
        // Chunks of several coded frames are left to the library for the rest of the stream:
        // their length is not known before they are decoded.
        s_multi_seen = s_multi_seen || s_chunk->multi();
        s_lost.store(s_lost_before + s_chunk->failures(), std::memory_order_relaxed);
        s_chunk->reset();
    }
    void *item = s_item;
    s_item = nullptr;
    if (item != nullptr && s_ret != nullptr) {
        s_ret(s_owner, item);
    }
}

}  // namespace

bool take(void *item, const uint8_t *data, size_t len, uint32_t frame_bytes, uint32_t channels,
          uint32_t max_frames, ReturnFn ret, void *owner)
{
    end();
    if (!s_enabled.load(std::memory_order_relaxed) || s_multi_seen || !ss_flacdec_frame_ready() ||
        (size_t)ss_flacdec_max_block() * frame_bytes < MIN_CHUNK_BYTES) {
        return false;
    }
    const uint32_t window = ss_flacdec_window();
    const size_t need = (size_t)(window + 1u) * frame_bytes;
    if (s_staging_bytes < need) {
        release_storage();
        // Written and read for every frame: internal RAM.
        s_staging = static_cast<uint8_t *>(heap_caps_malloc(need, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (s_staging == nullptr) {
            s_refused.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        s_staging_bytes = need;
        s_chunk = new (s_chunk_mem) ss_win::Chunk(s_staging, s_staging_bytes);
    }
    const ss_win::Source src = { src_begin, src_next, src_end, window, nullptr };
    if (!s_chunk->begin(src, data, len, frame_bytes, channels, max_frames)) {
        s_refused.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    s_item = item;
    s_ret = ret;
    s_owner = owner;
    s_taken.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool active()
{
    return s_chunk != nullptr && s_chunk->active();
}

bool holds(const void *item)
{
    return item != nullptr && item == s_item;
}

size_t available()
{
    return active() ? s_chunk->available() : 0;
}

void drop_front(size_t bytes)
{
    if (!active()) {
        return;
    }
    s_chunk->drop_front(bytes);
    if (s_chunk->available() == 0) {
        give_back();
    }
}

int32_t soft_drop()
{
    return active() ? s_chunk->soft_drop() : 0;
}

int32_t soft_insert()
{
    return active() ? s_chunk->soft_insert() : 0;
}

size_t emit(SinkFn sink, void *sink_ctx)
{
    if (!active()) {
        return 0;
    }
    const size_t n = s_chunk->emit(sink, sink_ctx);
    if (s_chunk->available() == 0) {
        give_back();
    }
    return n;
}

void end()
{
    if (active() || s_item != nullptr) {
        give_back();
    }
}

void release_storage()
{
    end();
    if (s_chunk != nullptr) {
        s_lost_before += s_chunk->failures();
        s_chunk->~Chunk();
        s_chunk = nullptr;
    }
    heap_caps_free(s_staging);
    s_staging = nullptr;
    s_staging_bytes = 0;
    s_multi_seen = false;
}

void set_enabled(bool on)
{
    s_enabled.store(on, std::memory_order_relaxed);
}

bool enabled()
{
    return s_enabled.load(std::memory_order_relaxed);
}

void status(char *buf, size_t len)
{
    snprintf(buf, len, "syncwin=%s chunks=%u refused=%u lost=%u", enabled() ? "on" : "off",
             (unsigned)s_taken.load(), (unsigned)s_refused.load(), (unsigned)s_lost.load());
}

}  // namespace ss_sync_bridge
