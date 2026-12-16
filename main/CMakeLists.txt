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
