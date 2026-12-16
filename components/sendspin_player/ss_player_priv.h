// State and types the player's translation units share; private to this
// component (the contract is in include/sendspin_player.h).
//
// The definitions are in sendspin_player.cpp, in one translation unit, so
// the order of their initialisation stays fixed. State that only the audio
// output and the statistics read stays there, outside this header.

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"

#include "sendspin/client.h"
#include "sendspin/controller_role.h"
#include "sendspin/player_role.h"
#include "sendspin_player.h"
#include "ss_rate.h"

namespace ss_player {

constexpr const char *TAG = "sendspin";

constexpr uint32_t LOOP_MS = 10;
// After the A2DP stream was requested (or the link came up) the speaker gets
// this long to start streaming before audio is discarded instead of queued.
constexpr int64_t START_GRACE_US = 3000000;
// A speaker answers an absolute-volume command with a volume notification;
// notifications this soon after our own command are taken as that answer.
constexpr int64_t VOLUME_ECHO_US = 1500000;
constexpr uint8_t VOLUME_STEP = 5;
constexpr int64_t RESTART_RETRY_US = 5000000;
// The library holds one admitted connection plus two still in their
// handshake, and needs one socket more to turn a surplus server away with a
// goodbye; with fewer sockets a server that reconnects while its old
// connection is still open waits unanswered in the TCP backlog. A socket
// costs memory only while a connection is open.
constexpr uint8_t MAX_CONNECTIONS = 4;
// Each record costs internal RAM in the library; a home has one server.
constexpr size_t MAX_PAIRING_RECORDS = 4;
// One packet bt_source prepares ahead (aptX/SBC plans stay below this).
constexpr uint32_t PACKET_AHEAD_MS = 25;

constexpr const char *NVS_NS = "sendspin";
constexpr const char *SERVICE_TYPE = "_sendspin";
constexpr const char *SERVICE_PROTO = "_tcp";

enum class Msg : uint8_t {
    BT_STATE,       // a wake-up only: housekeeping() reads the link state
    BT_REMOTE_VOLUME,
    BT_ABS_VOLUME,
    BT_BUTTON,
    CONSOLE_CMD,    // a controller command typed on the console (arg: SendspinControllerCommand)
    CFG_CHANGED,
    WIFI_UP,
    UNPAIR,
    RESTART,
    RESTART_LATE,
    SET_PIPE,
    RETUNE,
    PUBLISH_STATE,  // the client state changed outside the library (the start lead)
};

struct Message {
    Msg msg;
    uint32_t arg;
};

// --- Shared state (comments at the definitions) -------------------------------

extern sendspin_player_config_t s_cfg;
extern QueueHandle_t s_queue;
#if CONFIG_SENDSPIN_PLAYER_LEAD
extern std::atomic<uint16_t> s_start_lead_ms;
extern std::atomic<bool> s_start_lead_high;
#endif
extern nvs_handle_t s_nvs;
extern bool s_nvs_ok;

extern std::atomic<sendspin::PlayerRole *> s_notify_target;
extern std::atomic<int> s_notify_inflight;

extern std::atomic<int> s_link_state;
extern std::atomic<int64_t> s_link_since_us;

extern std::atomic<uint32_t> s_owed;

extern std::atomic<bool> s_discarding;
extern std::atomic<int64_t> s_virt_end_us;

extern std::atomic<uint32_t> s_rate;
extern std::atomic<uint8_t> s_bits;

extern SemaphoreHandle_t s_pipe_done;
extern audio_pipe_t *s_new_pipe;
extern uint32_t s_new_pipe_ms;
extern uint32_t s_new_offer[SENDSPIN_PLAYER_OFFER_MAX];
extern unsigned s_new_offer_n;

extern uint32_t s_offer[SENDSPIN_PLAYER_OFFER_MAX];
extern unsigned s_offer_n;
extern std::atomic<uint8_t> s_offer_mask;

extern ss_rate_t s_rc;
extern std::atomic<uint32_t> s_rc_answer;
extern uint32_t s_rc_answer_seen;
extern uint32_t s_rc_completed_seen;
extern uint32_t s_rc_failed_seen;

extern SemaphoreHandle_t s_write_gate;

extern std::atomic<uint8_t> s_fmt_codec;
extern std::atomic<uint32_t> s_fmt_rate;
extern std::atomic<uint8_t> s_fmt_bits;
extern bool s_fmt_logged;

extern std::atomic<uint32_t> s_commands_sent;
extern std::atomic<uint32_t> s_client_starts;

extern std::atomic<bool> s_running;
extern std::atomic<bool> s_connected;
extern std::atomic<bool> s_paired;
extern std::atomic<bool> s_time_synced;
extern std::atomic<bool> s_lib_stream;
extern std::atomic<bool> s_available;
extern std::atomic<uint8_t> s_volume;
extern std::atomic<bool> s_muted;
extern std::atomic<uint16_t> s_delay_ms;
extern std::atomic<uint32_t> s_buffer_bytes;
extern std::atomic<bool> s_group_playing;
extern TaskHandle_t s_task;

extern portMUX_TYPE s_token_mux;
extern char s_token[sendspin::SendspinClient::PAIRING_TOKEN_LENGTH + 1];
extern bool s_token_valid;

extern SemaphoreHandle_t s_unpair_done;
extern std::atomic<esp_err_t> s_unpair_result;

// --- Player task state (main loop only) -------------------------------------

struct Loop {
    std::unique_ptr<sendspin::SendspinClient> client;
    sendspin::PlayerRole *player = nullptr;
    sendspin::ControllerRole *controller = nullptr;
    int64_t retry_at_us = 0;
    int64_t linger_until_us = 0;
    int64_t link_down_since_us = 0;
    bool available = true;
    bool abs_volume = false;
    uint8_t volume = 50;
    int64_t volume_sent_us = INT64_MIN / 2;
    bool volume_dirty = false;
    int64_t volume_save_at_us = 0;
};
extern Loop s_loop;

inline int64_t now_us()
{
    return esp_timer_get_time();
}

// --- Functions across the player's files --------------------------------------

// ss_client.cpp: a message to the player task; dropped (logged) when its
// queue is full.
void post(Msg msg, uint32_t arg);

// ss_client.cpp, player task: applies a volume chosen on this side, and
// stores the volume once it has settled.
void apply_volume(uint8_t v);
void schedule_volume_save();

// sendspin_player.cpp: the library's listeners and network provider, all
// one object of that file.
struct Listeners {
    sendspin::SendspinClientListener *client;
    sendspin::PlayerRoleListener *player;
    sendspin::ControllerRoleListener *controller;
    sendspin::SendspinNetworkProvider *network;
};
Listeners listeners();

// sendspin_player.cpp, player task: moves the pipe to another rate (with
// the audio output held off); false when the pipe cannot hold its depth
// at that rate.
bool retune_pipe(uint32_t rate);

// sendspin_player.cpp: installs the audio output's progress callback in
// bt_source.
void progress_attach();

// ss_console.cpp: registers the "sendspin" console command and the status
// line provider.
void ss_console_register();

} // namespace ss_player
