// Sendspin player glue; the contract is in include/sendspin_player.h.
//
// This file holds the audio output and what it needs in one translation
// unit, so that its helpers are inlined and its listener object keeps the
// section names the hot-path linker fragments place:
//   - shared state (ss_player_priv.h; atomics read by several tasks, the
//     rest belongs to the player task, the library's "main loop")
//   - audio output: the library's sync task writes into the pipe, bt_source's
//     stream task reports progress, both meet in one counter of owed frames
//   - library listeners and providers
//   - statistics and the rate answers of the application
// The client lifecycle and the player task are in ss_client.cpp, the
// console command and the status line in ss_console.cpp.

#include "sendspin_player.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <span>
#include <string_view>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "cfg_ap.h"
#include "cfg_settings.h"
#include "cfg_wifi.h"
#include "sendspin/client.h"
#include "sendspin/controller_role.h"
#include "sendspin/player_role.h"
#if CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS
#include "ss_sync.h"
#endif
#include "ss_rate.h"
#include "ss_player_priv.h"
#if CONFIG_SENDSPIN_PLAYER_LEAD
#include "ss_lead.h"
#endif

#if CONFIG_BRIDGE_COEX_POLICY_TICKTOCK
extern "C" void ss_tt_gate(unsigned who);
#endif

using namespace sendspin;
using namespace ss_player;

// --- Shared state (ss_player_priv.h) -----------------------------------------

namespace ss_player {

sendspin_player_config_t s_cfg;
QueueHandle_t s_queue;
#if CONFIG_SENDSPIN_PLAYER_LEAD
std::atomic<uint16_t> s_start_lead_ms{CONFIG_SENDSPIN_PLAYER_START_LEAD_MS};
std::atomic<bool> s_start_lead_high{false};
#endif
nvs_handle_t s_nvs;
bool s_nvs_ok;

// Library notify target: set and cleared by the player task around client
// construction and destruction; the in-flight count lets the player task wait
// until no other task is inside notify_audio_played() before destroying the
// role.
std::atomic<PlayerRole *> s_notify_target{nullptr};
std::atomic<int> s_notify_inflight{0};

// Speaker link, written from bt_source events.
std::atomic<int> s_link_state{BT_SOURCE_STATE_IDLE};
std::atomic<int64_t> s_link_since_us{0};      // last state change

// Frames accepted into the pipe and not yet reported to the library.
std::atomic<uint32_t> s_owed{0};

// Sync task (audio output) state. s_virt_end_us is reset by the player task
// at stream end, while the sync task is outside the stream.
std::atomic<bool> s_discarding{false};
std::atomic<int64_t> s_virt_end_us{0};

// Format of the pipe, read by the sync task (audio output) and the stats.
// Written by the player task only while no client exists.
std::atomic<uint32_t> s_rate{AUDIO_PIPE_RATE};
std::atomic<uint8_t> s_bits{16};

// Pipe replacement (sendspin_player_set_pipe / _set_offer), answered by the player task.
SemaphoreHandle_t s_pipe_done;
audio_pipe_t *s_new_pipe;
uint32_t s_new_pipe_ms;
uint32_t s_new_offer[SENDSPIN_PLAYER_OFFER_MAX];
unsigned s_new_offer_n;

// The offer: rates listed in the hello, highest first, at the pipe's width.
// None (n = 0): the pipe's rate alone. Written by the player task while no
// client exists; the mask is read by the sync task.
uint32_t s_offer[SENDSPIN_PLAYER_OFFER_MAX];
unsigned s_offer_n;
std::atomic<uint8_t> s_offer_mask{0};   // ss_rate_bit() of each listed rate

// Rate changes (ss_rate.h). s_rc belongs to the sync task; the player task
// resets it only while no client (and so no sync task) exists. Answers from
// the application arrive packed in one word: generation << 9 | ok << 8 |
// bit of the rate the link runs << 4 | bit of the rate requested.
ss_rate_t s_rc;
std::atomic<uint32_t> s_rc_answer{0};
uint32_t s_rc_answer_seen;                   // sync task
uint32_t s_rc_completed_seen;                // sync task: s_rc counters already in the statistics
uint32_t s_rc_failed_seen;

// Held by the sync task around a pipe write, and by the player task while it
// retunes the pipe, so a retune never meets a write in progress.
SemaphoreHandle_t s_write_gate;

// The format the server announced for the current or last stream (stats).
std::atomic<uint8_t> s_fmt_codec{0};   // 0 none, 1 FLAC, 2 PCM, 3 Opus
std::atomic<uint32_t> s_fmt_rate{0};
std::atomic<uint8_t> s_fmt_bits{0};
bool s_fmt_logged;                       // player task

// Statistics.
std::atomic<uint32_t> s_commands_sent{0};
std::atomic<uint32_t> s_client_starts{0};

// Snapshots the player task refreshes for other tasks.
std::atomic<bool> s_running{false};
std::atomic<bool> s_connected{false};
std::atomic<bool> s_paired{false};
std::atomic<bool> s_time_synced{false};
std::atomic<bool> s_lib_stream{false};
std::atomic<bool> s_available{true};
std::atomic<uint8_t> s_volume{50};
std::atomic<bool> s_muted{false};
std::atomic<uint16_t> s_delay_ms{0};
std::atomic<uint32_t> s_buffer_bytes{0};
std::atomic<bool> s_group_playing{false};
TaskHandle_t s_task;

// Pairing token, cached after each client start (client_pairing_token() is
// main loop only). Not NUL-terminated in the library; stored with a NUL here.
portMUX_TYPE s_token_mux = portMUX_INITIALIZER_UNLOCKED;
char s_token[SendspinClient::PAIRING_TOKEN_LENGTH + 1];
bool s_token_valid;

// Unpair request from the console, answered by the player task.
SemaphoreHandle_t s_unpair_done;
std::atomic<esp_err_t> s_unpair_result{ESP_OK};

Loop s_loop;

} // namespace ss_player

namespace {

// --- Audio output and statistics state (this file only) -----------------------

// Last stream request (bt_source_stream_start()), read by the audio output.
std::atomic<int64_t> s_stream_wanted_us{0};

// Sync task: remainder of the virtual timeline of discarded audio.
uint64_t s_virt_rem;

// Rate request callback of the application (sendspin_player_set_rate_request_cb).
sendspin_player_rate_cb_t s_rate_cb;
void *s_rate_cb_ctx;
std::atomic<uint32_t> s_rate_requests{0};
std::atomic<uint32_t> s_rate_completed{0};
std::atomic<uint32_t> s_rate_failed{0};

// Statistics.
std::atomic<uint64_t> s_frames_written{0};
std::atomic<uint64_t> s_frames_reported{0};
std::atomic<uint64_t> s_frames_forced{0};
std::atomic<uint64_t> s_frames_discarded{0};
std::atomic<uint64_t> s_frames_flushed{0};
std::atomic<uint32_t> s_short_writes{0};
std::atomic<uint32_t> s_stream_starts{0};
std::atomic<uint32_t> s_stream_ends{0};
std::atomic<int32_t> s_sync_error_us{0};

// --- Audio output -----------------------------------------------------------

void notify_played(uint32_t frames, int64_t finish_us)
{
    s_notify_inflight.fetch_add(1);
    PlayerRole *p = s_notify_target.load();
    if (p != nullptr && frames > 0) {
        p->notify_audio_played(frames, finish_us);
    }
    s_notify_inflight.fetch_sub(1);
}

// bt_source stream task: a packet with `real` pipe frames was sent; the last
// of them finishes at finish_us. Only frames still owed are reported: after
// a stream end or a forced report the count is zero, and the packet that was
// prepared before that point reports nothing.
void on_progress(uint32_t real, int64_t finish_us, void *ctx)
{
    (void)ctx;
    uint32_t owed = s_owed.load();
    uint32_t take = 0;
    do {
        take = std::min(owed, real);
    } while (take != 0 && !s_owed.compare_exchange_weak(owed, owed - take));
    if (take == 0) {
        return;
    }
    s_frames_reported.fetch_add(take);
    notify_played(take, finish_us);
}

// Audio reaches the speaker only in STREAMING, or soon after the link came
// up or the stream was requested (the A2DP start takes a moment; the pipe
// holds what arrives meanwhile).
bool link_usable()
{
    int st = s_link_state.load();
    if (st == BT_SOURCE_STATE_STREAMING) {
        return true;
    }
    if (st != BT_SOURCE_STATE_CONNECTED) {
        return false;
    }
    int64_t since = std::max(s_link_since_us.load(), s_stream_wanted_us.load());
    return now_us() - since < START_GRACE_US;
}

// Flush the pipe and report everything owed (the pipe and a packet the
// stream task may have prepared but not sent) as played now, so that every
// frame is reported once and the library's count of queued audio returns to
// zero. Called by the writer (sync task), or with the write gate held.
// Inlined into each caller, so the audio output's own code does not change
// with it.
__attribute__((always_inline)) inline void force_report()
{
    audio_pipe_flush(s_cfg.pipe);
    uint32_t owed = s_owed.exchange(0);
    if (owed != 0) {
        s_frames_forced.fetch_add(owed);
        notify_played(owed, now_us());
    }
}

// Sync task: the speaker cannot take audio; what is owed is reported as
// played now.
void enter_discard()
{
    s_discarding.store(true);
    force_report();
    ESP_LOGW(TAG, "speaker not streaming: audio is discarded and reported as played");
}

// Sync task: accept frames without playing them, at the pace they would play,
// keeping at most one pipe depth ahead of real time (as the pipe would), and
// report them played at the end of a virtual timeline.
size_t discard(size_t frames, uint32_t rate, uint32_t timeout_ms)
{
    int64_t now = now_us();
    int64_t end = std::max(s_virt_end_us.load(), now);
    int64_t ahead = end - now;
    int64_t limit = (int64_t)s_cfg.pipe_ms * 1000;
    if (ahead > limit) {
        int64_t wait_us = ahead - limit;
        if (wait_us > (int64_t)timeout_ms * 1000) {
            if (timeout_ms != 0) {
                vTaskDelay(pdMS_TO_TICKS(timeout_ms));
            }
            return 0;
        }
        vTaskDelay(pdMS_TO_TICKS((uint32_t)((wait_us + 999) / 1000)));
        now = now_us();
        end = std::max(s_virt_end_us.load(), now);
    }
    uint64_t num = (uint64_t)frames * 1000000u + s_virt_rem;
    end += (int64_t)(num / rate);
    s_virt_rem = num % rate;
    s_virt_end_us.store(end);
    s_frames_discarded.fetch_add(frames);
    notify_played((uint32_t)frames, end);
    return frames;
}

// The decode thread (priority 6, unpinned) runs without blocking for as
// long as the pipe has room: when a stream starts, the server sends its
// buffer ahead in a burst and the thread decodes all of it back to back.
// Together with the radio stacks and the stream task that leaves neither
// core's idle task any time for seconds, and the task watchdog resets the
// device. A write that did not block for a while gives up one tick.
void yield_if_busy(int64_t write_start_us)
{
    static int64_t s_last_rest_us;
    const int64_t now = esp_timer_get_time();
    if (now - write_start_us >= 1000 || s_last_rest_us == 0) {
        s_last_rest_us = now;  // the write waited: the thread rested
    } else if (now - s_last_rest_us >= 50000) {
        vTaskDelay(1);
        s_last_rest_us = esp_timer_get_time();
    }
}

uint32_t rate_of_bit(uint8_t bit)
{
    switch (bit) {
    case 0x01: return 44100;
    case 0x02: return 48000;
    case 0x04: return 88200;
    case 0x08: return 96000;
    default: return 0;
    }
}

// Sync task: requests that ended since the last call go into the
// statistics, whichever call to ss_rate ended them (an answer, a write, the
// request timeout).
void rate_account(uint32_t rate)
{
    if (s_rc.completed != s_rc_completed_seen) {
        s_rate_completed.fetch_add(s_rc.completed - s_rc_completed_seen);
        s_rc_completed_seen = s_rc.completed;
        ESP_LOGI(TAG, "link at %u Hz: audio goes to the speaker again", (unsigned)rate);
    }
    if (s_rc.failed != s_rc_failed_seen) {
        s_rate_failed.fetch_add(s_rc.failed - s_rc_failed_seen);
        s_rc_failed_seen = s_rc.failed;
        ESP_LOGW(TAG, "the link did not change rate: that rate is discarded until the offer changes");
    }
}

// Sync task: the application's answer to a rate request, if a new one arrived.
void rate_take_answer()
{
    uint32_t a = s_rc_answer.load();
    if ((a >> 9) == (s_rc_answer_seen >> 9)) {
        return;
    }
    s_rc_answer_seen = a;
    ss_rate_on_result(&s_rc, rate_of_bit(a & 0x0F), rate_of_bit((a >> 4) & 0x0F), (a >> 8) & 1);
    rate_account(s_rate.load());
}


// Sync task: a write at an offered rate that is not the pipe's (ss_rate.h).
size_t rate_change_write(size_t frames, uint32_t write_rate, uint32_t pipe_rate, uint32_t timeout_ms)
{
    const int64_t drain_limit = ((int64_t)s_cfg.pipe_ms + PACKET_AHEAD_MS) * 1000;
    const ss_rate_act_t act =
        ss_rate_on_write(&s_rc, write_rate, pipe_rate, true, s_owed.load(), now_us(), drain_limit);
    rate_account(pipe_rate);
    switch (act) {
    case SS_RATE_ACT_WAIT:
        // The old audio plays out; the library retries the write.
        vTaskDelay(pdMS_TO_TICKS(std::min<uint32_t>(timeout_ms, 10)) + 1);
        return 0;
    case SS_RATE_ACT_FORCE_REQUEST: {
        force_report();
        s_rate_requests.fetch_add(1);
        ESP_LOGI(TAG, "stream at %u Hz, link at %u Hz: asking the link for %u Hz", (unsigned)write_rate,
                 (unsigned)pipe_rate, (unsigned)write_rate);
        sendspin_player_rate_cb_t cb = s_rate_cb;
        if (cb != nullptr) {
            cb(write_rate, s_rate_cb_ctx);
        }
        return discard(frames, write_rate, timeout_ms);
    }
    case SS_RATE_ACT_WRITE:   // not reached: the rates differ
    case SS_RATE_ACT_DISCARD:
    default:
        return discard(frames, write_rate, timeout_ms);
    }
}

size_t audio_output(std::span<const uint8_t> pcm, const AudioFormat &fmt, uint32_t timeout_ms)
{
    const uint32_t frame_bytes = (uint32_t)fmt.channels * (fmt.bits_per_sample / 8u);
    if (frame_bytes == 0 || fmt.sample_rate == 0) {
        return 0;
    }
    const size_t frames = pcm.size() / frame_bytes;
    const uint32_t rate = s_rate.load();
    // 16- and 24-bit samples both go into the pipe, which converts them to
    // its own width (the 16-bit fallback formats of a 24-bit pipe).
    const bool shape = fmt.channels == AUDIO_PIPE_CHANNELS && (fmt.bits_per_sample == 16 || fmt.bits_per_sample == 24);
    const bool native = fmt.sample_rate == rate && shape;
    if (!native) {
        rate_take_answer();
        const uint8_t bit = ss_rate_bit(fmt.sample_rate);
        // Also after the link was down: enter_discard() has emptied the pipe,
        // and the flag clears only with a write at the pipe's rate, which
        // a stream at the new rate never makes.
        if (shape && bit != 0 && (s_offer_mask.load() & bit) && link_usable()) {
            // An offered rate the link does not run yet: drain, ask, follow.
            return rate_change_write(frames, fmt.sample_rate, rate, timeout_ms) * frame_bytes;
        }
        // Only offered formats are advertised; anything else cannot go to the
        // pipe (nothing resamples), and it is accounted like audio without a
        // speaker.
        return discard(frames, fmt.sample_rate, timeout_ms) * frame_bytes;
    }
    if (!link_usable()) {
        if (!s_discarding.load()) {
            enter_discard();
        }
        return discard(frames, rate, timeout_ms) * frame_bytes;
    }
    if (s_discarding.exchange(false)) {
        ESP_LOGI(TAG, "speaker streaming again: audio goes to the speaker");
    }
    if (s_rc.state != SS_RATE_IDLE) {
        // Back at the pipe's rate: a request for it completes, a drain for another ends.
        rate_take_answer();
        ss_rate_on_write(&s_rc, rate, rate, true, s_owed.load(), now_us(), 0);
        rate_account(rate);
    }
#if CONFIG_BRIDGE_COEX_POLICY_TICKTOCK
    ss_tt_gate(0);
#endif
    const int64_t t0 = esp_timer_get_time();
    const audio_pipe_src_t src = fmt.bits_per_sample == 24 ? AUDIO_PIPE_SRC_S24_PACKED : AUDIO_PIPE_SRC_S16;
    xSemaphoreTake(s_write_gate, portMAX_DELAY);
    size_t n = 0;
    if (s_rate.load() == rate) {   // a retune between the check and the gate: the next call decides
        n = audio_pipe_write_fmt(s_cfg.pipe, pcm.data(), src, frames, timeout_ms);
        // Counted before anything can report it: bt_source only reads what the
        // pipe already holds, and reports after it has read.
        s_owed.fetch_add((uint32_t)n);
    }
    xSemaphoreGive(s_write_gate);
    s_frames_written.fetch_add(n);
    if (n < frames) {
        s_short_writes.fetch_add(1);
    }
    yield_if_busy(t0);
    return n * frame_bytes;
}

} // namespace

namespace ss_player {

// Player task: the link runs at another rate, and the pipe follows while
// empty. Owed frames are reported first (in write order); a writer waits at
// the gate.
bool retune_pipe(uint32_t rate)
{
    xSemaphoreTake(s_write_gate, portMAX_DELAY);
    force_report();
    const bool ok = audio_pipe_retune(s_cfg.pipe, rate, AUDIO_PIPE_FRAMES_FROM_MS_AT(s_cfg.pipe_ms, rate));
    if (ok) {
        s_rate.store(rate);
    }
    xSemaphoreGive(s_write_gate);
    return ok;
}

void progress_attach()
{
    bt_source_set_progress_cb(on_progress, nullptr);
}

} // namespace ss_player

namespace {

// --- Listeners ----------------------------------------------------------------

class Glue final : public SendspinClientListener,
                   public PlayerRoleListener,
                   public ControllerRoleListener,
                   public SendspinNetworkProvider {
public:
    // Network provider (main loop). It only decides when the library starts
    // its server, which also serves the status page: with the own access
    // point up as well, so the page is reachable there at 192.168.4.1 for
    // the first set-up before any network is stored. Once started, the
    // server stays; the music server finds the player only on the network.
    bool is_network_ready() override
    {
        return wifi_is_ready() || cfg_ap_running();
    }

    // Client listener (main loop)
    void on_group_state(const GroupState &g) override
    {
        if (g.playback_state.has_value()) {
            s_group_playing.store(*g.playback_state == SendspinPlaybackState::PLAYING);
        }
    }

    void on_time_sync_updated(float error) override
    {
        s_sync_error_us.store((int32_t)error);
#if CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS
        ss_sync_burst_done();
#endif
    }

    void on_request_high_performance() override
    {
        wifi_set_high_performance(true);
#if CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS
        // Outside a stream only a time burst asks for it.
        ss_sync_hp_request(s_lib_stream.load());
#endif
    }

    void on_release_high_performance() override
    {
        wifi_set_high_performance(false);
#if CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS
        ss_sync_hp_release();
#endif
    }

    void on_pairing_attempt(std::string_view server_id) override
    {
        ESP_LOGI(TAG, "pairing attempt from server %.*s", (int)server_id.size(), server_id.data());
    }

    void on_paired(std::string_view server_id) override
    {
        ESP_LOGI(TAG, "paired with server %.*s", (int)server_id.size(), server_id.data());
    }

    void on_pairing_aborted(std::string_view server_id, SendspinPairAbortReason reason) override
    {
        ESP_LOGW(TAG, "pairing with server %.*s aborted (reason %u)", (int)server_id.size(), server_id.data(),
                 (unsigned)reason);
    }

    // Player listener: sync task
    size_t on_audio_output(std::span<const uint8_t> pcm, const AudioFormat &format, uint32_t timeout_ms) override
    {
        return audio_output(pcm, format, timeout_ms);
    }

    // Player listener: main loop
    void on_stream_start() override
    {
        s_fmt_logged = false;
        s_stream_starts.fetch_add(1);
        s_lib_stream.store(true);
#if CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS
        // The library asked for high performance for this stream just before.
        ss_sync_stream_started();
#endif
        s_loop.linger_until_us = 0;
        s_stream_wanted_us.store(now_us());
        bt_source_stream_start();
    }

    void on_stream_end() override
    {
        // The sync task has left the stream and the library has dropped its
        // count of queued frames: what the pipe still holds belongs to no
        // stream and is neither played nor reported.
        s_stream_ends.fetch_add(1);
        s_lib_stream.store(false);
        s_frames_flushed.fetch_add(audio_pipe_flush(s_cfg.pipe));
        s_owed.store(0);
        s_virt_end_us.store(0);
        s_loop.linger_until_us = now_us() + (int64_t)SENDSPIN_PLAYER_LINGER_MS * 1000;
    }

    void on_volume_changed(uint8_t volume) override
    {
        apply_volume(volume);
        schedule_volume_save();
    }

    void on_mute_changed(bool muted) override
    {
        s_muted.store(muted);
        audio_pipe_set_mute(s_cfg.pipe, muted);
    }

    void on_output_delay_changed(uint16_t delay_ms) override
    {
        // Already stored through the persistence provider; repeating it is
        // free (an unchanged setting is not written).
        cfg_set_output_delay_ms(delay_ms);
        s_delay_ms.store(delay_ms);
        ESP_LOGI(TAG, "output delay set by the server: %u ms", delay_ms);
    }

    // Controller listener: main loop
    void on_controller_state_clear() override {}
};

Glue s_glue;

} // namespace

Listeners ss_player::listeners()
{
    return {&s_glue, &s_glue, &s_glue, &s_glue};
}

#if CONFIG_SENDSPIN_PLAYER_LEAD
void sendspin_player_set_start_lead_high(bool high)
{
    s_start_lead_high.store(high);
    if (ss_lead_set_extra(high ? s_start_lead_ms.load() : 0)) {
        post(Msg::PUBLISH_STATE, 0);
    }
}
#endif


#if CONFIG_BRIDGE_COEX_POLICY_TICKTOCK
// --- Tick-tock of the coexistence policy -----------------------------------------
//
// While the Wi-Fi window of the proven own table of a high-rate link is
// open, the decoder's hand-off (sync task) waits, so the processor serves
// the reception; below the low-water mark of the pipe in front of the
// encoder it goes on (counted). The protocol task is never held: it answers
// the clock synchronisation and the control messages, and a reply held for
// a window spoils the clock. The policy decides (coex_tt_gate(),
// coex_policy_tt.h); while tick-tock is not active it answers at once.
extern "C" uint32_t coex_tt_gate(unsigned who, uint32_t fill, uint32_t lw, bool again) __attribute__((weak));
static constexpr uint32_t TT_LW_MS = 60;

extern "C" void ss_tt_gate(unsigned who)
{
    audio_pipe_t *pipe = s_cfg.pipe;
    if (coex_tt_gate == nullptr || pipe == nullptr) {
        return;
    }
    const uint32_t lw = (uint32_t)((uint64_t)audio_pipe_rate(pipe) * TT_LW_MS / 1000u);
    bool again = false;
    for (;;) {
        uint32_t w = coex_tt_gate(who, audio_pipe_fill(pipe), lw, again);
        if (w == 0) {
            return;
        }
        again = true;
        vTaskDelay(pdMS_TO_TICKS((w + 999u) / 1000u));
    }
}
#endif

// --- Public functions -----------------------------------------------------------

extern "C" void sendspin_player_get_stats(sendspin_player_stats_t *st)
{
    *st = {};
    st->running = s_running.load();
    st->connected = s_connected.load();
    st->paired = s_paired.load();
    st->time_synced = s_time_synced.load();
    st->streaming = s_lib_stream.load();
    st->available = s_available.load();
    st->guest = cfg_get_sendspin_guest();
    st->discarding = s_discarding.load();
    st->volume = s_volume.load();
    st->muted = s_muted.load();
    st->output_delay_ms = s_delay_ms.load();
    st->sync_error_us = s_sync_error_us.load();
    st->buffer_bytes = s_buffer_bytes.load();
    st->client_starts = s_client_starts.load();
    st->stream_starts = s_stream_starts.load();
    st->stream_ends = s_stream_ends.load();
    st->frames_written = s_frames_written.load();
    st->frames_reported = s_frames_reported.load();
    st->frames_forced = s_frames_forced.load();
    st->frames_discarded = s_frames_discarded.load();
    st->frames_flushed = s_frames_flushed.load();
    st->short_writes = s_short_writes.load();
    st->commands_sent = s_commands_sent.load();
    st->task_stack_free = s_task != nullptr ? (uint32_t)uxTaskGetStackHighWaterMark(s_task) : 0;
    st->pipe_rate = s_rate.load();
    st->pipe_bits = s_bits.load();
    st->stream_codec = s_fmt_codec.load();
    st->stream_rate = s_fmt_rate.load();
    st->stream_bits = s_fmt_bits.load();
    st->rate_requests = s_rate_requests.load();
    st->rate_completed = s_rate_completed.load();
    st->rate_failed = s_rate_failed.load();
    st->offer_mask = s_offer_mask.load();
}

extern "C" const char *sendspin_player_codec_name(uint8_t codec)
{
    switch (codec) {
    case 1: return "flac";
    case 2: return "pcm";
    case 3: return "opus";
    default: return "none";
    }
}

extern "C" void sendspin_player_set_rate_request_cb(sendspin_player_rate_cb_t cb, void *ctx)
{
    s_rate_cb_ctx = ctx;
    s_rate_cb = cb;
}

extern "C" void sendspin_player_rate_result(uint32_t requested_hz, uint32_t link_hz, bool ok)
{
    uint32_t a = s_rc_answer.load();
    uint32_t next;
    do {
        next = ((((a >> 9) + 1) & 0x7FFFFFu) << 9) | (ok ? 1u << 8 : 0u) |
               ((uint32_t)ss_rate_bit(link_hz) << 4) | ss_rate_bit(requested_hz);
    } while (!s_rc_answer.compare_exchange_weak(a, next));
}
