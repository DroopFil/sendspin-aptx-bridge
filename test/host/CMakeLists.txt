# Host-side tests for the firmware components. Plain CMake, system compiler,
# no ESP-IDF. Each group of tests lives in its own subdirectory; add new
# groups with add_subdirectory() below and, if they need a firmware
# component, a host library for it in the "Host builds of firmware
# components" section.

cmake_minimum_required(VERSION 3.16)
project(esp32_aptx_bridge_host_tests C)

enable_testing()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

get_filename_component(FIRMWARE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(FIRMWARE_COMPONENTS_DIR "${FIRMWARE_ROOT}/components")

# Warning set close to what ESP-IDF applies to components, so code that
# builds cleanly here does not break the firmware build on warnings.
set(HOST_COMPONENT_WARNINGS
    -Wall -Wextra -Werror
    -Wno-unused-parameter -Wno-sign-compare)

# Helper scripts shared by all test groups.
set(HOST_TEST_CMAKE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# Some groups and cases need inputs this file cannot provide: managed
# components that only a firmware build fetches (micro-flac, sendspin-cpp,
# libsodium, noise-c), ESP-IDF (IDF_PATH), the Xtensa compiler, ffmpeg.
# Without one of them the part is left out, which a passing run does not
# show; every such part is reported through host_test_left_out() and listed
# at the end of the configuration. With HOST_TESTS_REQUIRE_ALL the first one
# stops the configuration instead, so a run that must cover everything
# (CI) cannot pass with a group missing. Inputs that are extra data by
# design (LDAC_EXTRA_PCM_DIR, FAAC_EXTRA_PCM_DIR, FLAC_STREAM_MUSIC_DIR)
# are not reported.
option(HOST_TESTS_REQUIRE_ALL
    "Stop the configuration when a test group or case is left out for a missing input" OFF)
function(host_test_left_out what reason)
    if(HOST_TESTS_REQUIRE_ALL)
        message(FATAL_ERROR "${what} left out: ${reason} (HOST_TESTS_REQUIRE_ALL is on)")
    endif()
    set_property(GLOBAL APPEND PROPERTY HOST_TESTS_LEFT_OUT "${what}: ${reason}")
endfunction()

# --- Host builds of firmware components --------------------------------------

# components/freeaptx, in both encoder configurations of the ESP-IDF
# component; section flags match ESP-IDF so --gc-sections behaves the same
# way in host links.
#   freeaptx_host           the default: fast/aptx_enc_fast.c + aptx16.c
#   freeaptx_host_upstream  the unmodified libfreeaptx + aptx16.c
set(FREEAPTX_DIR "${FIRMWARE_COMPONENTS_DIR}/freeaptx")
add_library(freeaptx_host STATIC
    "${FREEAPTX_DIR}/fast/aptx_enc_fast.c"
    "${FREEAPTX_DIR}/aptx16.c")
target_compile_definitions(freeaptx_host PRIVATE APTX16_FAST_ENCODER=1)
target_include_directories(freeaptx_host
    PUBLIC "${FREEAPTX_DIR}/include" "${FREEAPTX_DIR}/libfreeaptx"
    PRIVATE "${FREEAPTX_DIR}/fast")

add_library(freeaptx_host_upstream STATIC
    "${FREEAPTX_DIR}/libfreeaptx/freeaptx.c"
    "${FREEAPTX_DIR}/aptx16.c")
target_include_directories(freeaptx_host_upstream PUBLIC
    "${FREEAPTX_DIR}/include" "${FREEAPTX_DIR}/libfreeaptx")

foreach(lib freeaptx_host freeaptx_host_upstream)
    target_compile_options(${lib} PRIVATE
        ${HOST_COMPONENT_WARNINGS} -ffunction-sections -fdata-sections -O2)
endforeach()

# components/codec: the codec logic. esp_a2dp_api.h and esp_err.h come from
# a test shim (codec/shim); the SBC encoder library binding
# (codec_sbc_esp.c) is target-only, the tests link a stub instead
# (codec/sbc_lib_stub.c). Built with all of -Wall -Wextra.
#   codec_host         with aptX HD and LDAC (Kconfig CODEC_APTX_HD=y,
#                      CODEC_LDAC=y; LDAC through ldac_host, the float build)
#   codec_host_noldac  with aptX HD, without LDAC (the default configuration)
#   codec_host_nohd    without aptX HD and LDAC (CODEC_APTX_HD=n)
foreach(lib codec_host codec_host_noldac codec_host_nohd)
    add_library(${lib} STATIC
        "${FIRMWARE_COMPONENTS_DIR}/codec/codec.c"
        "${FIRMWARE_COMPONENTS_DIR}/codec/codec_aptx.c"
        "${FIRMWARE_COMPONENTS_DIR}/codec/codec_sbc.c"
        "${FIRMWARE_COMPONENTS_DIR}/codec/codec_vendor.c"
        "${FIRMWARE_COMPONENTS_DIR}/codec/codec_select.c"
        "${FIRMWARE_COMPONENTS_DIR}/codec/codec_offer.c"
        "${FIRMWARE_COMPONENTS_DIR}/codec/codec_ldac_rate.c")
    target_include_directories(${lib} PUBLIC
        "${FIRMWARE_COMPONENTS_DIR}/codec/include"
        "${FIRMWARE_COMPONENTS_DIR}/codec"
        "${CMAKE_CURRENT_SOURCE_DIR}/codec/shim")
    target_link_libraries(${lib} PUBLIC freeaptx_host)
    target_compile_options(${lib} PRIVATE -Wall -Wextra -Werror)
endforeach()
target_sources(codec_host PRIVATE "${FIRMWARE_COMPONENTS_DIR}/codec/codec_ldac.c")
target_link_libraries(codec_host PUBLIC ldac_host)
target_compile_definitions(codec_host PUBLIC CONFIG_CODEC_APTX_HD=1 CONFIG_CODEC_LDAC=1)
target_compile_definitions(codec_host_noldac PUBLIC CONFIG_CODEC_APTX_HD=1)
# codec_host_aac: with aptX HD, LDAC and AAC (CODEC_AAC=y, as the product
# builds it): the AAC back end on the wrapper as the firmware builds
# it (faac_host, defined in the faac group), and AAC's work block, which
# only an image with AAC has.
add_library(codec_host_aac STATIC
    "${FIRMWARE_COMPONENTS_DIR}/codec/codec.c"
    "${FIRMWARE_COMPONENTS_DIR}/codec/codec_aptx.c"
    "${FIRMWARE_COMPONENTS_DIR}/codec/codec_sbc.c"
    "${FIRMWARE_COMPONENTS_DIR}/codec/codec_vendor.c"
    "${FIRMWARE_COMPONENTS_DIR}/codec/codec_select.c"
    "${FIRMWARE_COMPONENTS_DIR}/codec/codec_offer.c"
    "${FIRMWARE_COMPONENTS_DIR}/codec/codec_area.c"
    "${FIRMWARE_COMPONENTS_DIR}/codec/codec_ldac_rate.c"
    "${FIRMWARE_COMPONENTS_DIR}/codec/codec_ldac.c"
    "${FIRMWARE_COMPONENTS_DIR}/codec/codec_aac.c"
    "${FIRMWARE_COMPONENTS_DIR}/codec/codec_aac_rate.c")
target_include_directories(codec_host_aac PUBLIC
    "${FIRMWARE_COMPONENTS_DIR}/codec/include"
    "${FIRMWARE_COMPONENTS_DIR}/codec"
    "${CMAKE_CURRENT_SOURCE_DIR}/codec/shim")
target_link_libraries(codec_host_aac PUBLIC freeaptx_host ldac_host faac_host)
target_compile_options(codec_host_aac PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(codec_host_aac PUBLIC CONFIG_CODEC_APTX_HD=1 CONFIG_CODEC_LDAC=1 CONFIG_CODEC_AAC=1)

# components/audio_pipe with its POSIX platform layer.
find_package(Threads REQUIRED)
add_library(audio_pipe_host STATIC
    "${FIRMWARE_COMPONENTS_DIR}/audio_pipe/audio_pipe.c"
    "${FIRMWARE_COMPONENTS_DIR}/audio_pipe/port/audio_pipe_port_posix.c")
target_include_directories(audio_pipe_host
    PUBLIC "${FIRMWARE_COMPONENTS_DIR}/audio_pipe/include"
    PRIVATE "${FIRMWARE_COMPONENTS_DIR}/audio_pipe/port")
target_link_libraries(audio_pipe_host PUBLIC Threads::Threads)
target_compile_options(audio_pipe_host PRIVATE -Wall -Wextra -Werror)
# With the low-water mark (CONFIG_AUDIO_PIPE_LOW_WATER); the rebase variant
# below is built without it, so both forms are tested.
target_compile_definitions(audio_pipe_host PUBLIC AUDIO_PIPE_LOW_WATER=1)
# The same pipe with its frame counters brought back after a few thousand
# frames instead of 2^31, so the wrap and stress tests cross that step often.
add_library(audio_pipe_host_rebase STATIC
    "${FIRMWARE_COMPONENTS_DIR}/audio_pipe/audio_pipe.c"
    "${FIRMWARE_COMPONENTS_DIR}/audio_pipe/port/audio_pipe_port_posix.c")
target_include_directories(audio_pipe_host_rebase
    PUBLIC "${FIRMWARE_COMPONENTS_DIR}/audio_pipe/include"
    PRIVATE "${FIRMWARE_COMPONENTS_DIR}/audio_pipe/port")
target_link_libraries(audio_pipe_host_rebase PUBLIC Threads::Threads)
target_compile_options(audio_pipe_host_rebase PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(audio_pipe_host_rebase PRIVATE AUDIO_PIPE_POS_LIMIT=3000u)

# components/config: value parsing and the settings store. The NVS/FreeRTOS
# port (cfg_port_esp.c), the console and Wi-Fi are target-only; the tests
# link an in-memory port (config/fake_port.c) and an esp_err.h shim
# (config/shim). CFG_HOST_TEST enables the store's reset hook for the tests.
add_library(config_host STATIC
    "${FIRMWARE_COMPONENTS_DIR}/config/cfg_values.c"
    "${FIRMWARE_COMPONENTS_DIR}/config/cfg_settings.c"
    "${FIRMWARE_COMPONENTS_DIR}/config/cfg_known.c"
    "${FIRMWARE_COMPONENTS_DIR}/config/cfg_table.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/config/fake_port.c")
target_include_directories(config_host PUBLIC
    "${FIRMWARE_COMPONENTS_DIR}/config/include"
    "${FIRMWARE_COMPONENTS_DIR}/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/config/shim")
target_compile_definitions(config_host PUBLIC CFG_HOST_TEST)
target_compile_options(config_host PRIVATE -Wall -Wextra -Werror)

# components/speaker_ctl: the parts without ESP-IDF dependencies (text
# helpers, frame codec, sending layer, registry, drivers), with and without
# write rows; the transport, the service and the console are target-only.
add_library(speaker_ctl_host STATIC
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/spk_util.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/spk_frame_mcl.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/spk_link.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/spk_set.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/spk_registry.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/spk_ident.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/drivers/spk_drv_soundcore.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/drivers/spk_drv_soundcore_earbuds.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/drivers/spk_drv_soundcore_boom.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/drivers/spk_driver_list.c")
target_include_directories(speaker_ctl_host PUBLIC
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/include"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl")
target_compile_options(speaker_ctl_host PRIVATE -Wall -Wextra -Werror)
# The same files in a build without write rows (CONFIG_SPEAKER_CTL_WRITE off).
add_library(speaker_ctl_host_ro STATIC
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/spk_util.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/spk_frame_mcl.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/spk_link.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/spk_set.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/spk_registry.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/spk_ident.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/drivers/spk_drv_soundcore.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/drivers/spk_drv_soundcore_earbuds.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/drivers/spk_drv_soundcore_boom.c"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/drivers/spk_driver_list.c")
target_include_directories(speaker_ctl_host_ro PUBLIC
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl/include"
    "${FIRMWARE_COMPONENTS_DIR}/speaker_ctl")
target_compile_definitions(speaker_ctl_host_ro PUBLIC SPK_WRITE=0)
target_compile_options(speaker_ctl_host_ro PRIVATE -Wall -Wextra -Werror)

# components/ldac: the vendored library's encoder layer (libldac/src/ldaclib.c,
# a unity file) and the frame-level wrapper, in the variants the component
# can be built in, with the component's own options (-O2, no fused
# multiply-add):
#   ldac_host         float build
#   ldac_host_fixed   fixed-point build (-D_32BIT_FIXED_POINT)
#   ldac_host_sqrtf   float build with the forced include port/ldac_port.h
#                     that maps the library's sqrt() to sqrtf()
set(LDAC_DIR "${FIRMWARE_COMPONENTS_DIR}/ldac")
foreach(lib ldac_host ldac_host_fixed ldac_host_sqrtf)
    add_library(${lib} STATIC
        "${LDAC_DIR}/libldac/src/ldaclib.c"
        "${LDAC_DIR}/ldac_enc.c"
        "${LDAC_DIR}/port/ldac_state_pool.c")
    target_include_directories(${lib}
        PUBLIC "${LDAC_DIR}/include"
        PRIVATE "${LDAC_DIR}/libldac/inc" "${LDAC_DIR}/libldac/src" "${LDAC_DIR}/port")
    target_compile_options(${lib} PRIVATE -O2 -ffp-contract=off -ffunction-sections -fdata-sections)
    target_link_libraries(${lib} PUBLIC m)
endforeach()
# The float build as the firmware builds it (the port, LDAC_PORT): the
# library from port/ldaclib.c and the patched library files it includes
# (port_patch.cmake), found before the vendored ones, with the per-frame
# tables copied while an encoder is open; every float reference comparison
# runs through the port and the copies.
include("${LDAC_DIR}/port_patch.cmake")
ldac_port_sources("${CMAKE_CURRENT_BINARY_DIR}/ldac_port_src")
target_sources(ldac_host PRIVATE "${LDAC_DIR}/port/ldaclib.c")
get_target_property(_ldac_host_srcs ldac_host SOURCES)
list(REMOVE_ITEM _ldac_host_srcs "${LDAC_DIR}/libldac/src/ldaclib.c")
set_target_properties(ldac_host PROPERTIES SOURCES "${_ldac_host_srcs}")
target_include_directories(ldac_host BEFORE PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/ldac_port_src")
target_compile_definitions(ldac_host PRIVATE LDAC_PORT=1 LDAC_PORT_CHECK_STATUS=1 LDAC_PORT_CHECK_ALLOC=1)
target_compile_definitions(ldac_host_fixed PRIVATE _32BIT_FIXED_POINT)
target_compile_definitions(ldac_host_sqrtf PRIVATE LDAC_PORT_SQRT_SINGLE)
target_compile_options(ldac_host_sqrtf PRIVATE -include "${LDAC_DIR}/port/ldac_port.h")
# ldac_host_io: ldac_host as a revision 1 image builds it with
# CONFIG_LDAC_LIB_NO_PSRAM_FIX (LDAC_ENC_INTERNAL_IO): the wrapper keeps every
# address the library touches internal; the test defines which addresses
# count as internal (ldac_enc_host_internal()).
add_library(ldac_host_io STATIC
    "${LDAC_DIR}/port/ldaclib.c"
    "${LDAC_DIR}/ldac_enc.c"
    "${LDAC_DIR}/port/ldac_state_pool.c")
target_include_directories(ldac_host_io
    PUBLIC "${LDAC_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/ldac_port_src" "${LDAC_DIR}/libldac/inc" "${LDAC_DIR}/libldac/src"
            "${LDAC_DIR}/port")
target_compile_options(ldac_host_io PRIVATE -O2 -ffp-contract=off -ffunction-sections -fdata-sections)
target_compile_definitions(ldac_host_io PRIVATE LDAC_PORT=1 LDAC_ENC_INTERNAL_IO=1)
target_link_libraries(ldac_host_io PUBLIC m)
# The wrapper is project code: full warnings. The vendored library is
# compiled as published.
set_source_files_properties("${LDAC_DIR}/ldac_enc.c" "${LDAC_DIR}/port/ldac_state_pool.c"
    PROPERTIES COMPILE_OPTIONS "${HOST_COMPONENT_WARNINGS}")

# components/ota/core: image checks, the confirmation rules, the access key,
# the update port's parser and gate, the streaming update order; pure logic
# without ESP-IDF;
# the device side of components/ota is target-only.
add_library(ota_core_host STATIC
    "${FIRMWARE_COMPONENTS_DIR}/ota/core/ota_image.c"
    "${FIRMWARE_COMPONENTS_DIR}/ota/core/ota_health.c"
    "${FIRMWARE_COMPONENTS_DIR}/ota/core/ota_access.c"
    "${FIRMWARE_COMPONENTS_DIR}/ota/core/ota_app_logic.c"
    "${FIRMWARE_COMPONENTS_DIR}/ota/core/ota_trigger.c"
    "${FIRMWARE_COMPONENTS_DIR}/ota/core/ota_stream.c")
target_include_directories(ota_core_host PUBLIC
    "${FIRMWARE_COMPONENTS_DIR}/ota/core")
target_compile_options(ota_core_host PRIVATE -Wall -Wextra -Werror)

# recovery/main: the pure part of the recovery image (why it runs, when it
# tries an unconfirmed application again); the rest is target-only.
add_library(rcv_core_host STATIC
    "${FIRMWARE_ROOT}/recovery/main/rcv_start.c")
target_include_directories(rcv_core_host PUBLIC
    "${FIRMWARE_ROOT}/recovery/main")
target_link_libraries(rcv_core_host PUBLIC ota_core_host)
target_compile_options(rcv_core_host PRIVATE -Wall -Wextra -Werror)

# components/coex_policy: the pure logic of the coexistence policy
# (decision, estimates, classification, state machine, controller). The
# radio part and the glue are target-only. The logic's files are listed in
# coex_policy_logic.cmake, shared with the component.
include("${FIRMWARE_COMPONENTS_DIR}/coex_policy/coex_policy_logic.cmake")
set(coex_policy_logic_host_srcs ${COEX_POLICY_LOGIC_SRCS})
list(TRANSFORM coex_policy_logic_host_srcs PREPEND "${FIRMWARE_COMPONENTS_DIR}/coex_policy/")
add_library(coex_policy_host STATIC
    ${coex_policy_logic_host_srcs}
    "${FIRMWARE_COMPONENTS_DIR}/coex_policy/coex_policy_valve.c"
    "${FIRMWARE_COMPONENTS_DIR}/coex_policy/coex_policy_text.c"
    "${FIRMWARE_COMPONENTS_DIR}/coex_policy/coex_policy_trace.c"
    "${FIRMWARE_COMPONENTS_DIR}/coex_policy/coex_policy_ttl.c")
target_include_directories(coex_policy_host PUBLIC
    "${FIRMWARE_COMPONENTS_DIR}/coex_policy")
target_compile_options(coex_policy_host PRIVATE -Wall -Wextra -Werror)

# components/sendspin_player: the time-sync counters' pure part (log line
# recogniser and burst tracker); the log tap and the player are target-only.
add_library(sendspin_sync_host STATIC
    "${FIRMWARE_COMPONENTS_DIR}/sendspin_player/ss_sync_track.c")
target_include_directories(sendspin_sync_host PUBLIC
    "${FIRMWARE_COMPONENTS_DIR}/sendspin_player")
target_compile_options(sendspin_sync_host PRIVATE -Wall -Wextra -Werror)

# components/bt_source: the pure link policy (bt_conn_policy.c): role,
# paging, slots of a media packet, the speaker's record. The rest of
# bt_source is target-only.
add_library(bt_conn_policy_host STATIC
    "${FIRMWARE_COMPONENTS_DIR}/bt_source/bt_conn_policy.c")
target_include_directories(bt_conn_policy_host PUBLIC
    "${FIRMWARE_COMPONENTS_DIR}/bt_source")
target_compile_options(bt_conn_policy_host PRIVATE -Wall -Wextra -Werror)

# --- Test groups --------------------------------------------------------------

add_subdirectory(freeaptx)
add_subdirectory(codec)
add_subdirectory(audio_pipe)
add_subdirectory(config)
add_subdirectory(speaker_ctl)
add_subdirectory(tools)
add_subdirectory(ldac)
add_subdirectory(ota)
add_subdirectory(coex_policy)
add_subdirectory(sendspin_player)
add_subdirectory(bt_source)
add_subdirectory(sendspin)
add_subdirectory(board_modem)
add_subdirectory(flac_stream)
add_subdirectory(fastaead)
add_subdirectory(netcon)
add_subdirectory(faac)
add_subdirectory(web_ui)
add_subdirectory(panic_note)

get_property(_left_out GLOBAL PROPERTY HOST_TESTS_LEFT_OUT)
if(_left_out)
    list(LENGTH _left_out _n)
    set(_text "")
    foreach(_l IN LISTS _left_out)
        string(APPEND _text "\n  ${_l}")
    endforeach()
    message(WARNING "${_n} part(s) of the host suite left out for a missing input:${_text}\n"
                    "Configure with -DHOST_TESTS_REQUIRE_ALL=ON to make this an error.")
endif()
