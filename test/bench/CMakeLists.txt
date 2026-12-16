# On-device aptX encoder benchmark and LDAC encoder benchmark
# (main/bench_ldac.c). Uses the firmware's freeaptx
# component and the same configuration as the firmware:
#   idf.py -B build-wrover build
#
# Variants (cache variables, set at first configure of a build directory):
#   -DFREEAPTX_ENCODER=upstream   unmodified libfreeaptx instead of the default
#                                 fast encoder (read by components/freeaptx)
#   -DBENCH_OPT=-O2        compile freeaptx with this flag (list) instead of its own -O3
#   -DBENCH_IRAM=ON        place the freeaptx code in IRAM (tables stay in flash)
#   -DBENCH_PROFILE=ON     fast encoder only: count CPU cycles per encoder stage
#                          and print a PROFILE line per phase (the counting
#                          adds a little overhead of its own)
# LDAC cases:
#   -DLDAC_ARITH=float|fixed     encoder arithmetic (read by components/ldac;
#                                default float, as the firmware)
#   -DLDAC_SQRT=single|stock     float build: square root (components/ldac;
#                                default single, as the firmware)
#   -DBENCH_LDAC_OPT=-O3         compile the LDAC library with these flags (list),
#                                after its own -O2
#   -DBENCH_PCM=internal|psram   where the PCM the LDAC encoder reads lives;
#                                the wrapper context with its de-interleave
#                                scratch follows it (LDAC_CTX of components/ldac)
#   -DBENCH_LDAC_MATRIX=ON       run the whole level x rate x width matrix,
#                                not only the default LDAC cases
#   -DBENCH_LDAC_PROFILE=ON      count CPU cycles per LDAC encoder stage and print a
#                                PROFILE line per LDAC case (LDAC_PROFILE of
#                                components/ldac; the counting adds a little time)
#   -DBENCH_LDAC_ONLY=ON         only the LDAC cases, radios off (phase A), with
#                                cases of 10 s: a short run for encoder work
#   -DBENCH_LDAC_CASES="a;b"     only the LDAC cases of these names
#   -DBENCH_LDAC_VARIANTS="0;1"  with the profile: each case once per encoder
#                                variant (ldac_prof_variant, a run-time switch)
#   -DBENCH_PAD=<octets>         unused code and read-only data of this size
#                                linked into the benchmark, to move the code and
#                                tables after it to other flash cache positions
# AAC cases (main/bench_aac.c; components/faac, FAAC fetched at its pin):
#   -DBENCH_AAC=ON               build the AAC encoder and run its cases after
#                                the LDAC cases (off: the image has no AAC code)
#   -DBENCH_AAC_ONLY=ON          only the AAC cases, radios off (phase A),
#                                12 s per case and variant (implies BENCH_AAC)
#   -DBENCH_AAC_CASES="a;b"      only the AAC cases of these names
#   -DBENCH_AAC_VARIANTS="3;67"  run-time switches per case (placement of the
#                                classes, cache eviction, tool set; bench_aac.c)
#   -DBENCH_AAC_PROFILE=ON       stage profile and C library call counts of
#                                the encoder (PROFILE lines; wrappers add cost)
#   -DFAAC_STATS=ON              the library's counters: requant= in the RESULT
#                                line (same bitstream, a little more work)
# FLAC decoders:
#   -DBENCH_FLAC_STREAM=ON       run only the FLAC decoder matrix: the library
#                                against components/flac_stream, block sizes
#                                1024-8192, buffers internal and external
# Cipher cases (main/bench_cipher.c, ChaCha20-Poly1305: libsodium against
# components/fastaead):
#   -DBENCH_CIPHER_ONLY=ON   run only the cipher self-test and cases (phase A)
#   -DBENCH_CIPHER_IRAM=ON   place the per-message cipher code of both in IRAM
# Give each variant its own build directory, for example:
#   idf.py -B build-O2-wrover -DBENCH_OPT=-O2 build
cmake_minimum_required(VERSION 3.22)

set(BOARD_ROOT "${CMAKE_CURRENT_LIST_DIR}/../..")
include("${BOARD_ROOT}/tools/cmake/board.cmake")

set(BENCH_OPT "" CACHE STRING "Optimisation flag for freeaptx in the benchmark (empty: component default)")
option(BENCH_IRAM "Place freeaptx code in IRAM" OFF)
option(BENCH_PROFILE "Per-stage cycle counts in the fast encoder" OFF)
option(BENCH_FLAC_STREAM "Only the FLAC decoder matrix (library against the streaming decoder)" OFF)
set(FREEAPTX_ENCODER "fast" CACHE STRING "aptX encoder: fast or upstream")
if(BENCH_PROFILE AND NOT FREEAPTX_ENCODER STREQUAL "fast")
    message(FATAL_ERROR "BENCH_PROFILE needs FREEAPTX_ENCODER=fast")
endif()

set(BENCH_LDAC_OPT "" CACHE STRING "Optimisation flags for the LDAC library (empty: component default)")
set(BENCH_PCM "internal" CACHE STRING "LDAC benchmark PCM buffer: internal or psram")
option(BENCH_CIPHER_ONLY "Run only the ChaCha20-Poly1305 cases" OFF)
option(BENCH_CIPHER_IRAM "Per-message cipher code in IRAM" OFF)
option(BENCH_LDAC_MATRIX "Run every LDAC level x rate x width case" OFF)
option(BENCH_LDAC_PROFILE "Cycle counts per LDAC encoder stage" OFF)
option(BENCH_LDAC_ONLY "Only the LDAC cases, phase A, 10 s each" OFF)
set(BENCH_LDAC_PLACE "" CACHE STRING "LDAC code in IRAM: empty (all in flash), base (the firmware audio hot path's LDAC functions), small (base and the smaller per-frame functions), main (small and the library's main body)")
set(BENCH_LDAC_VARIANTS "" CACHE STRING "With BENCH_LDAC_PROFILE: run each LDAC case once per value of ldac_prof_variant in this list (port/ldac_prof_stages.h)")
set(BENCH_LDAC_CASES "" CACHE STRING "Only these LDAC cases (list of names; empty: all)")
option(BENCH_AAC "AAC encoder cases" OFF)
option(BENCH_AAC_ONLY "Only the AAC cases, phase A" OFF)
option(BENCH_AAC_PROFILE "AAC stage profile and call counts" OFF)
set(BENCH_AAC_CASES "" CACHE STRING "Only these AAC cases (list of names; empty: all)")
set(BENCH_AAC_VARIANTS "" CACHE STRING "AAC run-time switches per case (list; empty: 3,67,1,2,0,7)")
if(BENCH_AAC_ONLY)
    set(BENCH_AAC ON CACHE BOOL "AAC encoder cases" FORCE)
endif()
# components/faac builds without CONFIG_CODEC_AAC (a firmware option of
# components/codec, which the benchmark does not include) when FAAC_BUILD is set.
set(FAAC_BUILD "${BENCH_AAC}" CACHE BOOL "Build components/faac (benchmark)" FORCE)
set(BENCH_PAD "0" CACHE STRING "Octets of unused code and read-only data (flash placement test)")
if(NOT BENCH_PCM MATCHES "^(internal|psram)$")
    message(FATAL_ERROR "BENCH_PCM='${BENCH_PCM}' is not one of: internal psram")
endif()
if(NOT BENCH_PAD MATCHES "^[0-9]+$")
    message(FATAL_ERROR "BENCH_PAD='${BENCH_PAD}' is not a number of octets")
endif()

set(LDAC_PROFILE "${BENCH_LDAC_PROFILE}" CACHE BOOL "LDAC stage profile (benchmark)" FORCE)

# The wrapper context follows the PCM (read by components/ldac).
set(LDAC_CTX "${BENCH_PCM}" CACHE STRING "LDAC wrapper context: internal or psram" FORCE)

set(EXTRA_COMPONENT_DIRS "${BOARD_ROOT}/components/freeaptx" "${BOARD_ROOT}/components/ldac"
    "${BOARD_ROOT}/components/flac_stream" "${BOARD_ROOT}/components/fastaead"
    # empty unless FAAC_BUILD is set (BENCH_AAC)
    "${BOARD_ROOT}/components/faac"
    # the board option's modem switch-off, as in the bridge (a stub on a generic board)
    "${BOARD_ROOT}/components/board_modem")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(aptx_bench)
board_check_config()
board_flash_guard()

idf_component_get_property(freeaptx_lib freeaptx COMPONENT_LIB)
if(BENCH_OPT)
    # Appended after the component's own -O3; GCC uses the last -O option.
    target_compile_options(${freeaptx_lib} PRIVATE ${BENCH_OPT})
endif()
if(BENCH_PROFILE)
    target_compile_definitions(${freeaptx_lib} PRIVATE APTX_FAST_PROFILE)
endif()

if(BENCH_PAD GREATER 0)
    # Into the freeaptx library: its read-only data is placed before the
    # LDAC library's, so the pad moves the encoder's tables (see bench_pad.c).
    target_sources(${freeaptx_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/main/bench_pad.c")
    target_compile_definitions(${freeaptx_lib} PRIVATE BENCH_PAD_OCTETS=${BENCH_PAD})
endif()

idf_component_get_property(ldac_lib ldac COMPONENT_LIB)
if(BENCH_LDAC_OPT)
    # Appended after the component's own -O2; GCC uses the last -O option.
    target_compile_options(${ldac_lib} PRIVATE ${BENCH_LDAC_OPT})
endif()
