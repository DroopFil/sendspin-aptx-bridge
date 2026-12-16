# Settings store (NVS), serial console, Wi-Fi station bring-up and the
# set-up access point (cfg_ap.h); see the
# headers in include/ and README.md. cfg_values.c, cfg_settings.c,
# cfg_known.c, cfg_table.c, cfg_ap_rule.c and cfg_wifi_pin.c are also built by the host tests (test/host/config) against an in-memory
# replacement for cfg_port_esp.c.

idf_component_register(
    SRCS
        "cfg_values.c"
        "cfg_settings.c"
        "cfg_known.c"
        "cfg_table.c"
        "cfg_port_esp.c"
        "cfg_console.c"
        "cfg_wifi.c"
        "cfg_restart.c"
        "cfg_ap_rule.c"
        "cfg_wifi_pin.c"
        "cfg_ap.c"
    INCLUDE_DIRS
        "include"
    REQUIRES
        console
    PRIV_REQUIRES
        esp_wifi
        nvs_flash
        esp_netif
        esp_event
        esp_timer
        esp_hw_support
        heap
        heap_low
        log)
