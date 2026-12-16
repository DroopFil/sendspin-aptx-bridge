# sendspin-aptx-bridge

[![build](https://github.com/gyimesibalazs/sendspin-aptx-bridge/actions/workflows/build.yml/badge.svg)](https://github.com/gyimesibalazs/sendspin-aptx-bridge/actions/workflows/build.yml)

ESP32 firmware that shows up in [Music Assistant](https://music-assistant.io)
as a [Sendspin](https://components.espressif.com/components/sendspin/sendspin-cpp)
player and forwards the audio to a Bluetooth speaker over A2DP.

```
Music Assistant ──Wi-Fi, Sendspin (FLAC or PCM)──▶ ESP32 ──Bluetooth A2DP──▶ speaker
```

It turns a Bluetooth speaker into a synchronised Music Assistant player,
without a phone, a computer or a cloud service in between.

## What it does

- **Sendspin player**: found over mDNS, paired with a token, encrypted,
  synchronised with the other players; static output delay, volume and
  mute from Music Assistant. The player is unavailable while the speaker
  is not connected.
- **Every common A2DP codec**: LDAC, aptX HD, aptX, AAC and SBC. `auto`
  takes the best one the speaker offers (LDAC first); a preference can be
  set and changed while playing.
- **Up to 96 kHz / 24-bit** with LDAC, 48 kHz / 24-bit with aptX HD and
  AAC; aptX and SBC get 16-bit samples. 44.1 kHz, 16-bit and the highest
  rate are settings.
- **Wi-Fi and Bluetooth share one radio.** A coexistence policy chooses,
  per stream, how the radio's time is split, and lowers the LDAC level when
  both cannot fit ([`components/coex_policy`](components/coex_policy/README.md)).
- **Speaker handling**: finds the speaker by name or address, remembers the
  bond, reconnects by itself, asks for the master role on the link,
  AVRCP absolute volume. Keeps a list of the speakers it has connected to,
  and switches between them from the page.
- **The speaker's own settings**: for speakers it has a driver for, the
  model, firmware, battery, volume and EQ over the speaker's control
  channel, on the page and the console (`spk`;
  [`docs/SPEAKER_PROTOCOL.md`](docs/SPEAKER_PROTOCOL.md)).
- **Set-up and updates without a cable**: a set-up access point with a
  web page, a status and configuration page protected by an access key,
  and network updates through a small recovery image that stays on the
  module.
- **Serial console** for set-up and diagnostics. Settings live in NVS.

## Hardware

| Module | Image |
|---|---|
| ESP32 with PSRAM (WROVER, WROVER-E), chip revision 3 | the default build; release files without a suffix |
| LilyGO T-A7670 (WROVER-E with a 4G modem) | `-DOVERLAY=lilygo`; release files `-lilygo`. Keeps the modem switched off: once powered it survives resets and disturbs Wi-Fi and Bluetooth |
| ESP32 with PSRAM, chip revision 1 | `-DOVERLAY=rev1`; release files `-rev1`. Carries the external-RAM cache workaround these chips need; it also runs on revision 3, slower |

The board and the chip revision are the only differences between the
images. Not supported: modules without PSRAM (WROOM; the Sendspin client
does not fit next to Wi-Fi and Bluetooth Classic), and the S2, S3, C3, C5
and C6 chips (no Bluetooth Classic, so no A2DP). A 4 MB flash is enough.
The speaker must be an A2DP sink.

## Building

Requirements: ESP-IDF at the commit in
[`tools/ci/idf-version`](tools/ci/idf-version). The A2DP source interface
for external codecs exists only on ESP-IDF master; the build warns when
another commit is active, and `tools/ci/install-idf.sh` installs the pinned
one.

```sh
. ~/esp/esp-idf/export.sh
idf.py -B build-wrover build                          # revision 3 module
idf.py -B build-lilygo-wrover -DOVERLAY=lilygo build  # LilyGO T-A7670
idf.py -B build-rev1-wrover -DOVERLAY=rev1 build      # revision 1 chip
(cd recovery && idf.py -B build-wrover build)         # the recovery image
(cd recovery && idf.py -B build-rev1-wrover -DOVERLAY=rev1 build)
```

The default build is the product; an overlay only selects the board or the
chip revision. Managed components (sendspin-cpp, mDNS, the SBC codec,
micro-flac) are fetched on the first build, FAAC is fetched at a pinned
commit and patched. Development overlays, the flash layout and the CI
scripts are described in [`tools/README.md`](tools/README.md). How the
firmware is put together, the rules for memory and placement, testing and
measuring: [`docs/DEVELOPMENT.md`](docs/DEVELOPMENT.md).

## Download and flashing

Every version tag publishes the release files, per image (no suffix,
`-lilygo`, `-rev1`):

| File | Use |
|---|---|
| `aptx-bridge-<version>-full.bin` | a new module: bootloader, partition table, blank settings, the application, the recovery image and the boot selection, written at `0x0` |
| `aptx-bridge-<version>-app.bin` | an update of the application |
| `aptx-bridge-<version>-recovery.bin` | the recovery image alone; normally not needed |
| `*.elf` | symbols for decoding a crash; not flashed |
| `SHA256SUMS` | checksums |

The newest full and app images are also at fixed names, for example
[aptx-bridge-full.bin](https://github.com/gyimesibalazs/sendspin-aptx-bridge/releases/latest/download/aptx-bridge-full.bin)
and
[aptx-bridge-app.bin](https://github.com/gyimesibalazs/sendspin-aptx-bridge/releases/latest/download/aptx-bridge-app.bin)
(`aptx-bridge-lilygo-full.bin` and so on for the variants).

**A new module**: write the full image at offset 0 with
[esptool](https://docs.espressif.com/projects/esptool/) or a web flasher
such as [ESP Tool](https://espressif.github.io/esptool-js/):

```sh
esptool --chip esp32 write-flash 0x0 aptx-bridge-<version>-full.bin
```

It erases the settings (Wi-Fi, speaker bond, Music Assistant pairing), so
use it for a new module or on purpose for a clean start.

**A local build**: `tools/flash.sh` places each image by the partition
table; `idf.py flash` is refused, because it would write the application
over the recovery image.

```sh
PORT=/dev/ttyUSB0 tools/flash.sh --init-otadata build-wrover recovery/build-wrover   # first time
PORT=/dev/ttyUSB0 tools/flash.sh build-wrover                                         # later
```

Flashing an application keeps the settings; `factory-reset confirm` on the
console erases the bridge settings, `sendspin unpair confirm` the Music
Assistant pairing.

## First set-up

A module without a stored Wi-Fi network opens the access point
`aptx-bridge-xxxx-setup` (open on a new module; the digits come from the
MAC address).

1. Join it and open `http://192.168.4.1/`.
2. Under Configuration, set the access key (8 to 63 characters, twice).
   From then on the browser asks for it. Optionally give the access point a
   key of its own.
3. Under "Move to another network", enter your network and its password.
   The bridge tries it and stores it only once it gets an address; the
   page shows the outcome. The access point closes a little later.
4. Back on your network, open `http://aptx-bridge-xxxx.local:8928/`.
5. Put the speaker in pairing mode, run "Bluetooth search" and choose it.
6. In Music Assistant the player appears as `aptx-bridge-xxxx`. When Music
   Assistant asks for the player token, read it on the serial console
   (`sendspin token`).

The same is possible on the serial console (115200 baud; every command
answers with one line starting with `OK` or `ERR`):

```
bridge> wifi "My Network" "my pass phrase"
bridge> speaker My Speaker
bridge> ota key "<8 to 63 characters>"
bridge> sendspin token
```

`speaker` takes the speaker's name, part of it, or its Bluetooth address.
The access point comes back by itself when the stored network gives no
address for a minute (see [`components/config/README.md`](components/config/README.md)).

## The page and its protection

The page at `http://<device>:8928/` shows the live figures (link, codec,
rate, LDAC level, underruns, processor time, heap), sets the codec
preference, LDAC quality and highest rate, shows the speaker's pairing and
codecs, searches for speakers, and moves the bridge to another network.

Once an access key is stored, every request needs it (HTTP Basic
authentication; any user name, the key as password); wrong keys make the
bridge wait longer and longer before it answers again. While no key is
stored the page is open, for the first set-up. **The page uses plain HTTP:
the key and everything the page shows travel unencrypted, so they are only
as private as the network.** The details and the page's interface are in
[`components/web_ui/README.md`](components/web_ui/README.md).

## Updates

The application is replaced by the recovery image, which stays on the
module: the application restarts into recovery, recovery receives and
checks the new image, and the bootloader starts it on probation. An image
that does not confirm itself within five minutes (Bluetooth, the console
and the update port up, and Wi-Fi when a network is stored) is rolled back
to recovery, which serves its page again. Updates need the access key.

From a PC on the same network:

```sh
OTA_KEY=<key> tools/ota.sh upload <device-ip> aptx-bridge-<version>-app.bin
```

From a browser: `OTA_KEY=<key> tools/ota.sh trigger <device-ip>` (or `ota
recovery` on the console) restarts the bridge into recovery; its page at
`http://<device-ip>/` takes the app image. Over a serial port, write the
app image at `0x10000`. Every way keeps the settings. How the update and
the recovery image work: [`components/ota/README.md`](components/ota/README.md).

## Console

| Command | Purpose |
|---|---|
| `status` | one line per part: Wi-Fi, speaker link, codec, Sendspin, coexistence |
| `get [key]`, `set <key> <value>` | show or change any setting (`""` restores the default) |
| `wifi <ssid> [password]` | store the Wi-Fi network and reconnect |
| `speaker <address>\|<name>\|clear` | choose the speaker |
| `codec auto\|ldac\|aptxhd\|aptx\|aac\|sbc` | codec preference; switches the running link |
| `ldac auto\|hq\|sq\|mq` | the highest LDAC quality |
| `rate 44100\|48000`, `bits 16\|24` | base rate and sample width (`set rate_max`, `set rate_mode` for rates above 48 kHz) |
| `delay <ms>` | static output delay towards Music Assistant |
| `name <name>` | player name, also the host name |
| `bt scan`, `bt pair [s]`, `bt unpair`, `bt disc` | search by name again, be discoverable, forget the bond, drop the link |
| `bt stats`, `bt caps` | link and stream counters, the speaker's codecs |
| `bt role master\|ask\|any`, `bt role forget` | link role policy; allow role reconnects again |
| `coex`, `coex auto\|stock` | the coexistence policy's state; its setting |
| `sendspin [status\|token\|restart]`, `sendspin unpair confirm` | Sendspin state and token; erase the pairing |
| `ota status\|recovery\|key` | update state, restart into recovery, set the access key |
| `factory-reset confirm`, `reboot` | erase the bridge settings; restart |

While streaming, the bridge prints statistics lines every few seconds
(`STATS`, `BT`, `SS`, `CX`): queue overflows, late packets, underruns,
idle time per core, heap, sync error and Wi-Fi state. They are the first
place to look when the sound drops out.

## Known limits

- **One radio for Wi-Fi and Bluetooth.** LDAC at its top level needs a
  large, steady share of air time; when Wi-Fi needs more, the policy lowers
  the level. A speaker that refuses the master role, a weak Wi-Fi signal
  or a busy channel leave less room.
- **Rate and format changes are not seamless.** With `rate_mode fixed`
  (the default) the bridge offers one rate and Music Assistant converts
  every track to it; with `rate_mode follow` the link follows each track,
  with a short silence at every change. Changing codec, rate or width
  interrupts the sound briefly; a rate change reconnects the speaker.
- **Processor headroom** is smallest at the highest rates with 24-bit
  FLAC; `bits 16` or a lower `rate_max` is the first thing to try when the
  sound breaks up.
- **Plain HTTP** for the page, the update port and recovery: use them on a
  network you trust.
- **The player token** for Music Assistant is shown only on the serial
  console.

## Repository layout

| Path | Contents |
|---|---|
| `main/` | the application: start-up, console commands, statistics |
| `components/bt_source/` | A2DP source: connection manager, stream task, AVRCP, link policy |
| `components/codec/` | codec back ends and their packet plans |
| `components/ldac/`, `components/freeaptx/`, `components/faac/` | the LDAC, aptX and AAC encoders |
| `components/coex_policy/` | the coexistence policy |
| `components/audio_pipe/` | PCM ring between the Sendspin player and the encoder |
| `components/sendspin_player/` | the Sendspin player on sendspin-cpp |
| `components/flac_stream/` | streaming FLAC decoder |
| `components/fastaead/` | ChaCha20-Poly1305 for the Sendspin transport |
| `components/config/` | settings, serial console, Wi-Fi station, set-up access point |
| `components/web_ui/` | the status and configuration page |
| `components/ota/` | update support of the application |
| `components/panic_note/` | panic record, lock-up and network watch |
| `components/hot_path/` | linker fragments that place the hottest code in IRAM |
| `components/board_modem/` | the LilyGO board's modem switch-off |
| `components/heap_low/` | lowest free internal heap |
| `components/speaker_ctl/` | the speaker's control channel: its settings over the Serial Port Profile |
| `components/netcon/`, `components/sprof/` | development only: network console, sampling profiler |
| `recovery/` | the recovery image |
| `test/host/` | host test suite ([`test/host/README.md`](test/host/README.md)) |
| `test/bench/` | on-device encoder benchmark |
| `tools/` | build configuration, CI, flashing and console scripts |
| `docs/` | developer guide ([`docs/DEVELOPMENT.md`](docs/DEVELOPMENT.md)), design decisions ([`docs/DECISIONS.md`](docs/DECISIONS.md)) and the speaker control channel |

## Licence

The project is under the Apache License 2.0 ([`LICENSE`](LICENSE),
[`NOTICE`](NOTICE)). Third-party code keeps its own licence: libfreeaptx
and the encoder derived from it (`components/freeaptx/`) and FAAC with its
patches (`components/faac/`) are LGPL-2.1-or-later and are linked
statically into the image; libldac and the files derived from it
(`components/ldac/`), the copied Sendspin sync task
(`components/sendspin_player/sync_override/`) and the parts of the FLAC
decoder that follow micro-flac (`components/flac_stream/`) are Apache-2.0.
[`THIRD_PARTY.md`](THIRD_PARTY.md) lists every third-party part, its
licence and how it is used, what a distributor of a binary image has to
provide for the LGPL parts, and a note on AAC patents.

aptX and aptX HD are trademarks of Qualcomm; LDAC is a trademark of Sony.
This project is not affiliated with Qualcomm, Sony, Music Assistant or any
speaker manufacturer.
