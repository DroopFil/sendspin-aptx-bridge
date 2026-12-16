# The Sendspin to Bluetooth bridge.
#
# coex_policy is required so that its Kconfig options exist in every build
# (the build includes only what main requires): with
# CONFIG_BRIDGE_COEX_POLICY off it compiles nothing and links no wrapper.
# netcon likewise: without CONFIG_NETCON it compiles nothing.
# app_coex.c compiles to nothing without CONFIG_BRIDGE_COEX_POLICY,
# app_web.c without CONFIG_BRIDGE_WEB_UI, app_spk.c without
# CONFIG_BRIDGE_WEB_UI_SPEAKER_CTL.
set(app_srcs "app/app_main_bridge.c" "app/app_known.c" "app/app_offer.c" "app/app_stats.c" "app/app_web.c" "app/app_spk.c"
    "app/app_console.c" "app/app_log.c" "app/app_coex.c" "app/app_layout.c" "mem_report.c")

# BRIDGE_BENCH_AAC (cache variable, default OFF): the `bench aac` console
# command, the AAC benchmark of test/bench inside the bridge, for a module
# reached only over the network (app/app_bench_aac.c). Needs AAC in the
# image (CONFIG_CODEC_AAC, on by default); the cases run from the bench project's own source.
set(BRIDGE_BENCH_AAC OFF CACHE BOOL "bench aac console command (needs CONFIG_CODEC_AAC)")
set(bench_in_app OFF)
if(BRIDGE_BENCH_AAC AND CONFIG_CODEC_AAC)
    set(bench_in_app ON)
    list(APPEND app_srcs "app/app_bench_aac.c" "${CMAKE_CURRENT_LIST_DIR}/../test/bench/main/bench_aac.c")
endif()

# BRIDGE_BENCH_LDAC (cache variable, default OFF): the `ldacbench` console
# command, the LDAC encoder on a test signal without a speaker
# (app/app_bench_ldac.c); with LDAC_PROFILE=ON also the stage profile.
set(BRIDGE_BENCH_LDAC OFF CACHE BOOL "ldacbench console command")
set(ldac_bench_in_app OFF)
if(BRIDGE_BENCH_LDAC AND CONFIG_CODEC_LDAC)
    set(ldac_bench_in_app ON)
    list(APPEND app_srcs "app/app_bench_ldac.c")
endif()

idf_component_register(
    SRCS
        ${app_srcs}
    INCLUDE_DIRS "."
    PRIV_REQUIRES
        board_modem
        bt_source
        bt
        codec
        ldac
        esp_coex
        coex_policy
        audio_pipe
        config
        sendspin_player
        speaker_ctl
        sprof
        heap_low
        netcon
        panic_note
        nvs_flash
        ota
        esp_wifi
        esp_netif
        esp_event
        esp_timer
        esp_psram
        esp_partition
        esp_app_format
        esp_driver_uart
        esp_ringbuf
        fastaead
        freertos
        hot_path
        log
        spi_flash
        web_ui
        faac)
if(ldac_bench_in_app)
    target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../test/host/ldac"
        "${CMAKE_CURRENT_LIST_DIR}/../components/ldac/port")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE BRIDGE_BENCH_LDAC=1)
    if(LDAC_PROFILE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE BRIDGE_BENCH_LDAC_PROFILE=1)
    endif()
endif()
if(bench_in_app)
    set(_root "${CMAKE_CURRENT_LIST_DIR}/..")
    target_include_directories(${COMPONENT_LIB} PRIVATE "${_root}/test/bench/main" "${_root}/test/host/faac"
        "${_root}/test/host/ldac")
    set_source_files_properties("${_root}/test/bench/main/bench_aac.c" PROPERTIES COMPILE_DEFINITIONS
        "BENCH_AAC_ONLY=1;BENCH_VARIANT=\"app\";BENCH_AAC_STACK=12288")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE BRIDGE_BENCH_AAC=1)
endif()
