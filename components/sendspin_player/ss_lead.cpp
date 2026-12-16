// Audio lead held on the device (SENDSPIN_PLAYER_LEAD, sendspin_player.h):
// the play time of the newest audio chunk received, on the local clock,
// minus now.
//
// The newest chunk's server timestamp is taken where the protocol task
// hands it to the sync task: InboundConsumer::hand_message() (inbound_ring.cpp),
// called from player_role.cpp and wrapped at link time. The conversion to
// the local clock is the one the sync task applied to the chunk it decoded
// last (ss_lead_hook_offset(), sync_override/sync_task.cpp): the newest
// chunk has not been decoded yet, and the conversion moves by microseconds
// between the two.
//
// The start lead the player announces (client/state required_lead_time_ms)
// is raised by sendspin_player_set_start_lead_high() while the link needs
// more time to deliver a stream's first chunks: PlayerRole::Impl::
// build_state_fields() (player_role.cpp), called from client.cpp, is wrapped
// at link time. The first chunk of each start (play time earlier than the
// newest one before, or after a gap in arrivals once the audio before it
// has played) logs the lead it arrived with, which shows whether the server
// gave the announced lead, and gives the time until a start's first play
// (sendspin_player_get_start_ms()).

#include "sdkconfig.h"

#include <atomic>
#include <cinttypes>
#include <cstdint>

#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "audio_types.h"
#include "inbound_ring.h"
#include "protocol_messages.h"

#include "sendspin_player.h"
#include "ss_lead.h"

namespace {

portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
int64_t s_newest_server_us;
int64_t s_offset_us;
bool s_have_chunk;
bool s_have_offset;
int64_t s_last_rx_us;
int64_t s_first_server_us; // the first chunk of the current start
bool s_have_first;
std::atomic<uint16_t> s_extra_ms{0};

const char *TAG = "ss_lead";

// A new start: the play time went back (a clear, a new stream), or nothing
// arrived for this long and everything before has played (a resume).
constexpr int64_t START_GAP_US = 1000000;

int64_t be64(const uint8_t *b)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) {
        v = (v << 8) | b[i];
    }
    return static_cast<int64_t>(v);
}

}  // namespace

extern "C" {

bool __real__ZN8sendspin15InboundConsumer12hand_messageERNS_14InboundMessageENS_17InboundItemFieldsEm(
    sendspin::InboundConsumer *self, sendspin::InboundMessage &message, sendspin::InboundItemFields fields,
    uint32_t generation);

bool __wrap__ZN8sendspin15InboundConsumer12hand_messageERNS_14InboundMessageENS_17InboundItemFieldsEm(
    sendspin::InboundConsumer *self, sendspin::InboundMessage &message, sendspin::InboundItemFields fields,
    uint32_t generation)
{
    // roles/player/v1.md "Audio Chunks (Binary)": the type byte, then the
    // 8-byte big-endian play time in server microseconds.
    if (fields.type == sendspin::CHUNK_TYPE_ENCODED_AUDIO && message.data != nullptr && message.len >= 9) {
        const int64_t ts = be64(message.data + 1);
        const int64_t now = esp_timer_get_time();
        portENTER_CRITICAL(&s_mux);
        // A gap counts only once the audio before it has played out: a stall
        // in the middle of a stream is not a start.
        const bool first = !s_have_chunk || ts < s_newest_server_us ||
                           (now - s_last_rx_us > START_GAP_US && s_have_offset && s_newest_server_us + s_offset_us < now);
        const bool known = s_have_offset;
        const int64_t lead_us = ts + s_offset_us - now;
        if (first) {
            s_first_server_us = ts;
            s_have_first = true;
        }
        s_newest_server_us = ts;
        s_last_rx_us = now;
        s_have_chunk = true;
        portEXIT_CRITICAL(&s_mux);
        if (first && known) {
            ESP_LOGI(TAG, "start: first chunk arrived %" PRId64 " ms ahead of its play time (start lead +%u ms)",
                     lead_us / 1000, (unsigned)s_extra_ms.load());
        }
    }
    return __real__ZN8sendspin15InboundConsumer12hand_messageERNS_14InboundMessageENS_17InboundItemFieldsEm(
        self, message, fields, generation);
}

void __real__ZNK8sendspin10PlayerRole4Impl18build_state_fieldsERNS_18ClientStateMessageE(
    const void *self, sendspin::ClientStateMessage &msg);

void __wrap__ZNK8sendspin10PlayerRole4Impl18build_state_fieldsERNS_18ClientStateMessageE(
    const void *self, sendspin::ClientStateMessage &msg)
{
    __real__ZNK8sendspin10PlayerRole4Impl18build_state_fieldsERNS_18ClientStateMessageE(self, msg);
    const uint32_t extra = s_extra_ms.load();
    if (extra != 0 && msg.player.has_value()) {
        const uint32_t v = msg.player->required_lead_time_ms + extra;
        msg.player->required_lead_time_ms = static_cast<uint16_t>(v > 0xffffu ? 0xffffu : v);
    }
}

bool ss_lead_set_extra(uint16_t ms)
{
    return s_extra_ms.exchange(ms) != ms;
}

uint16_t ss_lead_extra(void)
{
    return s_extra_ms.load();
}

void ss_lead_hook_offset(int64_t offset_us)
{
    portENTER_CRITICAL(&s_mux);
    s_offset_us = offset_us;
    s_have_offset = true;
    portEXIT_CRITICAL(&s_mux);
}

bool sendspin_player_get_start_ms(int32_t *to_first_ms)
{
    portENTER_CRITICAL(&s_mux);
    const bool ok = s_have_first && s_have_offset;
    const int64_t t = s_first_server_us + s_offset_us;
    portEXIT_CRITICAL(&s_mux);
    if (!ok) {
        return false;
    }
    int64_t ms = (t - esp_timer_get_time()) / 1000;
    *to_first_ms = static_cast<int32_t>(ms > INT32_MAX ? INT32_MAX : ms < -INT32_MAX ? -INT32_MAX : ms);
    return true;
}

bool sendspin_player_get_lead_ms(int32_t *lead_ms)
{
    portENTER_CRITICAL(&s_mux);
    const bool ok = s_have_chunk && s_have_offset;
    const int64_t t = s_newest_server_us + s_offset_us;
    portEXIT_CRITICAL(&s_mux);
    if (!ok) {
        return false;
    }
    int64_t ms = (t - esp_timer_get_time()) / 1000;
    if (ms > INT32_MAX) {
        ms = INT32_MAX;
    } else if (ms < -INT32_MAX) {
        ms = -INT32_MAX;
    }
    *lead_ms = static_cast<int32_t>(ms);
    return true;
}

}  // extern "C"
