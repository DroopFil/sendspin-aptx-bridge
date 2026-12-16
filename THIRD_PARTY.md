# Third-party software

The project's own code is under the Apache License 2.0 (`LICENSE`,
`NOTICE`). The parts below come from other projects and keep their own
licences. Each licence below is the one the licence file and the file
headers of the copy the build uses state. This page describes what the tree
does; it is not legal advice.

## In the firmware image

| Part | Where | Licence | How it is used |
|------|-------|---------|----------------|
| ESP-IDF (pinned commit, `tools/ci/idf-version`) | installed separately | Apache-2.0 (`LICENSE` of ESP-IDF); its closed Wi-Fi, Bluetooth controller and coexistence libraries are provided in object form under the same licence (`README.rst` next to them); bundled projects under their own licences (lwIP and wpa_supplicant BSD, FreeRTOS MIT, Mbed TLS Apache-2.0, picolibc and newlib BSD), listed in ESP-IDF's `docs/en/COPYRIGHT.rst` | framework, radio stacks, Bluedroid, C library; linked into the application, the recovery image and the bootloader |
| libfreeaptx, commit `476e2d5` | `components/freeaptx/libfreeaptx/` | LGPL-2.1-or-later (`COPYING`, every file's header) | vendored unmodified (host test `freeaptx.vendored_matches_upstream.*`) |
| fast aptX encoder | `components/freeaptx/fast/` | LGPL-2.1-or-later | modified derivative of libfreeaptx; its header keeps the original notices and lists the changes. The image uses it by default (`FREEAPTX_ENCODER_FAST`) |
| libldac, commit `eeee1a3` | `components/ldac/libldac/` | Apache-2.0 (`LICENSE`), Sony's `NOTICE` kept with it and reproduced in the root `NOTICE` | vendored unmodified (host test `ldac.vendored_matches_upstream.*`) |
| libldac port | `components/ldac/port/`, `components/ldac/patches/` | Apache-2.0 | each port file derived from the library opens with its origin, the licence and "Modified for this project" (host test `ldac.port_notices`); the patched copies the build makes from `patches/` carry a line naming their patch |
| FAAC, tag `faac-3.0.1` | fetched by the build (`components/faac/faac_pin.cmake`) | LGPL-2.1-or-later (`COPYING` of the checkout, every compiled file's header) | see "FAAC" below |
| Sendspin client library `sendspin/sendspin-cpp` 0.10.0 | managed component | Apache-2.0 (`LICENSE`, file headers) | linked as published, except one file (next row) |
| Sendspin sync task | `components/sendspin_player/sync_override/sync_task.cpp` | Apache-2.0 | modified copy of the library's `src/sync_task.cpp`, built in its place (`SENDSPIN_PLAYER_SYNC_OVERRIDE`, on in the product). The build checks the SHA-256 of the original and of its header and stops when they differ from the version the copy was made from. The file keeps the original notice and states that it is modified and how |
| micro-flac `esphome/micro-flac` 0.3.2, with its bundled micro-ogg-demuxer | managed component | Apache-2.0 (`LICENSE`, file headers) | FLAC stream parsing and fallback decoding, linked as published |
| streaming FLAC decoder | `components/flac_stream/` | Apache-2.0 | project code whose bit reader and frame checks follow micro-flac's; `flac_stream.c` carries micro-flac's notice |
| noise-c `esphome/noise-c` 0.1.31 | managed component | MIT (`LICENSE`) | Noise handshake of the Sendspin transport |
| libsodium `esphome/libsodium` 1.10021.12 | managed component | ISC (libsodium, `libsodium/LICENSE`); MIT (the ESPHome packaging, `LICENSE`) | cryptographic primitives for noise-c; the firmware's own cipher kernels (`components/fastaead`) are checked against it |
| ArduinoJson `bblanchon/arduinojson` 7.4.3 | managed component | MIT (`LICENSE.txt`) | JSON of the Sendspin protocol (dependency of the library) |
| `espressif/esp_websocket_client` 1.9.0 | managed component | Apache-2.0 (`LICENSE`) | dependency of the Sendspin library |
| `espressif/mdns` 1.15.1 | managed component | Apache-2.0 (`LICENSE`) | server discovery announcement |
| `espressif/esp_audio_codec` 2.6.2 | managed component | Espressif Modified MIT (`LICENSE`): use, copying and redistribution only with Espressif products | the SBC encoder, a precompiled library |

The managed components are downloaded by the ESP-IDF component manager at
the versions in the `idf_component.yml` files of `components/` (the
transitive ones as `dependencies.lock` resolves them) and are not part of
the repository.

## FAAC

The build clones FAAC at the pinned commit into the build directory,
checks the commit and the SHA-256 of every file it uses (and of `COPYING`)
against `components/faac/upstream.sha256`, then applies the patch series
`components/faac/patches/` to a copy in the build directory and compiles
the AAC LC encoder from that copy. The fetched checkout stays as published.
Each patch file states that it contains FAAC lines and is under FAAC's
licence; the patched files themselves carry no added notice. Without
`CODEC_AAC` nothing is fetched.

FAAC and libfreeaptx are LGPL libraries linked statically into the image.
Whoever distributes an image that contains them has to give its recipients
the licence text and the means to relink the image with a modified version
of the library: the complete corresponding source of the library as used
(for FAAC, the pinned upstream commit and the patch series, or the patched
copy), and the source or object files of the rest of the image with what is
needed to build it. The release files the CI produces contain the images
only.

## AAC

The AAC encoder in the image is LGPL code (FAAC). AAC is covered by patents;
licensing them is the responsibility of whoever distributes a product that
contains the encoder. FAAC's own README says the same. An image built
without `CODEC_AAC` contains no AAC encoder.

## LDAC, aptX

libldac's `NOTICE` states that products using LDAC need Sony's
certification. aptX and aptX HD are trademarks of Qualcomm; LDAC is a
trademark of Sony.

## Development and test only

Not part of any image:

- The host tests clone the pinned commits of libfreeaptx, libldac and FAAC
  as reference encoders (`test/host/README.md`); licences as above.
- The host tests use ffmpeg and numpy where they are installed; nothing of
  them is copied into the tree.
- The benchmark (`test/bench`) links micro-flac as the firmware does.
