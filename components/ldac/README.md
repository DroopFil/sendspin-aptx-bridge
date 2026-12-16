# ldac component

LDAC encoder for the firmware: Sony's libldac, vendored unmodified, a port
that compiles the library's float build with a few functions replaced by
faster ones computing the same values, and a small project wrapper
(`ldac_enc`) that encodes one LDAC frame (128 stereo PCM frames) per call.
The codec back end `components/codec/codec_ldac.c` (Kconfig `CODEC_LDAC`,
on by default) builds the A2DP packets from these frames.

## Upstream

| | |
|---|---|
| Project | libldac (LDAC encoder of the Android Open Source Project) |
| URL | https://android.googlesource.com/platform/external/libldac |
| Commit | `eeee1a3f5f8df1282e3a6d297085885fd886737b` |
| Licence | Apache-2.0, see `libldac/LICENSE`; `libldac/NOTICE` is Sony's notice and is kept with the sources |
| Vendored files | `libldac/LICENSE`, `libldac/NOTICE`, `libldac/inc/ldacBT.h`, all of `libldac/src/`, `libldac/abr/inc/ldacBT_abr.h`, `libldac/abr/src/ldacBT_abr.c` |
| Patches | none under `libldac/`, which is byte-identical to the commit above; the port compiles six library files with the two patches in `patches/` applied at configure time (see "The port") |

The host test `ldac.vendored_matches_upstream.*` (see `test/host/`) compares
the vendored files with a fresh checkout of that commit. When updating,
change the commit both here and in `test/host/ldac/CMakeLists.txt`, then run
the whole `ldac` and `codec` host test groups: they prove that the wrapper
still produces the stock encoder's bitstream.

Upstream's build files (`Android.bp`, `METADATA`, `OWNERS` and the like) are
not vendored.

`libldac/NOTICE` states that products using LDAC need Sony's certification.
Whoever distributes a build that contains the encoder has to settle that
first.

## What is compiled

Only the library layer: `libldac/src/ldaclib.c` is a unity file that
includes the other library sources. Not compiled into the firmware:

- `libldac/src/ldacBT.c` (the stock transport layer `ldacBT_*`, which packs
  frames into packets of its own and keeps about 11 KB of buffers the
  firmware already has). The host tests build it from the upstream checkout
  as the reference encoder.
- `libldac/abr/` (Android's adaptive bit rate library, which reads the
  depth of the transmit queue; the firmware has its own rate controller,
  `components/codec/codec_ldac_rate.c`).

## The port

The firmware's float build compiles `port/ldaclib.c` instead of the vendored
unity file: the same include list as its float branch, in the same order
(host test `ldac.unity_matches_vendored`). Six of the files it includes are
patched copies that `port_patch.cmake` makes in the build directory from the
vendored files and the patch series in `patches/`, and that are found before
the vendored ones (the host tests build them the same way; a patch that no
longer applies stops the configuration):

- `0001-narrow-spectra.patch` (`ldac.h`, `quant_ldac.c`): the quantised
  spectra are stored as `short`. The library writes every element through a
  cast to `short`, so no value changes; the encoder's state is 2 KB smaller
  per stereo stream.
- `0002-port-entry-points.patch` (`bitalloc_ldac.c`, `bitalloc_sub_ldac.c`,
  `pack_ldac.c`, `ldaclib_api.c`): the definitions of the functions the port
  replaces get the suffix `_stock`, those of the two entry points it wraps
  `_lib`. The library's calls keep the original names; `port/ldaclib.c` maps
  them to the port's functions with plain macros around the include of the
  file that calls them.

Each patched file carries a line naming its patch; each port file derived
from the library opens with the same notice of its origin, the library's
licence and that it is modified (host test `ldac.port_notices`).

`port/ldac_hot_tables.h` sits between the table files and the code that
reads them. It copies the tables
read on every frame into the internal heap while an encoder is open and
points the library at the copies (through its MDCT pointer arrays, the
scale factor code descriptor and, for the tables the code names directly,
macros over pointers); the flash tables stay the source and the fallback.
The host build `ldac_host` uses it, so every float reference comparison
runs through the copies; `ldac.hot_tables` compares copies with flash and
checks that one encoder holds them at a time.

The port replaces some of the library's encoder functions with versions
that compute the same values with less work on this core; the library's own
versions stay compiled under other names (`_stock`), as the host build's
checks and the benchmark's profile use them:

- `port/ldac_frame_status.h` (frame analysis): the library computes a
  pseudo spectrum of 128 lines per channel, one square root each, and its
  centroid on every frame, but the frame status depends on the centroid
  only when the low-band energy is above its lowest threshold and the
  signal crosses zero often, which is rare in music. Here the energy and
  the zero crossings come first and the pseudo spectrum only when needed.
  `ldac_host` is built with `LDAC_PORT_CHECK_STATUS`, which runs both
  analyses on every frame and aborts on any difference.
- `port/ldac_bitalloc.h` and `port/ldac_bitalloc_top.h` (bit allocation):
  the search's pass for each candidate gradient only counts bits, from one
  table of a unit's cost per size class and clamped word length index, for
  both channels in one loop; the word lengths of the last candidate are
  stored once, where the library reads them. The search itself is the
  library's, step for step; same bit counts, word lengths and gradient.
  `ldac_host` is built with `LDAC_PORT_CHECK_ALLOC`, which runs the
  library's allocation on a copy of every block and aborts on any
  difference in the block's or the channels' state.
- `port/ldac_sfc.h` (scale factor coding of the first channel): modes 0
  and 1 are priced in one walk over the weight tables instead of two.
- `port/ldac_pack.h` (packing): every field store stays inside the frame or
  frame header being packed (the library's store writes two octets past the
  field, which at the end of a frame lie behind it), and spectra and
  residuals are packed through a register bit writer. Same octets inside
  the frame.
- `port/ldac_setpcm.h` (input stage): 24-bit input comes in interleaved,
  as the wrapper gets it, and one pass converts both channels, instead of a
  de-interleaving pass in the wrapper and a conversion of each channel in
  the library. Same values.

Placement: `ldac_hot.lf` puts the small per-frame tables that are not
copied at run time into internal RAM. The encoder's most used code is
placed by the audio path's profile-ranked fragments (`components/hot_path`).
The search steps are declared `noipa` in `port/ldaclib.c` so that their
sections keep the names the benchmark's placement fragments name.

`port/ldac_prof.h` wraps the encoder's stage calls with cycle counter reads
for the benchmark's stage profile (`LDAC_PROFILE`, a development build
only; `test/bench`, `BENCH_LDAC_PROFILE`), and offers run-time switches back
to the library's versions there for A/B runs in one image.

Because nothing outside `components/codec` references the library, a build
without `CODEC_LDAC` links none of it, although the component is compiled.

## Wrapper `ldac_enc`

`ldac_enc.c` / `include/ldac_enc.h` are project code. They call the library layer (`ldaclib_*`) in
the order the stock `ldacBT_*` functions use it, and write each frame's
3-octet header with `ldaclib_set_frame_header()` as `ldacBT_encode()` does:

- open: handle, sampling rate index, configuration (rate, channel mode,
  frame length), encode setting of the level, `ldaclib_init_encode()`;
- level change: encode setting and frame length of the new level; takes
  effect with the next frame, without a reset, as in the stock layer at a
  packet boundary;
- encode: one frame of 128 PCM frames, 16-bit or 24-bit (24-bit samples in
  `int32_t` are passed to the library as 32-bit samples shifted left by 8,
  which both arithmetic variants convert exactly);
- reset: the library's encoder state is initialised again; the output
  afterwards equals that of a newly opened encoder. The state (channel and
  block state, about 12 KB for two channels) lies in one block the wrapper
  takes at open (`port/ldac_state_pool.c`): the library's caller-supplied
  memory mode (`p_mempos`) hands out parts of it and frees nothing, and
  every initialisation clears it and starts it at the same place. A reset
  therefore neither frees nor allocates: the reset at each stream start
  does not move ~12 KB of internal heap while the start's other
  allocations run, which would leave holes and shift blocks between the
  heap's regions. A failed initialisation leaves the encoder refusing to
  encode until it is closed.

The context (about 2 KB of it the input scratch) comes from internal RAM,
like the library's state: both are read on every frame.

The host tests compare the wrapper's frames octet by octet with the stock
`ldacBT_encode()` output of the same arithmetic (all levels, both rates,
16 and 24 bits, level changes at packet boundaries).

## Variants

The firmware builds one variant: the float build with the single-precision
square root, the port, and the context in internal RAM. On a chip with the
external RAM cache workaround (revision 1) the library is compiled without
the workaround (`CONFIG_LDAC_LIB_NO_PSRAM_FIX`, no prompt; see its help).
Development builds choose other variants with cache variables (the
benchmark in `test/bench` builds several from one configuration):

| Cache variable | Meaning |
|---|---|
| `LDAC_ARITH=float\|fixed` | the library's float build (default: fastest on this core, same bitstream as the host) or its fixed-point build (`-D_32BIT_FIXED_POINT`, the vendored unity file, no port) |
| `LDAC_SQRT=single\|stock` | float build: the library's double-precision `sqrt()` mapped to `sqrtf()` (default) or left as published |
| `LDAC_CTX=internal\|psram` | wrapper context on the internal heap (default) or in external RAM; the benchmark sets it from `BENCH_PCM`; refused on a chip with the cache workaround |
| `LDAC_PROFILE=ON` | cycle counts per encoder stage (`port/ldac_prof.h`) |
| `LDAC_LIB_OPTS_EXTRA="..."` | further compiler options for the library |

The single-precision square root works through a forced include,
`port/ldac_port.h`. It includes `<math.h>` and then defines `sqrt(x)` as `sqrtf(x)`. The library
only takes square roots of single-precision values and stores the result as
single precision; the correctly rounded single-precision root of a
single-precision value equals the double-precision root rounded to single
precision, so the bitstream does not change (host test
`ldac.sqrtf_matches_stock.*`), and the double-precision routines, which the
ESP32 runs in software, are not called.

The library is compiled with its own `-O2` and `-ffp-contract=off` (no fused
multiply-add; the host reference uses the same option, so the float build
computes the same values on the host and on the target). Warnings of the
vendored sources are not turned into errors.

## Symbol check

`check_symbols.cmake` runs the target's `nm -u` on the built library and,
with the single-precision square root, fails if the library references
`sqrt` or a double-precision helper of the compiler's run-time library
(`__extendsfdf2`, `__truncdfsf2`, `__*df3`, double comparisons and
conversions). Run it on any build that contains the component:

```sh
cmake --build <build dir> --target ldac_check_symbols
```
