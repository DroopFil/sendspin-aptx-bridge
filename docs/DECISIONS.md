# Decisions

Pinned versions and the design decisions of the firmware, each with its
reason. Figures measured on a particular board or network are not recorded
here.

## Pins

| Item | Pin |
|------|-----|
| ESP-IDF | one master commit (v6.3-dev), recorded only in `tools/ci/idf-version`. `tools/cmake/board.cmake` reads it and warns at configure time when the active ESP-IDF is at another commit; the CI build installs exactly that commit. |
| Toolchain | the one installed by that ESP-IDF commit (`xtensa-esp-elf` esp-16.2.0_20261109, GCC 16.2) |
| libfreeaptx | `476e2d56b0374c643c50bc37ab5cfee3012e2144`, vendored unmodified in `components/freeaptx` (see its README) |
| Flash tools | esptool 5.7 and pyserial 3.5 in the Python that runs the scripts in `tools/` |

The A2DP source vendor codec API (`esp_a2d_source_register_stream_endpoint`,
`esp_a2d_source_register_vendor_codec_ops`) exists only on ESP-IDF master, so
no release can be used. Moving the pin means checking start-up and the
A2DP paths on a board again: the API and the stack behaviour behind it are still changing.

## Build and board configuration

- One board configuration: an ESP32 with PSRAM (WROVER class), in
  `sdkconfig.defaults`. Boards without PSRAM are not supported: the Sendspin
  client with its buffers does not fit next to Wi-Fi and Bluetooth Classic
  in internal RAM, and a reduced configuration would leave too little
  network buffer to ride out the time the radio spends on Bluetooth.
  The defaults are the product (every codec, the coexistence policy,
  update support, the status page and the set-up access point, for a
  revision 3 chip without board parts). The product variants, a board
  (`lilygo`) and the chip revision (`rev1`), and the development additions
  are overlays (`-DOVERLAY=<name>`, `tools/sdkconfig.overlay.<name>`). Each
  build directory keeps its own `sdkconfig`.
- Missing PSRAM stops the device instead of running degraded:
  `SPIRAM_IGNORE_NOTFOUND` is off, so the startup code aborts when the chip
  does not answer, and the application checks again before it starts
  anything (`mem_report_require_psram()`), logging the reason repeatedly
  and doing nothing else. The build itself refuses a configuration without
  `CONFIG_SPIRAM` or with `SPIRAM_IGNORE_NOTFOUND` (`board_check_config()`,
  and an `#error` in `main/mem_report.c`).
- Board option (`BRIDGE_BOARD`, component `board_modem`): the generic
  choice drives no GPIO. `BRIDGE_BOARD_LILYGO_T_A7670`, selected by
  the `lilygo` overlay for every image of that board, keeps its cellular
  modem switched off. Once powered, such a modem survives
  resets and reflashes of the ESP32, and while it runs it transmits next to
  the 2.4 GHz band and draws current in bursts. Wi-Fi then loses frames and
  round trips grow, and the Bluetooth link congests with no cause inside the
  bridge. At start-up, before either radio, the power key and reset lines
  are held at their inactive levels and DTR at its idle level (the
  vendor's published pin definitions; the power key and reset go through
  inverting transistors). One short probe on the modem's UART follows
  (about a third of a second when it is off). Only if the modem answers is
  it told to switch its radio off and power down; then the code checks that
  it stopped answering. The UART is released and its pins become inputs
  with pull-downs. The power-enable line is left alone: it is also a
  strapping pin, and on battery supply some board revisions reset unless it
  stays high. The power key is never pulsed, because that would switch an
  idle modem on. The status line shows `modem=off`,
  `modem=was-on,switched-off` or `modem=still-on`. No identifier of the
  modem or the SIM is read. The power-down path is host-tested
  (`test/host/board_modem`) but not exercised on hardware.
- The build includes only `main`, `esp_psram` and their dependencies
  (`COMPONENTS`). `esp_psram` must stay in the build: a component outside the
  build has no Kconfig, and the PSRAM lines of the defaults would be
  dropped silently.
- Partition table: the update layout ("layout B"): NVS and PHY data, the application in `ota_0` (3 MB at `0x10000`, the region of the single-application layout's factory partition), the recovery image in `ota_1` (896 KB), `otadata`. See "OTA updates".
- CPU 240 MHz, flash QIO 80 MHz, `-O2` for the whole image, FreeRTOS tick
  1 kHz, run-time statistics on (per-task CPU), task watchdog on with panic.
- C++: the toolchain default standard (gnu++26) covers C++20. Exceptions and
  RTTI are off (ESP-IDF default); a component that needs them must say so.

## Memory

- Flash in QIO mode and PSRAM at 80 MHz. Most code runs from flash through the cache and the large buffers live in
  PSRAM. With DIO flash and 40 MHz PSRAM, streaming aptX HD leaves each core
  only a small idle margin, and the extra load when a stream starts (the
  Sendspin server sends its buffer ahead while the Bluetooth stream starts)
  can starve an idle task for longer than the task watchdog allows, which
  resets the device. QIO doubles the flash read bandwidth and 80 MHz the PSRAM
  bandwidth, so each cache miss costs about half as long; the Bluetooth
  stack, FLAC decoding and the Wi-Fi tasks gain the most, and each change
  helps on its own.
- IRAM is the tight static resource with Wi-Fi and Bluedroid together. The
  lwIP IRAM speed optimisations and the extra Wi-Fi one are off. The main
  and RX Wi-Fi ones (`ESP_WIFI_IRAM_OPT`, `ESP_WIFI_RX_IRAM_OPT`) stay on:
  the image leaves room for them, and from flash the Wi-Fi driver's hot
  paths miss the cache more often because PSRAM traffic shares the bus, so
  Wi-Fi takes more of core 0, which it shares with the Bluetooth controller
  and host. SoftAP support is off.
- Wi-Fi RX buffers and block-ack window are set to the values ESP-IDF uses
  without PSRAM. With PSRAM enabled ESP-IDF raises them by default, and the
  static RX buffers must be in internal DMA-capable RAM, which the radio
  stacks need. With PSRAM ESP-IDF also forces static Wi-Fi TX buffers
  (internal RAM, allocated at init); the player transmits little
  (acknowledgements, short protocol messages), so their number is halved.
- TCP receive window and socket mailbox are raised well above the lwIP
  defaults. Audio and the Sendspin time-sync messages share one TCP
  connection; with a window of a few segments the receiver takes little
  more than the audio rate while the radio is shared with Bluetooth, the
  server's backlog grows, time-sync replies arrive too late to be used,
  clock sync is lost and the player's buffer runs dry. The window's
  segments sit in Wi-Fi RX buffers, which are in PSRAM.
- The bridge's own transmissions on the audio connection are paced in the
  coexistence configuration (`SENDSPIN_PLAYER_TCP_PACING`, on in the
  product; `ss_tcp_pace.c`). lwIP
  acknowledges every second segment at once, so at the stream's rate a
  pure ACK goes out every few milliseconds, each a request for air time on
  the radio that Bluetooth holds most of the time; they queue behind
  Bluetooth's slots and leave in clusters. Link-time wrappers of
  `tcp_input()`, `tcp_output()` and `tcp_recved()` acknowledge every
  fourth in-order segment on that connection only (the established pcb on
  the library's WebSocket server port), send a held ACK after 5 ms at the
  latest, and keep immediate what the sender needs at once: ACKs for gaps
  and out-of-order data, ACKs that carry data or a FIN, and every ACK and
  window update while the offered window is below 16 KB. What it does:
  fewer and more evenly spaced transmissions at an unchanged intake. It is
  not a remedy for Bluetooth queue overflows; nothing beyond the smaller
  transmission count should be read into it. The wrappers depend on lwIP internals (pcb
  fields, `tcp_input_pcb`, the order in which `tcp_input()` sends); the
  file stops the build when the lwIP version or those fields and
  signatures change. `sendspin tcp` changes the settings until the next
  reboot, and the statistics line counts held ACKs and window updates.
- Late clock measurements are kept away from the Sendspin library's
  clock filter (`SENDSPIN_PLAYER_CLOCK_GATE`, `ss_clock_gate.cpp`;
  compiled into the product and inactive at start unless
  `SENDSPIN_PLAYER_CLOCK_GATE_START_ON` is set; `sendspin clock on|off`
  switches it until the next reboot). The library feeds every burst's
  best measurement to its Kalman filter, whatever its round trip. While
  audio fills the downlink the time replies queue behind it, and the
  offset such a measurement gives is off by a large part of the round
  trip, on one side; the filter moves (its drift, taken from the first two
  measurements, can turn one late measurement into thousands of ppm) and
  playback sees a step beyond the library's 5 ms hard-resync threshold,
  which is inside its sync task and stays as it is. The gate passes a
  burst when its half round trip is within a multiple of the lowest of the
  recent bursts, each aged by a relaxation rate so that a path that became
  slower for good is followed within the history's length; a passed burst
  above that floor goes in with its error scaled by its ratio to the
  floor. The filter is never frozen on one old sample. The conversion
  playback uses follows the filter at a bounded rate, below what the
  library's soft sync corrects; a change beyond a pass-through bound (a
  server clock that was set) is taken at once, and the bound is low enough
  that the filter's own stepwise approach to such a change passes it. Host
  tests run the library's filter behind the gate on recorded round trips:
  no step from late bursts, a crystal-size drift tracked within a few ms
  over ten minutes, a slower path and a clock that was set followed in
  bounded time. Not addressed: a stream whose data all arrives after its
  play time (the backlog itself), and bursts that get no reply at all.
  The filter's first two measurements are taken unweighed (the second
  sets the offset again and the drift from the difference). A connection
  made for a stream (the client restarts at a rate change) measures its
  first bursts while the server sends its lead, so a late measurement
  could become the second and set an offset off by many milliseconds and
  a drift of hundreds of ppm, which the filter works off over minutes with
  a hard resynchronisation at every larger step. The second measurement
  is therefore judged against the first one's own error, not against the
  aged floor (which grows with time and, after minutes of replies queued
  behind a backlog, admits a late one): it goes in when its error is at
  most the larger of the absolute bound and twice the first one's. The
  wait is bounded so that a path that became slower for good is still
  followed: two minutes after the first measurement the reference grows
  by 1 ms per second. Two minutes is well above the start-up lead a server
  sends, and the offset held meanwhile (the first measurement's,
  without drift) drifts by less than the 5 ms threshold at the tolerance
  of two ordinary crystals. While the filter is young a measurement with
  less than half the error of the worse of its first two starts it again
  from that one, and the second measurement after such a restart is
  judged in the same way from the new first.
- A stream whose chunks all keep arriving after their play time can be
  ended by the player (`SENDSPIN_PLAYER_LATE_RECOVERY`, `ss_late.h`,
  `ss_late.cpp`; it needs the modified sync task of
  `SENDSPIN_PLAYER_SYNC_OVERRIDE`; compiled into the product, the restart
  inactive at start unless `SENDSPIN_PLAYER_LATE_RECOVERY_START_ON` is set;
  `sendspin late on|off`). The server counts a chunk as held by the player from the start
  of its socket write until its play time, delivered or not, and checks
  for late chunks only as they leave its application queue. After a stall
  of the TCP stream the chunks wait in its socket buffer; their play times
  pass, the server sees an empty player buffer and refills the socket up
  to about the announced capacity, and every chunk behind that queue
  arrives late. The player drops each one undecoded and stays silent while
  data arrives at the stream rate; the time replies wait in the same
  queue. The state ends only when the network delivers enough faster than
  the stream to drain the queue, which repeated loss can postpone
  indefinitely. Nothing the client may send within the protocol shortens
  that queue (a lower output delay is out of range, availability false
  stops a solo group, a smaller announced capacity only takes effect at a
  new connection and shrinks the protection against short stalls as
  much); closing the connection does, and the server joins a reconnected
  player to the running stream at the playhead. The detector restarts the
  client when every chunk has been late for 5 s while chunks keep
  arriving (a gap of 1.5 s ends the count: with nothing arriving a new
  connection brings nothing sooner), unless the time conversion stepped
  shortly before or during that time (a wrong clock, which a new
  connection would not mend) or the server still sends most late chunks
  with at least two thirds of the lead it had on this connection while
  chunks played (in a backlog its queue holds them until little lead is
  left; a server whose lead is unknown or under half a second leaves this
  test out). A playable chunk ends the count, so a stream that recovers
  by itself first is left alone. The hold-off after a restart starts at a
  minute and doubles up to ten minutes; five minutes of playable chunks
  without a late state return it to a minute. A restart costs the
  reconnection, one to two seconds without audio. The library already
  skips a wholly late chunk before decoding it, but judges it against its
  playtime estimate, which trails the current time while the output runs
  dry; while the recovery is active the skip is judged against the
  current time there too, as the synchronisation step measures. The right
  place for the fix is the sender: a socket that holds little unsent data
  (for example `TCP_NOTSENT_LOWAT`), so the backlog stays in the queue
  where the late check sees it, or a late check that counts the socket's
  queue. Host tests run the detector on timelines of a model of the
  sending side with the library's clock filter: a short stall, no action;
  a backlog on a link that only just carries the stream, one restart and
  then playback; repeated loss bursts, actions bounded by the hold-off; a
  wrong clock, no action.
- Task stacks may be placed in PSRAM when a task asks for it
  (`FREERTOS_TASK_CREATE_ALLOW_EXT_MEM`); the Sendspin library's protocol
  and HTTP server tasks and the mDNS task do. Such a task must never write flash or be timing
  critical: it cannot run while the flash cache is disabled.
- IRAM extends into SRAM1 (`ESP_SYSTEM_ESP32_SRAM1_REGION_AS_IRAM`, a
  project default): code that runs every packet period can live in
  internal RAM although the regular 128 KB IRAM region is full. Only what
  is placed beyond that region costs internal heap (its data-bus alias is
  removed from the heap at start). The application then needs a bootloader
  whose own data stays clear of that part of SRAM1. The project's
  bootloader, built from the pinned ESP-IDF, is; bootloaders of older
  ESP-IDF releases kept their data there and cannot start such an
  application. A device is therefore updated over the air to an image
  with this option only if its bootloader comes from this project (or an
  ESP-IDF release with the same layout); a device with an older
  bootloader needs the full image (bootloader, partition table and
  application) written over the serial port once. The bootloader itself
  does not depend on the option, and an application without it (the
  recovery image, if built without it) boots on the same bootloader.
- Code memory goes first to the radio path on core 0, chosen by a sampling
  profile, not by guessing groups of functions (`HOT_PATH_IRAM`,
  `components/hot_path`, on by default). The Bluetooth controller
  and host, the Wi-Fi driver and lwIP share core 0, and their per-packet
  code is many times larger than the core's flash cache, which the network
  buffers in PSRAM also pass through; from flash these tasks spend most of
  their time waiting for instruction fetches. A sampling profile of a
  stream (`CONFIG_SPROF_SAMPLER`, `tools/sprof.py`) ranks the flash code by
  samples per byte; the top of that ranking, some kilobytes, frees far more
  processor time per kilobyte than any other use of the same IRAM. Both
  cores gain: the two caches refill over one shared bus, so every miss
  core 0 no longer takes is bus time the other core's misses do not wait
  for. The fragment names exact
  input sections and is regenerated from a new profile when the code on
  that path changes (`tools/README.md`, "Sampling profile"). The budget is
  set by the internal heap's low point in a stream: what does not fit the
  regular IRAM lies in SRAM1 and costs that much heap. A large share of
  the core's time runs with interrupts masked (critical sections of the radio
  stacks, the controller's interrupts); a timer-based profiler sees it only
  where the mask is lifted, so that code is ranked by where it ends, and
  ROM code cannot be moved at all. Taking zero-sample code out of IRAM to
  make room does not work through a project fragment: ESP-IDF's own
  symbol-level mappings take precedence, and the closed libraries' IRAM
  sections are matched by the generic rule before any object mapping; code
  with no samples there is mostly masked code, not idle code.
- The audio path's hottest flash code is placed in IRAM as well, by the
  same method (`HOT_PATH_AUDIO_IRAM`, `components/hot_path`, on by
  default). At high sample rates the core that runs the transport
  decryption, the FLAC decoder and the LDAC encoder has no time to spare,
  and from flash their inner kernels (ChaCha20 and Poly1305, the encoder's
  transform and quantisation steps, the decoder's output windowing) and
  the hand-over to the Bluetooth stack compete for the cache with the PSRAM
  buffers they stream through. A few kilobytes, the top of that core's ranking
  without the radio path's entries, frees a few points of the core,
  mostly in the encoder and the decryption; the entries below that point
  bought no measurable time, so the list stops there and leaves the heap
  its margin over the floor at stream starts. The budget is the internal
  heap: this code lies entirely in SRAM1 and costs its size in heap, and
  the low point in a high-rate stream must keep its floor with every
  thread layout. Two large functions with high sample counts stay in
  flash: the FLAC decoder's main function spends nearly all its samples
  in a few hundred bytes of loops that stay cached while a block is
  decoded and wait for their data, not their code, so its several
  kilobytes are not expected to buy much; the encoder's main function would push the
  heap below its floor. The list is regenerated when the code on the path
  changes, so that routines left as fallbacks leave internal RAM. Profiling ranks candidates; an A/B of the stream
  decides.
- Working memory of the hot code is internal, buffers are external: the
  state, tables and scratch that the encoder, the decoder or another
  per-sample stage of the audio path reads and writes on every frame live
  in internal RAM; data that passes through once (rings, queues, network
  and receive buffers, stacks of tasks that are not timing critical and
  never write flash) goes to PSRAM to make the room. PSRAM is reached
  through the same cache as the code in flash, and both cores' network,
  decoding and encoding traffic share its bus, so working memory there
  costs time in proportion to everything else that runs, which a benchmark
  on an idle chip does not show. The FLAC decoder's block of samples and
  the library's output buffer are such working memory, but their size
  follows the stream's block size and they are placed at the stream's
  start, before the Bluetooth link has moved to the stream's rate, whose
  switch then allocates the encoder's buffers for that rate (the PCM
  buffer grows with the rate, the LDAC tables with the frame length). The
  encoder comes first: each decoder buffer goes to internal RAM only when
  it is not larger than a set limit and the internal heap keeps, after it,
  what the A2DP stream will still take at the rate the stream's header
  names (`bt_source_internal_need()`, `components/bt_source/bt_enc_mem.h`)
  plus a set floor. That estimate also holds while the link has closed its
  encoder to change the rate: it counts the context the last encoder took
  when it was opened, the tables of the new rate and its PCM buffer, all of
  which are allocated after the decoder has decided, and when the encoder's largest buffer still finds a
  block (`SENDSPIN_PLAYER_DECODER_INTERNAL_MAX`, `_RESERVE`;
  `components/sendspin_player/ss_decmem.c`). The block is placed before
  the output buffer, as it saves more. A limit of 16 KB admits blocks of
  up to 2048 frames; larger blocks, or a heap without the room, put them
  in PSRAM (internal RAM only if PSRAM fails). With the streaming FLAC
  decoder (the default, below) there is no block in internal RAM: the
  output buffer is the decoder's only large buffer and is placed on its
  own by the same rule. The library and micro-flac
  keep both buffers from one stream to the next; they are given back at
  every reset of the decoder (the decoder task going idle after a stream,
  whatever ended it, and before each codec header), so each stream
  decides afresh with its own rate and the room is held only while audio
  plays. If the encoder still finds no room for its PCM buffer or its
  table copies, it runs from PSRAM or flash and the statistics say so
  (`emem=` in the STATS line, `emem=` in `status`).
- FLAC frames are decoded by a streaming decoder (`components/flac_stream`,
  `SENDSPIN_PLAYER_FLAC_STREAM`, on by default) that keeps a short window
  of samples per channel instead of micro-flac's whole block of 32-bit
  samples. Its working memory is a few kilobytes of internal RAM per
  stream (window 256: 2.3 KB for 24-bit stereo) whatever the block size.
  The library's block, from internal RAM to be cheap, is not needed; with
  large blocks it lands in PSRAM, where the library costs much
  more per byte, takes the cache from the encoder and lets the Bluetooth
  stream run short. The streaming decoder costs somewhat more per byte
  than the library with its block in internal RAM (the first channel's
  residuals are read twice: once to find the second channel, once to
  decode) and clearly less than the library with its block in PSRAM. That
  trade is taken for the internal RAM it frees. micro-flac still reads the
  stream header and decodes every frame the streaming decoder does not
  take (more than two channels, an incomplete or damaged frame), so errors
  behave as with the library alone; its block is then allocated in PSRAM
  only. The console switch `sendspin flacdec [stream|lib]` remains as a
  diagnostic. A first-channel residual store
  (`SENDSPIN_PLAYER_FLAC_STREAM_STORE`, 16-bit values, off by default)
  removes the second read; on wide residuals it gains little, and its
  worth on typical music is not yet measured on the device. Packing
  through an internal staging area does not remove the extra cost of an
  output buffer in PSRAM: the same cache lines are written either way.
- The encoder's PCM buffer holds one packet of the LDAC level in force,
  not of the lowest level the link could carry (which packs more frames
  into a packet): sized at the stream's start, grown between two packets
  when the level drops (internal RAM only while the heap keeps its floor),
  never shrunk while the stream runs. Sizing for the lowest level held
  internal RAM the stream does not use at its usual level.
- Wi-Fi/lwIP and Bluedroid allocations prefer PSRAM; task stacks stay
  internal. The static data (BSS) of the Wi-Fi driver, lwIP and the
  supplicant is placed in PSRAM (`SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY`),
  the rest of BSS stays internal. That is a trade against the rule above:
  the network libraries touch their static data for every packet, and from
  PSRAM the Wi-Fi, lwIP and receive tasks take a few points more of core 0.
  It is made because the internal RAM it frees holds the FLAC decoder's
  working memory, which saves several times that processor time; without
  that use the data would belong inside. `malloc()` keeps blocks up to 16 KB internal: the aptX
  encoder context is a plain `malloc()` inside libfreeaptx and must not land
  in PSRAM.
- The default image requires ESP32 revision 3 or later (`ESP32_REV_MIN_3`):
  older chips need the PSRAM cache workaround, which adds memory barriers to
  all code and makes the image larger and slower with less free internal
  RAM. Those chips get their own product variant (`rev1` overlay, with the
  workaround); WROVER-E modules are revision 3.
- The ESP32 maps at most 4 MB of PSRAM into its address space; a module with
  an 8 MB chip boots with 4 MB usable and a warning.
- Internal RAM is for the working memory of hot paths. Code that decides
  (the coexistence policy's controller and its glue) holds no text and
  formats none: it hands over codes and numbers, and its readers (console,
  status field, statistics line) format them into a buffer of their own
  after releasing the lock, so no static text buffer stays in internal RAM
  for output that is read once every few seconds.
- State used once a second or on events lives in external RAM, allocated
  at start; only the working memory of hooks that run in the radio's
  contexts stays internal. A component under this rule has a budget of
  static internal RAM, checked on the link map after every link
  (`board_static_ram_budgets()`), so that growth shows up in the build,
  not in a heap minimum measured later.
- The internal heap's low point is reported twice. `min=` in the STATS
  line and `heap_min=` in the status line are ESP-IDF's figure, the sum of
  each heap region's own minimum. The regions reach their minima at
  different moments: when one region gives a block back and the next block
  is taken from another (at a stream start the free room of the usual
  region is in small holes, and a buffer that finds none there goes to the
  reserve region), both keep their lower figure and the sum falls by up to
  the free room of the region that was not at its minimum, although the
  free heap never did. That figure therefore shows low points that did not
  occur, by a few KB at stream starts. `low=` and `heap_low=` are the
  lowest free internal heap at one moment: the heap's allocation hook
  (`components/heap_low`, always built) reads the free heap after every
  allocation from internal RAM, the only event at which it falls. Limits
  on the internal heap are judged on `low=`; `min=` stays a conservative
  bound, the figure ESP-IDF's own reports use. The hook costs a
  check per allocation and a sum over the regions per internal one, and
  about 200 bytes of IRAM.
- The console's text buffers (the status line and the settings listing)
  come from external RAM: a command run at a stream start would otherwise
  lower the internal heap by their size at its busiest moment.
- The LDAC library's encoder state (channel and block state, about 12 KB
  for two channels) is one internal block the wrapper takes at open and
  keeps until close. The library frees and allocates this state on every
  reset, and the encoder is reset at every stream start, exactly when the
  start's buffers are allocated: the state's blocks then come back in
  other places, holes open in the usual region and buffers move to the
  reserve region, so each start could leave the heap in a different
  layout. The wrapper uses the library's caller-supplied memory mode
  instead (`p_mempos`, `components/ldac/port/ldac_state_pool.c`): every
  initialisation clears the block and takes the state from its start, and
  a reset takes nothing from the heap. Output is unchanged (the host tests
  compare a reset encoder with a newly opened one frame by frame).
- The AAC encoder keeps everything it holds in internal RAM in one block
  (`components/codec/include/codec_area.h`): its structure, the helper
  task's control block, semaphores and stack, the wrapper's handle and the
  inside part of its working arrays. The block is taken first at the
  encoder's open, when the link's codec is negotiated and before a
  stream's buffers, and freed whole at close. Taken piece by piece, these
  blocks of different sizes land wherever the heap has room among the
  stream's own allocations and leave holes of their sizes behind at
  close, which later allocations split further: the free heap stays the
  same, but its largest block shrinks, and a later request for one
  contiguous block (a task's stack) fails. The amount of internal RAM is
  unchanged; what stays inside is the per-packet work memory the
  placement benchmark chose. The LDAC block held between links is not
  reused for it: it is smaller than the AAC block, and holding a block of
  the larger size would take internal RAM from LDAC's streams.

## Continuous integration and releases

- `.github/workflows/build.yml` runs the host tests and builds the bridge,
  its variants, the development image and the benchmark; the steps are scripts in
  `tools/ci/` so they run the same way locally.
- ESP-IDF is installed natively at the pinned commit (shallow fetch of that
  commit and its submodules, `install.sh esp32`), and the tree and its tools
  are cached per commit. The `espressif/idf` container images are built for
  releases and moving branches; checking out another commit inside one
  still needs that commit's submodules and toolchain, so it saves nothing
  and adds a second toolchain to keep apart.
- Release files are named after `git describe`. The merged image
  (`-full.bin`) starts at 0x0 and `merge-bin` fills the gaps between the
  images with 0xFF, so it also overwrites the NVS partition: it is for a
  first install. An update writes the app image alone (or bootloader,
  partition table and app at their offsets), which leaves NVS and with it
  the settings and pairings untouched.
- `dependencies.lock` is not versioned, so a CI build resolves the managed
  components' version ranges afresh; the direct dependencies are pinned
  exactly or to patch releases in the components' `idf_component.yml`.

## Bluetooth

- Bluedroid, Classic only: controller in BR/EDR mode, BLE memory released at
  init, BLE host off. A2DP source with `BT_A2DP_USE_EXTERNAL_CODEC`,
  `BT_A2DP_CODEC_VENDOR_ENABLED`, three stream endpoints
  (`BT_A2DP_SEP_NUM_MAX=3`, the most the stack allows with vendor codecs):
  aptX HD, aptX and SBC, best first, because the stack takes the lowest
  matching SEID when the ESP32 initiates. AVRCP controller and target.
- External codec mode removes the stack's SBC encoder and its pacing: the
  application encodes SBC as well as aptX, and paces every send itself.
- `esp_a2d_source_init()` succeeds without any stream endpoint registered;
  endpoints are registered after init and before connecting.
- `esp_avrc_tg_init()` is deprecated on this ESP-IDF; use
  `esp_avrc_tg_init_with_cfg()`.
- Controller and Bluedroid host tasks run on core 0, the stream task on
  core 1 at the highest application priority. The Sendspin library's
  threads (decode and sync, protocol; pthreads) are unpinned: on core 0
  alone they saturate it together with both radio stacks (the Bluetooth
  host then answers late and packets queue until the stack drops them), on
  core 1 alone together with the stream task and its encoder.
- The ESP32 asks to be piconet master on the audio link. Bluedroid's role
  table only prefers master for A2DP when several links exist, and many
  speakers make themselves master when they accept a connection. As slave,
  the speaker polls and transmits on its own schedule and picks the hopping
  channels, without knowing when software coexistence has handed this
  device's radio to Wi-Fi; those exchanges fail and are retransmitted, the
  link is congested much of the time, the stack's transmit queue overflows
  and audio packets are dropped (heard as short dropouts, worse with aptX HD,
  whose larger packets need more air time). The retransmission churn also
  costs the Bluetooth host and controller tasks noticeable CPU on core 0. As
  master, the controller schedules the link around the coexistence slices.
  Two mechanisms: the bt component is compiled with
  `BTA_AV_ROLE=BTA_MASTER_ROLE_ONLY` (from `components/bt_source/CMakeLists.txt`),
  so the stack requests the switch when the link opens and at each stream
  start; and bt_source retries a few times while the link stays slave
  (`BTM_SwitchRole`, a stack internal), because the request at connect time
  does not always succeed. Stored setting `bt_role` (master | ask | any;
  ask differs from master only in an image with the coexistence policy,
  where master also drops and pages again a link the speaker keeps slave;
  console `bt role`).
- The connected Wi-Fi channel plus a 2 MHz guard band is marked bad in the
  AFH host channel classification (stored setting `bt_afh`, auto | off;
  console `bt afh`). The range follows the station's channel, checked every
  stats period, and is re-applied on every Bluetooth connection. As master
  the controller uses it for the hop set; as slave it is only a report to
  the speaker. With the master role in place it did not measurably change
  the stack's queue or the access point's retransmissions to this device:
  the controller already learns the Wi-Fi channel from the coexistence
  module. It stays on because it costs nothing and protects the case where
  that does not happen.
- Raising the BR/EDR transmit power and restricting the ACL packet types
  (no 3 Mbit/s packets) were measured with the ESP32 as slave and did not
  reduce the losses; they remain switches of development images (`bt
  txpwr`, `bt pkt`, `bt afh FIRST LAST`), not defaults.

## aptX encoder cost

- libfreeaptx is compute-bound on the ESP32: the QMF analysis and the
  adaptive predictor are 64-bit multiply-accumulate loops, and the Xtensa
  core has no 64-bit add, so each tap costs a multiply pair plus a carry
  branch. The component is therefore compiled at `-O3`, which is cheaper than
  `-O2`; `-funroll-loops` on top makes it slower, and placing the encoder code
  in IRAM changes almost nothing, so it stays in flash. Radio activity on
  core 0 does not slow the encoder on core 1.
- The encoder reads its lookup tables from internal RAM. In flash they
  share the small two-way flash cache with the encoder code, and whether
  they collide depends on where the linker happens to place them: an
  unrelated change elsewhere in the firmware can make the encoder several
  times slower, the stream task then misses its deadlines and the idle
  tasks starve until the task watchdog resets the device. With the tables
  in RAM the encoder's cost no longer depends on the rest of the image.
  They are copied into the internal heap when an encoder opens, only for
  its variant (aptX or aptX HD), and freed when it closes
  (`components/freeaptx/fast/aptx_enc_fast.c`); a static placement would
  cost the RAM of both variants in every image, also while LDAC or SBC plays
  or nothing does. The encoder takes its table sizes and limits from the
  constant table, so the code is as fast as with a static placement. If
  the copy cannot be allocated the encoder reads the flash
  tables, with the same output but the placement risk above.
- Classic aptX at 44.1 kHz therefore takes a large share of one core;
  the on-device benchmark (`test/bench`) gives the figures.

## LDAC encoder cost

- The LDAC encoder (`components/ldac`) uses the library's float build with
  the double-precision square root mapped to `sqrtf()` (`LDAC_SQRT=single`,
  the component's default).
  The library's own call goes through the software double-precision
  routine for 256 values per frame and makes the encoder more than twice
  as slow; the toolchain's `sqrtf()` already uses the FPU's square-root seed
  instruction, so a project square root would gain nothing. The fixed-point
  build is correct as well but slower than the float build on this core,
  whose single-precision FPU does the float build's arithmetic directly
  while the fixed-point build needs 64-bit products.
- The library stays at its own `-O2`: `-O3`, also with the options the aptX
  encoder uses, does not change its speed by more than the variation that
  the position of its tables in flash causes. `-Os` makes it markedly
  slower; because the component sets its own level, a size-optimised image
  does not slow the encoder.
- The tables the encoder reads on every frame are copied into the
  internal heap when an encoder opens and freed when it closes
  (`components/ldac/port/ldac_hot_tables.h`). Their
  position in flash matters little on an idle chip, so a benchmark alone
  does not show the need; in the bridge the rest of the firmware evicts the flash
  cache between two packets, every frame starts with refills, and the
  encoder takes markedly longer than on an idle chip. Only the MDCT tables
  of the stream's frame length are copied, so the cost is a few KB of heap
  while an LDAC stream runs and nothing for the other codecs or when idle;
  static placement would cost the same RAM in every image all the time.
  If the allocation fails the encoder reads the flash tables, with the
  same output. The vendored unity file stays unmodified: the firmware
  compiles a copy of its include list with the hook in between, which a
  host test keeps in step with the vendored file.
- The encoder's helper functions could be placed in IRAM for the same
  reason as the tables: in flash they are refilled into the cache at every
  frame. The product leaves them
  in flash and gives their IRAM to the radio path on core 0 (see Memory):
  a sampling profile ranks that code several times higher per kilobyte,
  and with it in IRAM the encoder itself gets faster, because the other
  core's cache misses no longer hold the shared bus as often. The main body `ldaclib_encode` stays in flash as well. It does not fit the regular
  IRAM, so it would lie in SRAM1 (see Memory) and cost its size in
  internal heap, for a small part of what the helpers gain. Internal
  memory is given in order of processor time freed per kilobyte, judged
  on the whole system, and the heap's low point in a stream must not end
  lower for it. Making room by
  moving the allocator to flash (`HEAP_PLACE_FUNCTION_INTO_FLASH`, after
  turning off the SPI master and slave interrupt handlers in IRAM, which
  the firmware does not use) was measured and rejected: the Bluetooth
  host and the receive path allocate per packet and per chunk, their
  processor time grows by more than the encoder saves, and the encoder
  itself gets slower because more code competes for the flash cache. The
  logging and libc IRAM options cannot be changed on this chip; the Wi-Fi
  IRAM options are left as they are.
- The wrapper context is in internal RAM (see Memory: working memory
  internal, buffers external). A benchmark on an idle chip shows no cost
  for PSRAM; in the bridge the encoder's
  time per packet grows with the network receive and the FLAC decoder
  running beside it, which share the cache and the PSRAM bus, so that
  benchmark does not decide the placement. The stream's PCM buffer is in
  internal RAM as well: from PSRAM, the copy out of the pipe and the
  encoder's reads of it lengthen every packet's work in the bridge. Its
  room comes from buffers that moved to PSRAM: the log writer's stack and
  the Bluetooth task's event queue.
- A second task using the FPU on the same core, and radio activity on the
  other core, add only a small share to the encoder's time.
- Where the encoder's time goes is measured per stage with the benchmark's
  stage profile (`test/bench`, `BENCH_LDAC_PROFILE`), not guessed from a
  sampling profile, which credits most stages to the one large function
  they are inlined into. The bit allocation's search, the frame analysis
  and the MDCT take most of it; packing, quantisation, normalisation and
  the input stage a few percent each. The library computes no
  double-precision values in the float build with the single-precision
  square root, and its two single-precision divisions per channel and
  frame are negligible.
- Changes to the library's arithmetic are made in the port layer and must
  leave the bitstream unchanged: the replaced function is compiled under
  another name and the port's version takes its place (`port/ldaclib.c`).
  Every host comparison with the stock encoder runs through them, also on
  audio from a directory named at test time (`ldac.extra_pcm_matches_stock`),
  and the benchmark's CRC must equal the host's. A replacement is kept
  only if it saves a clear share of the encoder's time per packet on the
  chip; arrangements that only reorder independent operations (a
  restructured MDCT loop, the square root's instruction sequence inline
  instead of called) saved too little to be worth the extra code.
- The frame analysis computes the pseudo spectrum (a square root per line)
  only when the frame status depends on it: the centroid decides only for
  a channel with enough low-band energy whose signal crosses zero often,
  which music rarely does, so the square roots were work whose result was
  never read (`port/ldac_frame_status.h`). The host build runs both
  analyses on every frame and stops at any difference.
- The bit allocation's search runs a pass over every quantisation unit of
  both channels for each candidate gradient, a dozen or more per frame,
  and only the bit count of a candidate steers it. Those passes only count
  (`port/ldac_bitalloc.h`): one table gives a unit's cost for its clamped
  word length index and size class, in place of two lookups, a multiply
  and a chain of branches, and both channels share one loop. The word
  lengths are stored once, from the last candidate, at the two places the
  library reads them (`port/ldac_bitalloc_top.h`, which keeps the
  library's search step for step). Storing them for every candidate was
  work whose result was overwritten.
- The benchmark's stage profile can evict the flash cache before every
  packet (variant bit 64), as other tasks on the encoder's core do between
  packets in a stream. The encoder's code and the tables not copied to
  internal RAM are then fetched again for every packet, which costs a
  clear share of the encoder's time at 96 kHz, most of it in the bit
  allocation and the packing; a parallel FLAC decode on the same core, by
  contrast, leaves the warm-cache figure unchanged. That share is the
  difference between the benchmark's figures and the encoder's time in a
  stream. Recovering it means internal placement of code or tables, which
  is decided under Memory for the whole system, or a smaller footprint of
  the code a frame runs.
- That refill is priced per part with the same tool: after the eviction,
  reading a group of tables back (variant bits 7 to 10) removes that
  group's share, and benchmark builds place further code sets in IRAM
  (`BENCH_LDAC_PLACE`). Code and tables used once per packet are evicted
  between packets by the other tasks' flash and external-RAM traffic, so
  they are fetched again every packet; a table costs a refill for every
  line it is read from, the same as code, but a frame reads far fewer
  bytes of tables than of code. Per byte of internal RAM the small
  per-frame tables still in flash recover about twice as much as any code
  set, so they come first (`components/ldac/ldac_hot.lf`, about 1 KB). The
  bit allocation's search steps (about 2 KB, `BENCH_LDAC_PLACE=small`) and
  the library's main body (`BENCH_LDAC_PLACE=main`) recover
  most of the rest but cost IRAM beyond the regular region, that is heap
  byte for byte; they stay off until the heap's low point in a stream
  allows them. The gradient resampling table is large and only a row of
  it is read per frame; it stays in flash.
- Two further bit-exact rewrites were measured and dropped: a packer that
  gathers fields in a register instead of writing three octets per field
  saved too little, and stopping the scale factor cost sum once a
  weighting table cannot win cost more in its loop than it saved.
- 24-bit input reaches the library's input stage interleaved, and one pass
  converts both channels (`port/ldac_setpcm.h`); the wrapper makes
  no de-interleaving copy for 24-bit input.
- Changes that alter the low-order bits of the output (fused multiply-add
  in the MDCT, a square root that is not correctly rounded) are not made
  by default: the bitstream would no longer match the stock encoder, and
  the bit-exact comparison with it is what the host tests rely on.

## A2DP source (components/bt_source)

- All Bluedroid callbacks only copy their parameters into a queue; one
  bt_source task on core 0 owns the connection state, calls the stack's
  control functions and opens and closes encoders. A callback that blocked
  or allocated would stall the stack's own task and with it every profile.
- The SBC source endpoint must list the capabilities A2DP makes mandatory
  for a source (mono besides a stereo mode, all four block lengths, 8
  subbands, loudness). The stack refuses a narrower endpoint and silently
  keeps its default one, which offers configurations the encoder does not
  implement. The SBC codec's local capability therefore lists everything the
  encoder can do plus mono; when it configures the stream itself the stack
  prefers 44.1 kHz joint stereo, 16 blocks, 8 subbands, loudness, so mono is
  only chosen by a sink that supports nothing else, and the encoder refuses
  it when opened.
- Every SEID is registered explicitly, also those that carry SBC: the stack
  pre-fills an unregistered SEID with its default SBC endpoint, which offers
  configurations the encoder does not implement. The stack refuses a vendor
  registration that would replace the last SBC endpoint, so the highest
  SEID (SBC) is registered first, then the lower ones.
- The endpoint set follows the codec preference: the vendor codecs it allows
  best first, SBC on every other SEID (auto and aptxhd: aptX HD, aptX, SBC;
  aptx: aptX, SBC, SBC; sbc: SBC on all three). A codec the preference
  excludes is not registered, so a speaker that opens the connection itself
  cannot choose it either.
- Endpoints can only be registered while no link exists. A preference change
  on a live link therefore suspends the stream and asks for the new
  configuration with `esp_a2d_source_set_pref_mcc()`; the endpoints follow at
  the next disconnect. That only reaches codecs whose endpoint was registered
  when the link was opened: for any other one the stack never looked at the
  speaker's matching endpoint, so the link is reconnected with the new set.
  The preferred configuration is forgotten by the stack when the peer goes
  away, so it is applied again on every connection.
- Media start and suspend go through `esp_a2d_media_ctrl_by_handle()`; the
  stream task is only started on the audio-state STARTED event, because
  `esp_a2d_source_audio_data_send()` refuses packets until then.
- The stream task sends on absolute deadlines taken from the codec's packet
  plan, waits with an esp_timer one-shot and a task notification, and never
  stretches the schedule. The one-shot is dispatched from the timer
  interrupt (`ESP_TIMER_SUPPORTS_ISR_DISPATCH_METHOD`): dispatched by the
  esp_timer task, which runs on core 0 below the Wi-Fi and Bluetooth
  controller tasks, the wake-up is delayed for as long as the radios keep
  that core busy, and packets go out late in bursts. A deadline missed by more than a resync threshold
  moves the schedule to the present instead of sending a burst, because a
  burst overflows the stack's transmit queue and the speaker's buffer.
- The playback position reported to the application is derived from the same
  deadlines, so it is the time at which the speaker is expected to have
  received the audio, without its own latency.
- The speaker's endpoint list as reported by the stack contains only codecs
  the stack can match: SBC, AAC when AAC support is compiled in, and vendor
  codecs for which a local endpoint exists. A speaker's aptX HD endpoint is
  therefore only visible while a local aptX HD endpoint is registered;
  finding out whether it offers AAC would need a build that registers an
  AAC endpoint.
- Without a stored address the speaker is found by inquiry, which only sees
  it while it is discoverable (in pairing mode). Once connected, its address
  is stored and later connections page it directly, so pairing mode is only
  needed the first time or after the pairing was removed.
- The stack reports transmit congestion and dropped media packets only as
  log lines (L2CAP "is_cong_cback_context" when a congested channel clears
  with a packet waiting; "bta_av_co_audio_drop"; AVDTP "Dropped media
  packet"). The congestion line itself is harmless: the packet is queued and
  sent on the next completed-packets event. It is printed once per packet
  while the channel hovers at its limit, and printing it on the console
  blocks the stack's task. The queue-overflow warning is printed inside the
  send call, in the stream task. bt_source therefore counts these lines
  through a log hook (`bt_source_log_tap_start()`, counters in
  `bt_source_stats_t`) and suppresses the congestion and queue-overflow
  lines by default (console: `bt log show`). The L2CAP flush
  timeout of the media channel is infinite, so the controller never discards
  audio silently; a stall on the air shows up as congestion and as added
  delay, not as a lost packet.
- Congestion on the audio link follows Wi-Fi activity: Bluetooth and Wi-Fi
  share one radio, and a Wi-Fi scan takes it away from the audio link for
  long enough that packets back up in L2CAP. The send-side counters (queue
  full, drops, underruns) stay at zero through this; what the listener may
  hear is the speaker's buffer running short while delivery stalls. Periodic
  scans must therefore be avoided while streaming, and bt_source tells the
  coexistence scheduler when A2DP is streaming
  (`ESP_COEX_BT_ST_A2DP_STREAMING`). An active Wi-Fi link (the Sendspin
  stream itself, and much more while a server fills the player's buffer)
  still takes enough air time from the audio link for congestion to build
  until the stack's queue overflows and packets are lost; aptX's fixed bit
  rate leaves the link little reserve. The coexistence preference
  (deprecated `esp_coex_preference_set()`) does not remove this in either
  direction, so it stays balanced. The less air time Wi-Fi needs for the same stream, the less
  the audio link loses: a strong Wi-Fi signal (high rate, few retries)
  matters, which is why the station connects to the strongest access point
  of its network.
- Several short Wi-Fi windows per beacon interval do not serve Wi-Fi
  better than one window of the same total length; they serve it worse.
  The scheme can alternate Wi-Fi and Bluetooth phases within one period,
  but the station wakes the access point's buffer only after the traffic
  map of a handled beacon or when it transmits itself: a window that does
  not begin at a handled beacon mostly stays unused for downlink, and each
  window pays its own fixed cost (the guard before the phase end in which
  no wake starts, the phase-end lead, the sleep frame). The effect of
  splitting is a longer round trip for the stream and late time-sync
  replies, while Bluetooth merely gets back the unused windows. The
  coexistence policy's own tables therefore keep one Wi-Fi window per
  period, starting at the handled beacon.
- A speaker that loses the link (a restart of the bridge, or radio loss)
  pages the bridge to reconnect. If the bridge pages it at the same moment, the two connection attempts
  collide: the stack ends up with two ACL links to the same device, one of
  them half open, and every further connection attempt is refused because a
  connection "already exists" until that link times out, which keeps the
  speaker silent for tens of seconds. bt_source therefore waits a few
  seconds after start-up before paging a known speaker, and does not page
  while a link from the speaker itself is coming up.

## LDAC in the A2DP source

- The stack keeps two stream endpoints for vendor codecs next to the
  mandatory SBC one, and shows a speaker's vendor codec only on a link
  opened while a local endpoint of the same codec is registered. With
  three vendor codecs (LDAC, aptX HD, aptX) the endpoints are therefore
  chosen from what is known of the speaker: codecs known to be absent are
  left out, unknown ones keep their place in the ranking. What each link
  shows is kept per speaker, firmware codec set and sampling rate in NVS
  (`peer_caps`), so a known speaker connects without probing; it is
  forgotten on `bt scan`, `bt unpair`, `bt caps clear` and a rate change.
- A link that ends on a codec below one whose presence is unknown is
  reconnected once with the next selection; each codec is probed at most
  once per speaker. A link the speaker opened itself reports none of its
  endpoints, so the bridge waits briefly for a report and holds the stream
  start meanwhile, rather than starting and then cutting the stream for
  the reconnect.
- A switch to LDAC on a live link asks for a configuration built from the
  speaker's stored LDAC octets; without them the codec is reached by the
  reconnect instead.
- When an encoder cannot be opened, planned or renewed for the negotiated
  configuration, its codec is marked unusable for that link and the next
  codec of the ranking is configured, instead of leaving the link silent.
- The LDAC rate control reads congestion from Bluetooth stack log lines
  (see Logging). A build with LDAC that removes those lines stops with a
  message naming the option, unless `CONFIG_BT_SOURCE_RATE_WITHOUT_LOG_SIGNALS`
  says the loss is intended; then the rate control has only the refused
  sends to go by, which come later, and an LDAC stream starts one level
  lower.
- LDAC packet size per level. Two HQ frames fill one 2-DH5 baseband
  packet, so HQ sends half again as many packets as SQ and needs more of
  the shared radio than the stock coexistence table leaves it; on links
  that need an own table, Wi-Fi then gets only short windows and the
  stream's round trip grows. Three HQ frames fit one 3-DH5 packet, which
  takes the same five slots: HQ then has SQ's packet rate. The encoder
  chooses the large packet for HQ by itself when the negotiated media MTU
  holds three HQ frames (payload limit of at least 991 octets: the sink
  offers an L2CAP MTU of at least 1003 on the media channel), the speaker
  has 3 Mbit/s EDR ACL and 5-slot EDR packets, and the link's packet types
  allow the packet; otherwise two frames. Many LDAC sinks offer
  exactly the 2-DH5 size (679) or no 3 Mbit/s packets and keep two frames.
  The choice is made per level, at the encoder's packet plan and again at
  every level change; the coexistence policy takes the packet interval of
  each level from the same plan. The other levels keep the 2-DH5 packet:
  they fit the stock table already, the 2 Mbit/s modulation is the more
  robust one, and a lost packet costs fewer frames; a larger packet there
  would save air time the link does not need. Should 3 Mbit/s packets fail
  on a weak link, the rate control's level step to SQ also returns to
  2-DH5 packets. The statistics line shows the packet size in force and
  why (`lpk=990/ok`, `lpk=660/mtu`, `no3M`, `no5slotEDR`, `types`,
  `feat?`, `level`, `set`); in development images `bt ldacpkt 660|990`
  fixes the size for every level, `bt ldacpkt 0` returns to the automatic
  choice.
- The settings for LDAC (`codec ldac`, `ldac_q`) exist in every image,
  since stored values outlive the image that wrote them: an image without
  LDAC keeps them and uses the aptX HD ranking.

## Logging

- The console is a UART at 115200 baud and ESP-IDF's log output makes the
  logging task wait until its line is transmitted. Lines logged by the
  Bluetooth stack's tasks, the stream task or the network tasks then hold
  up the audio link and the delivery of audio. The bridge formats log lines
  into a ring buffer in PSRAM and a low-priority task writes
  them out; when the ring is full lines are dropped and counted, never
  waited for. Console replies are written directly.
- The congestion, queue overflow and drop counters come from Bluedroid log
  lines, recognised by pieces of their format strings
  (`components/bt_source/bt_logtap_strings.h`). bt_source keeps the three
  stack tags at warning or above with a per-tag level, which a later global
  level change does not lower, and `tools/ci/check-logtap-strings.sh` checks
  the strings and their trace macros against the pinned ESP-IDF tree.
- The same holds for the Sendspin library's time-sync warnings (a time
  message without a reply, a loss of sync), counted by the player when
  `CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS` is set
  (`components/sendspin_player/ss_logtap_strings.h`): the player keeps
  their two tags at warning or above, reports when a build cannot see the
  lines, and the same script checks strings, tags and the warning macro
  against the library version the build fetched.

## OTA updates

- Layout B with the recovery image as the second OTA slot (`ota_1`), no
  factory partition. Both directions use ESP-IDF's update calls and the
  bootloader's rollback; there is no own otadata writer and no own
  selection logic. Reason: a factory partition cannot be the target of the
  stock calls, so replacing recovery from the application, and starting
  the application from recovery, each needed own code on the path that
  decides whether the device still starts.
- Recovery confirms itself at every start, and `otadata` written by serial
  holds both entries (recovery's behind the application's). Without either,
  an application that does not confirm itself would be started again by
  the rollback instead of recovery.
- Recovery writes an uploaded application as it arrives, without staging
  in PSRAM: the head is checked before anything is erased, the whole image
  and the file's SHA-256 before it is selected. A broken transfer costs
  the application slot, never recovery, and recovery accepts the upload
  again. No download client, no request record; images without the
  confirmation capability are refused.
- The application replaces the recovery image through its update port
  (3232, only with an access key set; refused while it is on probation and
  while a stream plays unless forced). A cut leaves the recovery slot
  invalid while the application keeps running and keeps accepting a new
  recovery image; it does not restart into an invalid recovery.
- The application's share of the update path costs about 27 KB of flash
  (own code and ESP-IDF's update and image-check code), no IRAM and about
  250 bytes of static DRAM; the update port and the recovery update are
  worth that much flash.
- The update port holds no internal stack of its own: its listener
  touches neither flash nor NVS and keeps its stack in external RAM. It
  reads each request, checks the key against a digest kept in RAM and
  decides. The steps of a restart into recovery that touch the flash
  (checking the recovery image, selecting it, the restart) run with the
  flash cache disabled, which a task with its stack in external RAM must
  not do; they run on the application task, which exists anyway and
  whose stack is sized for them (`ota_set_host()`). A task created per
  request would need one contiguous internal block of several KB at that
  moment, which a heap split by a stream's allocations often lacks: the
  request would be refused although the update itself needs no memory,
  and an image without a console could not be updated until it
  restarts. The permanent cost is 1 KB more stack for the application
  task. A new recovery image is written as it arrives over the whole
  transfer, so it still gets a writer task with an internal stack
  created for it; when the heap has no block for that stack the request
  is refused with 503 and a "no memory" text. Requests are served one at
  a time. `ota status` shows the lowest free stack of the writer tasks
  (`request_stack_free`).
- Out of memory is reported as such on the update and settings paths
  (console, update port, page): a failed allocation is never shown as a
  missing recovery image, a storage error, a busy device or a damaged
  application. A recovery image check that failed is repeated at the
  next request instead of being kept, since a failure inside the check
  cannot be told apart from a damaged image.
- The bootloader's GPIO factory-reset option is not available (it needs a
  factory partition).

## Set-up access point

- A module without Wi-Fi credentials opens the access point
  `<host name>-setup`; the application and recovery use
  the same rule, name and key setting (`components/config/include/cfg_ap.h`),
  so one device never shows two networks. Its key is the setting `ap_key`:
  empty, the state of a new module, leaves it open; otherwise WPA2. It is
  never printed back.
- It closes once the station has an address and no client is on it, or
  two minutes after that with a client still on it, so the client that
  entered the credentials sees the result before the network goes. It
  returns when the stored network gives no address for 60 s. It goes while
  a stream plays (it shares the radio) unless the setting `ap` is `on`.
- The set-up access point is a product feature of the application
  (`CONFIG_BRIDGE_SETUP_AP`, default on; it selects the driver's soft-AP
  part, which costs flash and some IRAM, and nothing at run time while the
  access point is down), independent of the network console. An image
  built without it restarts into recovery when no credentials are stored,
  and recovery serves the same access point with its Wi-Fi form.
- The recovery page asks for the access key on the access point only when
  the access point is open and a key is stored. Recovery never makes up a
  key: one that only a serial console could show would lock out a user
  without one.

## Network console (components/netcon)

- A board whose serial port cannot be reached still needs the console. The
  overlay `netcon` (`CONFIG_NETCON`, off by default) makes it reachable over
  TCP. It is a development tool: there is no password and no command is
  held back, so anyone on the network who reaches the port has the whole
  console, stored secrets included (Wi-Fi credentials can be set, the
  settings erased, the device restarted). It belongs in development images
  only, never in released ones.
- Plain lwIP sockets in one task of its own (priority 1, core 1), not a
  second instance of the HTTP server the Sendspin library runs: that would
  bring its own task, a control socket and per-session state for a line
  protocol that needs none of it. One client at a time; a second
  connection gets one line and is closed. Keepalive and a send timeout drop
  a client that has gone away or stopped reading, so its unsent data does
  not stay in the network buffers.
- The output to the client is taken where the serial port gets it: the
  write function of stdout's buffered writer is replaced by one that copies
  the bytes and then calls the original. No further `esp_log_set_vprintf()`
  hook is added, so the order of the existing hooks (asynchronous log
  writer, Bluetooth and Sendspin log taps) stays as it is, and the client
  sees exactly what the serial port sees, after the taps' own filtering.
  The copy cuts the stream into lines and puts each line whole into a ring
  in external RAM without a lock (one producer, serialised by stdout's own
  lock; one consumer, the network task). A line that does not fit is
  dropped and counted, never waited for; once the client has caught up it
  gets one line with the count.
- While a stream plays, only warnings, errors and the periodic summary
  lines are copied by default (`netcon log auto`): each copied line is
  sent over Wi-Fi, which shares the radio and the core with the audio path.
  `netcon log all|summary|off` changes this until the next restart.
- A client's command runs through `esp_console_run()`, the dispatcher of
  the serial console. Its output is recognised by the task that writes it:
  while the network task runs a command, its own writes to stdout go to a
  capture buffer in external RAM and from there to the client, not to the
  serial port. `esp_console_run()` is wrapped with a mutex, because its
  argument buffer is shared and the serial console may run a command at
  the same time.
- Memory: ring (8 KB), capture buffer (12 KB) and line buffers are one
  block in external RAM, allocated at start. Internal RAM holds the task's
  stack (5 KB: commands write NVS, which needs an internal stack), a control
  block and lwIP's state for the listening and the connected socket. The
  overlay raises `CONFIG_LWIP_MAX_SOCKETS` to 12, so that the listener, its
  client and a refused connection do not take sockets the Sendspin server
  counts on. The stdout hook and the line code are not on any audio path
  and stay in flash.
- The command output capture needs picolibc (stdout's buffered writer with
  a replaceable write function); the option depends on it.

## Sampling rate and sample width

- One rate for the whole chain, set by `rate` (44100 or 48000): Sendspin
  is offered only that rate, the pipe runs at it, and the Bluetooth
  endpoints offer only it. Nothing on the device resamples, so a
  configuration at another rate would play at the wrong speed. The cost is
  that a speaker without the configured rate for a codec cannot fall back
  to the other rate for that codec; the codec preference falls through to
  the next codec instead.
- Defaults: 48 kHz / 24-bit. 48 kHz is the rate most streaming sources and
  the server's own processing use, and AOSP pairs aptX HD with it.
- 24 bits travel end to end only where the codec carries them: the pipe
  holds 24-bit samples in `int32_t`, and aptX HD encodes them unchanged
  (`aptx24_encode`, bit-exact against the stock encoder). SBC and classic
  aptX are 16-bit codecs; for them the stream task rounds to 16 bits
  (round to nearest, saturated at the top, no dither: the error is below
  half a 16-bit step, and the codecs' own quantisation noise is far above
  it).
- When the codec cannot use 24 bits (the codec preference excludes aptX HD,
  or the speaker negotiated another codec), the application switches the
  pipe to 16 bits, and Sendspin is asked for 16 bits: decoding and Wi-Fi
  carry no bits the codec would drop.
- The Sendspin format list is in preference order, the server takes the
  first entry it can produce: FLAC, then PCM, at the configured width; with
  24 bits the 16-bit entries follow as a fallback for a server that cannot
  produce 24 bits (the pipe widens them). The format the server announces
  is logged at each stream start and shown in the SS statistics line
  (`offer=` what is advertised, `got=` what the server chose).
- Gain and mute at 24 bits work on the 24-bit value with a 64-bit product,
  rounded to nearest; below unity the result never exceeds the input, so
  there is no clipping, and nothing is dithered. At unity the samples pass
  bit-exact.
- A change of format (rate, width, or a codec change that changes the
  width) builds a new pipe and hands it to both ends. The Sendspin client
  is restarted, because the formats are part of its hello message: the
  running stream ends, the server reconnects within seconds, and playback
  may have to be started again from the server. A new rate also needs new
  Bluetooth endpoints, which the stack only takes without a link, so the
  speaker link is dropped and reconnected: a few seconds of silence. A
  width change alone only restarts the Bluetooth stream task.
- Packet plans at 48 kHz: aptX HD keeps its 660-octet packet (440 frames,
  about 9.17 ms), which fits one 2-DH5 baseband packet with the RTP
  header. Classic aptX sends one 672-octet packet every 14 ms (as AOSP
  does at 48 kHz); without an RTP header it fits one 2-DH5 packet as well.
  SBC keeps its frames per packet; each frame is shorter in time.

## PCM pipe

- The pipe's lock only guards index and counter updates; both ring copies
  happen outside it, and on FreeRTOS it is a spinlock. With a mutex held
  around the reader's copy, the stream task could wait for a lower-priority
  writer or statistics reader that a busy core had preempted while holding
  it, and miss its packet deadline.
