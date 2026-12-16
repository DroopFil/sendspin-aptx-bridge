# Tests for components/flac_stream, the streaming FLAC frame decoder.
#
# References: micro-flac's FLACDecoder, built here for the host from the
# managed component that a firmware build fetches (MICRO_FLAC_DIR), and
# ffmpeg as an independent decoder (FFMPEG; the comparisons with it are
# skipped when it is not installed). Every stream is generated into the
# build directory; none is kept in the repository:
#
#   flac_stream.crafted     streams from flac_craft.c that cover every coding
#                           choice of the format, against their own signal and
#                           the library, at window sizes from 1 to 65535
#   flac_stream.encoder     micro-flac's encoder at nine settings, eight formats
#   flac_stream.ffmpeg      ffmpeg encodes (block sizes 16-65535, stereo modes,
#                           predictor orders up to 32, 16/20/24/32 bits, rates
#                           8-384 kHz), plus the two above: each file against
#                           the library, its STREAMINFO MD5 and ffmpeg's decode
#   flac_stream.music       the same for real music from the directory in the
#                           environment variable FLAC_STREAM_MUSIC_DIR (whole
#                           files, and the first 20 s re-encoded at several
#                           block sizes); skipped when it is not set
#   flac_stream.trunc.*     every truncation of several frames
#   flac_stream.fuzz.*      corrupted frames under AddressSanitizer and
#                           UndefinedBehaviorSanitizer, a bounded number of
#                           iterations; -DFLAC_STREAM_FUZZ_LONG=ON adds a long
#                           run (label "long")
#   flac_stream.fallback    streams of more than two channels go to the library
#   flac_stream.lpc         the prediction restore's split form against the
#                           library and the arithmetic written out, at the
#                           edges of its bounds
#   flac_stream.libguard    the guard of the library's restore assembly where
#                           the external RAM workaround is on: its choice by
#                           memory, its C forms against the library

set(MICRO_FLAC_DIR "${FIRMWARE_ROOT}/managed_components/esphome__micro-flac" CACHE PATH
    "micro-flac sources (the managed component a firmware build fetches)")
if(NOT EXISTS "${MICRO_FLAC_DIR}/src/flac_decoder.cpp")
    host_test_left_out("group flac_stream"
        "no micro-flac at ${MICRO_FLAC_DIR} (build the firmware once, or set MICRO_FLAC_DIR)")
    return()
endif()

enable_language(CXX)
find_program(FFMPEG ffmpeg)
option(FLAC_STREAM_FUZZ_LONG "Add a long fuzz run of the streaming FLAC decoder" OFF)

set(FS_DIR "${FIRMWARE_COMPONENTS_DIR}/flac_stream")
set(MF_SRCS)
foreach(f crc frame_header pcm_packing flac_decoder decorrelation lpc flac_encoder lpc_analysis
          rice_partitions subframe_coding)
    list(APPEND MF_SRCS "${MICRO_FLAC_DIR}/src/${f}.cpp")
endforeach()

# Two builds of everything: plain (-O2, 64-bit bit buffer) and with the
# sanitizers (32-bit bit buffer, as on the ESP32).
foreach(variant "" "_asan")
    set(san)
    if(variant STREQUAL "_asan")
        set(san -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
    endif()

    add_library(micro_flac_host${variant} STATIC ${MF_SRCS})
    target_include_directories(micro_flac_host${variant}
        PUBLIC "${MICRO_FLAC_DIR}/include" PRIVATE "${MICRO_FLAC_DIR}/src")
    target_compile_definitions(micro_flac_host${variant} PUBLIC MICRO_FLAC_DISABLE_OGG)
    # The library marks its wrapping arithmetic for the sanitizer only in this mode.
    target_compile_definitions(micro_flac_host${variant} PRIVATE FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
    target_compile_features(micro_flac_host${variant} PUBLIC cxx_std_14)
    target_compile_options(micro_flac_host${variant} PRIVATE -O2 ${san})

    add_library(flac_stream_host${variant} STATIC "${FS_DIR}/flac_stream.c" "${FS_DIR}/flac_stream_lpc.cpp")
    target_include_directories(flac_stream_host${variant}
        PUBLIC "${FS_DIR}/include" PRIVATE "${FS_DIR}" "${MICRO_FLAC_DIR}/src")
    target_compile_options(flac_stream_host${variant} PRIVATE -Wall -Wextra -Werror -O2 ${san})
    # counts of the stage profile (no cycle counts on the host), for "storefit"
    target_compile_definitions(flac_stream_host${variant} PRIVATE FLAC_STREAM_PROFILE=1)
    if(variant STREQUAL "_asan")
        # the sanitized build reads with the ESP32's 32-bit bit buffer
        target_compile_definitions(flac_stream_host${variant} PUBLIC FLAC_STREAM_BB32)
    endif()
    target_link_libraries(flac_stream_host${variant} PUBLIC micro_flac_host${variant})

    add_executable(test_flac_stream${variant} test_flac_stream.cpp flac_craft.c)
    target_compile_options(test_flac_stream${variant} PRIVATE -Wall -Wextra -Werror -O2 ${san})
    target_link_libraries(test_flac_stream${variant} PRIVATE flac_stream_host${variant} m)
    target_include_directories(test_flac_stream${variant} PRIVATE "${FS_DIR}" "${MICRO_FLAC_DIR}/src")
    target_link_options(test_flac_stream${variant} PRIVATE ${san})
endforeach()

set(D "${CMAKE_CURRENT_BINARY_DIR}/corpus")
add_test(NAME flac_stream.corpus_dirs
         COMMAND ${CMAKE_COMMAND} -E make_directory "${D}/crafted" "${D}/enc" "${D}/ffmpeg" "${D}/music")
set_tests_properties(flac_stream.corpus_dirs PROPERTIES FIXTURES_SETUP fs_dirs)

add_test(NAME flac_stream.crafted COMMAND test_flac_stream crafted 400 1 "${D}/crafted")
set_tests_properties(flac_stream.crafted PROPERTIES FIXTURES_REQUIRED fs_dirs FIXTURES_SETUP fs_crafted)
add_test(NAME flac_stream.encoder COMMAND test_flac_stream encoder "${D}/enc")
set_tests_properties(flac_stream.encoder PROPERTIES FIXTURES_REQUIRED fs_dirs FIXTURES_SETUP fs_enc)
# The generated streams once more with the sanitizers.
add_test(NAME flac_stream.crafted_asan COMMAND test_flac_stream_asan crafted 80 7)
add_test(NAME flac_stream.fallback COMMAND test_flac_stream fallback)
# The prediction restore's split form at the edges of its bounds, with the sanitizers.
add_test(NAME flac_stream.lpc COMMAND test_flac_stream_asan lpc 200000 3)
# The guard of the library's restore assembly: its choice by memory, its C forms against the library.
add_test(NAME flac_stream.libguard COMMAND test_flac_stream_asan libguard 200000 5)

if(FFMPEG)
    add_test(NAME flac_stream.ffmpeg
             COMMAND ${CMAKE_COMMAND} -DPROG=$<TARGET_FILE:test_flac_stream> -DFFMPEG=${FFMPEG} -DDIR=${D}
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/compare.cmake")
    set_tests_properties(flac_stream.ffmpeg PROPERTIES FIXTURES_REQUIRED "fs_crafted;fs_enc" TIMEOUT 1800)
    add_test(NAME flac_stream.music
             COMMAND ${CMAKE_COMMAND} -DPROG=$<TARGET_FILE:test_flac_stream> -DFFMPEG=${FFMPEG} -DDIR=${D}
                     -DMUSIC=1 -P "${CMAKE_CURRENT_SOURCE_DIR}/compare.cmake")
    set_tests_properties(flac_stream.music PROPERTIES FIXTURES_REQUIRED fs_dirs TIMEOUT 3600
                         SKIP_REGULAR_EXPRESSION "FLAC_STREAM_MUSIC_DIR is not set")
else()
    host_test_left_out("flac_stream.ffmpeg, flac_stream.music" "ffmpeg not found")
endif()

# Truncation and corruption, with the sanitizers: generated streams of the
# kinds that matter (24-bit stereo, the 33-bit side channel of 32-bit
# audio, mono, odd depths, variable block size) and two encoder streams.
set(FS_SOURCES
    "crafted:11:24:2:4096" "crafted:12:32:2:1152" "crafted:13:16:1:576" "crafted:14:20:2:0"
    "crafted:15:12:2:256" "crafted:16:8:1:0")
set(i 0)
foreach(src IN LISTS FS_SOURCES)
    add_test(NAME flac_stream.trunc.${i} COMMAND test_flac_stream_asan trunc "${src}" 3)
    add_test(NAME flac_stream.fuzz.${i} COMMAND test_flac_stream_asan fuzz "${src}" 4000 ${i})
    if(FLAC_STREAM_FUZZ_LONG)
        add_test(NAME flac_stream.fuzz_long.${i} COMMAND test_flac_stream_asan fuzz "${src}" 400000 1${i})
        set_tests_properties(flac_stream.fuzz_long.${i} PROPERTIES LABELS long TIMEOUT 7200)
    endif()
    math(EXPR i "${i} + 1")
endforeach()
foreach(f enc_l8_c2_b24_r96000 enc_l0_c2_b16_r44100 enc_l5_c1_b24_r96000)
    add_test(NAME flac_stream.trunc.${f} COMMAND test_flac_stream_asan trunc "${D}/enc/${f}.flac" 2)
    add_test(NAME flac_stream.fuzz.${f} COMMAND test_flac_stream_asan fuzz "${D}/enc/${f}.flac" 4000 5)
    set_tests_properties(flac_stream.trunc.${f} flac_stream.fuzz.${f} PROPERTIES FIXTURES_REQUIRED fs_enc)
endforeach()

# The windowed hand-off of components/sendspin_player (ss_sync_window.cpp)
# against the library's sync task operations, on streams of micro-flac's
# encoder. Its blends use sendspin-cpp's sample conversion (SENDSPIN_CPP_DIR).
set(SENDSPIN_CPP_DIR "${FIRMWARE_ROOT}/managed_components/sendspin__sendspin-cpp" CACHE PATH
    "sendspin-cpp sources (the managed component a firmware build fetches)")
if(EXISTS "${SENDSPIN_CPP_DIR}/src/audio_utils.h")
    foreach(variant "" "_asan")
        set(san)
        if(variant STREQUAL "_asan")
            set(san -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
        endif()
        add_executable(test_ss_sync_window${variant} test_ss_sync_window.cpp
                       "${FIRMWARE_COMPONENTS_DIR}/sendspin_player/ss_sync_window.cpp")
        target_include_directories(test_ss_sync_window${variant} PRIVATE
            "${FIRMWARE_COMPONENTS_DIR}/sendspin_player" "${SENDSPIN_CPP_DIR}/src")
        target_compile_features(test_ss_sync_window${variant} PRIVATE cxx_std_20)
        target_compile_options(test_ss_sync_window${variant} PRIVATE -Wall -Wextra -Werror -O2 ${san})
        target_link_libraries(test_ss_sync_window${variant} PRIVATE flac_stream_host${variant} m)
        target_link_options(test_ss_sync_window${variant} PRIVATE ${san})
    endforeach()
    add_test(NAME flac_stream.sync_window COMMAND test_ss_sync_window)
    add_test(NAME flac_stream.sync_window_asan COMMAND test_ss_sync_window_asan)
else()
    host_test_left_out("flac_stream.sync_window"
        "no sendspin-cpp at ${SENDSPIN_CPP_DIR} (build the firmware once, or set SENDSPIN_CPP_DIR)")
endif()
