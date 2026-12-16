# Tests for components/codec (logic only; see the codec_host library in the
# top-level file). The aptX stream test reuses the test signal and the stock
# freeaptxenc reference produced by the freeaptx group.

set(CODEC_TEST_WARNINGS -Wall -Wextra -Werror)
set(FREEAPTX_DATA_DIR "${CMAKE_BINARY_DIR}/freeaptx/data")

# The SBC library stub, once per codec_host configuration.
foreach(cfg "" "_noldac" "_nohd" "_aac")
    add_library(sbc_lib_stub${cfg} STATIC sbc_lib_stub.c)
    target_link_libraries(sbc_lib_stub${cfg} PUBLIC codec_host${cfg})
    target_compile_options(sbc_lib_stub${cfg} PRIVATE ${CODEC_TEST_WARNINGS})
endforeach()

foreach(t vendor plan sbc aptx_stream)
    add_executable(test_codec_${t} test_codec_${t}.c)
    target_link_libraries(test_codec_${t} PRIVATE codec_host sbc_lib_stub)
    target_compile_options(test_codec_${t} PRIVATE ${CODEC_TEST_WARNINGS})
endforeach()
target_link_libraries(test_codec_aptx_stream PRIVATE audio_pipe_host)

# The same vendor and plan tests against the build without LDAC (the
# default configuration) and without aptX HD: what is compiled out is
# refused like any unknown vendor codec, the rest behaves as with it.
foreach(cfg _noldac _nohd)
    foreach(t vendor plan)
        add_executable(test_codec_${t}${cfg} test_codec_${t}.c)
        target_link_libraries(test_codec_${t}${cfg} PRIVATE codec_host${cfg} sbc_lib_stub${cfg})
        target_compile_options(test_codec_${t}${cfg} PRIVATE ${CODEC_TEST_WARNINGS})
    endforeach()
endforeach()

# LDAC (codec_host only) and the endpoint selection / rate controller logic.
foreach(t ldac_vendor ldac_plan ldac_payload ldac_stream ldac_levels ldac_restart select ldac_rate)
    add_executable(test_codec_${t} test_codec_${t}.c)
    target_link_libraries(test_codec_${t} PRIVATE codec_host sbc_lib_stub)
    target_compile_options(test_codec_${t} PRIVATE ${CODEC_TEST_WARNINGS})
endforeach()
foreach(t ldac_vendor select)
    add_executable(test_codec_${t}_noldac test_codec_${t}.c)
    target_link_libraries(test_codec_${t}_noldac PRIVATE codec_host_noldac sbc_lib_stub_noldac)
    target_compile_options(test_codec_${t}_noldac PRIVATE ${CODEC_TEST_WARNINGS})
endforeach()
# The restart test fails allocations on purpose: the allocator is wrapped.
target_link_options(test_codec_ldac_restart PRIVATE -Wl,--wrap=calloc -Wl,--wrap=malloc -Wl,--wrap=free)
add_executable(test_codec_select_nohd test_codec_select.c)
target_link_libraries(test_codec_select_nohd PRIVATE codec_host_nohd sbc_lib_stub_nohd)
target_compile_options(test_codec_select_nohd PRIVATE ${CODEC_TEST_WARNINGS})

add_test(NAME codec.vendor_ops COMMAND test_codec_vendor)
add_test(NAME codec.vendor_ops_nohd COMMAND test_codec_vendor_nohd)
add_test(NAME codec.packet_plan COMMAND test_codec_plan)
add_test(NAME codec.packet_plan_nohd COMMAND test_codec_plan_nohd)
add_test(NAME codec.vendor_ops_noldac COMMAND test_codec_vendor_noldac)
add_test(NAME codec.packet_plan_noldac COMMAND test_codec_plan_noldac)
add_test(NAME codec.vendor_ops_ldac COMMAND test_codec_ldac_vendor)
add_test(NAME codec.vendor_ops_ldac_off COMMAND test_codec_ldac_vendor_noldac)
add_test(NAME codec.packet_plan_ldac COMMAND test_codec_ldac_plan)
add_test(NAME codec.ldac_payload COMMAND test_codec_ldac_payload)
add_test(NAME codec.ldac_levels COMMAND test_codec_ldac_levels)
add_test(NAME codec.ldac_restart COMMAND test_codec_ldac_restart)
add_test(NAME codec.ldac_rate COMMAND test_codec_ldac_rate)
foreach(part pref_ranking select_endpoints switch_cfg probe caps_record rate_usable)
    add_test(NAME codec.${part} COMMAND test_codec_select ${part})
    add_test(NAME codec.${part}_noldac COMMAND test_codec_select_noldac ${part})
    add_test(NAME codec.${part}_nohd COMMAND test_codec_select_nohd ${part})
endforeach()
add_test(NAME codec.sbc COMMAND test_codec_sbc)

# Payload limits: typical L2CAP MTUs, the reference packet size and just
# below it, and a small one that forces short packets.
add_test(NAME codec.aptx_matches_stock
    COMMAND test_codec_aptx_stream
            "${FREEAPTX_DATA_DIR}/test.s16le" "${FREEAPTX_DATA_DIR}/reference.aptx"
            1005 895 672 668 339)
set_tests_properties(codec.aptx_matches_stock PROPERTIES
    FIXTURES_REQUIRED "freeaptx_audio;freeaptx_reference_aptx")

# aptX HD: payload limits as above seen through the RTP-header case
# (audio_mtu + 1), the reference packet size and just below it, and a small one.
add_test(NAME codec.aptx_hd_matches_stock
    COMMAND test_codec_aptx_stream --hd
            "${FREEAPTX_DATA_DIR}/test.s16le" "${FREEAPTX_DATA_DIR}/reference.aptxhd"
            993 883 660 659 341)
set_tests_properties(codec.aptx_hd_matches_stock PROPERTIES
    FIXTURES_REQUIRED "freeaptx_audio;freeaptx_reference_aptxhd")

# LDAC: the frames the back end sends, header octet stripped, equal the
# stock ldacBT reference streams of the ldac group (integer test signal),
# at payload limits that give each level its largest packets and smaller
# ones; and the level walk of the reference through set_level().
set(LDAC_DATA_DIR "${CMAKE_BINARY_DIR}/ldac/data")
foreach(rate 44100 48000 88200 96000)
    foreach(bits 16 24)
        # Limits: each level's largest packets and, where the level fits,
        # smaller payload limits (the level stays, the packets shrink).
        set(limits_hq 661 996 674)
        set(limits_sq 661 996 500 441)
        set(limits_mq 661 996 441 221)
        foreach(level hq sq mq)
            set(tname codec.ldac_stream.${rate}.${level}.${bits})
            add_test(NAME ${tname}
                COMMAND test_codec_ldac_stream --rate ${rate} --fmt s${bits} --level ${level}
                        "${LDAC_DATA_DIR}/int_${rate}.s${bits}le"
                        "${LDAC_DATA_DIR}/ref_int_${rate}_${level}_${bits}.ldac"
                        ${limits_${level}})
            set_tests_properties(${tname} PROPERTIES
                FIXTURES_REQUIRED "ldac_sig_${rate};ldac_ref_int_${rate}_${level}_${bits}")
        endforeach()
        add_test(NAME codec.ldac_stream_walk.${rate}.${bits}
            COMMAND test_codec_ldac_stream --rate ${rate} --fmt s${bits} --level hq --walk
                    "${LDAC_DATA_DIR}/int_${rate}.s${bits}le" "${LDAC_DATA_DIR}/walk_${rate}_${bits}.ldac"
                    661 996)
        set_tests_properties(codec.ldac_stream_walk.${rate}.${bits} PROPERTIES
            FIXTURES_REQUIRED "ldac_sig_${rate};ldac_walk_${rate}_${bits}")
    endforeach()
endforeach()
# The same streams with the frames fetched one at a time into the encoder's
# input area (encode_pull_s24, the stream task's path for 24-bit samples).
foreach(rate 44100 48000 88200 96000)
    foreach(level hq sq mq)
        add_test(NAME codec.ldac_stream_pull.${rate}.${level}
            COMMAND test_codec_ldac_stream --rate ${rate} --fmt s24 --level ${level} --pull
                    "${LDAC_DATA_DIR}/int_${rate}.s24le" "${LDAC_DATA_DIR}/ref_int_${rate}_${level}_24.ldac"
                    ${limits_${level}})
        set_tests_properties(codec.ldac_stream_pull.${rate}.${level} PROPERTIES
            FIXTURES_REQUIRED "ldac_sig_${rate};ldac_ref_int_${rate}_${level}_24")
    endforeach()
    add_test(NAME codec.ldac_stream_pull_walk.${rate}
        COMMAND test_codec_ldac_stream --rate ${rate} --fmt s24 --level hq --walk --pull
                "${LDAC_DATA_DIR}/int_${rate}.s24le" "${LDAC_DATA_DIR}/walk_${rate}_24.ldac" 661 996)
    set_tests_properties(codec.ldac_stream_pull_walk.${rate} PROPERTIES
        FIXTURES_REQUIRED "ldac_sig_${rate};ldac_walk_${rate}_24")
endforeach()

# The Sendspin format offer (codec_offer.c), with and without the LDAC back end.
add_executable(test_codec_offer test_codec_offer.c)
target_link_libraries(test_codec_offer PRIVATE codec_host sbc_lib_stub)
target_compile_options(test_codec_offer PRIVATE ${CODEC_TEST_WARNINGS})
add_executable(test_codec_offer_noldac test_codec_offer.c)
target_link_libraries(test_codec_offer_noldac PRIVATE codec_host_noldac sbc_lib_stub_noldac)
target_compile_options(test_codec_offer_noldac PRIVATE ${CODEC_TEST_WARNINGS})
add_test(NAME codec.offer COMMAND test_codec_offer)
add_test(NAME codec.offer_noldac COMMAND test_codec_offer_noldac)

# The coexistence policy's inputs for an LDAC link at 88.2 and 96 kHz
# (packet of every level, source bit rate) and its decision on them.
add_executable(test_codec_ldac_hires_policy test_codec_ldac_hires_policy.c)
target_link_libraries(test_codec_ldac_hires_policy PRIVATE codec_host sbc_lib_stub coex_policy_host)
target_compile_options(test_codec_ldac_hires_policy PRIVATE ${CODEC_TEST_WARNINGS})
add_test(NAME codec.ldac_hires_policy COMMAND test_codec_ldac_hires_policy)

# AAC: the bit rate rule and packet
# arithmetic (codec_aac_rate.c, compiled into the firmware with
# CONFIG_CODEC_AAC only), and the LATM header against hand-built vectors,
# the reference writer and the pinned stack's writer.
add_executable(test_codec_aac_rate test_codec_aac_rate.c "${FIRMWARE_COMPONENTS_DIR}/codec/codec_aac_rate.c")
target_include_directories(test_codec_aac_rate PRIVATE
    "${FIRMWARE_COMPONENTS_DIR}/codec/include" "${CMAKE_CURRENT_SOURCE_DIR}/shim")
target_compile_options(test_codec_aac_rate PRIVATE -Wall -Wextra -Werror)
add_test(NAME codec.aac_bitrate_rule COMMAND test_codec_aac_rate rule)
add_test(NAME codec.aac_plan COMMAND test_codec_aac_rate plan)

add_executable(test_codec_aac_latm test_codec_aac_latm.c aac_latm_ref.c
    "${FIRMWARE_COMPONENTS_DIR}/codec/codec_aac_rate.c")
target_include_directories(test_codec_aac_latm PRIVATE
    "${FIRMWARE_COMPONENTS_DIR}/codec/include" "${CMAKE_CURRENT_SOURCE_DIR}/shim" "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(test_codec_aac_latm PRIVATE -Wall -Wextra -Werror)
# The pinned stack's LATM writer, compiled from ESP-IDF when IDF_PATH is set
# (shim_bt supplies the Bluedroid base types it needs; nothing else).
set(AAC_IDF_LATM "$ENV{IDF_PATH}/components/bt/host/bluedroid/btc/profile/std/a2dp")
if(DEFINED ENV{IDF_PATH} AND EXISTS "${AAC_IDF_LATM}/btc_a2dp_latm_raw.c")
    target_sources(test_codec_aac_latm PRIVATE "${AAC_IDF_LATM}/btc_a2dp_latm_raw.c")
    target_include_directories(test_codec_aac_latm PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/shim_bt" "${AAC_IDF_LATM}/include"
        "$ENV{IDF_PATH}/components/bt/host/bluedroid/stack/include")
    target_compile_definitions(test_codec_aac_latm PRIVATE AAC_LATM_STACK=1
        TRUE=1 FALSE=0 A2D_INCLUDED=1 BTC_AV_CODEC_AAC_INCLUDED=1 BTC_AV_SRC_INCLUDED=1 BTC_AV_SINK_INCLUDED=0)
    set_source_files_properties("${AAC_IDF_LATM}/btc_a2dp_latm_raw.c" PROPERTIES COMPILE_OPTIONS "-w")
else()
    host_test_left_out("codec.aac_latm_stack" "IDF_PATH not set or not an ESP-IDF tree")
endif()
add_test(NAME codec.aac_latm_vectors COMMAND test_codec_aac_latm vectors)
add_test(NAME codec.aac_latm_stack COMMAND test_codec_aac_latm stack)
set_tests_properties(codec.aac_latm_stack PROPERTIES SKIP_REGULAR_EXPRESSION "IDF_PATH not set at configure time: skipped")
add_test(NAME codec.aac_alloc_exact COMMAND test_codec_aac_latm alloc)

# The AAC back end and the codec layer with AAC built in (codec_host_aac).
add_executable(test_codec_aac test_codec_aac.c)
target_link_libraries(test_codec_aac PRIVATE codec_host_aac sbc_lib_stub_aac m)
# faac_port_pool.h: the host's switch that fails requests for internal RAM.
target_include_directories(test_codec_aac PRIVATE "${FIRMWARE_COMPONENTS_DIR}/faac/port")
target_compile_options(test_codec_aac PRIVATE ${CODEC_TEST_WARNINGS})
foreach(part caps open peer stream area select offer)
    add_test(NAME codec.aac_${part} COMMAND test_codec_aac ${part})
endforeach()
# The codec tests of the other back ends against the build with AAC, and
# the LDAC streams through the back end in that build (LDAC keeps its own
# block; the AAC work block stays AAC's).
foreach(t vendor plan select ldac_vendor)
    add_executable(test_codec_${t}_aac test_codec_${t}.c)
    target_link_libraries(test_codec_${t}_aac PRIVATE codec_host_aac sbc_lib_stub_aac)
    target_compile_options(test_codec_${t}_aac PRIVATE ${CODEC_TEST_WARNINGS})
endforeach()
add_test(NAME codec.vendor_ops_aac COMMAND test_codec_vendor_aac)
add_test(NAME codec.packet_plan_aac COMMAND test_codec_plan_aac)
add_test(NAME codec.vendor_ops_ldac_aac COMMAND test_codec_ldac_vendor_aac)
foreach(part pref_ranking select_endpoints switch_cfg probe caps_record rate_usable)
    add_test(NAME codec.${part}_aac COMMAND test_codec_select_aac ${part})
endforeach()
add_executable(test_codec_ldac_stream_aac test_codec_ldac_stream.c)
target_link_libraries(test_codec_ldac_stream_aac PRIVATE codec_host_aac sbc_lib_stub_aac)
target_compile_options(test_codec_ldac_stream_aac PRIVATE ${CODEC_TEST_WARNINGS})
foreach(rate 44100 48000 88200 96000)
    foreach(level hq sq mq)
        set(tname codec.ldac_stream_with_aac.${rate}.${level}.24)
        add_test(NAME ${tname}
            COMMAND test_codec_ldac_stream_aac --rate ${rate} --fmt s24 --level ${level}
                    "${LDAC_DATA_DIR}/int_${rate}.s24le" "${LDAC_DATA_DIR}/ref_int_${rate}_${level}_24.ldac" 661 996)
        set_tests_properties(${tname} PROPERTIES FIXTURES_REQUIRED "ldac_sig_${rate};ldac_ref_int_${rate}_${level}_24")
    endforeach()
    add_test(NAME codec.ldac_stream_walk_with_aac.${rate}.24
        COMMAND test_codec_ldac_stream_aac --rate ${rate} --fmt s24 --level hq --walk
                "${LDAC_DATA_DIR}/int_${rate}.s24le" "${LDAC_DATA_DIR}/walk_${rate}_24.ldac" 661 996)
    set_tests_properties(codec.ldac_stream_walk_with_aac.${rate}.24 PROPERTIES
        FIXTURES_REQUIRED "ldac_sig_${rate};ldac_walk_${rate}_24")
endforeach()
