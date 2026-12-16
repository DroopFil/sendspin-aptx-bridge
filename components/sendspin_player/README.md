# sendspin_player

Sendspin player for the bridge: a Sendspin server (Music Assistant) connects
over Wi-Fi, the decoded PCM goes into the `audio_pipe` that `bt_source`
streams to the speaker. C++ glue around
the sendspin-cpp library behind the C façade
`include/sendspin_player.h`, which carries the contract: threads, audio
accounting, delay knobs, availability, pairing, restarts and memory.

## Dependencies

From the component registry (`idf_component.yml`):

- `sendspin/sendspin-cpp` 0.10.0, exact: the glue depends on the library's
  threading and accounting rules, which change between minor versions. It
  pulls in `bblanchon/arduinojson`, `esphome/noise-c`, `esphome/libsodium`,
  `esphome/micro-flac` and `espressif/esp_websocket_client`.
- `espressif/mdns` ~1.15.1.

The library's roles are chosen in sdkconfig (`CONFIG_SENDSPIN_ENABLE_*`):
player and controller on, everything else off. Where its threads run is
set by this component (`sendspin threads` below, and the header).

`CMakeLists.txt` relaxes one warning in the library build
(`missing-field-initializers`): the library initialises an ESP-IDF struct
that has gained a member it does not name; the omitted member is zero, which
keeps esp_http_server's own handling of control frames.

## Source layout

- `sendspin_player.cpp`: the shared state, the audio output (the library's
  sync task writes into the pipe, bt_source's progress callback reports
  what was played), the library's listener object and the statistics.
  The per-chunk path and its helpers stay in this one translation unit so
  that they are inlined; the hot-path linker fragments name this object
  and the listener's methods (`components/hot_path/`).
- `ss_client.cpp`: the player task (the library's main loop): client
  start, restart and teardown, messages from other tasks, volume, mDNS,
  pairing storage, and the public functions that post to the task.
- `ss_console.cpp`: the `sendspin` console command and the status line.
- `ss_player_priv.h`: the state, messages and constants these files
  share; private to the component.

Each subcommand of `sendspin` is a handler in `ss_console.cpp` that checks
its own arguments. An optional feature exposes its controls in its own
header (`ss_<feature>_ctl.h` or its normal header) and adds one guarded
block to `ss_console.cpp` (the handler, its table row `SS_SUB_*` and its
usage hint `SS_HINT_*`), and names those two macros once each, in the
table and in `SS_CMD_HINT`.
Feature files themselves do not depend on the console.

## Use

```c
sendspin_player_config_t sc = SENDSPIN_PLAYER_CONFIG_DEFAULT();
sc.pipe = pipe;            /* the pipe given to bt_source_set_pipe() */
sc.pipe_ms = ring_ms;      /* its depth */
ESP_ERROR_CHECK(sendspin_player_start(&sc));
/* and in the bt_source event callback: */
sendspin_player_bt_event(evt);
```

Requires `cfg_init()`, the default event loop, `wifi_start_sta()` and
`bt_source_init()` first.

## Console

```
bridge> sendspin token
OK token=SP:...
bridge> sendspin
OK sendspin=paired sync=yes stream=no audio=speaker avail=yes records=1 guest_access=off vol=50 delay=200 buffer=1000000
bridge> sendspin guest on
OK sendspin_guest=on
bridge> sendspin unpair confirm
OK pairings erased, rebooting
```

`sendspin restart` rebuilds the client (as a settings change of transport,
name or buffer size does).

`sendspin threads [SC SP PC PP [HC [HP]]]` shows or sets, until the next
reboot, the core and priority of the library's decode thread (SsSync),
protocol thread (SsProto) and WebSocket server task (httpd): core -1
(either), 0 or 1; priority 0 (the library's own) or 1..19. The server task
reads the audio connection; above the decode thread it drains the socket
as soon as data arrives, which matters when Wi-Fi shares the radio and the
data comes in bursts. The library
creates these with its own settings and no core affinity; link-time wrappers
of `esp_pthread_set_cfg()` and `httpd_start()` (`ss_threads.c`) apply the
layout when they are created, so it takes effect at the next client start
(`sendspin restart`). The Kconfig options `SENDSPIN_PLAYER_*_TASK_CORE` and
`*_TASK_PRIO` set the values at boot. The defaults leave the decode and
protocol threads as the library creates them and place the WebSocket
server task on core 0 at priority 17, below the radio and network-stack
tasks there: its per-byte receive work then no longer competes with the
decoder and the encoder on the other core when the stream catches up after
a delivery gap. `sendspin threads -1 0 -1 0 -1 0` restores the library's
own placement until the next reboot.

`sendspin flacdec [stream|lib]` (with `CONFIG_SENDSPIN_PLAYER_FLAC_STREAM`)
shows or selects, until the next reboot and from the next frame on, the
decoder of FLAC frames: the streaming decoder (`components/flac_stream`, the
default) or micro-flac's own. `sendspin syncwin [on|off]` (with
`CONFIG_SENDSPIN_PLAYER_SYNC_OVERRIDE`) shows or switches, from the next
chunk on, the window-by-window hand-off of FLAC chunks to the output (on by
default). Both exist to compare the two paths in one session.

`sendspin tcp [N HOLD UPD LOW]` (with `CONFIG_SENDSPIN_PLAYER_TCP_PACING`)
shows or sets, until the next reboot, the pacing of the bridge's own TCP
transmissions on the audio connection (`ss_tcp_pace.c`, docs/DECISIONS.md):
an ACK every Nth in-order segment (2 or less: lwIP's own), a held ACK sent
after HOLD ms at the latest, a window update once reading opened UPD bytes
(0: lwIP's threshold), and nothing held while the offered window is below
LOW bytes; with the counters of held ACKs, ACKs sent by the hold timer,
paced and early window updates, and updates left out. The statistics line
carries the same counters as `tcp=on|off/held/timer/wupd/wlow/wskip`.
`sendspin tcpwnd` shows the receive window the audio connection offered
since the previous call: the configured window, the smallest offered, how
often it was below 16 KB, and the ACKs sent.

`sendspin clock [RATIO RELAX SLEW]` (with `CONFIG_SENDSPIN_PLAYER_CLOCK_GATE`)
shows or sets, until the next reboot, the gate between the library's clock
measurements and its filter (`ss_clock_gate.cpp`, docs/DECISIONS.md): the
share of the recent floor above which a measurement is kept out, the rate
at which remembered round trips age, and the rate at which playback's clock
follows the filter; with counters of passed, weighted and rejected
measurements, restarts of a young filter from a far better measurement,
changes taken at once, and the largest gap between the clock
playback saw and the filter's. `sendspin clock on|off` switches gate and slew
together: off, measurements go into the filter as they are and playback sees
the filter's offset, as without the option; on, the gate judges from the
bursts after the switch. The state at start is
`CONFIG_SENDSPIN_PLAYER_CLOCK_GATE_START_ON` (off by default: the gate is
compiled in, because the time window builds on it, and waits for `sendspin
clock on`).

`sendspin tw [on|off|log on|off]` (with `CONFIG_SENDSPIN_PLAYER_TIME_WINDOW`,
on by default) shows or switches, until the next reboot, the time-sync
exchange inside the Wi-Fi window of the coexistence policy's own table
(`ss_time_window.h`). While tick-tock runs, a time reply queues behind the
audio the server has written into the same connection and comes back a
period or more later, on one leg. A burst then opens only at a window's
opening, its first message's offset is taken from the uplink leg alone (the
server's receive time against the send time, less the path's one-way delay
learnt without tick-tock), within the full exchange's bound and within 3 ms
of the lowest of the last eight such offsets (a request that still waited a
window is larger by about a period), and a burst without such a measurement
goes not into the filter, which keeps its offset and drift. The line counts
bursts, measurements taken, left above the envelope or outside the bound,
bursts fed and held, and each message's round trip by where in the window
it was sent; `log on` prints one line per measurement.

With `CONFIG_SENDSPIN_PLAYER_LEAD` (on by default with the sync override)
the player measures how much audio the device holds ahead of playback:
the play time of the newest chunk the protocol task hands to the sync task
(a link-time wrapper of the library's hand-over), converted with the
conversion the sync task applied to its last chunk, minus now
(`sendspin_player_get_lead_ms()`). It covers the inbound ring and the pipe
together; the coexistence policy reads it once a second (its valve) and
shows it as `held=` in the `CX` line.

The same option lets the player ask for a longer start lead: while the
coexistence policy has a high-rate link on its proven table it calls
`sendspin_player_set_start_lead_high(true)`, and the player adds
`CONFIG_SENDSPIN_PLAYER_START_LEAD_MS` to the lead it announces in its state
(a link-time wrapper of the library's state fields) and sends the state
again. The server applies the announced lead at a stream's start and after
a clear, so the first chunk plays that much later: the device fills up
before playback begins, and the policy can begin the stream at the proven
share and level. Other streams keep the library's lead. The clock is not
affected: the start is later, the offset is the same.
`sendspin_player_get_start_ms()` gives the time until the first chunk of
the current start plays; the line `start: first chunk arrived N ms ahead of
its play time` shows what the server made of the lead.
`sendspin startlead [MS]` shows or sets the extra lead until the next
reboot (0 to 5000 ms).

`sendspin cmd play|pause|next|previous` sends the controller command the
speaker's keys send, for this player, through the player task.

`sendspin late [on|off|LATE HOLD MAX]` (with
`CONFIG_SENDSPIN_PLAYER_LATE_RECOVERY`, which needs
`CONFIG_SENDSPIN_PLAYER_SYNC_OVERRIDE`) shows or sets, until the next
reboot, the late-stream recovery (`ss_late.h`, docs/DECISIONS.md): how long
every chunk must be late before the client restarts (ms), the first
hold-off after a restart and the most it doubles to (ms); with the
restarts made, the late states that reached the threshold, the decisions
taken (also while off), those not acted on for the hold-off, a clock step
or a server that still sent with its lead, the late states of a second or
more, the last and longest, and the server's lead on this connection.
`sendspin late on|off` switches it: off, the detector still runs and logs
what it would do, the library alone decides on each chunk. The status line
carries `late=on|off/detected/restarts/last ms`. The state at start is
`CONFIG_SENDSPIN_PLAYER_LATE_RECOVERY_START_ON` (off by default: the
detector counts, and the restart waits for `sendspin late on`).

`sendspin chacha [kernel|c]` (with `CONFIG_FASTAEAD_XTENSA_REV1`, a revision
1 chip only) shows or selects, until the next reboot, whether the
transport's ChaCha20 runs on the guarded Xtensa kernel or the portable C
form, with the blocks each one took.

With `CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS` the status reply ends with the
time-sync counters since boot (`bursts=`, `unanswered=`, `lost=`), or
`ts=off` when the build cannot see the library's lines.

## Time-sync counters

`CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS`, selected by the coexistence policy
(`CONFIG_BRIDGE_COEX_POLICY`), which reads them. The
library reports a time message without a reply and a loss of sync only as
warning lines; a log tap (`ss_sync.c`) counts them, and the end of each
burst comes from `on_time_sync_updated`. `ss_sync_track.c` is the pure part
(line recogniser, counters, burst timing) with host tests in
`test/host/sendspin_player`. `sendspin_player_get_sync_counters()` gives
the counters, `sendspin_player_burst_wait_ms()` how long a Bluetooth page
should wait so as not to meet a burst. The strings are in
`ss_logtap_strings.h` and checked against the fetched library by
`tools/ci/check-logtap-strings.sh`.

Cost: a few comparisons per log line in the task that logs, a spinlock
around a few additions per burst event, about a hundred octets of internal
RAM; nothing in IRAM, since nothing runs in interrupt context or with the
cache disabled.

## Storage

NVS namespace `sendspin`: `keypair` (client identity), `rec_<n>` and
`rec_order` (pairing records), `pairing_psk` (behind the pairing token),
`last_played`. The output delay is the bridge's `delay` setting in
`bridge_cfg`, shared with the console. A settings factory reset leaves the
`sendspin` namespace alone; `sendspin unpair confirm` erases all of it except
`keypair`.
