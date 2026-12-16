# Host tests

Tests for the firmware components that run on the development machine
with the system C/C++ compiler and CMake, without hardware. Run from the
repository root:

```sh
cmake -S test/host -B build-host -G "Unix Makefiles"
cmake --build build-host -j
ctest --test-dir build-host --output-on-failure -LE "bench|quality|long" -j
```

`tools/ci/host-tests.sh [--require-all] [BUILD_DIR]` does the same.

## Labels

- `bench`: speed on this host, informative only, never fails on time.
- `quality`: the AAC quality comparison of `tools/aac_quality.py` against
  ffmpeg's encoders (needs ffmpeg and numpy; up to 15 minutes).
- `long`: the long fuzz run of the FLAC decoder
  (`-DFLAC_STREAM_FUZZ_LONG=ON`).

The default run leaves all three out.

## Inputs

The configure step clones the pinned upstream commits of libfreeaptx,
libldac and FAAC for the reference encoders, so it needs `git` and network
access. Offline, point
`FETCHCONTENT_SOURCE_DIR_LIBFREEAPTX_UPSTREAM`,
`FETCHCONTENT_SOURCE_DIR_LIBLDAC_UPSTREAM` and
`FETCHCONTENT_SOURCE_DIR_FAAC_UPSTREAM` at checkouts of those commits.
Python 3 is required.

Some parts need more, and are left out without it:

| Input | Parts |
|-------|-------|
| managed components of a firmware build (`managed_components/`: micro-flac, sendspin-cpp, libsodium, noise-c) | the `flac_stream` and `fastaead` groups; the clock gate, time window and late-stream cases of `sendspin_player`; `flac_stream.sync_window` |
| ESP-IDF (`IDF_PATH` set at configure) | `codec.aac_latm_stack` (the stack's own LATM writer) |
| the Xtensa compiler (`. $IDF_PATH/export.sh`) | `fastaead.xtensa_kernel_sim`, `faac.mem_classes_32` |
| `ffmpeg` | `flac_stream.ffmpeg`, `faac.decodes_ffmpeg.*` |

Every part left out is listed in a warning at the end of the
configuration. `-DHOST_TESTS_REQUIRE_ALL=ON` (or `--require-all`) turns
the first one into an error; CI runs that way, after a firmware build.
`ctest -N` lists only what was configured, so the warning is the place to
see what is missing.

Extra audio is optional by design and only skips its own case:
`LDAC_EXTRA_PCM_DIR`, `FAAC_EXTRA_PCM_DIR` and `FLAC_STREAM_MUSIC_DIR`
name directories of real audio (see the group's `CMakeLists.txt`).

## Layout

- `CMakeLists.txt`: common settings, the host libraries built from
  `components/` (for example `freeaptx_host`, `ldac_host`, `codec_host`
  and their configurations), and one `add_subdirectory()` per group.
- `<group>/`: one directory per component. Its `CMakeLists.txt` header
  says what the group proves and where its references come from; each
  test function's comment states the rule its case checks. Test names are
  `<group>.<case>`.
- `cmake/`: helper scripts for any group (`run_stdio.cmake` runs a program
  with redirected standard input and output, `check_symbols.cmake` checks
  a binary for present or absent symbols).

The codec groups compare against the stock encoders bit for bit; their
libraries are compiled with `-O2 -ffp-contract=off`, the firmware's
options, so a float reference does not depend on the host compiler's
default contraction.

## Adding a group

Create `<group>/CMakeLists.txt` with a header comment, prefix its test
names with the group name, add it with `add_subdirectory()` in the
top-level file, and add a host library there for any new component so
other groups can link it. A part that needs one of the inputs above calls
`host_test_left_out("<what>" "<missing input>")` instead of skipping
silently.
