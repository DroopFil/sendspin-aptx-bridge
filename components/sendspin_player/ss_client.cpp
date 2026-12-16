// Sendspin player: the client's lifecycle and the player task (the
// library's main loop), mDNS, pairing storage, volume, and the public
// functions that start the player or post to its task. The audio output
// and the library's listeners are in sendspin_player.cpp.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mdns.h"
#include "nvs.h"
#include "sdkconfig.h"

#include "cfg_restart.h"
#include "cfg_settings.h"
#include "cfg_wifi.h"
#include "sendspin/client.h"
#include "sendspin/controller_role.h"
#include "sendspin/persistence_keys.h"
#include "sendspin/player_role.h"
#include "sendspin_player.h"
#include "ss_buf_auto.h"
#if CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS
#include "ss_sync.h"
#endif
#include "ss_player_priv.h"
#include "ss_rate.h"
#if CONFIG_SENDSPIN_PLAYER_LATE_RECOVERY
#include "ss_late_ctl.h"
#endif

using namespace sendspin;
using namespace ss_player;

namespace {

// --- Volume (player task) ---------------------------------------------------

uint32_t gain_for(uint8_t volume)
{
    // roles/player/v1.md: amplitude = (volume / 100) ^ 1.5
    double a = std::pow((double)volume / 100.0, 1.5);
    return (uint32_t)(a * (double)AUDIO_PIPE_GAIN_UNITY + 0.5);
}

} // namespace

namespace ss_player {

void schedule_volume_save()
{
    s_loop.volume_dirty = true;
    s_loop.volume_save_at_us = now_us() + (int64_t)SENDSPIN_PLAYER_VOLUME_SAVE_MS * 1000;
}

// Applies a volume chosen on this side (server, restore, local step): the
// speaker's absolute volume when it has one, the pipe gain otherwise.
void apply_volume(uint8_t v)
{
    s_loop.volume = v;
    s_volume.store(v);
    esp_err_t err = bt_source_set_volume(v);
    if (err == ESP_OK) {
        audio_pipe_set_gain(s_cfg.pipe, AUDIO_PIPE_GAIN_UNITY);
        s_loop.volume_sent_us = now_us();
    } else {
        audio_pipe_set_gain(s_cfg.pipe, gain_for(v));
    }
}

} // namespace ss_player

namespace {

// --- Persistence provider -----------------------------------------------------

// Pairing material in NVS namespace "sendspin", one blob per library key,
// written through (each write commits). The output delay is not stored here:
// it is the bridge's "delay" setting, so the console, the server and the
// library share one value.
class NvsStore final : public SendspinPersistenceProvider {
public:
    std::optional<size_t> read_blob(std::string_view key, std::span<uint8_t> out) override
    {
        if (key == persistence_keys::OUTPUT_DELAY) {
            if (out.size() < persistence_keys::OUTPUT_DELAY_SIZE) {
                return std::nullopt;
            }
            uint16_t v = (uint16_t)cfg_get_output_delay_ms();
            std::memcpy(out.data(), &v, sizeof(v));
            return sizeof(v);
        }
        char k[NVS_KEY_NAME_MAX_SIZE];
        if (!s_nvs_ok || !copy_key(key, k)) {
            return std::nullopt;
        }
        size_t len = 0;
        if (nvs_get_blob(s_nvs, k, nullptr, &len) != ESP_OK || len > out.size()) {
            return std::nullopt;
        }
        if (nvs_get_blob(s_nvs, k, out.data(), &len) != ESP_OK) {
            return std::nullopt;
        }
        return len;
    }

    bool write_blob(std::string_view key, std::span<const uint8_t> data) override
    {
        if (key == persistence_keys::OUTPUT_DELAY) {
            if (data.size() != persistence_keys::OUTPUT_DELAY_SIZE) {
                return false;
            }
            uint16_t v;
            std::memcpy(&v, data.data(), sizeof(v));
            return cfg_set_output_delay_ms(v) == ESP_OK;
        }
        char k[NVS_KEY_NAME_MAX_SIZE];
        if (!s_nvs_ok || !copy_key(key, k)) {
            return false;
        }
        esp_err_t err = nvs_set_blob(s_nvs, k, data.data(), data.size());
        if (err == ESP_OK) {
            err = nvs_commit(s_nvs);
        }
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "storing %s: %s", k, esp_err_to_name(err));
        }
        return err == ESP_OK;
    }

    bool commit() override
    {
        return s_nvs_ok && nvs_commit(s_nvs) == ESP_OK;
    }

private:
    static bool copy_key(std::string_view key, char (&out)[NVS_KEY_NAME_MAX_SIZE])
    {
        if (key.empty() || key.size() >= sizeof(out)) {
            return false;
        }
        key.copy(out, key.size());
        out[key.size()] = '\0';
        return true;
    }
};

NvsStore s_store;

void send_controller(SendspinControllerCommand c)
{
    ControllerRole *ctl = s_loop.controller;
    if (ctl == nullptr) {
        return;
    }
    const auto &supported = ctl->get_controller_state().supported_commands;
    if (std::find(supported.begin(), supported.end(), c) == supported.end()) {
        // Not offered by the server right now (or no server): nothing to do.
        ESP_LOGD(TAG, "controller command %u not supported now", (unsigned)c);
        return;
    }
    if (ctl->send_command({.command = c})) {
        s_commands_sent.fetch_add(1);
    }
}

bool command_supported(SendspinControllerCommand c)
{
    ControllerRole *ctl = s_loop.controller;
    if (ctl == nullptr) {
        return false;
    }
    const auto &supported = ctl->get_controller_state().supported_commands;
    return std::find(supported.begin(), supported.end(), c) != supported.end();
}

// --- Client lifecycle (player task) ---------------------------------------------

// Highest rate listed: the first of the offer, else the pipe's.
uint32_t offer_top_rate()
{
    return s_offer_n != 0 ? s_offer[0] : s_rate.load();
}

// Failed client starts with an automatic buffer size (ss_buf_auto.h); kept
// until the next reboot.
unsigned s_buf_auto_step;

// The automatic size in force, KiB; 0: none (a size is set, or the
// library's default serves).
uint32_t buffer_auto_kb()
{
    return cfg_get_sendspin_buf_kb() == 0 ? ss_buf_auto_kb(offer_top_rate(), s_buf_auto_step) : 0;
}

size_t buffer_capacity()
{
    uint32_t kb = cfg_get_sendspin_buf_kb();
    if (kb == 0) {
        kb = buffer_auto_kb();
    }
    if (kb != 0) {
        return (size_t)kb * 1024u;
    }
    return PlayerRoleConfig::DEFAULT_AUDIO_BUFFER_CAPACITY;
}

// Worst-case bytes per ms of any advertised format: PCM at the highest
// offered rate and the pipe's width (24-bit samples travel as 3 octets).
uint32_t max_bytes_per_ms()
{
    uint32_t sample_bytes = s_bits.load() == 24 ? 3u : 2u;
    return (offer_top_rate() * AUDIO_PIPE_CHANNELS * sample_bytes + 999u) / 1000u;
}

// The offer as text, "96000,48000" (the pipe's rate when none was set).
void offer_text(char *out, size_t len)
{
    if (s_offer_n == 0) {
        snprintf(out, len, "%u", (unsigned)s_rate.load());
        return;
    }
    size_t pos = 0;
    out[0] = '\0';
    for (unsigned i = 0; i < s_offer_n && pos < len; i++) {
        int w = snprintf(out + pos, len - pos, "%s%u", i ? "," : "", (unsigned)s_offer[i]);
        if (w < 0) {
            break;
        }
        pos += (size_t)w;
    }
}

// min_buffer_ms must fit the advertised share of the buffer (two thirds) at
// the highest bitrate offered; a quarter is left as margin.
uint16_t min_buffer_ms(size_t capacity)
{
    size_t share = capacity * 2 / 3;
    size_t fit_ms = share / max_bytes_per_ms() * 3 / 4;
    return (uint16_t)std::clamp<size_t>(fit_ms, 100, PlayerRoleConfig::DEFAULT_MIN_BUFFER_MS);
}

// The client's inbound ring is one block of external RAM, megabytes at the
// larger buffer settings. A client restart (a new offer, a buffer change)
// frees it and the next client allocates it again; in between, the new
// client's own smaller allocations and other users would take pieces of
// the freed region, and once that region is split the ring no longer fits
// although plenty of external RAM is free. So while one client is replaced
// by the next, the largest free block is held ("parked") and given back
// right before the new client allocates its ring.
constexpr size_t RING_PARK_MIN = 256 * 1024;
void *s_ring_park;

void ring_park_hold()
{
    if (s_ring_park != nullptr) {
        return;
    }
    const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (largest >= RING_PARK_MIN) {
        s_ring_park = heap_caps_malloc(largest, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
}

void ring_park_release()
{
    heap_caps_free(s_ring_park);
    s_ring_park = nullptr;
}

// Restart goodbye: how long the server connection may take to close after it.
constexpr int GOODBYE_WAIT_MS = 500;

// restarting: the client comes back at once (a new offer); the server is
// told so (client/goodbye reason restart) instead of the shutdown goodbye
// stop() sends, which makes it drop the player and end its stream.
void destroy_client(bool restarting = false)
{
    if (!s_loop.client) {
        return;
    }
    if (restarting && s_loop.client->is_connected()) {
        s_loop.client->disconnect(SendspinGoodbyeReason::RESTART);
        for (int waited = 0; waited < GOODBYE_WAIT_MS && s_loop.client->is_connected(); waited += 10) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    s_notify_target.store(nullptr);
    while (s_notify_inflight.load() != 0) {
        vTaskDelay(1);
    }
    s_loop.client->stop();
    s_loop.client.reset();
    if (restarting) {
        ring_park_hold();
    }
    s_loop.player = nullptr;
    s_loop.controller = nullptr;
    s_running.store(false);
    s_connected.store(false);
#if CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS
    ss_sync_connection_lost();
#endif
    s_paired.store(false);
    s_time_synced.store(false);
    s_lib_stream.store(false);
    portENTER_CRITICAL(&s_token_mux);
    s_token_valid = false;
    portEXIT_CRITICAL(&s_token_mux);
}

bool build_client()
{
    char name[CFG_PLAYER_NAME_MAX];
    cfg_get_player_name(name);

    SendspinClientConfig cc;
    cc.name = name;
    cc.product_name = "ESP32 aptX bridge";
    if (s_cfg.software_version != nullptr) {
        cc.software_version = s_cfg.software_version;
    }
    // The pairing token is shown by the device itself (serial console).
    cc.pairing_psk_locations = {"device"};
    cc.max_pairing_records = MAX_PAIRING_RECORDS;
    cc.server_max_connections = MAX_CONNECTIONS;
    cc.inbound_ring_location = MemoryLocation::PREFER_EXTERNAL;
    cc.noise_buffer_location = MemoryLocation::PREFER_EXTERNAL;
    cc.json_arena_size = SendspinClientConfig::DEFAULT_JSON_ARENA_SIZE;
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    // Neither task writes flash (which needs the stack in internal RAM)
    // and neither is timing critical.
    cc.httpd_psram_stack = true;
#if CONFIG_FASTAEAD_XTENSA_REV1
    // The transport decrypt runs on the protocol task; the ChaCha20 kernel
    // runs there only on a stack in internal RAM (fa_chacha_guard.h).
    cc.protocol_task_psram_stack = false;
#else
    cc.protocol_task_psram_stack = true;
#endif
#else
    cc.httpd_psram_stack = false;
    cc.protocol_task_psram_stack = false;
#endif

#if CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS
    ss_sync_client_started((uint32_t)cc.time_burst_interval_ms, cc.time_burst_size);
#endif
    auto client = std::make_unique<SendspinClient>(std::move(cc));

    // Formats, in the order the server should prefer them (it takes the
    // first one it can produce): each offered rate, highest first, at the
    // pipe's width, FLAC before PCM as the transport setting allows; with a
    // 24-bit pipe the same codecs at 16 bits follow as a fallback for a
    // server that cannot produce 24 bits (the pipe widens them). Only rates
    // the speaker link can run are offered (sendspin_player_set_offer();
    // without an offer, the pipe's rate alone): nothing resamples.
    PlayerRoleConfig pc;
    const uint32_t rate = s_rate.load();
    const uint8_t bits = s_bits.load();
    cfg_transport_t transport = cfg_get_transport();
    uint32_t rates[SENDSPIN_PLAYER_OFFER_MAX] = {rate};
    unsigned n_rates = 1;
    uint8_t mask = 0;
    if (s_offer_n != 0) {
        n_rates = s_offer_n;
        std::copy(s_offer, s_offer + s_offer_n, rates);
    }
    for (unsigned i = 0; i < n_rates; i++) {
        mask |= ss_rate_bit(rates[i]);
    }
    auto add = [&pc, transport](uint32_t r, uint8_t depth) {
        if (transport != CFG_TRANSPORT_PCM) {
            pc.audio_formats.push_back({SendspinCodecFormat::FLAC, (uint8_t)AUDIO_PIPE_CHANNELS, r, depth});
        }
        if (transport != CFG_TRANSPORT_FLAC) {
            pc.audio_formats.push_back({SendspinCodecFormat::PCM, (uint8_t)AUDIO_PIPE_CHANNELS, r, depth});
        }
    };
    for (unsigned i = 0; i < n_rates; i++) {
        add(rates[i], bits);
    }
    if (bits != 16) {
        for (unsigned i = 0; i < n_rates; i++) {
            add(rates[i], 16);
        }
    }
    size_t capacity = buffer_capacity();
    pc.audio_buffer_capacity = capacity;
    pc.min_buffer_ms = min_buffer_ms(capacity);
    pc.fixed_delay_us = 0;
    pc.initial_output_delay_ms = (uint16_t)cfg_get_output_delay_ms();
    pc.required_lead_time_ms = (uint16_t)(PlayerRoleConfig::pipeline_lead_time_ms(pc.extra_startup_silence_ms) +
                                          s_cfg.pipe_ms + PACKET_AHEAD_MS);
    // The sync task decodes; its stack stays internal for speed.
    pc.psram_stack = false;
    // The decode (output) buffer is the decoder's working memory: internal
    // RAM when it fits the budget of ss_decmem.c, which turns this request
    // into PSRAM first otherwise.
    pc.decode_buffer_location = MemoryLocation::PREFER_INTERNAL;
    pc.priority = PlayerRoleConfig::DEFAULT_SYNC_TASK_PRIORITY;

    PlayerRole &player = client->add_player(std::move(pc));
    const Listeners glue = listeners();
    player.set_listener(glue.player);
    player.set_output_delay_adjustable(true);
    player.update_volume(s_loop.volume);
    player.update_muted(s_muted.load());

    ControllerRole &controller = client->add_controller();
    controller.set_listener(glue.controller);

    client->set_listener(glue.client);
    client->set_network_provider(glue.network);
    client->set_persistence_provider(&s_store);
    client->set_unpaired_access_enabled(cfg_get_sendspin_guest());
    client->set_available(s_loop.available);

    s_notify_target.store(&player);
    s_owed.store(0);
#if CONFIG_SENDSPIN_PLAYER_LATE_RECOVERY
    // No sync task exists yet: the new connection's chunks start afresh.
    ss_late_connection_start();
#endif
    // No sync task exists yet: a new client starts with no rate change in progress.
    ss_rate_init(&s_rc);
    s_rc_answer_seen = s_rc_answer.load();
    s_rc_completed_seen = 0;
    s_rc_failed_seen = 0;
    s_offer_mask.store(s_offer_n != 0 ? mask : 0);
    ring_park_release();
    if (!client->start()) {
        ring_park_hold();  // the retry finds the region whole again
        if (buffer_auto_kb() != 0) {
            // Most likely the ring did not fit: the retry asks for less.
            s_buf_auto_step++;
            ESP_LOGW(TAG, "audio buffer of %u B did not start; next try %u KiB (0: the library's default)",
                     (unsigned)capacity, (unsigned)buffer_auto_kb());
        }
        ESP_LOGE(TAG, "Sendspin client did not start (internal free %u largest %u); retrying in %d s",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (int)(RESTART_RETRY_US / 1000000));
        s_notify_target.store(nullptr);
        while (s_notify_inflight.load() != 0) {
            vTaskDelay(1);
        }
        return false;
    }

    s_loop.player = &player;
    s_loop.controller = &controller;
    s_loop.client = std::move(client);
    s_buffer_bytes.store((uint32_t)capacity);
    s_delay_ms.store(player.get_output_delay_ms());
    s_running.store(true);
    s_client_starts.fetch_add(1);

    auto token = s_loop.client->client_pairing_token();
    portENTER_CRITICAL(&s_token_mux);
    s_token_valid = token.has_value();
    if (token) {
        std::memcpy(s_token, token->data(), token->size());
        s_token[token->size()] = '\0';
    }
    portEXIT_CRITICAL(&s_token_mux);

    const std::string &id = s_loop.client->client_id();
    char offer[48];
    offer_text(offer, sizeof(offer));
    ESP_LOGI(TAG,
             "client started: \"%s\", id %s, formats %s %s Hz %u-bit%s, buffer %u B, min buffer %u ms, "
             "guest access %s, internal free %u largest %u",
             name, id.c_str(), cfg_transport_name(transport), offer, (unsigned)bits,
             bits != 16 ? " (16-bit fallback)" : "", (unsigned)capacity,
             (unsigned)min_buffer_ms(capacity), cfg_get_sendspin_guest() ? "on" : "off",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    return true;
}

void restart_client(const char *why)
{
    ESP_LOGI(TAG, "restarting the Sendspin client (%s)", why);
    destroy_client(true);
    if (!build_client()) {
        s_loop.retry_at_us = now_us() + RESTART_RETRY_US;
    }
}

// --- mDNS ------------------------------------------------------------------

void mdns_apply_name()
{
    char name[CFG_PLAYER_NAME_MAX];
    char host[CFG_HOSTNAME_MAX];
    cfg_get_player_name(name);
    cfg_get_hostname(host);
    mdns_hostname_set(host);
    mdns_instance_name_set(name);
    mdns_service_instance_name_set(SERVICE_TYPE, SERVICE_PROTO, name);
    mdns_service_txt_item_set(SERVICE_TYPE, SERVICE_PROTO, "name", name);
}

esp_err_t mdns_start()
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        return err;
    }
    char name[CFG_PLAYER_NAME_MAX];
    char host[CFG_HOSTNAME_MAX];
    cfg_get_player_name(name);
    cfg_get_hostname(host);
    mdns_hostname_set(host);
    mdns_instance_name_set(name);
    mdns_txt_item_t txt[] = {
        {"path", "/sendspin"},
        {"name", name},
    };
    return mdns_service_add(name, SERVICE_TYPE, SERVICE_PROTO, SendspinClientConfig::DEFAULT_SERVER_PORT, txt,
                            sizeof(txt) / sizeof(txt[0]));
}

void mdns_announce()
{
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta != nullptr) {
        mdns_netif_action(sta, (mdns_event_actions_t)(MDNS_EVENT_ENABLE_IP4 | MDNS_EVENT_ANNOUNCE_IP4));
    }
}

// --- Unpair ------------------------------------------------------------------------

bool is_pairing_key(const char *key)
{
    return std::strncmp(key, persistence_keys::RECORD_SLOT_PREFIX, std::strlen(persistence_keys::RECORD_SLOT_PREFIX)) ==
               0 ||
           std::strcmp(key, persistence_keys::PAIRING_PSK) == 0 || std::strcmp(key, persistence_keys::LAST_PLAYED) == 0;
}

// Erases every pairing record, their order, the pairing PSK (so the token
// changes) and the last-playback server; keeps the keypair (client id).
esp_err_t erase_pairings()
{
    if (!s_nvs_ok) {
        return ESP_ERR_INVALID_STATE;
    }
    std::vector<std::string> keys;
    nvs_iterator_t it = nullptr;
    esp_err_t err = nvs_entry_find_in_handle(s_nvs, NVS_TYPE_ANY, &it);
    while (err == ESP_OK) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        if (is_pairing_key(info.key)) {
            keys.emplace_back(info.key);
        }
        err = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);
    for (const auto &k : keys) {
        err = nvs_erase_key(s_nvs, k.c_str());
        if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
            return err;
        }
    }
    return nvs_commit(s_nvs);
}

// --- Player task ----------------------------------------------------------------

void handle_button(bt_source_button_t b)
{
    switch (b) {
    case BT_SOURCE_BUTTON_PLAY:
    case BT_SOURCE_BUTTON_PAUSE: {
        // Speakers differ in what their play/pause key sends; toggle on the
        // group's state either way.
        bool playing = s_group_playing.load() || s_lib_stream.load();
        if (!playing) {
            send_controller(SendspinControllerCommand::PLAY);
        } else if (command_supported(SendspinControllerCommand::PAUSE)) {
            send_controller(SendspinControllerCommand::PAUSE);
        } else {
            send_controller(SendspinControllerCommand::STOP);
        }
        break;
    }
    case BT_SOURCE_BUTTON_STOP:
        send_controller(SendspinControllerCommand::STOP);
        break;
    case BT_SOURCE_BUTTON_NEXT:
        send_controller(SendspinControllerCommand::NEXT);
        break;
    case BT_SOURCE_BUTTON_PREVIOUS:
        send_controller(SendspinControllerCommand::PREVIOUS);
        break;
    case BT_SOURCE_BUTTON_VOLUME_UP:
    case BT_SOURCE_BUTTON_VOLUME_DOWN: {
        // With absolute volume the speaker changes its own volume and sends
        // a notification; without it the keys step the player volume.
        if (s_loop.abs_volume) {
            break;
        }
        int v = s_loop.volume + (b == BT_SOURCE_BUTTON_VOLUME_UP ? VOLUME_STEP : -(int)VOLUME_STEP);
        v = std::clamp(v, 0, 100);
        apply_volume((uint8_t)v);
        if (s_loop.player != nullptr) {
            s_loop.player->update_volume((uint8_t)v);
        }
        schedule_volume_save();
        break;
    }
    }
}

void handle_remote_volume(uint8_t v)
{
    if (now_us() - s_loop.volume_sent_us < VOLUME_ECHO_US || v == s_loop.volume) {
        return;
    }
    // Changed on the speaker: it applies it itself; tell the server.
    s_loop.volume = v;
    s_volume.store(v);
    audio_pipe_set_gain(s_cfg.pipe, AUDIO_PIPE_GAIN_UNITY);
    if (s_loop.player != nullptr) {
        s_loop.player->update_volume(v);
    }
    schedule_volume_save();
}

void handle_cfg(cfg_key_t key)
{
    switch (key) {
    case CFG_KEY_OUTPUT_DELAY: {
        uint16_t v = (uint16_t)cfg_get_output_delay_ms();
        if (s_loop.player != nullptr && s_loop.player->get_output_delay_ms() != v) {
            s_loop.player->update_output_delay(v);
        }
        s_delay_ms.store(v);
        break;
    }
    case CFG_KEY_PLAYER_NAME:
        mdns_apply_name();
        restart_client("player name changed");
        break;
    case CFG_KEY_TRANSPORT:
        restart_client("transport changed");
        break;
    case CFG_KEY_SENDSPIN_BUF:
        restart_client("buffer size changed");
        break;
    case CFG_KEY_SENDSPIN_GUEST:
        if (s_loop.client) {
            s_loop.client->set_unpaired_access_enabled(cfg_get_sendspin_guest());
        }
        ESP_LOGI(TAG, "unpaired access %s", cfg_get_sendspin_guest() ? "on" : "off");
        break;
    case CFG_KEY_VOLUME: {
        // Set on the console ("set volume N"); the player's own saves come
        // back here with the value it already has.
        uint8_t v = (uint8_t)std::min<uint32_t>(cfg_get_volume(), 100);
        if (v != s_loop.volume) {
            apply_volume(v);
            if (s_loop.player != nullptr) {
                s_loop.player->update_volume(v);
            }
        }
        break;
    }
    case CFG_KEY_RING:
        ESP_LOGI(TAG, "the new ring depth applies after a reboot");
        break;
    default:
        break;
    }
}

void handle(const Message &m)
{
    switch (m.msg) {
    case Msg::BT_STATE:
        break; // housekeeping() reads the link state
    case Msg::BT_REMOTE_VOLUME:
        handle_remote_volume((uint8_t)m.arg);
        break;
    case Msg::BT_ABS_VOLUME:
        s_loop.abs_volume = m.arg != 0;
        // Push the player's volume to the speaker, or back to the pipe gain.
        apply_volume(s_loop.volume);
        break;
    case Msg::BT_BUTTON:
        handle_button((bt_source_button_t)m.arg);
        break;
    case Msg::CONSOLE_CMD:
        send_controller((SendspinControllerCommand)m.arg);
        break;
    case Msg::PUBLISH_STATE:
        if (s_loop.client) {
            s_loop.client->publish_state();
        }
        break;
    case Msg::CFG_CHANGED:
        handle_cfg((cfg_key_t)m.arg);
        break;
    case Msg::WIFI_UP:
        mdns_announce();
        break;
    case Msg::UNPAIR: {
        destroy_client();
        esp_err_t err = erase_pairings();
        s_unpair_result.store(err);
        xSemaphoreGive(s_unpair_done);
        if (err == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(300));
            // Deliberate: refused only while a fresh update is on probation
            // (cfg_restart.h); the pairings are erased either way and the
            // next restart applies it.
            if (cfg_restart(false) != ESP_OK) {
                ESP_LOGW(TAG, "unpair: restart postponed until the update is confirmed");
            }
        }
        s_loop.retry_at_us = now_us();
        break;
    }
    case Msg::RESTART:
        restart_client("requested");
        break;
    case Msg::RESTART_LATE:
        // The server's socket queue goes with the connection (ss_late.h).
        restart_client("every chunk arrives late");
        break;
    case Msg::SET_PIPE:
        // The sync task writes into the pipe and goes away with the client;
        // gain and mute are carried over before the new client starts.
        if (s_new_pipe == s_cfg.pipe && s_new_offer_n == s_offer_n &&
            std::equal(s_new_offer, s_new_offer + s_new_offer_n, s_offer)) {
            xSemaphoreGive(s_pipe_done);   // the same pipe and offer: nothing to restart
            break;
        }
        destroy_client(true);
        s_offer_n = s_new_offer_n;
        std::copy(s_new_offer, s_new_offer + s_new_offer_n, s_offer);
        s_cfg.pipe = s_new_pipe;
        s_cfg.pipe_ms = s_new_pipe_ms;
        s_rate.store(audio_pipe_rate(s_cfg.pipe));
        s_bits.store((uint8_t)audio_pipe_bits(s_cfg.pipe));
        s_owed.store(0);
        s_virt_end_us.store(0);
        s_discarding.store(false);
        audio_pipe_set_mute(s_cfg.pipe, s_muted.load());
        apply_volume(s_loop.volume);
        {
            // The offer, not the pipe's rate: the pipe stays at the link's rate until the link moves.
            char offer[48];
            offer_text(offer, sizeof(offer));
            ESP_LOGI(TAG, "offer now %s Hz %u-bit (pipe %u Hz); restarting the Sendspin client", offer,
                     (unsigned)s_bits.load(), (unsigned)s_rate.load());
        }
        if (!build_client()) {
            s_loop.retry_at_us = now_us() + RESTART_RETRY_US;
        }
        xSemaphoreGive(s_pipe_done);
        break;
    case Msg::RETUNE: {
        // The link runs at another rate: the pipe follows while empty.
        const uint32_t rate = m.arg;
        const bool ok = retune_pipe(rate);
        if (ok) {
            ESP_LOGI(TAG, "pipe now at %u Hz", (unsigned)rate);
        } else {
            ESP_LOGE(TAG, "the pipe cannot hold %u ms at %u Hz", (unsigned)s_cfg.pipe_ms, (unsigned)rate);
        }
        break;
    }
    }
}

void housekeeping()
{
    int64_t now = now_us();
    SendspinClient *c = s_loop.client.get();

    if (c == nullptr && s_loop.retry_at_us != 0 && now >= s_loop.retry_at_us) {
        s_loop.retry_at_us = 0;
        if (!build_client()) {
            s_loop.retry_at_us = now + RESTART_RETRY_US;
        }
        c = s_loop.client.get();
    }

    if (c != nullptr) {
#if CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS
        const bool connected = c->is_connected();
        if (s_connected.exchange(connected) && !connected) {
            ss_sync_connection_lost();
        }
#else
        s_connected.store(c->is_connected());
#endif
        s_paired.store(c->is_paired());
        s_time_synced.store(c->is_time_synced());
    }

    // The format the server chose for this stream, once per stream.
    if (!s_fmt_logged && s_lib_stream.load() && s_loop.player != nullptr) {
        auto info = s_loop.player->stream_info();
        if (info) {
            s_fmt_logged = true;
            uint8_t codec = info->codec == SendspinCodecFormat::FLAC  ? 1
                          : info->codec == SendspinCodecFormat::PCM   ? 2
                          : info->codec == SendspinCodecFormat::OPUS  ? 3 : 0;
            s_fmt_codec.store(codec);
            s_fmt_rate.store(info->sample_rate);
            s_fmt_bits.store(info->bit_depth);
            ESP_LOGI(TAG, "server stream format: %s %u Hz %u ch %u-bit (pipe %u Hz %u-bit)",
                     sendspin_player_codec_name(codec), (unsigned)info->sample_rate, (unsigned)info->channels,
                     (unsigned)info->bit_depth, (unsigned)s_rate.load(), (unsigned)s_bits.load());
        }
    }

    // End of the linger after a stream end: let the A2DP stream suspend.
    if (s_loop.linger_until_us != 0 && now >= s_loop.linger_until_us) {
        s_loop.linger_until_us = 0;
        if (!s_lib_stream.load()) {
            bt_source_stream_stop();
        }
    }

    // Availability follows the speaker link, with a hold-off for short drops.
    int st = s_link_state.load();
    bool link_up = st == BT_SOURCE_STATE_CONNECTED || st == BT_SOURCE_STATE_STREAMING;
    if (link_up) {
        s_loop.link_down_since_us = 0;
        if (!s_loop.available) {
            s_loop.available = true;
            if (c != nullptr) {
                c->set_available(true);
            }
            ESP_LOGI(TAG, "speaker back: reported available");
        }
    } else if (s_loop.link_down_since_us == 0) {
        s_loop.link_down_since_us = now;
    } else if (s_loop.available &&
               now - s_loop.link_down_since_us > (int64_t)SENDSPIN_PLAYER_UNAVAILABLE_AFTER_S * 1000000) {
        s_loop.available = false;
        if (c != nullptr) {
            c->set_available(false);
        }
        ESP_LOGW(TAG, "no speaker for %d s: reported unavailable", SENDSPIN_PLAYER_UNAVAILABLE_AFTER_S);
    }
    s_available.store(s_loop.available);

    // Store the volume once it has settled, outside streams: a flash write
    // stops code execution from flash on both cores, which the stream task
    // and the encoder need.
    if (s_loop.volume_dirty && now >= s_loop.volume_save_at_us && !s_lib_stream.load()) {
        s_loop.volume_dirty = false;
        cfg_set_volume(s_loop.volume);
    }
}

void player_task(void *arg)
{
    (void)arg;
    uint32_t v = cfg_get_volume();
    s_loop.volume = (uint8_t)std::min<uint32_t>(v, 100);
    apply_volume(s_loop.volume);
    s_delay_ms.store((uint16_t)cfg_get_output_delay_ms());

    if (!build_client()) {
        s_loop.retry_at_us = now_us() + RESTART_RETRY_US;
    }
    for (;;) {
        Message m;
        TickType_t wait = pdMS_TO_TICKS(LOOP_MS);
        while (xQueueReceive(s_queue, &m, wait) == pdTRUE) {
            handle(m);
            wait = 0;
        }
        if (s_loop.client) {
            s_loop.client->loop();
        }
        housekeeping();
    }
}

} // namespace

namespace ss_player {

void post(Msg msg, uint32_t arg)
{
    if (s_queue == nullptr) {
        return;
    }
    Message m{msg, arg};
    if (xQueueSend(s_queue, &m, 0) != pdTRUE) {
        ESP_LOGW(TAG, "player task queue full; message %u dropped", (unsigned)msg);
    }
}

} // namespace ss_player

namespace {

void on_cfg_change(cfg_key_t key, void *ctx)
{
    (void)ctx;
    post(Msg::CFG_CHANGED, (uint32_t)key);
}

void on_wifi_state(bool up, void *ctx)
{
    (void)ctx;
    if (up) {
        post(Msg::WIFI_UP, 0);
    }
}

} // namespace

// --- Public functions -----------------------------------------------------------

extern "C" esp_err_t sendspin_player_start(const sendspin_player_config_t *cfg)
{
    if (cfg == nullptr || cfg->pipe == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_queue != nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    if (cfg->offer_n > SENDSPIN_PLAYER_OFFER_MAX || (cfg->offer_n != 0 && cfg->offer == nullptr)) {
        return ESP_ERR_INVALID_ARG;
    }
    s_cfg = *cfg;
    s_offer_n = cfg->offer_n;
    if (cfg->offer_n != 0) {
        std::copy(cfg->offer, cfg->offer + cfg->offer_n, s_offer);
    }
    s_cfg.offer = nullptr;   // copied: the caller's array need not outlive the call
    s_rate.store(audio_pipe_rate(cfg->pipe));
    s_bits.store((uint8_t)audio_pipe_bits(cfg->pipe));

    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &s_nvs);
    s_nvs_ok = err == ESP_OK;
    if (!s_nvs_ok) {
        // The client still runs, with a new identity and no pairings each boot.
        ESP_LOGE(TAG, "NVS namespace %s: %s; pairings will not be kept", NVS_NS, esp_err_to_name(err));
    }

    s_queue = xQueueCreate(32, sizeof(Message));
    s_unpair_done = xSemaphoreCreateBinary();
    s_pipe_done = xSemaphoreCreateBinary();
    s_write_gate = xSemaphoreCreateMutex();
    if (s_queue == nullptr || s_unpair_done == nullptr || s_pipe_done == nullptr || s_write_gate == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    err = mdns_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mDNS: %s; servers will not discover the player", esp_err_to_name(err));
    }

    progress_attach();
    ESP_ERROR_CHECK(cfg_on_change(on_cfg_change, nullptr));
    wifi_register_state_cb(on_wifi_state, nullptr);
    ss_console_register();

    if (xTaskCreatePinnedToCore(player_task, "sendspin", s_cfg.task_stack, nullptr, s_cfg.task_priority, &s_task,
                                s_cfg.task_core) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

#if CONFIG_SENDSPIN_PLAYER_LATE_RECOVERY
extern "C" void sendspin_player_late_restart(void)
{
    post(Msg::RESTART_LATE, 0);
}
#endif

extern "C" void sendspin_player_bt_event(const bt_source_event_t *evt)
{
    switch (evt->id) {
    case BT_SOURCE_EVT_STATE:
        if (s_link_state.exchange(evt->state) != evt->state) {
            s_link_since_us.store(now_us());
        }
        post(Msg::BT_STATE, evt->state);
        break;
    case BT_SOURCE_EVT_REMOTE_VOLUME:
        post(Msg::BT_REMOTE_VOLUME, evt->volume);
        break;
    case BT_SOURCE_EVT_ABS_VOLUME:
        post(Msg::BT_ABS_VOLUME, evt->abs_volume_supported ? 1 : 0);
        break;
    case BT_SOURCE_EVT_BUTTON:
        post(Msg::BT_BUTTON, evt->button);
        break;
    default:
        break;
    }
}

namespace {
esp_err_t replace(audio_pipe_t *pipe, uint32_t pipe_ms, const uint32_t *rates, unsigned n)
{
    if (pipe == nullptr || n > SENDSPIN_PLAYER_OFFER_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    for (unsigned i = 0; i < n; i++) {
        if (ss_rate_bit(rates[i]) == 0 || (i > 0 && rates[i] >= rates[i - 1])) {
            return ESP_ERR_INVALID_ARG;   // a rate the bridge cannot run, or not highest first
        }
    }
    if (s_queue == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_pipe_done, 0);
    s_new_pipe = pipe;
    s_new_pipe_ms = pipe_ms;
    s_new_offer_n = n;
    std::copy(rates, rates + n, s_new_offer);
    Message m{Msg::SET_PIPE, 0};
    if (xQueueSend(s_queue, &m, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    if (xSemaphoreTake(s_pipe_done, pdMS_TO_TICKS(15000)) != pdTRUE) {
        ESP_LOGE(TAG, "the player task did not take the new pipe");
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}
} // namespace

extern "C" esp_err_t sendspin_player_set_pipe(audio_pipe_t *pipe, uint32_t pipe_ms)
{
    // The offer stays; with none, the new pipe's rate is listed.
    return replace(pipe, pipe_ms, s_offer, s_offer_n);
}

extern "C" esp_err_t sendspin_player_set_offer(audio_pipe_t *pipe, uint32_t pipe_ms, const uint32_t *rates,
                                               unsigned n)
{
    return replace(pipe, pipe_ms, rates, n);
}

extern "C" esp_err_t sendspin_player_retune(uint32_t rate_hz)
{
    if (ss_rate_bit(rate_hz) == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_queue == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    Message m{Msg::RETUNE, rate_hz};
    return xQueueSend(s_queue, &m, pdMS_TO_TICKS(1000)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}
