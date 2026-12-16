# faac component

AAC LC encoder for the firmware: FAAC, fetched at build time at a pinned
commit and patched, and a small project wrapper (`aac_enc`) that encodes
one AAC frame (1024 stereo PCM frames) per call into one raw access unit.
Built with Kconfig `CODEC_AAC` (on by default); without it the component
is empty and nothing is fetched.

## Upstream

| | |
|---|---|
| Project | FAAC, Freeware Advanced Audio Coder |
| URL | https://github.com/FreewareAdvancedAudio/faac |
| Tag, commit | `faac-3.0.1`, `abe837f95ef10b4c51eb5b4c7723ab5530d3c4e0` |
| Licence | LGPL-2.1-or-later (`COPYING` of the checkout; every source file carries the notice) |
| In this repository | only `faac_pin.cmake` (URL, tag, commit, file list, options), `upstream.sha256` (the SHA-256 of every upstream file used, and of `COPYING`) and `patches/` |

The build fetches the commit with CMake's FetchContent into the build
directory, then checks it: `HEAD` must be the pinned commit, and every file
listed in `upstream.sha256` must have its recorded hash. A changed upstream
(a moved tag, a rewritten commit, a different file) stops the build.
Offline builds name a checkout of the commit:
`-DFETCHCONTENT_SOURCE_DIR_FAAC_UPSTREAM=<dir>` (it is checked the same
way). The checkout is cloned and the patches are applied without
line-ending conversion, whatever the builder's git configuration or
attributes file says, so the hashes, the patches and the patched copy are
the same on every host.

The patched copy is made in the build directory (`faac-patched/`); the
fetched checkout stays as published.

Licence: FAAC is LGPL-2.1-or-later. The image links it statically, so a
distributed image must let its recipient relink it with a modified FAAC
(object files of the rest, or the whole source) and carry the licence and
notice. A release with AAC therefore has to ship one of those with the
image. The patch files are derived from FAAC and are under the same
licence (each says so); the wrapper `aac_enc.c` and `port/` are project
code.

## What is compiled

The LC-only encoder, as upstream's "Without Meson" list describes it:
`libfaac/` bitstream, blockswitch, channels, cpu_compute, faac, filtbank,
frame, huff2, huffdata, quantize, ratecontrol, stereo, tns, util, and
`common/fft.c`. Not compiled: the SSE quantiser, SBR and parametric stereo,
the resampler, DRC, and `common/sfb_tables.c` (only the decoder and SBR use
it). Definitions: `MAX_CHANNELS=2`, `FAAC_ENCODER_SBR=0`,
`FAAC_ENCODER_PS=0`, `FAAC_ENCODER_DRC=0`, `FAAC_WHOLE_FRAMES=1`; options
`-O2 -fno-math-errno -ffp-contract=off` (no fused multiply-add, so the host
tests compute the same products as the chip).

The allocation macros of `libfaac/util.h` are redirected by the forced
include `port/faac_port.h` to `port/faac_port.c`: the wrapper's pools.

## Patches

Patches 0001 to 0003 keep the bitstream identical; the host group
`test/host/faac` proves it for every patch level against the unpatched
library, access unit by access unit (`faac.p1_matches_stock.*`,
`faac.p2_matches_stock.*`, `faac.p3_matches_stock.*`). From 0004 on a patch
may change the bitstream; its proof is that no unit exceeds the ceiling over
the whole test matrix (`faac.ceiling.*`, which also print the passes per
frame), that the units decode (`faac.decodes*`), and the relative quality
check of `test/host/tools/aac_quality.py` against the encoder without it.
A later patch that keeps the bitstream must give the units of the level
before it over the same matrix (`faac.p<N>_matches_p<N-1>.*`, the list
`FAAC_EXACT_LATER` of `faac_pin.cmake`). The wrapper gives the fully patched library's units octet for octet
(`faac.port_matches_lib.*`).

| | Patch | Why |
|---|---|---|
| 0001 | `allocation-classes`: `AllocBuffer`/`FreeBuffer` for the sample buffers, `AllocTable`/`FreeTable` for the shared tables, both defaulting to `AllocMemory` | the wrapper can put the sample buffers into external RAM and the working state into internal RAM |
| 0002 | `shared-tables-on-demand`: the static float tables of `fft.c`, `filtbank.c` and `quantize.c` become one `AllocTable` block, built at the first open and freed with the last close; `faacEncTablesAcquire()`/`Release()` keep them across a reopen | no 20 KB of tables in internal RAM while no encoder is open; a reset does not build them again |
| 0003 | `whole-frame-input`: with `FAAC_WHOLE_FRAMES=1` a call carries exactly one frame, converted straight into the sample buffer; no input FIFO | 16 KB less (two frames per channel), one copy fewer per frame |
| 0004 | `bounded-ceiling`: a frame over the per-frame ceiling is corrected by a power-law prediction of its bits against quality (assumed exponent first, then the secant of two passes), at most twice, and coded without spectral bands if still over; replaces a search of up to a dozen passes | bounded work per frame: at most three quantiser passes; changes the bitstream of frames over the ceiling on the first pass |
| 0005 | `quantise-by-thresholds`: values below 16 are quantised by comparing the scaled magnitude with the exact float thresholds of each value, found once with the quantiser's own expression; larger values keep the two square roots | about nine lines in ten without the two square roots, which are library calls on the target; output identical to 0004 (`faac.p5_matches_p4.*`); on a host with inline vector square roots it is slower |
| 0006 | `band-log-and-power`: the per-band `powf` of the masking targets and `log10f` of the scalefactors computed by a reduced mantissa and fitted polynomials (log2 within 1.8e-7 absolute, exp2 within 1.0e-7 relative); other arguments go to the C library | about a third of a quantiser pass on the target; not exact by construction, but on the test signals every unit equals that of 0005 and the quality figures are unchanged |
| 0007 | `pass-targets`: the masking targets before the quality factor are kept from a frame's first quantiser pass (one float per band and channel, 1 KB of W) and reused by the passes after it | a second or third pass no longer derives the targets (two powers and several divisions a band); output identical to 0006 (`faac.p7_matches_p6.*`) |
| 0008 | `band-constants`: each band's treble roll-off and tilt factor computed once at open; a division by a window or neighbour count that is a power of two becomes a multiplication by its reciprocal | two divisions and a knot search less per band and pass, and most count divisions gone; divisions are library calls on the target; output identical to 0007 (`faac.p8_matches_p7.*`) |
| 0009 | `round-without-calls`: the per-band `lrintf` by adding and subtracting 1.5 * 2^23 (below 2^22 in magnitude, single-precision evaluation only), the mid/side `fminf` by a comparison | two library calls less per coded band and pass; output identical to 0008 (`faac.p9_matches_p8.*`) |
| 0010 | `working-arrays-class`: `AllocArray`/`FreeArray` (default `AllocMemory`) for the large working arrays (spectra, transform scratch, codeword buffers); the codeword buffers allocated at open instead of lying inside the coder state | the wrapper places the parts of W by access, not only W as a whole; output identical to 0009 (`faac.p10_matches_p9.*`); the port pins the arrays' order and sizes (`faac.work_arrays`) |
| 0011 | `tns-scratch-off-stack`: the TNS fit's two arrays of 1024 floats in the window scratch the filter bank and block switching already share, not on the stack | the encode call's stack need drops by 8 KB; output identical to 0010 (`faac.p11_matches_p10.*`), and with the scratch overwritten with NaN at the entry of each stage that uses it (`faac.scratch_poisoned_matches_lib.*`) |
| 0012 | `quantiser-values-off-stack`: the quantised values of a channel (1024 ints) in the same window scratch, not on the stack | the deepest path of the encode call loses 4 KB; output identical to 0011 (`faac.p12_matches_p11.*`) and with the scratch poisoned |
| 0013 | `sample-rate-table-read-only`: the table of scalefactor band widths per rate (`srInfo`, about 1 KB) and the pointers to it `const`; only set-up reads it | the table leaves initialised RAM for flash; output identical to 0012 (`faac.p13_matches_p12.*`) |

How to regenerate a patch: apply the set to a checkout of the pin
(`git apply`), change the files, `git diff` per patch; keep the message
form (what, why, effect, the licence sentence). Work with line-ending
conversion off (`git -c core.autocrlf=false`): a patch has the LF line
ends of the upstream files, or it does not apply.

## Memory

Three classes (`include/aac_enc.h`), as `aac_enc_mem()` reports them; sizes
for one stereo encoder in the chip's layout (host test
`faac.mem_classes_32`, from the target compiler):

| Class | Octets | What |
|---|---|---|
| T | 20760 | shared tables: long and short windows, MDCT and FFT twiddles, gain and log tables; one block for all encoders |
| W | 43544 | the small state (6680: handle 1452, coder settings of both channels 1356 each, peak snapshots, the targets kept across passes, block-switch state), the spectrum of each channel (2 x 8192), the transform scratch (8192), the codeword buffers (2 x 6144) |
| B | 40960 | sample buffers (4 frames per channel, 32 KB) and the library's output scratch (8 KB; the library always asks for 8192 octets of room) |

W is placed by part (`AAC_ENC_PLACE_STATE`, `_SPEC_L`, `_SPEC_R`, `_XFORM`,
`_CODE`): the parts inside form one internal block, the others one external
block; B is one block. The library takes its parts through a bump allocator
during its open and never allocates while encoding. A reset closes and reopens the library in the same blocks with no
heap call (`faac.reset` counts them). Placement per class is the caller's
(`aac_enc_cfg_t.place`). Alternatively the caller hands over a work area
(`aac_enc_cfg_t.area`, `aac_enc_area_need(place)` octets) that holds the
wrapper's handle, the inside part of W and optionally T and is not freed
by the encoder, so that an open in an area takes nothing from the internal
heap; the codec layer's encoder block
(`components/codec/include/codec_area.h`) is used this way
(`faac.work_area`, `faac.work_arrays`).

The stack the encode call needs is measured on the chip with the
benchmark (`test/bench`).

## Delay

3072 PCM frames from input to decoder output: the library's lookahead of
two frames, which the wrapper fills with silence at open so that every call
returns a unit, and the transform's one frame of overlap (`faac.delay`).

## Moving the pin

1. Change `FAAC_UPSTREAM_TAG` and `FAAC_UPSTREAM_COMMIT` in `faac_pin.cmake`.
2. Regenerate `upstream.sha256` from a checkout of the new commit:
   `sha256sum libfaac/*.c libfaac/*.h common/*.c common/*.h include/faac.h COPYING`.
3. Refresh the patches against it.
4. Run the whole `faac` and `codec` host groups and the quality check
   (`ctest -L quality`); compare its report with the last one.
