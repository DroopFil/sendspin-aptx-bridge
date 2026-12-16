/*
 * sendspin_player: the bridge's Sendspin player. Music Assistant (or any
 * Sendspin server) connects to it over Wi-Fi; the decoded PCM goes into the
 * audio_pipe that bt_source streams to the speaker. C façade over the
 * sendspin-cpp library (C++); nothing of the library shows through here.
 *
 * What it does
 *   - Advertises itself with mDNS (_sendspin._tcp, TXT path=/sendspin and
 *     name=<player name>) and accepts the server's WebSocket connection on
 *     port 8928.
 *   - Player role: stereo at the pipe's sample width and at the rates of the
 *     offer (sendspin_player_set_offer(): the rates the speaker link can
 *     run, highest first; without one, the pipe's rate alone, as the
 *     application created the pipe from the "rate" and "bits" settings), so
 *     nothing is resampled. The codec list comes
 *     from the "transport" setting: auto = FLAC then PCM, flac, pcm. A
 *     24-bit pipe offers the same codecs at 16 bits after the 24-bit ones,
 *     for a server that cannot produce 24 bits; the pipe widens them. The
 *     server takes the first entry it can produce; the format it announces
 *     is logged at each stream start and shown in the statistics.
 *   - Controller role: the speaker's play/pause/next/previous/stop buttons
 *     become commands to the server.
 *   - Volume and mute from the server: AVRCP absolute volume on the speaker
 *     when it has it, otherwise a software gain in the pipe. Speaker-side
 *     volume changes are reported back to the server. The volume is stored
 *     a few seconds after it settles (and not while a stream plays, see
 *     below) and restored at start.
 *   - Pairing records and the client identity are kept in their own NVS
 *     namespace ("sendspin"), apart from the bridge settings, so a settings
 *     factory reset keeps the pairing.
 *
 * Threads
 *   - One task of its own (the library's "main loop"): creates, starts and
 *     restarts the client, runs all library callbacks except the audio
 *     output, and every call that the library restricts to its main loop.
 *     Everything else in this header only posts to that task or reads
 *     snapshots, so it may be called from any task.
 *   - The library's own threads: SsSync (decode and audio output, priority
 *     6), SsProto (protocol, priority 5) and the HTTP server task that
 *     reads the audio connection. ss_threads.c places them by link-time
 *     wrappers (SENDSPIN_PLAYER_*_TASK_CORE and *_TASK_PRIO, "sendspin
 *     threads"). By default SsSync and SsProto stay unpinned
 *     (CONFIG_PTHREAD_DEFAULT_CORE_NO_AFFINITY=y): on core 0 alone they
 *     saturate it together with both radio stacks, on core 1 alone together
 *     with the stream task and its encoder; unpinned they use the time
 *     either core leaves (the stream task has the higher priority and
 *     preempts them). The HTTP server task goes to core 0 at priority 17,
 *     below the radio and network-stack tasks there, so its per-byte
 *     receive work does not compete with the decoder and the encoder.
 *   - bt_source's stream task calls the progress callback this component
 *     installs; it only does atomic arithmetic and a short library call.
 *
 * Audio accounting (why the numbers must add up)
 *   The library counts every frame its output accepted as queued until the
 *   output reports it played (notify_audio_played). Its playback position
 *   is "finish time of the last report + duration still queued"; a frame
 *   accepted and never reported shifts that estimate late for the rest of
 *   the stream, and the library then drops or stretches audio to chase a
 *   wrong position. So every frame is reported exactly once:
 *   - Frames that bt_source takes from the pipe and sends are reported from
 *     its progress callback, with the time the last of them finishes
 *     playing at the speaker's input.
 *   - Frames still owed when the speaker link goes away (pipe contents and
 *     a packet the stream task had prepared but never sent) are reported as
 *     played at that moment.
 *   - While the link is down, audio is discarded at real-time pace and
 *     reported as played, so the library and the server keep their
 *     timeline and nothing stalls. The same applies to a write in a format
 *     the pipe cannot take (a rate not offered or another channel count;
 *     never advertised; defensive).
 *   - A write at an offered rate the link does not run yet (ss_rate.h):
 *     the old audio plays out while such writes take nothing, at most for
 *     the pipe depth plus a packet; then every frame still owed is reported
 *     played at once (forced), so all frames of the old rate are reported
 *     before any of the new, the application is asked for the rate (the
 *     rate request callback), and writes at the new rate are discarded and
 *     reported at real-time pace until the pipe has been retuned to it
 *     (sendspin_player_retune()). A request that fails leaves that rate
 *     discarded until the offer changes. Every accepted frame is still
 *     reported exactly once, in write order, across the change.
 *   - At the end of a stream (stop, pause, a server taking the player role
 *     away) the library has already dropped its own count; the pipe is
 *     flushed and nothing is reported for it.
 *
 * Delay and latency: which knob aligns rooms
 *   Audio passes three buffers after the library hands it over:
 *     1. the PCM pipe (the "ring" setting, ms),
 *     2. one encoded packet bt_source prepares ahead (one packet interval,
 *        a few ms to about 25 ms),
 *     3. the speaker: its Bluetooth receive buffer and its decoder.
 *   The progress timestamps already cover 1 and 2 (they are taken when a
 *   frame is due at the speaker's input), so the library knows about them
 *   without any configuration: fixed_delay_us stays 0. What no timestamp can
 *   see is 3. That is output_delay_ms: the "delay" setting, the same value
 *   Music Assistant shows as the player's output delay and may change; both
 *   ends write the same stored value. The library sends each frame to the
 *   output that much earlier, so that it leaves the speaker on time. To
 *   align this speaker with other rooms: if it sounds late, raise "delay";
 *   if it sounds early, lower it (0 is the floor: a bridge that is early
 *   even at 0 needs the other rooms delayed instead).
 *   required_lead_time_ms (startup lead asked of the server) is the
 *   library's own pipeline allowance plus the pipe depth plus one packet,
 *   because the server's audio must reach the speaker input through 1 and 2
 *   before its timestamp.
 *
 * Speaker availability
 *   While the speaker link is down the player keeps accepting and discards
 *   audio (see above). After the link has been down for
 *   SENDSPIN_PLAYER_UNAVAILABLE_AFTER_S the player reports itself
 *   unavailable to the server (the protocol's only notion for "cannot play
 *   now"): the server moves it to a stopped group of its own and stops
 *   offering it for playback. It reports available again as soon as the
 *   link is back; regrouping is then up to the user.
 *
 * Stream start and end
 *   A stream start wants the A2DP stream (bt_source_stream_start). A stream
 *   end flushes the pipe and stops the A2DP stream only after
 *   SENDSPIN_PLAYER_LINGER_MS: a skip, a seek that the server handles as a
 *   new stream, or a quick pause/resume then does not suspend and restart
 *   the A2DP stream (several hundred ms of start-up on the speaker each
 *   time, and some speakers re-buffer or play a prompt). The cost is
 *   encoding silence for that long.
 *
 * Pairing and access (secure by default)
 *   Only servers that hold a pairing record may play ("sendspin_guest off").
 *   Pairing needs nothing but the serial console:
 *     1. "sendspin token" prints the pairing token (SP:...).
 *     2. In Music Assistant, add the player and choose "Enter the pairing
 *        token"; paste the token.
 *   "sendspin_guest on" (set sendspin_guest on, or "sendspin guest on")
 *   lets servers without a record play as well (Music Assistant approves
 *   such guests automatically); it is stored in the bridge settings and is
 *   off again after a factory reset. "sendspin unpair confirm" forgets every
 *   pairing record and the pairing token (a new token is generated), keeps
 *   the client identity, and reboots.
 *
 * Settings that need a client restart
 *   The audio formats, the player name and the buffer size are part of the
 *   client's hello message and of its construction, and the library has no
 *   way to change them on a running client. The same holds for the offer:
 *   a different list restarts the client, an equal one does nothing. A change of "transport",
 *   "name" or "sendspin_buf" therefore stops the client, builds a new one
 *   and starts it (the library supports stop()/start() cycles; the identity
 *   and pairing records come back from NVS). A running stream ends; the
 *   server reconnects within seconds. A change of "ring" changes the pipe
 *   and applies after a reboot. A change of "rate" or "bits" makes the
 *   application create a new pipe and hand it over
 *   (sendspin_player_set_pipe()), which restarts the client the same way.
 *
 * Memory (PSRAM is required)
 *   The library's audio buffer (sendspin_buf, default about
 *   1 MB; the ring the library allocates is somewhat larger), its inbound
 *   ring, Noise buffers and decode buffer are placed in PSRAM; the stacks
 *   of SsSync, SsProto and the HTTP server stay internal unless
 *   CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM is set, in which case SsProto
 *   and the HTTP server move to PSRAM (they never write flash, and their
 *   work is not timing critical). A smaller sendspin_buf lowers
 *   min_buffer_ms to what still fits the buffer.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "audio_pipe.h"
#include "bt_source.h"
#include "esp_err.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SENDSPIN_PLAYER_LINGER_MS           10000
#define SENDSPIN_PLAYER_UNAVAILABLE_AFTER_S 60
/* Volume is stored this long after the last change, outside streams. */
#define SENDSPIN_PLAYER_VOLUME_SAVE_MS      5000
/* Rates an offer can list (44.1, 48, 88.2, 96 kHz). */
#define SENDSPIN_PLAYER_OFFER_MAX           4

typedef struct {
    audio_pipe_t *pipe;            /* PCM ring that bt_source reads (bt_source_set_pipe) */
    uint32_t pipe_ms;              /* its depth in ms, as created */
    const char *software_version;  /* reported in client/hello; NULL omits it */
    int task_core;                 /* core of the player task */
    unsigned task_priority;        /* below the library's threads (5, 6) */
    uint32_t task_stack;           /* bytes, internal; client start (key generation) and NVS run here.
                                    * The default is sized to the deepest of those with a margin
                                    * (task_stack_free, "stk=" in the SS line) */
    const uint32_t *offer;         /* the first client's offer, as for sendspin_player_set_offer(); */
    unsigned offer_n;              /* ... 0: the pipe's rate alone */
} sendspin_player_config_t;

#define SENDSPIN_PLAYER_CONFIG_DEFAULT() { \
    .pipe = NULL,                          \
    .pipe_ms = 200,                        \
    .software_version = NULL,              \
    .task_core = 0,                        \
    .task_priority = 4,                    \
    .task_stack = 5632,                    \
    .offer = NULL,                         \
    .offer_n = 0,                          \
}

/*
 * Starts mDNS, the player task and the Sendspin client. Requires cfg_init(),
 * the default event loop, wifi_start_sta() (for the station netif mDNS
 * binds to) and bt_source_init(). Installs bt_source's progress callback,
 * registers the "sendspin" console command and a status provider, and
 * listens for setting changes (delay, transport, name, sendspin_buf,
 * sendspin_guest). Call once.
 */
esp_err_t sendspin_player_start(const sendspin_player_config_t *cfg);

/*
 * Forward every bt_source event here (from the application's bt_source
 * event callback). Uses: link state (audio output, availability), remote
 * and absolute volume, buttons. Never blocks.
 */
void sendspin_player_bt_event(const bt_source_event_t *evt);

typedef struct {
    bool running;            /* client started */
    bool connected;          /* a server connection is admitted */
    bool paired;             /* ... and it is a paired session */
    bool time_synced;
    bool streaming;          /* the library has a stream active */
    bool available;          /* as reported to the server */
    bool guest;              /* unpaired access enabled */
    bool discarding;         /* audio is being discarded (no speaker link) */
    uint8_t volume;          /* 0..100 */
    bool muted;
    uint16_t output_delay_ms;
    int32_t sync_error_us;   /* time filter error estimate, last reported */
    uint32_t buffer_bytes;   /* audio_buffer_capacity in use */
    uint32_t client_starts;  /* client (re)starts since boot */
    uint32_t stream_starts;
    uint32_t stream_ends;
    uint64_t frames_written;    /* accepted into the pipe */
    uint64_t frames_reported;   /* reported played from the Bluetooth progress */
    uint64_t frames_forced;     /* owed frames reported played when the link went away */
    uint64_t frames_discarded;  /* discarded and reported (no link, foreign format) */
    uint64_t frames_flushed;    /* dropped at stream end (the library dropped its count too) */
    uint32_t short_writes;      /* pipe writes that timed out before taking everything */
    uint32_t commands_sent;     /* controller commands from speaker buttons */
    uint32_t task_stack_free;   /* player task stack high-water mark, bytes */
    uint32_t pipe_rate;         /* format of the pipe = the formats offered */
    uint8_t pipe_bits;
    uint8_t stream_codec;       /* what the server announced for the current or last stream: */
    uint32_t stream_rate;       /* codec (sendspin_player_codec_name()), rate, bit depth; 0 none yet */
    uint8_t stream_bits;
    uint32_t rate_requests;     /* rate changes asked of the application */
    uint32_t rate_completed;    /* ... that ended with the pipe at the rate */
    uint32_t rate_failed;       /* ... that did not reach it */
    uint8_t offer_mask;         /* offered rates, bit 0 44.1, 1 48, 2 88.2, 3 96 kHz; 0: the pipe's rate alone */
} sendspin_player_stats_t;

void sendspin_player_get_stats(sendspin_player_stats_t *st);

/*
 * Time-sync health (CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS).
 *
 * The library measures the server clock in bursts of time messages, about
 * one burst every nine seconds. A reply that comes too late is the first
 * sign of a Wi-Fi link that does not deliver in time, long before the
 * received rate falls; a lost sync is the next. The library reports both
 * only as warning lines, which the player counts (ss_sync.c); it reports
 * the end of every burst while the clock is synced.
 *
 * Counters run since boot and may wrap; the reader takes differences.
 * counting is false when the build cannot see the lines (log format other
 * than version 1, log ceiling below warning) or the option is off: the
 * counters then stay at zero and mean nothing.
 *
 * sendspin_player_burst_wait_ms(): how long an activity of window_ms that
 * would take the radio away from Wi-Fi (a Bluetooth page) should wait so
 * that it neither meets a running burst nor one that comes due within the
 * window; 0 when it may start now, when no server is connected, or when
 * nothing is known yet. The caller adds its own margin to the window and
 * bounds how long it waits in total.
 */
typedef struct {
    bool counting;
    uint32_t bursts;          /* bursts completed while synced */
    uint32_t unanswered;      /* time messages that got no reply */
    uint32_t lost_sync;       /* losses of sync reported by the library */
    int64_t last_burst_us;    /* esp_timer time of the last completed burst; 0 none */
    uint32_t clock_fed;       /* measurements the time filter took (CLOCK_GATE builds; else bursts) */
} sendspin_player_sync_counters_t;

#if CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS
void sendspin_player_get_sync_counters(sendspin_player_sync_counters_t *out);
uint32_t sendspin_player_burst_wait_ms(uint32_t window_ms);
#else
static inline void sendspin_player_get_sync_counters(sendspin_player_sync_counters_t *out)
{
    out->counting = false;
    out->bursts = 0;
    out->unanswered = 0;
    out->lost_sync = 0;
    out->last_burst_us = 0;
    out->clock_fed = 0;
}
static inline uint32_t sendspin_player_burst_wait_ms(uint32_t window_ms)
{
    (void)window_ms;
    return 0;
}
#endif

/*
 * The audio connection's peer when it is IPv4 (ss_audio_peer.h): address
 * in network order, port in host order. false while no audio connection
 * is known or its peer is IPv6. Cheap (a copy under a spinlock).
 */
bool sendspin_player_audio_peer_v4(uint32_t *addr, uint16_t *port);

/*
 * Audio lead held on the device (CONFIG_SENDSPIN_PLAYER_LEAD, ss_lead.cpp):
 * the newest received chunk's play time on the local clock minus now, in
 * ms; negative when even that chunk is late. false while nothing is known
 * (no chunk received, none decoded yet) or without the option.
 */
#if CONFIG_SENDSPIN_PLAYER_LEAD
bool sendspin_player_get_lead_ms(int32_t *lead_ms);
/* Time until the first chunk of the current start (a stream start, a
 * restart or a track change) plays, in ms; negative once it played. */
bool sendspin_player_get_start_ms(int32_t *to_first_ms);
#else
static inline bool sendspin_player_get_start_ms(int32_t *to_first_ms)
{
    (void)to_first_ms;
    return false;
}
static inline bool sendspin_player_get_lead_ms(int32_t *lead_ms)
{
    (void)lead_ms;
    return false;
}
#endif

/*
 * Start lead (CONFIG_SENDSPIN_PLAYER_LEAD): true while the link needs more
 * time than usual to deliver a stream's first chunks (the coexistence
 * policy's proven table of a high-rate stream). The player then announces a
 * start lead larger by CONFIG_SENDSPIN_PLAYER_START_LEAD_MS ("sendspin
 * startlead"), so the server stamps the first chunk of a start or a track
 * change that much later: the track starts later, the clock is unchanged.
 */
#if CONFIG_SENDSPIN_PLAYER_LEAD
void sendspin_player_set_start_lead_high(bool high);
#else
static inline void sendspin_player_set_start_lead_high(bool high)
{
    (void)high;
}
#endif


/*
 * Pacing of the bridge's own TCP transmissions on the audio connection
 * (CONFIG_SENDSPIN_PLAYER_TCP_PACING, ss_tcp_pace.c): counters since boot.
 * Without the option all are zero and on is false.
 */
typedef struct {
    bool on;              /* ACK coalescing active (ack_every > 2) */
    uint32_t held;        /* immediate ACKs held back */
    uint32_t timer_acks;  /* held ACKs sent by the hold timer */
    uint32_t wnd_updates; /* window updates sent by the paced threshold */
    uint32_t wnd_low;     /* window updates sent early by the low-window guard */
    uint32_t wnd_skipped; /* updates lwIP would have sent at once and pacing left out */
} sendspin_player_tcp_pace_t;

#if CONFIG_SENDSPIN_PLAYER_TCP_PACING
void sendspin_player_get_tcp_pace(sendspin_player_tcp_pace_t *out);
#else
static inline void sendspin_player_get_tcp_pace(sendspin_player_tcp_pace_t *out)
{
    out->on = false;
    out->held = 0;
    out->timer_acks = 0;
    out->wnd_updates = 0;
    out->wnd_low = 0;
    out->wnd_skipped = 0;
}
#endif

/* "flac", "pcm", "opus" or "none" for sendspin_player_stats_t.stream_codec. */
const char *sendspin_player_codec_name(uint8_t codec);

/*
 * Replace the pipe (a new rate or sample width): the client is stopped,
 * the player switches to the new pipe (gain and mute carried over) and a
 * new client starts with formats at the new pipe's rate and width. Returns
 * once the old pipe is no longer written. A running stream ends; the server
 * reconnects within seconds and does not always resume playback by itself.
 * Must not be called from the player task or a bt_source event callback.
 */
esp_err_t sendspin_player_set_pipe(audio_pipe_t *pipe, uint32_t pipe_ms);

/*
 * The offer and the pipe together: `rates` (n of them, 0 for the pipe's
 * rate alone) highest first, each one the bridge can run; `pipe` the pipe
 * to write (the current one to keep it; it must be allocated for the
 * highest rate listed). When both are unchanged nothing happens; otherwise
 * the client restarts once, as with sendspin_player_set_pipe(). Same
 * calling rules.
 */
esp_err_t sendspin_player_set_offer(audio_pipe_t *pipe, uint32_t pipe_ms, const uint32_t *rates, unsigned n);

/*
 * Rate request: called from the library's sync task when a stream at an
 * offered rate needs the link at that rate (see "Audio accounting"). Must
 * only post (no blocking); answer with sendspin_player_rate_result().
 */
typedef void (*sendspin_player_rate_cb_t)(uint32_t rate_hz, void *ctx);
void sendspin_player_set_rate_request_cb(sendspin_player_rate_cb_t cb, void *ctx);

/*
 * Answer to a rate request: ok with link_hz == requested_hz when the link
 * runs at the rate (after sendspin_player_retune() to it), otherwise a
 * failure (the rate is discarded until the offer changes). Any task.
 */
void sendspin_player_rate_result(uint32_t requested_hz, uint32_t link_hz, bool ok);

/*
 * The link now runs at rate_hz: the player flushes the pipe (reporting what
 * was owed as played) and retunes it to rate_hz at its depth in ms. Posts
 * to the player task; any task.
 */
esp_err_t sendspin_player_retune(uint32_t rate_hz);

/*
 * Other pages on the library's HTTP server (web_ui.h): cb is called with the
 * server (an httpd_handle_t) each time the library has started it, before
 * the library registers its own handler, so a component can add URI
 * handlers on the same port. The audio connection is still told apart from
 * such connections by its peer (ss_threads.h). Set it before
 * sendspin_player_start(); NULL removes it.
 */
typedef void (*sendspin_player_httpd_cb_t)(void *httpd);
void sendspin_player_set_httpd_cb(sendspin_player_httpd_cb_t cb);

#ifdef __cplusplus
}
#endif
