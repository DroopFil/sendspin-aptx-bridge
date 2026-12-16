/*
 * Hooks into sendspin-cpp for the placement of the FLAC decoder's working
 * memory (ss_decmem.h, ss_decmem.c), applied at link time (CMakeLists.txt;
 * a link-time wrapper sees only calls between object files, which each of
 * these is):
 *
 * - SendspinDecoder::process_header(): the stream's rate, from its codec
 *   header, before the output buffer and the block are allocated, so the
 *   placement leaves the encoder the room it will take at that rate.
 * - TransferBuffer::allocate() of the decode (output) buffer: placed by the
 *   rule; the buffer is noted for its release.
 * - micro_flac::FLACDecoder::reset(): called by the library's
 *   reset_decoders() whenever the decoder task goes idle after a stream
 *   (whatever ended it: its end, a goodbye, an error, an abandoned stream)
 *   and before each new codec header (a new stream or a format change),
 *   always with no decoded audio held. The library keeps the output buffer
 *   and micro-flac keeps its block over a reset; here both are given back,
 *   so the next stream is placed afresh with its own rate and internal RAM
 *   is held only while audio plays. At a client stop the decoder task ends
 *   and the library's destructors free both; the output buffer noted for
 *   that task is then forgotten (ss_decmem_decoder_task_new(), when the
 *   next decoder task is configured).
 *
 * These reach into the library's private headers; the declarations below
 * fail to compile, and the wrapped symbols fail to link, when the parts
 * they rely on change.
 */

#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>

#include "audio_stream_info.h"
#include "decoder.h"
#include "micro_flac/flac_decoder.h"
#include "sdkconfig.h"
#include "ss_decmem_alloc.h"
#include "ss_flacdec.h"
#include "transfer_buffer.h"

using sendspin::AudioStreamInfo;
using sendspin::ChunkType;
using sendspin::MemoryLocation;
using sendspin::SendspinDecoder;
using sendspin::TransferBuffer;
using micro_flac::FLACDecoder;

// The output buffer of the current decoder task (nullptr: none allocated, or forgotten).
static TransferBuffer *s_out_buf;

extern "C" {

bool __real__ZN8sendspin15SendspinDecoder14process_headerEPKhjNS_9ChunkTypeEPNS_15AudioStreamInfoE(
    SendspinDecoder *self, const uint8_t *data, size_t size, ChunkType type, AudioStreamInfo *info);

bool __wrap__ZN8sendspin15SendspinDecoder14process_headerEPKhjNS_9ChunkTypeEPNS_15AudioStreamInfoE(
    SendspinDecoder *self, const uint8_t *data, size_t size, ChunkType type, AudioStreamInfo *info)
{
    const bool ok =
        __real__ZN8sendspin15SendspinDecoder14process_headerEPKhjNS_9ChunkTypeEPNS_15AudioStreamInfoE(
            self, data, size, type, info);
    ss_decmem_stream_rate(ok && info != nullptr ? info->get_sample_rate() : 0);
    return ok;
}

bool __real__ZN8sendspin14TransferBuffer8allocateEjNS_14MemoryLocationE(TransferBuffer *self, size_t size,
                                                                          MemoryLocation location);

bool __wrap__ZN8sendspin14TransferBuffer8allocateEjNS_14MemoryLocationE(TransferBuffer *self, size_t size,
                                                                          MemoryLocation location)
{
    // Only the player's decode buffer asks for PREFER_INTERNAL (ss_client.cpp).
    if (location != MemoryLocation::PREFER_INTERNAL) {
        return __real__ZN8sendspin14TransferBuffer8allocateEjNS_14MemoryLocationE(self, size, location);
    }
    const bool in = ss_decmem_out_want_internal(size);
    const bool ok = __real__ZN8sendspin14TransferBuffer8allocateEjNS_14MemoryLocationE(
        self, size, in ? MemoryLocation::PREFER_INTERNAL : MemoryLocation::PREFER_EXTERNAL);
    s_out_buf = ok ? self : nullptr;
    ss_decmem_out_placed(size, in, ok ? self->get_buffer_start() : nullptr);
    return ok;
}

void __real__ZN10micro_flac11FLACDecoder5resetEv(FLACDecoder *self);

void __wrap__ZN10micro_flac11FLACDecoder5resetEv(FLACDecoder *self)
{
#if CONFIG_SENDSPIN_PLAYER_FLAC_STREAM
    ss_flacdec_reset(self);
#endif
    __real__ZN10micro_flac11FLACDecoder5resetEv(self);
    if (ss_decmem_reset_release_out() && s_out_buf != nullptr) {
        s_out_buf->deallocate();
    }
    s_out_buf = nullptr;
    if (ss_decmem_reset_new_decoder()) {
        // micro-flac keeps its block (and side channel buffer) over a reset; only its destructor
        // frees them. A fresh decoder in the same place, with the library's setting carried over,
        // is what the reset leaves, without the buffers.
        const bool crc = self->is_crc_check_enabled();
        self->~FLACDecoder();
        new (self) FLACDecoder();
        self->set_crc_check_enabled(crc);
    }
}

#if CONFIG_SENDSPIN_PLAYER_FLAC_STREAM
// The library's decoder destroyed (a client stop ends its decode thread):
// the streaming decoder gives back its scratch with it.
void __real__ZN10micro_flac11FLACDecoderD1Ev(FLACDecoder *self);

void __wrap__ZN10micro_flac11FLACDecoderD1Ev(FLACDecoder *self)
{
    ss_flacdec_reset(self);
    __real__ZN10micro_flac11FLACDecoderD1Ev(self);
}
#endif

void ss_decmem_decoder_task_new(void)
{
    s_out_buf = nullptr;
    ss_decmem_forget_out();
}

}  // extern "C"
