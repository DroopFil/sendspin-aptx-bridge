# Development

How the firmware is put together, the rules its scarce resources impose,
and how it is built, tested and measured. The reasons behind individual
choices are in [`DECISIONS.md`](DECISIONS.md); each component's README
has the detail of its part.

## The parts

| Part | Role |
|------|------|
| `main/app/` | the application: start-up and its task (`app_main_bridge.c`), the pipe between player and link and its format changes (`app_offer.c`), statistics lines (`app_stats.c`), the status page's handlers (`app_web.c`) and its speaker part's worker (`app_spk.c`), the speakers the bridge has had a link with (`app_known.c`), the console commands (`app_console.c`; the Bluetooth part of `bt` is in bt_source), the glue to the coexistence policy (`app_coex.c`) |
| `components/sendspin_player` | the Sendspin player on the managed library `sendspin-cpp`: configuration, thread placement, receive path, clock gate, late-stream recovery, the modified sync task (`sync_override/`) |
| `components/flac_stream` | streaming FLAC decoder used by the player in place of micro-flac's block decoder |
| `components/fastaead` | ChaCha20-Poly1305 for the Sendspin transport (Noise), switched in after a self-test |
| `components/audio_pipe` | PCM ring between the player (writer) and the stream task (reader), with gain and mute |
| `components/bt_source` | A2DP source: connection manager, endpoints, the stream and sender tasks, AVRCP, link policy, log tap |
| `components/codec` | codec back ends (SBC, aptX, aptX HD, LDAC, AAC) behind one interface, packet plans, LDAC rate control |
| `components/freeaptx`, `ldac`, `faac` | the aptX, LDAC and AAC encoders (third-party code, see below) |
| `components/coex_policy` | how the radio's time is split between Wi-Fi and Bluetooth for each stream |
| `components/config` | settings in NVS, serial console, Wi-Fi station, set-up access point |
| `components/web_ui` | status and configuration page |
| `components/ota` | update support of the application; shared with `recovery/` |
| `components/panic_note`, `heap_low`, `hot_path`, `board_modem` | panic record and watches, internal heap low point and watch, IRAM placement fragments, the LilyGO modem switch-off |
| `components/speaker_ctl` | the speaker control channel (reads, and settings a driver has a write row for; layers, drivers, settings and the sending rule in `docs/SPEAKER_PROTOCOL.md`); its raw-frame and service-record diagnostics only with the `dev` overlay |
| `components/netcon`, `sprof` | development only: network console, sampling profiler |
| `recovery/` | the recovery image (own project, uses `config`, `heap_low`, `ota`) |
| `test/host`, `test/bench` | host test suite; on-device benchmark |
| `tools/` | build configuration, overlays, CI, flashing, capture and analysis scripts ([`tools/README.md`](../tools/README.md)) |

## The audio path

Network to Bluetooth, with the task that does each step:

| Step | Task | Core | Priority | Output buffer |
|------|------|------|----------|---------------|
| Wi-Fi receive, TCP | Wi-Fi driver, lwIP `tcpip` | 0; `tcpip` moves to 1 while a Wi-Fi window is open under tick-tock | ESP-IDF's; `tcpip` 18, raised to 22 by the coexistence policy while an own table is in force | TCP receive window (Wi-Fi receive buffers, external RAM) |
| WebSocket read, word-wise unmasking (`ss_wsrecv.c`) | library's HTTP server task (`httpd`) | 0 (`SENDSPIN_PLAYER_HTTPD_TASK_CORE`) | 17 | library's inbound ring (external RAM) |
| Noise decryption (`fastaead`), message handling | library's protocol thread `SsProto` | either | library's default (5) | library's audio buffer: what the server may send ahead (external RAM; larger above 48 kHz, `ss_buf_auto.h`) |
| FLAC decoding (`flac_stream`), timing against the server clock, sync corrections | library's sync thread `SsSync` (modified copy) | either | library's default (6) | `audio_pipe` ring (setting `ring`, default 200 ms; external RAM preferred) |
| pipe read, gain, encoding, packet schedule | `bt_stream` | 1 | 20 | one packet |
| hand-over to the stack, retry of refused packets | `bt_send` | 1 | 19 | sender queue (bounded wait depth) |
| L2CAP, AVDTP | Bluedroid host tasks | 0 | ESP-IDF's | stack's transmit queue |
| baseband | Bluetooth controller | 0 | ESP-IDF's | controller buffers |

Around it: the player's main loop `sendspin` (core 0, priority 4), the
connection manager `bt_source` (core 0, 8; all Bluedroid callbacks only
queue their parameters to it), the coexistence policy `coex` (core 0, 3),
the application task `bridge` (core 0, 2; statistics, setting changes),
the log writer `log` (either core, 1; stack in external RAM) and the AAC
helper `bt_aac` (the stream task's core and priority, for the library's
deep stack). `sendspin threads` changes the core and priority of the
library's threads until the next reboot.

Core 0 carries the radios: Wi-Fi, lwIP, the Bluetooth controller and
host. Core 1 carries the encoder and its schedule. Under the coexistence
policy's tick-tock (own tables above 48 kHz) the encoder prepares its
packets before each Wi-Fi window and the network task runs on core 1
while the window is open. The library's decode
and protocol threads float between the cores. Nothing busy-waits: the
stream task sleeps on an esp_timer one-shot dispatched from the timer
interrupt, so the radio tasks on core 0 cannot delay its wake-up.

The stream task sends on absolute deadlines from the codec's packet plan
and never stretches the schedule; a pipe that runs short gives silence,
not a stall. The writer side blocks while the pipe is full, which is the
back-pressure towards the library. Format changes (rate, width) build a
new pipe and hand it to both ends (`app_offer.c`).

## Rules from scarce resources

Internal RAM, IRAM and the flash cache are the limits; most rules follow
from them.

- **Working memory internal, buffers external.** State, tables and
  scratch that an encoder, decoder or other per-sample stage touches on
  every frame live in internal RAM; data that passes through once (rings,
  queues, network buffers, stacks of tasks that are not timing critical)
  goes to external RAM. External RAM shares the cache and the bus with
  code fetches, so working memory there costs time in proportion to
  everything else running, which a benchmark on an idle chip does not
  show. Encoder tables are copied to the internal heap while an encoder is
  open and freed when it closes, so idle codecs cost nothing.
- **Large decoder buffers are placed at each stream start** by what the
  internal heap still has after the encoder's need
  (`components/sendspin_player/ss_decmem.c`,
  `bt_source_internal_need()`); every allocation that falls back to
  external RAM is reported (`emem=` in `STATS` and `status`).
- **State used once a second or on events lives in external RAM**,
  allocated at start. Readers format text into their own buffers after
  releasing locks; the deciding code holds no text. Components with a
  budget of static internal RAM are checked against it after every link
  (`board_static_ram_budgets()` in `tools/cmake/board.cmake`).
- **Judge heap limits on `low=`** (the lowest free internal heap at one
  moment, `components/heap_low`), not on ESP-IDF's per-region sum `min=`.
- **Flash writes need an internal stack.** Writing flash (NVS settings,
  update slots, the boot selection) disables the cache; a task whose
  stack is in external RAM must never do it. The library's HTTP server
  and protocol tasks and the log writer have external stacks: the page's
  handlers hand setting changes to the application task
  (`components/web_ui/core/web_job.h`), and the update port hands its
  flash steps to the same task (`ota_set_host()` in `components/ota`).
- **Interrupt handlers and code that runs with the cache disabled** must
  be in IRAM and touch only internal RAM.
- **Revision 1 chips** (`rev1` overlay) need the external-RAM cache
  workaround: the compiler adds memory barriers to all code. Code built
  without them must never read or write external RAM on such an image:
  the LDAC library is compiled without the workaround and its wrapper
  copies any external input or output through internal scratch
  (`LDAC_LIB_NO_PSRAM_FIX`); the Xtensa ChaCha20 kernel is replaced by the
  C form unless the guarded variant is chosen (`FASTAEAD_XTENSA_REV1`);
  micro-flac's prediction assembly is reached only through a guard that
  checks its buffers (`flac_stream_libguard.h`), and the build checks the
  linked image for calls that bypass it (`board_wrap_checks()`,
  `tools/wrap_check.py`). New hand-written assembly or new code compiled
  without the workaround needs the same treatment. The `rev1` image also
  runs on revision 3 chips.
- **Per-packet code in IRAM.** The radio path's and the audio path's most
  used flash code is placed in IRAM by linker fragments generated from a
  sampling profile (`components/hot_path`: `hot_path.lf`,
  `hot_path_audio.lf`, `hot_path_hires.lf`, all on in the product; the
  others are development options). IRAM beyond the regular region comes
  out of the internal heap, so the budget is the heap's low point in a
  stream. Regenerate a fragment from a fresh profile when the code on its
  path changes (`tools/README.md`, "Sampling profile"); a fragment that is
  not regenerated keeps routines that are no longer hot. Hand-kept
  fragments: `components/ldac/ldac_hot.lf` (the LDAC encoder's small
  per-frame tables, in the product) and `components/fastaead/linker.lf`
  (a development alternative to the audio path's fragment). Fragments
  name archives, object files, functions and input sections: moving a
  function to another file, renaming a source file or a function that the
  compiler now inlines leaves an entry that matches nothing, and the code
  falls back to flash without a warning from the linker. The build checks
  every entry of the repository's fragments against the link map and
  fails on one that matches nothing (`board_fragment_check()`,
  `tools/fragment_check.py`).
- **Logging never waits.** Log lines go into a ring in external RAM and a
  low-priority task writes them out; a full ring drops and counts lines.
  The Bluetooth stack's congestion lines are counted through a log tap
  and suppressed by default.

## Wi-Fi and Bluetooth on one radio

The coexistence library splits the radio's time by a scheme table. The
policy (`components/coex_policy`) decides once per stream, after a
settling time, whether the library's own streaming table carries the
stream at the best LDAC level, whether an own table (one Wi-Fi window per
period of one or more beacon intervals) is needed, or whether the level has
to go down; it then holds that decision and watches its health. The own
table relies on internals of closed ESP-IDF libraries and is compiled only
when their archives match `tools/ci/idf-libs.sha256`; otherwise the build
links a fallback without an own table. The model, the states and the
status fields are described in
[`components/coex_policy/README.md`](../components/coex_policy/README.md),
including the checklist for moving the ESP-IDF pin.

## Building

ESP-IDF at the commit in `tools/ci/idf-version` (`tools/ci/install-idf.sh`
installs it); `. ~/esp/esp-idf/export.sh` before any build. Every build
directory keeps its own `sdkconfig` and its overlay list; use one
directory per list and delete it after changing `sdkconfig.defaults` or an
overlay.

| Build | Command | For |
|-------|---------|-----|
| product | `idf.py -B build-wrover build` | a revision 3 module without board parts; every codec, the coexistence policy, updates, page, set-up access point, the speaker control channel |
| LilyGO variant | `idf.py -B build-lilygo-wrover -DOVERLAY=lilygo build` | the LilyGO T-A7670 (keeps its modem off) |
| revision 1 variant | `idf.py -B build-rev1-wrover -DOVERLAY=rev1 build` | chips older than revision 3 (cache workaround) |
| recovery | `(cd recovery && idf.py -B build-wrover build)`, with `-DOVERLAY=rev1` for the revision 1 partner | the recovery image; build it with the same chip-revision settings as the application |
| development image | for example `idf.py -B build-dev-wrover -DOVERLAY=rev1,netcon,dev build` | board work: the network console (`netcon`), the development commands (`dev`, with the speaker control channel's diagnostics); never released |

Development overlays (`tools/sdkconfig.overlay.<name>`, each file's header
says what it does): `netcon` console over TCP without a password, `dev`
measurement and test commands, `sprof` sampling profiler, `heapw` internal
heap watch, `btdisc` Bluetooth discovery trace, `coextest` coexistence
test switches and trace. They stack in the order given; the full table is in
`tools/README.md`. `tools/ci/build-firmware.sh` builds everything the CI
checks; `tools/size_report.py --check` compares image sizes against the
application slot.

Flash with `tools/flash.sh`, which places each image by the partition
table; `idf.py flash` is refused in every project of the repository.

## Testing

- **Host suite** (`test/host`, [`README`](../test/host/README.md)): the
  components' logic built with the host compiler, the encoders compared
  bit for bit with the stock libraries, decoders against reference
  decoders, the coexistence policy on simulated and recorded seconds, the
  tools' scripts. Run `tools/ci/host-tests.sh --require-all` inside the
  ESP-IDF environment after a firmware build (it needs the managed
  components and the Xtensa compiler for some cases); it fails when a part
  would be left out. Labels `bench`, `quality` and `long` are excluded by
  default.
- **On-device benchmark** (`test/bench`): encoders, FLAC decoding and the
  transport cipher on the chip, with the radios off and on, and per-task
  load; variants by cache variables (`tools/README.md`, "Encoder
  benchmark"). Its LDAC output CRC must equal the host's. The bridge itself
  can carry the LDAC and AAC benchmarks as console commands
  (`-DBRIDGE_BENCH_LDAC=ON`, `-DBRIDGE_BENCH_AAC=ON`) for a module reached
  only over the network.
- **On a board**: the statistics lines (`STATS`, `LATE`, `BT`, `SS`,
  `TASKS`, `STACKS`, `CX`, every 10 s while streaming) carry the idle time
  per core, late packets, underruns, queue overflows, heap low point and
  the coexistence state. `tools/session.sh` captures the serial log and
  types console commands at given times; with `netcon` the same console is
  reachable over TCP. `tools/stats_summary.py` compares captures side by
  side, `tools/coex_replay.py` replays captured seconds through the
  policy's controller. The sampling profiler (`sprof` overlay, `sprof
  start|stop|dump`, `tools/sprof.py`) shows where each core's time goes
  and generates the IRAM fragments; the heap watch (`heapw` overlay,
  `heapw base|show`) charges internal-heap use to its callers. The
  completion record of the Bluetooth send path (`dev` overlay, `bt ackwin
  on|off|clear`) shows where in the coexistence period the controller
  completes the packets handed to it. Experiments
  use console switches of one development image rather than separate
  builds where the code allows it.

## Third-party code

[`THIRD_PARTY.md`](../THIRD_PARTY.md) lists every part with its licence.
How each is kept and checked:

| Part | Kept as | Checked by |
|------|---------|------------|
| libfreeaptx | vendored unmodified (`components/freeaptx/libfreeaptx`) | host test against a fresh checkout of the pinned commit |
| fast aptX encoder | modified derivative (`components/freeaptx/fast`) | host tests: same bitstream as the stock encoder |
| libldac | vendored unmodified (`components/ldac/libldac`), port files and two patches applied at configure time | host tests against the pinned checkout, the unity file's include list, the port notices; the stock bitstream frame by frame |
| FAAC | fetched at a pinned commit, patched in the build directory | commit and per-file SHA-256 at configure time (`upstream.sha256`); host tests per patch level |
| Sendspin sync task | modified copy (`sync_override/`) | SHA-256 of the original and its header at configure time; the build stops on another version |
| managed components | ESP-IDF component manager, versions pinned in each `idf_component.yml` (`dependencies.lock` is not versioned) | the build; `tools/ci/check-logtap-strings.sh` checks the library's log lines the player counts |
| closed ESP-IDF libraries | ESP-IDF at the pinned commit | `tools/ci/idf-libs.sha256` at configure time; the build links the coexistence fallback on a mismatch and the release build stops |
| ESP-IDF internals used by wrappers | lwIP pcb fields, `esp_http_server` private request data, Bluedroid log strings | compile-time checks in `ss_tcp_pace.c` and `ss_wsrecv.c`; `check-logtap-strings.sh` |

Changes to vendored code go into the port layer or a patch file, never into
the vendored copy. A port file derived from a library opens with its
origin, licence and a modification notice.

## Updates and recovery

Flash layout B (`partitions.csv`): the application in `ota_0` at
`0x10000`, the recovery image in `ota_1`, `otadata`, and NVS, which every
update leaves alone. Both directions use ESP-IDF's update calls and the
bootloader's rollback. The application restarts into recovery for an
update; recovery receives and checks the image, selects it, and the
bootloader starts it on probation. The application confirms itself by
its health signals (Bluetooth, console, update port, Wi-Fi when a network
is stored); one that does not is rolled back to recovery. The running
application can replace the recovery image through its update port.
Both need the access key. Details:
[`components/ota/README.md`](../components/ota/README.md).

An application and its recovery image must share the partition table and
the chip-revision settings; `tools/flash.sh` refuses a mismatched pair, and
`--init-otadata` writes `otadata` with both entries for a new board.
`tools/factory_image.py` and `tools/ci/package.sh` build the image for a
new module and the release files.
