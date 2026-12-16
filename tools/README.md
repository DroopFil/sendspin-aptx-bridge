# tools

Build configuration helpers and the scripts that flash and read the board from
WSL through a Windows COM port. All scripts are non-interactive and return when
done, so they can be called from other scripts.

## Build configuration

`tools/cmake/board.cmake` (included by the firmware, `test/bench` and `recovery/`)
sets up the one supported configuration, an ESP32 with PSRAM (WROVER
class), from `sdkconfig.defaults`. Boards without PSRAM are not supported.
Each build directory keeps its own `sdkconfig`, so several builds can live
side by side. The configuration step stops if PSRAM support is off in the
resulting `sdkconfig`, and warns when the active ESP-IDF is not the commit
pinned in `tools/ci/idf-version` (see `docs/DECISIONS.md`).

```sh
. ~/esp/esp-idf/export.sh
idf.py -B build-wrover build                          # the product, revision 3 module
idf.py -B build-lilygo-wrover -DOVERLAY=lilygo build  # the product for the LilyGO T-A7670
idf.py -B build-rev1-wrover -DOVERLAY=rev1 build      # the product for a revision 1 chip
idf.py -B build-wrover size
```

The defaults only seed a new `sdkconfig` in the build directory. After
changing `sdkconfig.defaults` or an overlay, delete the build directory (or
run `idf.py -B <dir> fullclean`) so the configuration is regenerated.

### The product configuration

`sdkconfig.defaults` with the components' Kconfig defaults is the product,
for a module with a revision 3 chip and no board-specific parts. It holds:

- every codec: SBC, aptX, aptX HD, LDAC (`components/ldac`; codec
  preference `ldac`, quality setting `ldac_q`, console `ldac`) and AAC
  (`components/faac`, FAAC fetched at the commit
  `components/faac/faac_pin.cmake` records, patched and checked file by
  file; the build fails if a library function outside the table generators
  uses double precision, `faac_check_symbols`). A configuration that
  silences the Bluetooth stack log lines the LDAC rate control reads
  (L2CAP trace level below error, APPL or AVDT below warning, log format
  other than version 1) stops the build unless it also sets
  `CONFIG_BT_SOURCE_RATE_WITHOUT_LOG_SIGNALS=y`;
- the coexistence policy (`components/coex_policy`, console `coex`,
  setting `coex`) with the network block an own scheme table needs (TCP
  window scaling, a large receive window and mailboxes, more dynamic
  receive buffers, SACK, a block-acknowledgement window of 16 with 16
  static receive buffers, 12 static transmit buffers, the network task on
  core 0). The radio part is compiled only when the closed ESP-IDF
  archives are the ones `tools/ci/idf-libs.sha256` records; otherwise the
  build warns and links `coex_policy_radio_none.c` (no own table);
  `-DCOEX_POLICY_LIBS_STRICT=ON` turns the warning into an error. The
  per-stream decision is applied and held. The policy raises lwIP's network
  task to priority 22 while an own table is in force (`tcpip=` in the `CX`
  line). Above 48 kHz the proven own table governs, with its valve, tight
  state, drop guard, tick-tock and start lead; what decides for each kind
  of stream is described in `components/coex_policy/README.md`;
- the Sendspin transport ciphers on `components/fastaead` (Xtensa ChaCha20
  kernel, branch-free Poly1305, one-pass decrypt, switched in after the
  first handshake's self-test);
- the windowed hand-off of FLAC chunks (`CONFIG_SENDSPIN_PLAYER_SYNC_OVERRIDE`,
  the modified sync task in `components/sendspin_player/sync_override`;
  `sendspin syncwin [on|off]`), the play-ahead measurement it carries, the
  time-sync exchange inside the Wi-Fi window, the clock gate and the
  late-stream recovery compiled in and inactive at start (`sendspin clock
  on|off`, `sendspin late on|off`), and the paced TCP transmissions of the
  audio connection (`sendspin tcp`);
- the radio path's, the audio path's and a 96 kHz stream's hottest flash
  code in IRAM (`components/hot_path`), the encoder's helper functions left
  in flash;
- update support (`components/ota`): the descriptor that marks the image
  as able to confirm a fresh install, the confirmation by health signals,
  the guard of deliberate restarts on probation, the restart-loop guard,
  console `ota status|recovery|key`, and the update port (3232, `ota_port`,
  only with an access key set): `POST /api/recovery` restarts into
  recovery, `POST /api/recovery-image` replaces the recovery image
  (`tools/ota.sh`). An image with it must confirm itself or the bootloader
  rolls it back to recovery, so it belongs on a module with the update
  layout and a recovery image of the same chip-revision settings;
- the status page (`components/web_ui`) guarded by the access key, and the
  set-up access point (`CONFIG_BRIDGE_SETUP_AP`; see
  `components/config/README.md` and `components/web_ui/README.md`).

### Configuration overlays

`-DOVERLAY=<name>` applies `tools/sdkconfig.overlay.<name>` after
`sdkconfig.defaults`: a product variant (a board or the chip revision) or a
development addition that a released image must not carry. Several
overlays are given as a comma-separated list, `-DOVERLAY=<a>,<b>,...`: the
files are applied in the order given, so a setting in a later overlay wins
over the same setting in an earlier one. Every named file must exist; a
missing one, an empty name or a name given twice stops the configuration
step. So does a line that does not hold in the resolved configuration (its
dependencies are not met, or another option overrides it;
`tools/overlay_check.py`), except for options of components the project
does not contain (an application option in the recovery image). Each
overlay file's header describes it.

The list, order included, is fixed for a build directory, since its
`sdkconfig` was seeded with it. It is recorded in
`<build-dir>/overlay-list.txt`; configuring the directory with another list
stops with an error, so use a separate build directory per list (by
convention `build-<variant>-wrover`). Without `-DOVERLAY` the recorded list
is used.

| Overlay | Class | What it adds |
|---------|-------|--------------|
| `lilygo` | product, board | the LilyGO T-A7670: its cellular modem is kept switched off at start-up (`components/board_modem`); every image for that board needs it |
| `rev1` | product, chip revision | ESP32 chips older than revision 3: minimum revision 1, the external RAM cache workaround, the C library groups not called with the flash cache disabled in flash, a smaller BTU stack, and the ISSI, MXIC and Winbond flash drivers left out (its IRAM comes out of a smaller internal heap); build the recovery image with it too |
| `flash-gd` | product, board | the ISSI, MXIC and Winbond flash drivers left out on a revision 3 module whose boot log says `spi_flash: detected chip: gd` or `generic` (frees their IRAM) |
| `recovery-no-ipv6` | product, recovery | the recovery image without IPv6: smaller; the recovery page is then reachable over IPv4 only |
| `recovery-no-wpa3` | product, recovery | the recovery image without WPA3-SAE as a station: smaller; a WPA3-only network cannot be joined |
| `netcon` | development | the console over TCP (`components/netcon`, port 2323, `netcon log`, status field `netcon=`). **No password: anyone who reaches the port has the whole console. Never in a released image** |
| `dev` | development | the speaker control channel's diagnostics (`spk raw`, `spk listen`, `spk sdp`, the channel and driver overrides of `spk info`), the capability probe (`probe`), the SBC self-test (`sbctest`), the completion record of the Bluetooth send path (`bt ackwin`), `panic_note abort\|block`, the measurement switches of `bt`, `aac` and `coex`, the test tone and `fastaead selftest` |
| `sprof` | development | the sampling profiler (`CONFIG_SPROF_SAMPLER`, section "Sampling profile") |
| `heapw` | development | the internal heap watch (`CONFIG_HEAP_WATCH`, `components/heap_low`, console `heapw base\|show`) |
| `btdisc` | development | the Bluetooth stack's application-layer trace at debug level: every endpoint of the speaker's discovery and the codec type of each one the stack examines |
| `coextest` | development | the coexistence policy's test switches (`coex force`, `coex recheck`, a level argument of `coex hold`), the trace from the start (`CXT`, `CXE`, for `tools/coex_replay.py`) |

```sh
idf.py -B build-lilygo-wrover -DOVERLAY=lilygo build
tools/flash.sh build-lilygo-wrover
idf.py -B build-dev-wrover -DOVERLAY=netcon,dev build      # two overlays stacked
cmake --build build-wrover --target ldac_check_symbols      # LDAC library linked through the wrapper only
```

### Image size

`tools/size_report.py [--baseline DIR] [--check] DIR...` prints, per build
directory, the image size, flash code and data, IRAM and DRAM left over
and the largest archives, with the difference to `--baseline`, and each
image against the ceiling of the application slot (the slot less 256 KB
kept for growth); `--check` fails when an image is above it. It runs
ESP-IDF's size tool on the link map (in the ESP-IDF environment) and caches
its output in `<build-dir>/size-report/`. String literals that the linker
merges across objects are counted against one archive, so per-archive
figures of string data are approximate; the image totals are exact.

```sh
tools/size_report.py --check --baseline build-wrover build-lilygo-wrover build-rev1-wrover
```

`tools/cmake/log_level.cmake` keeps the info lines of the project's own
components in an image built with a lower log level (the recovery image,
whose ESP-IDF and library lines stay at warning).

`tools/static_ram.py MAP ARCHIVE [--limit BYTES] [--list]` sums the
static internal RAM (data and BSS in the internal data RAM) that the
members of one archive take in a linked image, from the build's link map;
`--list` shows each section. With `--limit` it fails above the budget: the
build runs it after every link for the components with a budget
(`board_static_ram_budgets()` in `tools/cmake/board.cmake`; today the
coexistence policy, whose state lives in external RAM).

`tools/fragment_check.py --map MAP --sdkconfig SDKCONFIG FRAGMENT...`
checks that every entry of the given linker fragments (their conditions
evaluated against the sdkconfig) matches an archive, object, function or
input section of the link map; an entry that matches nothing places nothing
and the linker does not say so. The build runs it after every link on the
repository's own fragments (`board_fragment_check()` in
`tools/cmake/board.cmake`). A component that leaves a named object or
symbol out of some configurations declares it there (build property
`BOARD_FRAGMENT_ABSENT`).

`tools/stats_summary.py CAPTURE...` reads the `STATS`, `BT` and `SS` lines
of console captures, drops the first 120 s and prints the CPU idle per core
(mean and minimum), the increase of the error counters, the largest
`latemax` and the lowest internal heap (`min=` and `low=`, see below), one
column per capture, so a
reference run and a trial run can be compared side by side.

`tools/coex_replay.py CAPTURE...` feeds console captures through the
coexistence policy (`components/coex_policy`) on the host and prints, per
table the capture held, the seconds judged in each Wi-Fi class, the seconds
with Bluetooth short and the rules the policy applied. Captures of the
diagnostics build are converted from their ten-second `DIAG` and `STATS`
periods into one-second samples first (`--emit` prints the converted
input). A capture that begins inside a running stream is replayed from the
state its first `CX` line (or `coex` status reply) shows, and the output
says so; `--chain` takes several captures of one run as one input. Per
capture it also lists the level changes of the replay and the rules the
board applied, with their times. It needs the host binary
`build-host/coex_policy/coex_replay`
(the host test suite builds it) or `--replay BIN`; the script's help lists
its options. `test/host/coex_policy/replay/` holds trace excerpts (the
`coex` lines only) of streams at the top level that a policy too eager to
step down would lower; the host suite replays them (`tools.coex_replay`)
and fails if the policy leaves the top level.

### CI and release images

`tools/ci/` holds the steps the GitHub Actions workflow
(`.github/workflows/build.yml`) runs, so they can be run locally as well:

| Script | What it does |
|--------|--------------|
| `idf-version` | the pinned ESP-IDF commit (read by `board.cmake` and the workflow) |
| `idf-libs.sha256` | SHA-256 of the closed archives (coexistence, Wi-Fi, Bluetooth controller) the coexistence policy's radio part was read from, with the coexistence library's version string and the ESP-IDF commit; changed only together with `idf-version`, after the steps of "Moving the ESP-IDF pin" in `components/coex_policy/README.md` |
| `install-idf.sh [DIR]` | fetch ESP-IDF at exactly that commit, with submodules, and run `install.sh esp32` |
| `build-firmware.sh [TARGET...]` | build the product (no overlay), its `lilygo` and `rev1` variants (each must link the coexistence policy's radio part and its wrappers, the speaker control channel without its diagnostics, and none of the development images' wrappers, and stops when the closed archives differ from the recorded ones; the board's modem handling is checked in the image), the product against a wrong hash file (must link the fallback without wrappers), a development image with `netcon,dev,heapw,sprof` (must link the development wrappers and the speaker control channel's diagnostics), `test/bench` and the recovery image for both chip revisions |
| `check-logtap-strings.sh [IDF_DIR [SENDSPIN_DIR]]` | check that the Bluedroid sources still print the log lines the log tap counts (strings in `components/bt_source/bt_logtap_strings.h`), each with the trace macro named there; and that the Sendspin library (default: `managed_components/sendspin__sendspin-cpp`, present after a firmware build) still prints the time-sync lines `components/sendspin_player/ss_sync.c` counts, with their tags and warning macro (`ss_logtap_strings.h`) |
| `package.sh [--variant NAME] APP_BUILD RECOVERY_BUILD OUT_DIR` | release files of one product build and its recovery partner: the image for a new module (`factory_image.py`), the application and recovery images and both ELF files, named after the version and the variant, with `SHA256SUMS`; refuses an application image without the confirm capability (`image_desc.py`) |
| `ota.sh upload\|recovery\|trigger\|boot-app\|status ...` | wireless update from a PC on the same network: `OTA_KEY=<key> tools/ota.sh upload <device-ip> <image.bin>` asks the application to restart into recovery, posts the image with its SHA-256 to the recovery page and waits for the application; when recovery refuses the image it starts the installed application again (`--stay` leaves recovery serving); `trigger` is refused without `OTA_KEY`, since leaving recovery needs the same key; `boot-app` leaves recovery; `tools/ota.sh recovery <device-ip> <aptx_recovery.bin>` replaces the recovery image through the running application |
| `host-tests.sh [--require-all] [BUILD_DIR]` | build and run the host test suite without the `bench`, `quality` and `long` labels; `--require-all` stops when a group or case would be left out for a missing input (the workflow runs it so, after the firmware builds; `test/host/README.md`) |
| `release-notes.md` | text of a GitHub Release (`@VERSION@` is replaced); GitHub appends the commit list |

```sh
. ~/esp/esp-idf/export.sh
tools/ci/build-firmware.sh
tools/ci/package.sh build-wrover recovery/build-wrover dist
tools/ci/package.sh --variant rev1 build-rev1-wrover recovery/build-rev1-wrover dist
```

### Image inspection

`image_desc.py IMAGE.bin` checks an application image (segments, checksum,
appended SHA-256) and prints its project, version, chip and the project
descriptor that marks images with update support (magic `BRDC` at image
offset 288, directly behind ESP-IDF's application description; layout in
`components/ota/core/ota_image.h`). It needs only Python 3.

```sh
tools/image_desc.py build-wrover/aptx_bridge.bin
tools/image_desc.py --require-caps confirms --project aptx_bridge dist/aptx-bridge-<version>-app.bin
tools/image_desc.py --allow-missing old-release-app.bin   # inspect a release without update support
```

Exit status 0: valid image with the descriptor (and the capabilities asked
for with `--require-caps`); 1: descriptor missing, found at another offset,
or a capability missing; 2: not a valid application image, another project
(`--project`), or a usage error. The update paths refuse an image without
the descriptor, so a release image that lost it could not be installed over
the air; the check is meant to run on every release image.

### Sampling profile

A diagnostic image with `CONFIG_SPROF_SAMPLER=y` (off by default) has the
console command `sprof`: a hardware timer per core (periods not multiples of
the scheduler tick or the packet period) records the interrupted program
counter and the running task into a histogram in PSRAM. Start it once the
stream runs, stop it before the stream ends, and dump it into the captured
log:

```sh
tools/session.sh 120 --send "12:sprof start" --send "70:sprof stop" --send "80:sprof dump" > prof.log
tools/sprof.py prof.log --elf build-x/aptx_bridge.elf --map build-x/aptx_bridge.map --core 0
tools/sprof.py prof.log --elf ... --map ... --core -1      # both cores as one pool
```

The report gives, per core, the tasks, the split between flash, ROM and
IRAM, the share sampled where masked code lifts its mask (time spent in
critical sections and interrupt handlers, which a level-1 timer cannot
interrupt), the libraries and functions, and a ranking of flash code by
samples per byte with the curve "kilobytes placed in IRAM -> share of the
core that would run from IRAM". `--weight TASK=F` scales a task's samples,
for example by its measured instruction-fetch stall fraction.

`--fragment OUT.lf --budget BYTES --fragment-core N` writes a linker
fragment placing the top of the ranking in IRAM, by exact input sections
(including `.text.hot.*` / `.text.unlikely.*` and the literal pools that go
with them). `components/hot_path/hot_path.lf` is generated this way; after
the code on the radio path changes, regenerate it from a fresh profile of a
48 kHz stream on an image without the fragment and with `HOT_PATH_IRAM`
off, then check the placement in the new map (an entry of ESP-IDF's own
fragments for the same object takes precedence) and the internal heap's low
point in a stream.

`components/hot_path/hot_path_audio.lf` (`HOT_PATH_AUDIO_IRAM`) is the same
for the audio path: the ranking of the core that runs the audio tasks, from
a profile of a 96 kHz/24-bit LDAC stream with encryption and large FLAC
blocks, with the decoder, receive and protocol tasks pinned to core 1
(`sendspin threads 1 0 1 0 1`) so that core holds the whole audio path, on
an image with `HOT_PATH_AUDIO_IRAM` off (overlay `sprof` plus a local one
that turns the option off). The
radio path's sections are excluded, so the two fragments never name the same
section. The options that chose the entries are in the fragment's header;
`sprof.py` writes them there:

```sh
tools/sprof.py prof.log --elf build-x/aptx_bridge.elf --map build-x/aptx_bridge.map --core 1 \
    --fragment components/hot_path/hot_path_audio.lf --budget 5120 --fragment-core 1 --tag hot1 \
    --exclude-lib libsprof.a --exclude-sections-from components/hot_path/hot_path.lf
```

Samples per byte overstate what a move saves for a small loop that stays in
the cache while it runs (the FLAC decoder's main function spends almost all
of its samples in a few hundred bytes of Rice decoding and output packing,
bound by its data, not its code), so judge the budget by a measured A/B of
the stream, not by the curve alone. Code that a change leaves idle (a
replaced routine kept as a fallback) drops out of the list only when it is
regenerated; regenerate after such changes, and set the budget by the heap's
low point, not by the previous list's size.

## Flashing and the serial log

The board's USB serial port is a Windows COM port; WSL has no serial device.
The scripts run the Windows Python (with `esptool` and `pyserial` installed)
through WSL interop and stage the files under the Windows temp directory.

```sh
tools/flash.sh build-wrover                 # bootloader, partition table, bridge
tools/flash.sh --app-only build-wrover      # the application image only
tools/flash.sh --erase build-wrover         # erase the whole chip first (settings too)
tools/monitor.sh 20 --reset                 # restart, capture 20 s, exit
tools/monitor.sh 90 --reset --until 'BENCH DONE'
tools/monitor.sh 30 --reset --elf build-wrover/aptx_bridge.elf   # decode panics
PORT=COM5 tools/monitor.sh 10
```

- `flash.sh <build-dir>` takes flash mode/size/frequency and chip from the
  build and the offsets from its partition table (see "Flash layout and
  flashing" below), and resets the chip into the application afterwards.
- `monitor.sh [seconds] [--reset] [--until REGEX] [--elf FILE]` prints the log
  to stdout. `--reset` pulses EN through RTS (IO0 released) so the log starts
  at the ROM banner; without it the running chip is not disturbed. `--until`
  stops at the first matching line (exit status 1 if it never appears).
  `--elf` decodes `Backtrace:` lines with `xtensa-esp32-elf-addr2line`, which
  needs the ESP-IDF environment on `PATH`.
- `session.sh SECONDS [--reset] [--until RE] [--send T:LINE]...` captures
  like `monitor.sh` and also types console lines at given times (seconds
  from the start), e.g. to drive the bridge's console during a measurement:

  ```sh
  tools/session.sh 330 --send "5:bt log show" --send "300:bt stats"
  ```

  Output lines carry the host time offset; sent lines appear as `>>> LINE`.
- The port is closed when a script exits, also on errors. Only one program can
  hold a COM port at a time: a running capture blocks flashing and the other
  way round.

Environment (see `tools/env.sh`); values not in the environment are read
from `tools/env.local` (untracked, lines such as `PORT=COM5`):

| Variable     | Default |
|--------------|---------|
| `PORT`       | none: the scripts stop and ask for it |
| `BAUD`       | `921600` (flashing) |
| `WIN_PYTHON` | newest `C:\Users\*\AppData\Local\Programs\Python\Python3*\python.exe` |
| `WIN_STAGE`  | `<that user>\AppData\Local\Temp\esp32-aptx-bridge` |

The console runs at 115200 baud.

## Flash layout and flashing

The partition layout, the update paths and the recovery image are described
in `components/ota/README.md`.

`idf.py flash` and `idf.py app-flash` refuse to run in every project of
this repository: ESP-IDF writes any image to the first application slot
and a blank `otadata`, which would overwrite the application with
recovery or drop recovery's rollback entry. `tools/flash.sh` places every
image by project instead:

| Build | Image goes to | Bootloader and table |
|-------|---------------|----------------------|
| `recovery/` (`aptx_recovery`) | `ota_1` (`0x310000`); refused unless the table is layout B | written when no bridge build is given |
| bridge and its variants (`aptx_bridge`) | `ota_0` (`0x10000`) | written |
| benchmark, test applications | `ota_0` | not written |
| any application built with the single-factory table | `factory` (`0x10000`) | as above |

```sh
tools/flash.sh --init-otadata build-wrover recovery/build-wrover  # a new board, or the migration
tools/flash.sh build-wrover recovery/build-wrover     # everything except otadata
tools/flash.sh --app-only build-wrover                # the application only
tools/flash.sh --recovery-only recovery/build-wrover  # the recovery image only
tools/flash.sh --dry-run build-wrover recovery/build-wrover   # show, do not write
```

- `otadata` is written only with `--init-otadata`. In layout B it then
  holds both entries as the update calls would leave them: the
  application's (sequence 3) active, recovery's (sequence 2) behind it,
  both `VALID`. Blank `otadata` would also start the application, but a
  rollback would then find no other entry and start the unconfirmed
  application again; this is why ESP-IDF's own `otadata` image is never
  written. Use it after writing an application by serial while the
  previous one was on probation, and whenever recovery is written by
  serial for the first time.
- Two build directories (one application, one recovery) must have been
  built with the same partition table and for the same chip revision. An
  image larger than its partition is refused.
- **A board with the single-application layout** (one `factory`
  partition) gets the update layout once over serial: the partition
  table, recovery and `otadata` with
  `tools/flash.sh --init-otadata build-wrover recovery/build-wrover`. NVS
  is not touched; the application at `0x10000` stays where it is. The
  bootloader is rewritten only when its options changed. An application
  that finds itself in the single-application layout logs at start-up
  that updates are not available there.
- **A new module:** `tools/factory_image.py -o factory-4MB.bin [--pieces DIR]
  <app-build> <recovery-build>` builds one file for offset `0x0`:
  bootloader, the layout B table, a blank settings area (default settings,
  no Wi-Fi credentials), the application, the recovery image and `otadata`
  with both entries, each checked against the table (inside its partition,
  nothing overlapping, within the flash size). Writing it erases the
  settings: new modules only. With `esptool write-flash 0x0 factory-4MB.bin`
  in one call; for a writer that takes one piece per call, `--pieces DIR`
  cuts it into 256 KB pieces named by their offset (all-blank pieces in the
  unused end of the application slot are left out):

  ```sh
  idf.py -B build-rev1-wrover -DOVERLAY=rev1 build                # the product for a revision 1 chip
  (cd recovery && idf.py -B build-rev1-wrover -DOVERLAY=rev1 build)
  tools/factory_image.py -o build-rev1-wrover/factory-4MB.bin --pieces build-rev1-wrover/factory-pieces \
      build-rev1-wrover recovery/build-rev1-wrover
  ```

  The module then starts the application with no Wi-Fi credentials and
  opens the set-up access point (`components/web_ui/README.md`, "Setting
  up a new module from the page").
- `tools/layout.py <build-dir|table.bin> offset|size <subtype>` prints the
  offset or size of a partition from a built table (`ota_0`, `ota_1`,
  `ota`/`otadata`, `nvs`, ...; exit status 1 when the table has none);
  `layout` prints `factory`, `B` (the update layout) or `other`;
  `json` lists every entry. Plain Python, no ESP-IDF needed.
- Reading `otadata` from the board: `otatool.py` of ESP-IDF
  (`components/app_update/otatool.py --port <port> read_otadata`) needs a
  serial port in WSL; through the Windows Python, read the two sectors with
  `esptool read-flash 0x3F0000 0x2000 otadata.bin` and decode the first
  32 octets of each 4 KB sector (sequence number, label, state: `0` `NEW`,
  `1` `PENDING_VERIFY`, `2` `VALID`, `3` `INVALID`, `4` `ABORTED`; CRC).
  The valid entry with the highest sequence `n` selects slot `(n-1) % 2`.

## Encoder benchmark

`test/bench` is a separate ESP-IDF app that uses
`components/freeaptx` and the same configuration:

```sh
cd test/bench
idf.py -B build-wrover build
idf.py -B build-O2-wrover -DBENCH_OPT=-O2 build        # encoder at -O2
idf.py -B build-iram-wrover -DBENCH_IRAM=ON build      # encoder code in IRAM
cd ../..
tools/flash.sh test/bench/build-wrover
tools/monitor.sh 1800 --reset --until 'BENCH DONE'
```

It encodes with classic aptX (660-byte packets every 15 ms) and with aptX HD
(660-byte packets every 9.98 ms) and prints one `RESULT` line per codec
(`codec=aptx`, `codec=aptxhd`) for the radios-off phase and again with Wi-Fi
scanning and Bluetooth inquiry running, then per-task run-time statistics. It
shares the firmware's partition table and goes into the application
partition (`tools/flash.sh` writes only its image), so flashing it and then
the firmware again keeps the settings, the pairings and the recovery image;
it never erases NVS.

After the aptX cases each phase runs the LDAC cases (`codec=ldac48hq_s24`
and so on): the encoder of
`components/ldac` fed in packet-sized pieces, paced in real time. Their
`RESULT` lines add `frame_us`, `heap_delta`, `stack_hwm` and a `crc` that is
compared with the host's `ldac.bench_vectors` output for the same
arithmetic. Variants are cache variables listed at the top of
`test/bench/CMakeLists.txt`:

```sh
idf.py -B build-ldac-fixed-wrover -DLDAC_ARITH=fixed build      # fixed-point build
idf.py -B build-ldac-psram-wrover -DBENCH_PCM=psram build       # PCM and wrapper context in PSRAM
idf.py -B build-ldac-pad-wrover -DBENCH_PAD=40000 build         # move the encoder's tables in flash
idf.py -B build-ldac-matrix-wrover -DBENCH_LDAC_MATRIX=ON build # every level x rate x width
```

A build with `-DBENCH_FLAC_STREAM=ON` runs only the FLAC decoder matrix:
24-bit stereo at 48 kHz in blocks of 1024 to 8192 frames, decoded by
micro-flac and by `components/flac_stream` at several window sizes, with the
library's block buffer and the output buffer in internal and in external
RAM. Each `RESULT phase=flac_matrix` line gives `cycles_per_byte` (per
encoded byte) and `out_md`, a hash of the output that must be the same for
every decoder of a block size:

```sh
idf.py -B build-flacs-wrover -DBENCH_FLAC_STREAM=ON build
```

The LDAC cases include 24-bit audio at 96 kHz (HQ, SQ, MQ) and 88.2 kHz
(HQ, SQ), frames of 256 PCM frames,
the two 96 kHz cases again with the second FPU task, and combined cases
(`codec=ldac96hq_s24+flac96` and so on) in which a FLAC decoder task runs
below the encoder on core 1 at the pace of the audio; those add `idle1`
(idle share of core 1), `flac_worst_us` and `flac_blocks`. After the LDAC
cases each phase decodes FLAC (`codec=flac48_s24`, `codec=flac96_s24`, two
block sizes each, `block=`): a stream that micro-flac's encoder produced
from the 24-bit test signal at start-up, decoded the way the Sendspin
library decodes, with `core_pct`, `mean_us`, `worst_us`, `rt` (real-time
factor), `ratio`, `heap_delta` and `psram_delta`.

The default run takes about twenty-five minutes (two phases of some
twelve minutes each); a run with the full matrix about ten minutes more;
give `tools/monitor.sh` enough time (for example `2400`).
